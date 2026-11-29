/**
 * @file es8388.c
 * @brief ES8388 音频编解码器驱动（I2C 寄存器配置）
 *
 * 移植自正点原子官方 dht11/30_music 例程的 BSP/ES8388，
 * 改为直接使用 ESP-IDF 的 I2C 旧 API，并做幂等初始化：
 *   - 如果 key_button 已经初始化了 I2C_NUM_0，这里直接复用
 *   - ES8388 的 7-bit 地址是 0x10（官方常量 0x20 是 8-bit 写法）
 */

#include "audio.h"

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "ES8388";

#define ES8388_I2C_PORT   I2C_NUM_0
#define ES8388_I2C_SCL    GPIO_NUM_42
#define ES8388_I2C_SDA    GPIO_NUM_41
#define ES8388_I2C_FREQ   100000

static bool s_i2c_ready = false;
static bool s_inited    = false;

/* -------------------------------------------------------------------------- */
/* I2C                                                                        */
/* -------------------------------------------------------------------------- */

/**
 * @brief 初始化 ES8388 使用的 I2C 总线
 *
 * 与 key_button 组件共用 I2C_NUM_0（SCL=GPIO42, SDA=GPIO41）。
 * 如果按键组件已经安装过驱动，这里会返回 ESP_ERR_INVALID_STATE，
 * 直接视为成功，避免重复安装。
 */
static esp_err_t es8388_i2c_init(void)
{
    if (s_i2c_ready) {
        return ESP_OK;
    }

    i2c_config_t cfg = {
        .mode             = I2C_MODE_MASTER,
        .sda_io_num       = ES8388_I2C_SDA,
        .scl_io_num       = ES8388_I2C_SCL,
        .sda_pullup_en    = GPIO_PULLUP_ENABLE,
        .scl_pullup_en    = GPIO_PULLUP_ENABLE,
        .master.clk_speed = ES8388_I2C_FREQ,
    };
    i2c_param_config(ES8388_I2C_PORT, &cfg);

    esp_err_t ret = i2c_driver_install(ES8388_I2C_PORT, I2C_MODE_MASTER, 0, 0, 0);
    // 已经安装过了
    if (ret == ESP_ERR_INVALID_STATE) {
        ret = ESP_OK;
    }
    if (ret == ESP_OK) {
        s_i2c_ready = true;
    }
    return ret;
}

/**
 * @brief 写 ES8388 寄存器
 * @param reg 寄存器地址
 * @param val 要写入的值
 */
esp_err_t es8388_write_reg(uint8_t reg, uint8_t val)
{
    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    // 发送设备地址 + 写标志
    i2c_master_write_byte(cmd, (ES8388_I2C_ADDR << 1) | I2C_MASTER_WRITE, true);
    // 发送寄存器地址
    i2c_master_write_byte(cmd, reg, true);
    // 发送数据
    i2c_master_write_byte(cmd, val, true);
    i2c_master_stop(cmd);
    // 执行命令链，超时 100ms
    esp_err_t ret = i2c_master_cmd_begin(ES8388_I2C_PORT, cmd, pdMS_TO_TICKS(100));
    // 释放命令链内存
    i2c_cmd_link_delete(cmd);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "写寄存器 0x%02X 失败: %s", reg, esp_err_to_name(ret));
    }
    return ret;
}

/**
 * @brief 读 ES8388 寄存器
 * @param reg 寄存器地址
 * @param val 输出缓冲区
 */
esp_err_t es8388_read_reg(uint8_t reg, uint8_t *val)
{
    if (val == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    i2c_cmd_handle_t cmd = i2c_cmd_link_create();
    i2c_master_start(cmd);
    // 先写入要读取的地址
    i2c_master_write_byte(cmd, (ES8388_I2C_ADDR << 1) | I2C_MASTER_WRITE, true);
    i2c_master_write_byte(cmd, reg, true);
    // 重新拉起
    i2c_master_start(cmd);
    // 发送设备地址 + 读标志
    i2c_master_write_byte(cmd, (ES8388_I2C_ADDR << 1) | I2C_MASTER_READ, true);
    i2c_master_read_byte(cmd, val, I2C_MASTER_NACK);
    i2c_master_stop(cmd);

    esp_err_t ret = i2c_master_cmd_begin(ES8388_I2C_PORT, cmd, pdMS_TO_TICKS(100));
    i2c_cmd_link_delete(cmd);
    return ret;
}

/* -------------------------------------------------------------------------- */
/* ES8388 配置                                                                */
/* -------------------------------------------------------------------------- */

/**
 * @brief 初始化 ES8388（I2C + 寄存器序列）
 *
 * 流程：
 *   1. 初始化/复用 I2C 总线
 *   2. 读寄存器 0x00 探测芯片是否存在
 *   3. 软复位并写入约 20 条配置（电源、时钟、DAC 格式、混频器）
 *   4. 打开 DAC 和两路输出通道（耳机 + 喇叭）
 *
 */
esp_err_t es8388_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    esp_err_t ret = es8388_i2c_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C 初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    // 探测芯片：读一下寄存器 0x00，确认 I2C 上有响应
    uint8_t id = 0;
    ret = es8388_read_reg(0x00, &id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ES8388 无响应（地址 0x%02X），请检查 I2C 接线", ES8388_I2C_ADDR);
        return ret;
    }

    // 软复位 0x80 ，清除复位 0x00
    es8388_write_reg(0x00, 0x80);
    es8388_write_reg(0x00, 0x00);
    vTaskDelay(pdMS_TO_TICKS(100));
    // 配置芯片的主从模式与时钟源
    es8388_write_reg(0x01, 0x58);
    es8388_write_reg(0x01, 0x50);
    // 控制芯片各模块的上电/掉电
    es8388_write_reg(0x02, 0xF3);
    es8388_write_reg(0x02, 0xF0);
    // 关闭 ADC 模块与麦克风偏置电源
    es8388_write_reg(0x03, 0x09);   
    es8388_write_reg(0x00, 0x06);   // 参考 500K 驱动使能
    // 暂时关闭 DAC 的左右声道核心与输出通道
    es8388_write_reg(0x04, 0x00);
    // 配置为 I2S 从机模式
    es8388_write_reg(0x08, 0x00);   // MCLK 不分频
    es8388_write_reg(0x2B, 0x80);   // DACLRC 与 ADCLRC 相同
    // 配置麦克风前置放大器的增益（PGA）与静音控制：默认增益
    es8388_write_reg(0x09, 0x88);
    // 配置 ADC 的数字音频格式（如 16-bit I2S 格式）
    es8388_write_reg(0x0C, 0x4C);
    // 配置 ADC 时钟与主时钟（MCLK）的比例：256
    es8388_write_reg(0x0D, 0x02);
    // 把左右声道的 ADC 数字音量设为初始值（0dB）
    es8388_write_reg(0x10, 0x00);
    es8388_write_reg(0x11, 0x00);
    // 设置 DAC 的音频位深为 16-bit
    es8388_write_reg(0x17, 0x18);  
    // 配置 DAC 时钟与采样率（LRCK）的比例：256
    es8388_write_reg(0x18, 0x02);
    // 设定 DAC 左右声道的初始数字音量（0 dB 基准值）
    es8388_write_reg(0x1A, 0x00);
    es8388_write_reg(0x1B, 0x00);
    // 配置 DAC 内部混音器的路由开关
    // 0xB8 将 DAC 的数字音频信号直接路由到左右输出混频器，并关闭其他冗余输入源
    es8388_write_reg(0x27, 0xB8);
    es8388_write_reg(0x2A, 0xB8);
    vTaskDelay(pdMS_TO_TICKS(100));

    // 参数1：DAC 参数2：ADC。打开DAC
    es8388_adda_cfg(1, 0);
    /* 使用最初验证过能出声的配置：只开 OUT1。
     * 这块板的功放输入取自 OUT1，开 OUT2 反而可能导致输出异常。 */
    es8388_output_cfg(1, 0);
    // 设置音量
    es8388_hpvol_set(15);
    es8388_spkvol_set(15);

    s_inited = true;
    ESP_LOGI(TAG, "ES8388 初始化完成");
    return ESP_OK;
}

/**
 * @brief 强制重新初始化 ES8388（用于从异常/保护状态恢复）
 */
esp_err_t es8388_reinit(void)
{
    s_inited = false;
    return es8388_init();
}

/**
 * @brief 复位并暂停 ES8388（关闭 DAC/ADC）
 */
esp_err_t es8388_deinit(void)
{
    s_inited = false;
    return es8388_write_reg(0x02, 0xFF);   // 复位并暂停
}

/**
 * @brief 配置 DAC/ADC 电源
 * @param dacen 1=DAC 使能，0=关闭
 * @param adcen 1=ADC 使能，0=关闭
 *
 * 对应寄存器 0x02，注意该寄存器是 0=使能、1=掉电。
 */
void es8388_adda_cfg(uint8_t dacen, uint8_t adcen)
{
    // 寄存器 0x02 的 bit0/2 是 DAC，bit1/3 是 ADC；0 = 使能
    //
    uint8_t v = 0;
    v |= (!dacen) << 0;
    v |= (!adcen) << 1;
    v |= (!dacen) << 2;
    v |= (!adcen) << 3;
    es8388_write_reg(0x02, v);
}

/**
 * @brief 配置 DAC 输出通道
 * @param o1en 1=使能通道 1（LOUT1/ROUT1，耳机）
 * @param o2en 1=使能通道 2（LOUT2/ROUT2，功放/喇叭）
 */
void es8388_output_cfg(uint8_t o1en, uint8_t o2en)
{
    uint8_t v = 0;
    v |= o1en * (3 << 4);
    v |= o2en * (3 << 2);
    es8388_write_reg(0x04, v);
}

/**
 * @brief ADC 输入通道选择
 * @param in 0=通道1（MIC），1=通道2
 */
void es8388_input_cfg(uint8_t in)
{
    es8388_write_reg(0x0A, (uint8_t)((5 * in) << 4));
}

/**
 * @brief MIC PGA 增益
 * @param gain 0~8（0~24dB，3dB/step）
 */
void es8388_mic_gain(uint8_t gain)
{
    gain &= 0x0F;
    gain |= (uint8_t)(gain << 4);
    es8388_write_reg(0x09, gain);
}

/**
 * @brief ALC 配置
 * @param sel      0=关，1=右，2=左，3=立体声
 * @param maxgain  0~7
 * @param mingain  0~7
 */
void es8388_alc_ctrl(uint8_t sel, uint8_t maxgain, uint8_t mingain)
{
    uint8_t v = (uint8_t)(((sel & 0x03) << 6) |
                          ((maxgain & 0x07) << 3) |
                          (mingain & 0x07));
    es8388_write_reg(0x12, v);
}

/**
 * @brief SAI 数据格式
 * @param fmt 0=I2S/Philips
 * @param len 3=16bit
 */
void es8388_sai_cfg(uint8_t fmt, uint8_t len)
{
    fmt &= 0x03;
    len &= 0x07;
    es8388_write_reg(0x17, (uint8_t)((fmt << 1) | (len << 3)));
}

/**
 * @brief 设置耳机音量（LOUT1/ROUT1）
 * @param volume 0~33，数值越大越响
 */
void es8388_hpvol_set(uint8_t volume)
{
    if (volume > 33) {
        volume = 33;
    }
    es8388_write_reg(0x2E, volume);
    es8388_write_reg(0x2F, volume);
}

/**
 * @brief 设置喇叭音量（LOUT2/ROUT2，经 MD8002A 功放）
 * @param volume 0~33，数值越大越响
 */
void es8388_spkvol_set(uint8_t volume)
{
    if (volume > 33) {
        volume = 33;
    }
    es8388_write_reg(0x30, volume);
    es8388_write_reg(0x31, volume);
}

/**
 * @brief 设置 3D 环绕强度
 * @param depth 0~7，0=关闭，7=最强
 */
void es8388_3d_set(uint8_t depth)
{
    depth &= 0x7;
    es8388_write_reg(0x1D, depth << 2);
}
