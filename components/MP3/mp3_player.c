/**
 * @file mp3_player.c
 * @brief MP3 播放器（ES8388 + I2S + Helix 解码）
 *
 * 数据流：
 *   TF 卡 MP3 → Helix 解码 → 16-bit PCM → I2S → ES8388
 *
 * 同时负责耳机/扬声器输出切换、音量、播放进度，以及 NVS 持久化。
 */

#include "mp3.h"

#include "audio.h"
#include "audio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#include "mp3dec.h"        // chmorgan/esp-libhelix-mp3
#include "usb_storage.h"
#include "button.h"        // xl9555_spk_enable
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "MP3";

#define SAMPLE_RATE   44100

/* MP3 解码缓冲：输入 4KB（单帧最大约 1.5KB，留足余量），
 * 输出最大 576×2×2 = 2304 个采样（单声道转立体声时正好用满） */
#define MP3_INBUF_SIZE   (4 * 1024)
#define MP3_PCM_SAMPLES  (MAX_NSAMP * MAX_NGRAN * MAX_NCHAN)

static bool s_ready = false;
static volatile bool s_stop_request = false;
static volatile bool s_pause_request = false;   // 请求暂停
static volatile bool s_paused = false;          // 已经停在暂停点
static volatile bool s_playing = false;
static mp3_output_t s_output = MP3_OUTPUT_HEADPHONE;
static uint8_t s_volume = 15;

// 播放进度（UI 定时器读取）
static volatile uint32_t s_position_ms = 0;
static volatile uint32_t s_duration_ms = 0;


static void apply_output_config(void)
{
    if (s_output == MP3_OUTPUT_SPEAKER) {
        // 扬声器：只开 OUT2（功放输入），OUT1 关闭
        es8388_output_cfg(0, 1);
    } else {
        // 耳机：只开 OUT1，OUT2/功放关闭
        es8388_output_cfg(1, 0);
    }
}

static void apply_output_mode(void)
{
    xl9555_spk_enable(s_output == MP3_OUTPUT_SPEAKER);
}

/**
 * @brief 初始化播放器（ES8388 + I2S）
 *
 * 初始化顺序：先 ES8388（I2C 配置 + 打开 DAC/输出通道），
 * 再 I2S（时钟和数据引脚）。两者都成功才算就绪。
 */
esp_err_t mp3_player_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    // 1. ES8388：I2C 配置 + DAC/输出通道打开
    esp_err_t ret = es8388_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ES8388 初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    // 2. I2S TX
    ret = audio_i2s_init(SAMPLE_RATE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2S 初始化失败: %s", esp_err_to_name(ret));
        es8388_deinit();
        return ret;
    }

    // 3. 读取上次选择的输出方式与音量（默认耳机 / 15）
    uint8_t out = MP3_OUTPUT_HEADPHONE;
    uint8_t vol = 15;
    nvs_handle_t h;
    esp_err_t nvs_err = nvs_open("mp3", NVS_READONLY, &h);
    if (nvs_err == ESP_ERR_NVS_NOT_INITIALIZED) {
        nvs_flash_init();
        nvs_err = nvs_open("mp3", NVS_READONLY, &h);
    }
    if (nvs_err == ESP_OK) {
        if (nvs_get_u8(h, "out", &out) != ESP_OK) {
            out = MP3_OUTPUT_HEADPHONE;
        }
        if (nvs_get_u8(h, "vol", &vol) != ESP_OK) {
            vol = 15;
        }
        nvs_close(h);
    }
    s_output = (out == MP3_OUTPUT_SPEAKER) ? MP3_OUTPUT_SPEAKER : MP3_OUTPUT_HEADPHONE;
    s_volume = (vol > 33) ? 33 : vol;

    apply_output_config();
    es8388_hpvol_set(s_volume);
    es8388_spkvol_set(s_volume);

    // 按保存的模式设置功放：耳机=关，扬声器=开
    apply_output_mode();

    // 读回关键寄存器，确认 I2C 写入真的生效
    uint8_t r = 0;
    es8388_read_reg(0x02, &r); ESP_LOGI(TAG, "ES8388 reg02=0x%02X", r);
    es8388_read_reg(0x04, &r); ESP_LOGI(TAG, "ES8388 reg04(OUT)=0x%02X", r);
    es8388_read_reg(0x27, &r); ESP_LOGI(TAG, "ES8388 reg27=0x%02X", r);
    es8388_read_reg(0x2A, &r); ESP_LOGI(TAG, "ES8388 reg2A=0x%02X", r);
    es8388_read_reg(0x2E, &r); ESP_LOGI(TAG, "ES8388 reg2E(HP_L)=0x%02X", r);
    es8388_read_reg(0x30, &r); ESP_LOGI(TAG, "ES8388 reg30(SPK_L)=0x%02X", r);

    s_ready = true;
    ESP_LOGI(TAG, "MP3 播放器就绪（ES8388 + I2S），输出: %s，音量: %u，功放: %s",
             (s_output == MP3_OUTPUT_SPEAKER) ? "扬声器" : "耳机",
             (unsigned)s_volume,
             (s_output == MP3_OUTPUT_SPEAKER) ? "开" : "关");
    return ESP_OK;
}

/**
 * @brief 查询播放器是否已初始化
 */
bool mp3_player_is_ready(void)
{
    return s_ready;
}

esp_err_t mp3_player_recover_audio(void)
{
    esp_err_t ret = es8388_reinit();
    if (ret != ESP_OK) {
        return ret;
    }

    apply_output_config();
    es8388_hpvol_set(s_volume);
    es8388_spkvol_set(s_volume);
    apply_output_mode();
    ESP_LOGI(TAG, "音频编解码器已重新初始化");
    return ESP_OK;
}

/**
 * @brief 播放 MP3 文件（阻塞）
 *
 * 数据流：
 *   TF 卡文件 → 8KB 输入缓冲 → Helix 解码 → 16-bit PCM → I2S → ES8388
 *
 * 挂载点处理：
 *   MP3 需要 ESP 侧通过 FATFS 读 /udisk，而默认 TF 卡挂给电脑（MOUNT_USB）。
 *   所以播放前切到 MOUNT_APP，结束后切回 MOUNT_USB。
 */
static esp_err_t play_internal(const char *path, bool manage_mount)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "准备播放: %s", path);

    /* 1. 把 TF 卡交给 ESP（电脑上的 U 盘会暂时消失）
     *    如果调用者（UI）已经挂载了 APP，这里不再切换。 */
    if (manage_mount) {
        esp_err_t ret = usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    // 2. 打开文件与分配解码缓冲
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "打开文件失败: %s", path);
        if (manage_mount) {
            usb_storage_return_to_host();
        }
        return ESP_ERR_NOT_FOUND;
    }

    // 文件大小用于估算总时长；同时清零播放进度
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    s_position_ms = 0;
    s_duration_ms = 0;

    // 先分配最大的解码器，减少堆碎片导致失败的概率
    ESP_LOGI(TAG, "解码前空闲堆: %u 字节，最大连续块: %u 字节",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    HMP3Decoder dec = MP3InitDecoder();
    uint8_t *inbuf = malloc(MP3_INBUF_SIZE);
    short   *pcm   = malloc(MP3_PCM_SAMPLES * sizeof(short));

    if (dec == NULL || inbuf == NULL || pcm == NULL) {
        ESP_LOGE(TAG, "解码缓冲分配失败: dec=%p inbuf=%p pcm=%p，"
                      "剩余堆 %u 字节，最大连续块 %u 字节",
                 dec, inbuf, pcm,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        free(inbuf);
        free(pcm);
        MP3FreeDecoder(dec);
        fclose(f);
        if (manage_mount) {
            usb_storage_return_to_host();
        }
        return ESP_ERR_NO_MEM;
    }

    s_stop_request  = false;
    s_pause_request = false;
    s_paused        = false;
    s_playing       = true;

    // 确保功放状态与当前输出模式一致
    apply_output_mode();

    int bytes_left = 0;
    uint8_t *read_ptr = inbuf;
    uint32_t frames = 0;
    uint32_t current_rate = 0;
    bool eof = false;

    while (!s_stop_request) {
        /* 暂停：原地等，不销毁解码器，继续时从暂停点接着放。
         * 等待期间 I2S 没有数据，会自然静音。 */
        if (s_pause_request) {
            s_paused = true;
            while (s_pause_request && !s_stop_request) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            s_paused = false;
        }

        /* 剩余数据不足半个缓冲时补读，并把残留数据移到开头。
         * EOF 之后不能再补读，但缓冲里剩下的完整帧仍要继续解码。 */
        if (!eof && bytes_left < MP3_INBUF_SIZE / 2) {
            if (bytes_left > 0 && read_ptr != inbuf) {
                memmove(inbuf, read_ptr, bytes_left);
            }
            read_ptr = inbuf;
            size_t n = fread(inbuf + bytes_left, 1,
                             MP3_INBUF_SIZE - bytes_left, f);
            if (n == 0) {
                eof = true;
            }
            bytes_left += (int)n;
        }

        if (bytes_left <= 0) {
            break;
        }

        // 找 MP3 帧同步字
        int offset = MP3FindSyncWord(read_ptr, bytes_left);
        if (offset < 0) {
            if (eof) {
                break;      // 文件尾部没有完整帧了
            }
            bytes_left = 0;  // 丢弃无效数据，下一轮重新填缓冲
            continue;
        }
        read_ptr += offset;
        bytes_left -= offset;

        // 解码一帧
        int err = MP3Decode(dec, &read_ptr, &bytes_left, pcm, 0);
        if (err != 0) {
            // 输入数据不足
            if (err == ERR_MP3_INDATA_UNDERFLOW) {
                if (eof) {
                    break;  // 尾部残缺帧，无法再补数据
                }
                continue;   // 回到循环开头补读
            }
            // 主数据不足
            if (err == ERR_MP3_MAINDATA_UNDERFLOW) {
                // 位池数据不足，下一帧会补上；继续解码
                continue;
            }
            // 坏帧：跳过 1 字节重新找同步，避免卡死
            if (bytes_left > 0) {
                read_ptr++;
                bytes_left--;
            }
            continue;
        }

        MP3FrameInfo info;
        MP3GetLastFrameInfo(dec, &info);

        // 采样率变化时才重配 I2S（每次 disable/enable 有开销）
        if ((uint32_t)info.samprate != current_rate) {
            audio_i2s_set_sample_rate((uint32_t)info.samprate);
            current_rate = (uint32_t)info.samprate;
            ESP_LOGI(TAG, "采样率: %d Hz, 声道: %d", info.samprate, info.nChans);
        }

        // 更新播放进度；第一帧拿到 bitrate 后估算总时长
        if (s_duration_ms == 0 && info.bitrate > 0 && fsize > 0) {
            s_duration_ms = (uint32_t)((uint64_t)fsize * 8 * 1000 / (uint32_t)info.bitrate);
        }
        if (info.samprate > 0) {
            int chans = (info.nChans > 0) ? info.nChans : 1;
            uint32_t frame_ms = (uint32_t)((uint64_t)(info.outputSamps / chans) * 1000 /
                                           (uint32_t)info.samprate);
            s_position_ms += frame_ms;
            if (s_duration_ms > 0 && s_position_ms > s_duration_ms) {
                s_position_ms = s_duration_ms;
            }
        }

        /* I2S 固定为立体声：单声道文件把每个采样复制到左右两个声道。
         * 从后往前写，避免原地扩展时覆盖尚未读取的采样。 */
        int out_samps = info.outputSamps;
        if (info.nChans == 1) {
            for (int i = out_samps - 1; i >= 0; i--) {
                pcm[i * 2]     = pcm[i];
                pcm[i * 2 + 1] = pcm[i];
            }
            out_samps *= 2;
        }

        // 前几帧打印 PCM 峰值，确认解码结果不是全零
        if (frames < 3) {
            int peak = 0;
            for (int i = 0; i < out_samps; i++) {
                int v = pcm[i];
                if (v < 0) v = -v;
                if (v > peak) peak = v;
            }
            ESP_LOGI(TAG, "frame %u: peak=%d, out_samps=%d",
                     (unsigned)frames, peak, out_samps);
        }

        size_t bytes = (size_t)out_samps * sizeof(short);
        size_t written = audio_i2s_write(pcm, bytes, 1000);
        if (written != bytes) {
            ESP_LOGW(TAG, "I2S 写入不完整: %u/%u",
                     (unsigned)written, (unsigned)bytes);
        }
        frames++;
    }

    ESP_LOGI(TAG, "播放结束，共 %u 帧", (unsigned)frames);

    MP3FreeDecoder(dec);
    free(pcm);
    free(inbuf);
    fclose(f);

    s_playing = false;

    // 3. 还原给电脑（UI 自己管理挂载时不做任何切换）
    if (manage_mount) {
        usb_storage_return_to_host();
    }
    return ESP_OK;
}

esp_err_t mp3_player_play_file(const char *path)
{
    return play_internal(path, true);
}

esp_err_t mp3_player_play_file_mounted(const char *path)
{
    return play_internal(path, false);
}

void mp3_player_set_output(mp3_output_t out)
{
    mp3_output_t old = s_output;
    s_output = out;

    if (!s_ready) {
        return;
    }

    // 切换 OUT1/OUT2 前先软复位 ES8388，清掉可能残留的保护状态
    if (old != out) {
        es8388_reinit();
    }

    apply_output_config();
    es8388_hpvol_set(s_volume);
    es8388_spkvol_set(s_volume);
    apply_output_mode();

    // 保存到 NVS，复位后仍然保持用户选择
    nvs_handle_t h;
    esp_err_t err = nvs_open("mp3", NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED) {
        nvs_flash_init();
        err = nvs_open("mp3", NVS_READWRITE, &h);
    }
    if (err == ESP_OK) {
        nvs_set_u8(h, "out", (uint8_t)out);
        nvs_commit(h);
        nvs_close(h);
    }

    uint8_t r = 0;
    es8388_read_reg(0x04, &r);
    ESP_LOGI(TAG, "输出切换为: %s，reg04=0x%02X",
             (out == MP3_OUTPUT_SPEAKER) ? "扬声器" : "耳机", r);
}

mp3_output_t mp3_player_get_output(void)
{
    return s_output;
}

void mp3_player_set_volume(uint8_t volume)
{
    if (volume > 33) {
        volume = 33;
    }
    s_volume = volume;

    es8388_hpvol_set(s_volume);
    es8388_spkvol_set(s_volume);

    // 保存到 NVS
    nvs_handle_t h;
    esp_err_t err = nvs_open("mp3", NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED) {
        nvs_flash_init();
        err = nvs_open("mp3", NVS_READWRITE, &h);
    }
    if (err == ESP_OK) {
        nvs_set_u8(h, "vol", s_volume);
        nvs_commit(h);
        nvs_close(h);
    }

    ESP_LOGI(TAG, "音量设置为: %u/33", (unsigned)s_volume);
}

uint8_t mp3_player_get_volume(void)
{
    return s_volume;
}

uint32_t mp3_player_get_position_ms(void)
{
    return s_position_ms;
}

uint32_t mp3_player_get_duration_ms(void)
{
    return s_duration_ms;
}

void mp3_player_stop(void)
{
    s_stop_request = true;
}

bool mp3_player_is_playing(void)
{
    return s_playing;
}

void mp3_player_pause(void)
{
    if (s_playing) {
        s_pause_request = true;
    }
}

void mp3_player_resume(void)
{
    s_pause_request = false;
}

bool mp3_player_is_paused(void)
{
    return s_paused;
}
