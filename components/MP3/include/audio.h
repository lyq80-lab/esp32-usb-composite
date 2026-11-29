#pragma once

/**
 * @file audio.h
 * @brief 音频硬件层：I2S 总线 + ES8388 编解码器
 *
 * 引脚（以开发板原理图为准）：
 *   MCLK=GPIO3, BCLK=GPIO46, LRCK=GPIO9
 *   DAC 数据(ES8388 SDIN)=GPIO10
 *   ADC 数据(ES8388 SDOUT)=GPIO14
 *   I2C:  SCL=GPIO42, SDA=GPIO41, 7-bit 地址 0x10
 *   功放: SPK_EN 由 ES8388 控制（寄存器 0x04/0x08）
 *
 * I2S 负责收发 PCM，ES8388 负责采样率/音量/通道/MIC 增益，
 * 两者总是一起用，所以合成一个头。
 */

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* I2S 音频总线（ESP-IDF 5.3 新 API）                                            */
/* -------------------------------------------------------------------------- */

#define AUDIO_I2S_MCLK   GPIO_NUM_3
#define AUDIO_I2S_BCLK   GPIO_NUM_46
#define AUDIO_I2S_WS     GPIO_NUM_9
#define AUDIO_I2S_DOUT   GPIO_NUM_10
#define AUDIO_I2S_DIN    GPIO_NUM_14

/**
 * @brief 初始化 I2S TX（16-bit 立体声）
 * @param sample_rate 采样率，例如 44100
 */
esp_err_t audio_i2s_init(uint32_t sample_rate);

// 运行时修改采样率
esp_err_t audio_i2s_set_sample_rate(uint32_t sample_rate);

/**
 * @brief 写 PCM 数据
 * @param data     PCM 数据（16-bit 小端交错立体声）
 * @param len      字节数
 * @param timeout_ms 超时
 * @return 实际写入的字节数
 */
size_t audio_i2s_write(const void *data, size_t len, uint32_t timeout_ms);

/**
 * @brief 读 PCM 数据（录音用，I2S RX）
 * @param data     PCM 缓冲区（16-bit 小端交错立体声）
 * @param len      期望字节数
 * @param timeout_ms 超时
 * @return 实际读取的字节数
 */
size_t audio_i2s_read(void *data, size_t len, uint32_t timeout_ms);

// 使能 I2S RX（开始录音）
esp_err_t audio_i2s_rx_start(void);

// 关闭 I2S RX（结束录音）
esp_err_t audio_i2s_rx_stop(void);

// 停止并释放 I2S
void audio_i2s_deinit(void);

/* -------------------------------------------------------------------------- */
/* ES8388 音频编解码器                                                          */
/* -------------------------------------------------------------------------- */

#define ES8388_I2C_ADDR   0x10   // 7-bit 地址

// 初始化 ES8388（I2C + 寄存器配置），幂等
esp_err_t es8388_init(void);

// 写寄存器
esp_err_t es8388_write_reg(uint8_t reg, uint8_t val);

// 读寄存器
esp_err_t es8388_read_reg(uint8_t reg, uint8_t *val);

// 设置耳机音量 0~33
void es8388_hpvol_set(uint8_t volume);

// 设置喇叭音量 0~33
void es8388_spkvol_set(uint8_t volume);

// DAC/ADC 使能配置（dacen=1 开 DAC，adcen=1 开 ADC）
void es8388_adda_cfg(uint8_t dacen, uint8_t adcen);

// DAC 输出通道配置（o1en/o2en=1 开启通道）
void es8388_output_cfg(uint8_t o1en, uint8_t o2en);

// ADC 输入通道选择（0=通道1/MIC，1=通道2）
void es8388_input_cfg(uint8_t in);

// MIC PGA 增益（0~8）
void es8388_mic_gain(uint8_t gain);

// ALC 配置（sel: 0关/1右/2左/3立体声；maxgain/minigain: 0~7）
void es8388_alc_ctrl(uint8_t sel, uint8_t maxgain, uint8_t mingain);

// SAI 数据格式（fmt: 0=I2S/Philips；len: 3=16bit）
void es8388_sai_cfg(uint8_t fmt, uint8_t len);

// 3D 环绕深度 0~7
void es8388_3d_set(uint8_t depth);

// 强制重新初始化（从异常/保护状态恢复）
esp_err_t es8388_reinit(void);

// 复位/暂停编解码器
esp_err_t es8388_deinit(void);

#ifdef __cplusplus
}
#endif
