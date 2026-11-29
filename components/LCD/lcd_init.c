/**
 * @file lcd_init.c
 * @brief ST7735 屏幕底层 + LVGL 9 移植层
 *
 * 初始化顺序：
 *   lcd_init()  -> SPI2、面板 IO、ST7735 基础初始化
 *   lvgl_init() -> 调用 lcd_init()，再把面板注册到 esp_lvgl_port
 *
 * 关于横屏和镜像：
 *   面板原生是 128x160。横屏通过 swap_xy=true 交换行列，LVGL 逻辑分辨率
 *   变为 160x128；最终镜像由 lvgl_port_add_disp() 按
 *   disp_cfg.rotation.mirror_x/mirror_y 调用 esp_lcd_panel_mirror()。
 *   lcd_reinit() 用于异常恢复，必须使用和 LVGL 相同的 swap/mirror/gap。
 *
 * 引脚（当前板级接线）：
 *   SCLK=GPIO4, MOSI=GPIO5, CS=GPIO21, DC=GPIO40
 *   LCD 的 RESET/背光/电源由 XL9555 P1.0~P1.3 控制（见 key_button）。
 */

#include "lcd.h"
#include "lcd.h"

#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7735.h"

static const char *TAG      = "LCD";
static const char *TAG_LVGL = "LVGL";

static esp_lcd_panel_handle_t s_panel = NULL;
/* esp_lvgl_port 2.x 的 lvgl_port_add_disp() 要求 io_handle 非空，
 * 所以这里必须把它保存下来，不能作为局部变量丢掉。 */
static esp_lcd_panel_io_handle_t s_io_handle = NULL;
static lv_disp_t *s_disp = NULL;

/* ==========================================================================
 * 底层硬件引脚定义
 * ========================================================================== */
#define LCD_PIN_SCLK   GPIO_NUM_4
#define LCD_PIN_MOSI   GPIO_NUM_5
#define LCD_PIN_CS     GPIO_NUM_21
#define LCD_PIN_DC     GPIO_NUM_40

// ST7735 的 SPI 规格约 20MHz；40MHz 会超规格，导致白屏/花屏。
#define LCD_PIXEL_CLK  (20 * 1000 * 1000)

// SPI + ST7735 配置
esp_err_t lcd_init(void)
{
    esp_err_t ret;

    ESP_LOGI(TAG, "Initialize SPI bus");
    // 配置底层SPI物理总线与DMA
    spi_bus_config_t buscfg = {
        .sclk_io_num = LCD_PIN_SCLK,
        .mosi_io_num = LCD_PIN_MOSI,    // 数据输出引脚
        .miso_io_num = -1,              // 数据输入引脚，-1表示不分配
        .quadwp_io_num = -1,            // 四线 SPI 的写保护引脚，-1表示用不到
        .quadhd_io_num = -1,            // 四线 SPI 的保持引脚，-1表示用不到。
        // 单次 DMA 传输的最大字节数
        .max_transfer_sz = LCD_H_RES * LCD_V_RES * sizeof(uint16_t)
    };
    ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Install panel IO");
    // 创建LCD设备通信接口 (IO层)
    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = LCD_PIN_CS,
        .pclk_hz = LCD_PIXEL_CLK,
        .lcd_cmd_bits = 8,      // 发送“指令”时的位宽
        .lcd_param_bits = 8,    // 发送“参数/数据”时的位宽
        // Mode 0 表示时钟空闲时为低电平，且在时钟的上升沿采样数据（ST7735 的标准配置）
        .spi_mode = 0, 
        // 事务队列深度：允许最多 10 个 SPI 传输请求在底层排队         
        .trans_queue_depth = 10,
    };
    ret = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                   &io_config, &s_io_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "IO init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 实例化ST7735面板驱动对象 (Panel层)
    ESP_LOGI(TAG, "Install ST7735 driver");
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = -1,                   // Reset 相当于直接跟电压相连，所以直接写 -1
        .color_space = ESP_LCD_COLOR_SPACE_RGB, // ST7735 使用 RGB 顺序
        .bits_per_pixel = 16,                   // RGB565
    };
    ret = esp_lcd_new_panel_st7735(s_io_handle, &panel_config, &s_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ST7735 init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    // 给屏幕“强制重启”
    ESP_LOGI(TAG, "Reset and init panel");
    ret = esp_lcd_panel_reset(s_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel reset failed: %s", esp_err_to_name(ret));
        return ret;
    }
    // 给屏幕“配置参数”
    ret = esp_lcd_panel_init(s_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    // 给屏幕“解除休眠”
    ret = esp_lcd_panel_disp_on_off(s_panel, true);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel display on failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 位置偏移量
    esp_lcd_panel_set_gap(s_panel, 1, 2);

    ESP_LOGI(TAG, "LCD Initialization Success");
    return ESP_OK;
}

esp_err_t lcd_reinit(void)
{
    if (s_panel == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = esp_lcd_panel_init(s_panel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel re-init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 横屏：与 lvgl_init() 中 disp_cfg.rotation 的配置保持一致
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, true, false);
    esp_lcd_panel_set_gap(s_panel, 1, 2);

    ret = esp_lcd_panel_disp_on_off(s_panel, true);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "LCD re-initialized");
    }
    return ret;
}

// LVGL 配置
esp_err_t lvgl_init(void)
{
    // lcd初始化
    esp_err_t ret = lcd_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_LVGL, "LCD hardware init failed");
        return ret;
    }

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();

    // LVGL 端口（esp_lvgl_port 2.x内部会创建 taskLVGL）
    ret = lvgl_port_init(&lvgl_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_LVGL, "lvgl_port_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    // 屏幕添加到 LVGL 
    lvgl_port_display_cfg_t disp_cfg = {
        // 句柄
        .io_handle     = s_io_handle,
        .panel_handle  = s_panel,
        // 缓冲区128 * 20 = 2560 个像素（约 5KB）
        .buffer_size   = LCD_H_RES * 20, 
        // 双缓冲
        .double_buffer = true,
        .hres          = LCD_H_RES,
        .vres          = LCD_V_RES,
        .monochrome    = false,
        // 横屏，控制x和y
        .rotation = {
            .swap_xy  = true,
            .mirror_x = true,
            .mirror_y = false,
        },
        // 颜色与像素格式
        .flags = {
            .buff_dma = true,
            // ESP32 内部是小端模式，而 ST7735 的 SPI 默认按大端接收
            // 所以需要交换字节
            .swap_bytes = true,
        }
    };

    s_disp = lvgl_port_add_disp(&disp_cfg);
    if (s_disp == NULL) {
        ESP_LOGE(TAG_LVGL, "Failed to add display to LVGL");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG_LVGL, "LVGL initialized successfully");
    return ESP_OK;
}

/**
 * @brief 重新初始化 LCD 并强制 LVGL 重绘
 *
 * 用于面板被意外复位/掉电后恢复显示（UART 命令 LCDRESET）。
 */
void lvgl_lcd_reinit(void)
{
    if (s_disp == NULL) {
        ESP_LOGE(TAG_LVGL, "显示设备未初始化");
        return;
    }
    if (!lvgl_port_lock(0)) {
        ESP_LOGE(TAG_LVGL, "获取 LVGL 锁失败");
        return;
    }

    lcd_reinit();
    lv_obj_invalidate(lv_scr_act());
    lvgl_port_unlock();
}

