#include <stdio.h>
#include <led_breath.h>
#include "button.h"
#include <freertos/task.h>
#include <driver/gpio.h>
#include <driver/i2c.h>

/* 菜单按键队列：button_task 写入，UI 定时器读取。
 * 句柄保持在本文件内，外部通过 ui_key_get_queue() 访问。 */
static QueueHandle_t s_ui_key_queue = NULL;

/* PTT 事件队列：长按 KEY0 产生，语音模块读取 */
static QueueHandle_t s_ptt_queue = NULL;

/* 长按多久算 PTT（毫秒） */
#define PTT_HOLD_MS   1200

void ui_key_queue_init(void)
{
    if (s_ui_key_queue == NULL) {
        s_ui_key_queue = xQueueCreate(8, sizeof(ui_key_t));
    }
    if (s_ptt_queue == NULL) {
        s_ptt_queue = xQueueCreate(4, sizeof(btn_ptt_evt_t));
    }
}

QueueHandle_t ui_key_get_queue(void)
{
    return s_ui_key_queue;
}

QueueHandle_t ui_key_get_ptt_queue(void)
{
    return s_ptt_queue;
}

// XL9555 状态丢失时置位，通知 UI 重新初始化 LCD
static volatile bool s_lcd_reinit_request = false;

#define IIC_SCL_IO  42              // I2C 时钟线 GPIO
#define IIC_SDA_IO  41              // I2C 数据线 GPIO
#define IIC_MASTER_NUM  I2C_NUM_0   // 使用 I2C 控制器 0
#define IIC_MASTER_FREQ 100000      // I2C 时钟频率 100kHz
#define XL9555_ADDR 0x20            // XL9555 的 7 位 I2C 地址

//XL9555 寄存器地址
#define XL9555_INPUT_PORT1  0x01    // IO1 端口的输入寄存器
#define XL9555_CONFIG_PORT1 0x07    // IO1 端口的配置寄存器（1=输入，0=输出）

//IIC初始化
static void i2c_init(void)
{
    i2c_config_t i2c_cfg ={
        .mode = I2C_MODE_MASTER,
        .sda_io_num = IIC_SDA_IO,
        .scl_io_num = IIC_SCL_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = IIC_MASTER_FREQ,
    };

    i2c_param_config(IIC_MASTER_NUM,&i2c_cfg);
    // 安装 I2C 驱动，不使用缓冲区（0,0），不使用中断
    i2c_driver_install(IIC_MASTER_NUM,i2c_cfg.mode,0,0,0);
}


static void XL9555_write(uint8_t reg, uint8_t data)
{
    // 创建 I2C 命令链
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    // 发送设备地址 + 写标志
    i2c_master_write_byte(cmd,(XL9555_ADDR<<1)|I2C_MASTER_WRITE,true);
    // 发送寄存器地址
    i2c_master_write_byte(cmd,reg,true);
    // 发送数据
    i2c_master_write_byte(cmd,data,true);
    // 停止条件
    i2c_master_stop(cmd);
    // 执行命令链，超时 100ms
    i2c_master_cmd_begin(IIC_MASTER_NUM,cmd,pdMS_TO_TICKS(100));
    // 释放命令链内存
    i2c_cmd_link_delete(cmd);
}

static uint8_t XL9555_read(uint8_t reg)
{
    uint8_t data = 0;
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();

    // 第一阶段：写入要读取的寄存器地址
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd,(XL9555_ADDR<<1|I2C_MASTER_WRITE),true);
    i2c_master_write_byte(cmd,reg,true);

    // 第二阶段：重新起始，然后读取数据
    i2c_master_start(cmd);
    i2c_master_write_byte(cmd,(XL9555_ADDR<<1)|I2C_MASTER_READ,true);
    // 读取一个字节，发送 NACK 表示结束
    i2c_master_read_byte(cmd,&data,I2C_MASTER_NACK);
    i2c_master_stop(cmd);

    i2c_master_cmd_begin(IIC_MASTER_NUM,cmd,pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    return data;
}

/* P1.0~P1.3 = LCD_BL / CT_RST / SLCD_RST / SLCD_PWR：
 * 必须配置为输出并保持高电平；P1.4~P1.7 保持输入给按键。 */
static volatile bool s_backlight_on = true;

static void xl9555_lcd_pins_init(void)
{
    uint8_t out1 = XL9555_read(0x03);   // Output Port 1
    out1 |= 0x0F;
    // 息屏期间被 XL9555 状态恢复重跑时，别把背光又点亮
    if (!s_backlight_on) {
        out1 &= (uint8_t)~(1u << 0);
    }
    XL9555_write(0x03, out1);           // 先置高，再切换方向
    XL9555_write(XL9555_CONFIG_PORT1, 0xF0);
}

void xl9555_lcd_backlight(bool on)
{
    // LCD_BL = P1.0，高电平点亮
    uint8_t out1 = XL9555_read(0x03);
    if (on) {
        out1 |= (1u << 0);
    } else {
        out1 &= (uint8_t)~(1u << 0);
    }
    XL9555_write(0x03, out1);
    s_backlight_on = on;
}

bool xl9555_lcd_backlight_is_on(void)
{
    return s_backlight_on;
}

void xl9555_lcd_reset(void)
{
    uint8_t out1 = XL9555_read(0x03);

    // SLCD_RST = P1.2：拉低 → 延时 → 拉高
    XL9555_write(0x03, (uint8_t)(out1 & ~(1u << 2)));
    vTaskDelay(pdMS_TO_TICKS(20));
    XL9555_write(0x03, (uint8_t)(out1 | (1u << 2)));

    // 顺便把背光/电源/方向重新确保一遍
    xl9555_lcd_pins_init();
}

bool xl9555_take_lcd_reinit_request(void)
{
    bool req = s_lcd_reinit_request;
    s_lcd_reinit_request = false;
    return req;
}

void xl9555_spk_enable(bool on)
{
    // SPK_EN = P0.2，低电平使能 MD8002A
    uint8_t cfg0 = XL9555_read(0x06);
    cfg0 &= ~(1u << 2);                     // P0.2 配置为输出
    XL9555_write(0x06, cfg0);

    uint8_t out0 = XL9555_read(0x02);
    if (on) {
        out0 &= ~(1u << 2);                 // 0 = 功放工作
    } else {
        out0 |= (1u << 2);                  // 1 = 功放关闭
    }
    XL9555_write(0x02, out0);

    // 读回确认 I2C 写入生效（bit2=0 表示功放已使能）
    uint8_t rb = XL9555_read(0x02);
    printf("SPK_EN: on=%d, P0=0x%02X (bit2=%d)\n",
           (int)on, rb, (rb >> 2) & 1);
}

void button_task(void *pvParameter)
{
    i2c_init();

    /* ---- LCD 控制脚：P1.0~P1.3 必须配置为输出并保持高电平 ----
     * 正点原子 DNESP32S3 的接线（见官方 BSP xl9555.h）：
     *   P1.0 = LCD_BL   背光
     *   P1.1 = CT_RST   触摸复位
     *   P1.2 = SLCD_RST LCD 复位
     *   P1.3 = SLCD_PWR LCD 电源
     * P1.4~P1.7 才是 KEY 输入。
     *
     * 之前这里写 0xFF（整个 P1 口全设为输入），会把上面 4 根线变成高阻。
     * 上电初期还能靠锁存/电容维持，几秒后电平漂移 → LCD 复位或掉电 → 白屏。
     * 正确写法：低 4 位输出、高 4 位输入（0xF0），且输出锁存保持高电平。
     */
    xl9555_lcd_pins_init();

    /* ---- 音频功放 MD8002A ----
     * SPK_EN 接在 XL9555 的 P0.2（bit2），低电平使能。
     * 功放状态由 MP3 组件根据“耳机/扬声器”设置管理，
     * 这里不要覆盖，否则设置会在启动几秒后被改回。 */

    // 低 4 位：bit0=KEY3(P1.4) bit1=KEY2(P1.5) bit2=KEY1(P1.6) bit3=KEY0(P1.7)
    uint8_t raw_keys_prev = 0;    // 上一次原始采样
    uint8_t stable_keys   = 0;    // 消抖后的稳定状态
    TickType_t last_evt_tick = 0;
    TickType_t last_lcd_check = xTaskGetTickCount();
    uint8_t last_lcd_levels = 0x0F;

    // KEY0（返回键）的长按识别
    bool back_down = false;         // 是否按住
    TickType_t back_tick = 0;       // 按下的时刻
    bool ptt_started = false;       // 是否已经发出 PTT_DOWN

    while(1){
        /* ---- LCD 控制脚看门狗 ----
         * 如果 XL9555 因为供电波动/Brownout 复位，配置寄存器会回到默认值，
         * P1.0/P1.2/P1.3 重新变成输入 → LCD 掉电/复位 → 白屏。
         * 每秒检查一次，发现状态丢失就打印并重新配置。 */
        TickType_t now = xTaskGetTickCount();
        if (now - last_lcd_check >= pdMS_TO_TICKS(1000)) {
            last_lcd_check = now;

            uint8_t cfg1 = XL9555_read(XL9555_CONFIG_PORT1);
            uint8_t out1 = XL9555_read(0x03);
            /* 只校验 P1.1~P1.3（CT_RST/SLCD_RST/SLCD_PWR）：
             * bit0 是背光，息屏时本来就会被拉低，不能算"状态丢失"，
             * 否则每秒误判一次 → 反复重初始化 LCD（白屏闪烁）。 */
            if (cfg1 != 0xF0 || (out1 & 0x0E) != 0x0E) {
                printf("XL9555 state lost: cfg1=%02X out1=%02X -> re-apply\n",
                       cfg1, out1);
                xl9555_lcd_pins_init();
                // 面板很可能已经掉电/复位，需要重新走 ST7735 初始化
                s_lcd_reinit_request = true;
            }
        }

        // 读取 IO1 端口的当前电平状态
        uint8_t port1 = XL9555_read(XL9555_INPUT_PORT1);

        /* 监控 LCD 控制脚的实际电平：P1.0=BL, P1.2=SLCD_RST, P1.3=SLCD_PWR。
         * 如果这些位从 1 变 0，说明 LCD 被复位/掉电，白屏原因即可定位。 */
        uint8_t lcd_levels = port1 & 0x0F;
        if (lcd_levels != last_lcd_levels) {
            printf("LCD ctrl pins changed: in1=%02X (BL=%d CT_RST=%d RST=%d PWR=%d)\n",
                   port1,
                   (port1 >> 0) & 1, (port1 >> 1) & 1,
                   (port1 >> 2) & 1, (port1 >> 3) & 1);
            last_lcd_levels = lcd_levels;
        }

        /* 按键：P1.4~P1.7，低电平有效。
         *   KEY3(P1.4)=上  KEY2(P1.5)=确认
         *   KEY1(P1.6)=下  KEY0(P1.7)=返回
         * 取反后低 4 位就是“当前按下”的位图。 */
        uint8_t keys = (uint8_t)((~port1) >> 4) & 0x0F;

        /* 连续两次采样一致才认为状态稳定：
         *   - 机械抖动（几 ms）不会产生边沿
         *   - 相邻事件至少间隔 100ms，避免一次长按被拆成多次 */
        if (keys == raw_keys_prev && keys != stable_keys) {
            uint8_t prev     = stable_keys;
            uint8_t pressed  = keys & (uint8_t)(~prev);
            uint8_t released = (uint8_t)(~keys) & prev;
            stable_keys = keys;

            /* KEY3/KEY2/KEY1：按下即上报给 UI */
            uint8_t other = pressed & 0x07;
            if (other && (now - last_evt_tick) >= pdMS_TO_TICKS(100)) {
                ui_key_t ev = UI_KEY_OK;
                bool sent = true;

                if (other & 0x01) {            // KEY3 = P1.4
                    ev = UI_KEY_UP;
                } else if (other & 0x04) {     // KEY1 = P1.6
                    ev = UI_KEY_DOWN;
                } else if (other & 0x02) {     // KEY2 = P1.5
                    ev = UI_KEY_OK;
                } else {
                    sent = false;
                }

                if (sent && s_ui_key_queue != NULL) {
                    xQueueSend(s_ui_key_queue, &ev, 0);
                    last_evt_tick = now;
                    printf("KEY: %s\n",
                           (ev == UI_KEY_UP)   ? "UP(KEY3)" :
                           (ev == UI_KEY_DOWN) ? "DOWN(KEY1)" : "OK(KEY2)");
                }
            }

            /* KEY0（返回 / PTT）：按下先记时刻，松开时再区分短按与长按 */
            if (pressed & 0x08) {
                back_down = true;
                back_tick = now;
                ptt_started = false;
            }
            if ((released & 0x08) && back_down) {
                back_down = false;
                if (ptt_started) {
                    // 长按结束：交给语音模块开始识别
                    btn_ptt_evt_t ev = BTN_PTT_UP;
                    if (s_ptt_queue != NULL) {
                        xQueueSend(s_ptt_queue, &ev, 0);
                    }
                    printf("PTT: UP\n");
                } else if (s_ui_key_queue != NULL) {
                    // 短按：还是原来的"返回"
                    ui_key_t ev = UI_KEY_BACK;
                    xQueueSend(s_ui_key_queue, &ev, 0);
                    last_evt_tick = now;
                    printf("KEY: BACK(KEY0)\n");
                }
                ptt_started = false;
            }
        }

        /* 长按 KEY0 达到阈值：只发一次 PTT_DOWN */
        if (back_down && !ptt_started &&
            (now - back_tick) >= pdMS_TO_TICKS(PTT_HOLD_MS)) {
            ptt_started = true;
            btn_ptt_evt_t ev = BTN_PTT_DOWN;
            if (s_ptt_queue != NULL) {
                xQueueSend(s_ptt_queue, &ev, 0);
            }
            printf("PTT: DOWN\n");
        }

        raw_keys_prev = keys;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}