/**
 * @file audio_i2s.c
 * @brief I2S 音频输出（ESP-IDF 5.3 新 API）
 */

#include "audio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "esp_log.h"

static const char *TAG = "AUDIO_I2S";

static i2s_chan_handle_t s_tx = NULL;       // 播放（TX）
static i2s_chan_handle_t s_rx = NULL;       // 录音（RX）
static uint32_t          s_sample_rate = 0; // 当前采样率
static bool              s_rx_enabled = false;

/**
 * @brief 初始化 I2S TX 通道（16-bit 立体声，Philips 标准格式）
 * @param sample_rate 采样率（Hz），例如 44100
 *
 * 内部完成：创建通道 -> 配置标准模式 -> 使能通道。
 * MCLK = sample_rate × 256，与 ES8388 的寄存器 0x18 配置对应。
 */
esp_err_t audio_i2s_init(uint32_t sample_rate)
{
    if (s_tx != NULL) {
        return ESP_OK;
    }

    /* DMA 缓冲：8 个描述符 × 256 帧，44.1kHz 下约 46ms 余量。
     * 录音时 RX 也需要足够的缓冲，避免 SD 写入抖动导致溢出。 */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.auto_clear_after_cb = true;
    chan_cfg.dma_desc_num = 8;
    chan_cfg.dma_frame_num = 256;

    // 同时创建 TX（播放）和 RX（录音）通道
    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_tx, &s_rx);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel 失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                         I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = AUDIO_I2S_MCLK,
            .bclk = AUDIO_I2S_BCLK,
            .ws   = AUDIO_I2S_WS,
            .dout = AUDIO_I2S_DOUT,
            .din  = AUDIO_I2S_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };

    // 配置 TX/RX 标准模式（共用时钟和引脚）
    ret = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "TX init_std_mode 失败: %s", esp_err_to_name(ret));
        goto fail;
    }

    ret = i2s_channel_init_std_mode(s_rx, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "RX init_std_mode 失败: %s", esp_err_to_name(ret));
        goto fail;
    }

    // 默认只开 TX；RX 在开始录音时再使能
    ret = i2s_channel_enable(s_tx);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable 失败: %s", esp_err_to_name(ret));
        goto fail;
    }

    s_sample_rate = sample_rate;
    s_rx_enabled = false;
    ESP_LOGI(TAG, "I2S TX/RX 初始化完成: %u Hz / 16-bit / stereo",
             (unsigned)sample_rate);
    return ESP_OK;

fail:
    if (s_rx != NULL) {
        i2s_del_channel(s_rx);
        s_rx = NULL;
    }
    if (s_tx != NULL) {
        i2s_del_channel(s_tx);
        s_tx = NULL;
    }
    return ret;
}

/**
 * @brief 运行时修改采样率
 * @param sample_rate 希望切换到的新采样率（Hz）
 */
esp_err_t audio_i2s_set_sample_rate(uint32_t sample_rate)
{
    // I2S 通道运行中不能直接改时钟，严格按照以下流程
    if (s_tx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    // 只有新的音频与当前采样率不同，才需要调整
    // 避免每次都要调节采样率
    if (sample_rate == s_sample_rate) {
        return ESP_OK;
    }
    // TX/RX 共用时钟，先全部停掉，再一起重配
    bool rx_was_enabled = s_rx_enabled;
    if (rx_was_enabled && s_rx != NULL) {
        i2s_channel_disable(s_rx);
    }

    esp_err_t ret = i2s_channel_disable(s_tx);
    if (ret != ESP_OK) {
        return ret;
    }

    i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    ret = i2s_channel_reconfig_std_clock(s_tx, &clk_cfg);
    if (ret == ESP_OK && s_rx != NULL) {
        ret = i2s_channel_reconfig_std_clock(s_rx, &clk_cfg);
    }
    if (ret == ESP_OK) {
        s_sample_rate = sample_rate;
    }

    i2s_channel_enable(s_tx);
    if (rx_was_enabled && s_rx != NULL && ret == ESP_OK) {
        i2s_channel_enable(s_rx);
    } else if (ret != ESP_OK) {
        s_rx_enabled = false;
    }
    return ret;
}

esp_err_t audio_i2s_rx_start(void)
{
    if (s_rx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_rx_enabled) {
        return ESP_OK;
    }
    esp_err_t ret = i2s_channel_enable(s_rx);
    if (ret == ESP_OK) {
        s_rx_enabled = true;
    } else {
        ESP_LOGE(TAG, "I2S RX enable 失败: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t audio_i2s_rx_stop(void)
{
    if (s_rx == NULL || !s_rx_enabled) {
        s_rx_enabled = false;
        return ESP_OK;
    }
    esp_err_t ret = i2s_channel_disable(s_rx);
    s_rx_enabled = false;
    return ret;
}

/**
 * @brief 阻塞写入 PCM 数据
 * @param data       16-bit 小端、左右声道交错的 PCM
 * @param len        字节数
 * @param timeout_ms 等待 DMA 空位的超时
 * @return 实际写入的字节数（可能小于 len）
 */
size_t audio_i2s_write(const void *data, size_t len, uint32_t timeout_ms)
{
    if (s_tx == NULL || data == NULL || len == 0) {
        return 0;
    }

    size_t written = 0;
    esp_err_t ret = i2s_channel_write(s_tx, data, len, &written,
                                      pdMS_TO_TICKS(timeout_ms));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S 写失败: %s", esp_err_to_name(ret));
    }
    return written;
}

/**
 * @brief 阻塞读取 PCM 数据（录音）
 */
size_t audio_i2s_read(void *data, size_t len, uint32_t timeout_ms)
{
    if (s_rx == NULL || data == NULL || len == 0 || !s_rx_enabled) {
        return 0;
    }

    size_t read = 0;
    esp_err_t ret = i2s_channel_read(s_rx, data, len, &read,
                                     pdMS_TO_TICKS(timeout_ms));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S 读失败: %s", esp_err_to_name(ret));
    }
    return read;
}

/**
 * @brief 停止并释放 I2S 通道
 */
void audio_i2s_deinit(void)
{
    if (s_rx != NULL) {
        if (s_rx_enabled) {
            i2s_channel_disable(s_rx);
        }
        i2s_del_channel(s_rx);
        s_rx = NULL;
    }
    s_rx_enabled = false;

    if (s_tx != NULL) {
        i2s_channel_disable(s_tx);
        i2s_del_channel(s_tx);
        s_tx = NULL;
    }
    s_sample_rate = 0;
}
