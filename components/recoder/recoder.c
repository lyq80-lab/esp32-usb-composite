/**
 * @file recoder.c
 * @brief 录音 + MP3 压缩
 *
 * 流程：
 *   1. 写 WAV 头，开启 ES8388 ADC + I2S RX，后台任务持续写 PCM；
 *   2. 停止后回写 WAV 头；
 *   3. 用 Shine 定点编码器把 WAV 压缩为 MP3；
 *   4. 默认删除 WAV，只保留 MP3。
 */

#include "recoder.h"

#include "audio.h"
#include "audio.h"
#include "mp3.h"
#include "usb_storage.h"
#include "button.h"          // xl9555_spk_enable

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "layer3.h"          // Shine MP3 encoder

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *TAG = "RECODER";

#define REC_DIR             "/udisk/RECORDER"
#define REC_SAMPLE_RATE     44100
#define REC_CHANNELS        2
#define REC_BITS            16
#define REC_BYTES_PER_SEC   (REC_SAMPLE_RATE * REC_CHANNELS * (REC_BITS / 8))

/* 录音任务参数：
 * 录音阶段必须及时读走 I2S RX，否则 DMA 溢出；压缩阶段没有实时要求，
 * 降低优先级让 LVGL/USB/WiFi 继续运行。 */
#define REC_BUF_SIZE        (16 * 1024)
#define REC_TASK_STACK      12288
#define REC_TASK_PRIO_REC   8       // 录音阶段：高于 TinyUSB(7)
#define REC_TASK_PRIO_ENC   4       // 压缩阶段：低于 LVGL(6)

#define REC_MP3_BITRATE     128     // kbps
#define REC_KEEP_WAV        0       // 0 = MP3 成功后删除 WAV

typedef struct __attribute__((packed)) {
    char     riff[4];       //  文件标识
    uint32_t chunk_size;    //  从下一个字节开始到文件末尾的总字节数
    char     wave[4];       //  文件类型，固定填 "WAVE"
    char     fmt[4];        //  波形格式标志，固定填 "fmt "
    uint32_t fmt_size;      //  fmt 块大小，PCM 固定为 16
    uint16_t audio_format;  //  音频格式，1代表 PCM 编码
    uint16_t channels;      //  声道数
    uint32_t sample_rate;   //  采样率
    uint32_t byte_rate;     //  每秒的数据字节数（= 采样率 × 声道数 × 位深/8）
    uint16_t block_align;   //  数据块对齐单位（= 声道数 × 位深/8）
    uint16_t bits_per_sample;// 位深
    char     data[4];       //  数据标识，固定填 "data"
    uint32_t data_size;     //  真正音频数据的长度
} wav_header_t;

static volatile recoder_state_t s_state = RECODER_IDLE; // 状态
static volatile bool     s_stop = false;                // 停止请求标志位
static volatile uint32_t s_data_bytes = 0;              // 录音字节数统计
static volatile uint32_t s_duration_ms = 0;             // 录音时长
static volatile uint32_t s_encode_progress = 0;         // MP3压缩进度

static char s_wav_path[160];
static char s_mp3_path[160];
static char s_display_name[64];
static FILE *s_wav_file = NULL;
static TaskHandle_t s_task = NULL;

/* -------------------------------------------------------------------------- */
/* WAV 工具                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 填充标准 44 字节 PCM WAV 头
 * @param h          输出结构体
 * @param data_bytes PCM 数据字节数
 *
 * 录音开始时传 0 作为占位；停止录音后用实际数据长度重新填充并覆盖文件头。
 * 其中 chunk_size = 36 + data_bytes，data_size = data_bytes。
 */
static void recoder_fill_wav_header(wav_header_t *h, uint32_t data_bytes)
{
    memset(h, 0, sizeof(*h));
    memcpy(h->riff, "RIFF", 4);
    h->chunk_size = 36 + data_bytes;
    memcpy(h->wave, "WAVE", 4);
    memcpy(h->fmt, "fmt ", 4);
    h->fmt_size = 16;
    h->audio_format = 1;                 // PCM
    h->channels = REC_CHANNELS;
    h->sample_rate = REC_SAMPLE_RATE;
    h->byte_rate = REC_BYTES_PER_SEC;
    h->block_align = REC_CHANNELS * (REC_BITS / 8);
    h->bits_per_sample = REC_BITS;
    memcpy(h->data, "data", 4);
    h->data_size = data_bytes;
}

/**
 * @brief 扫描 RECORDER 目录，返回下一个可用的录音序号
 *
 * 匹配 RECxxxxx.wav / RECxxxxx.mp3（固定 5 位数字）。
 * 目录不存在或为空时返回 1。
 */
static int recoder_next_index(void)
{
    DIR *d = opendir(REC_DIR);
    int max_index = 0;

    if (d == NULL) {
        return 1;
    }

    struct dirent *e;   // 目录项
    while ((e = readdir(d)) != NULL) {
        int idx = 0;
        // 解析文件名中的 5 位序号
        if (sscanf(e->d_name, "REC%05d", &idx) == 1 && idx > max_index) {
            max_index = idx;
        }
    }
    closedir(d);
    return max_index + 1;
}

/* -------------------------------------------------------------------------- */
/* MP3 编码                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 把当前 WAV 压缩为 MP3（Shine 定点编码器）
 *
 * 使用前必须已设置：
 *   - s_wav_path：已回写好 WAV 头的文件
 *   - s_mp3_path：输出文件
 *   - s_data_bytes：WAV 中 PCM 数据的字节数
 *
 * 处理过程：
 *   1. 跳过 44 字节 WAV 头；
 *   2. 按 Shine 的 samples_per_pass 每次读一帧（16-bit 立体声）；
 *   3. 最后一帧不足时补零；
 *   4. 44.1kHz / JOINT_STEREO / 128kbps 编码；
 *   5. flush 编码器尾部数据；
 *   6. 成功后根据 REC_KEEP_WAV 决定是否删除 WAV。
 *
 * 失败时保留 WAV，方便重新压缩或排查。
 */
static esp_err_t recoder_encode_mp3(void)
{
    FILE *wav = fopen(s_wav_path, "rb");
    if (wav == NULL) {
        ESP_LOGE(TAG, "打开 WAV 失败: %s", s_wav_path);
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t header[44];
    // 跳过 44 字节 WAV 头
    if (fread(header, 1, sizeof(header), wav) != sizeof(header)) {
        fclose(wav);
        return ESP_FAIL;
    }

    FILE *mp3 = fopen(s_mp3_path, "wb");
    if (mp3 == NULL) {
        ESP_LOGE(TAG, "创建 MP3 失败: %s", s_mp3_path);
        fclose(wav);
        return ESP_FAIL;
    }

    // Shine 配置：44.1kHz、立体声、128kbps
    shine_config_t config;
    memset(&config, 0, sizeof(config));
    config.wave.channels = PCM_STEREO;
    config.wave.samplerate = REC_SAMPLE_RATE;
    shine_set_config_mpeg_defaults(&config.mpeg);
    config.mpeg.mode = JOINT_STEREO;
    config.mpeg.bitr = REC_MP3_BITRATE;

    shine_t enc = shine_initialise(&config);
    if (enc == NULL) {
        ESP_LOGE(TAG, "Shine 初始化失败");
        fclose(mp3);
        fclose(wav);
        return ESP_FAIL;
    }

    const int samples_per_pass = shine_samples_per_pass(enc);
    const size_t frame_bytes = (size_t)samples_per_pass * REC_CHANNELS * sizeof(int16_t);
    int16_t *pcm = malloc(frame_bytes);

    if (pcm == NULL) {
        ESP_LOGE(TAG, "PCM 缓冲分配失败");
        shine_close(enc);
        fclose(mp3);
        fclose(wav);
        return ESP_ERR_NO_MEM;
    }

    uint32_t total = s_data_bytes;
    uint32_t done = 0;
    s_encode_progress = 0;

    // 每次编码一帧；最后一帧不足时用 0 补齐
    while (done < total) {
        size_t want = frame_bytes;
        if (total - done < frame_bytes) {
            want = total - done;
        }

        size_t got = fread(pcm, 1, want, wav);
        if (got == 0) {
            break;
        }
        if (got < frame_bytes) {
            memset((uint8_t *)pcm + got, 0, frame_bytes - got);
        }

        int written = 0;
        unsigned char *out = shine_encode_buffer_interleaved(enc, pcm, &written);
        if (out != NULL && written > 0) {
            if (fwrite(out, 1, (size_t)written, mp3) != (size_t)written) {
                ESP_LOGE(TAG, "MP3 写入失败");
                break;
            }
        }

        done += (uint32_t)got;
        s_encode_progress = (total == 0) ? 100 : (uint32_t)((uint64_t)done * 100 / total);
        vTaskDelay(1);   // 压缩不是实时任务，让 UI 有机会刷新
    }

    // 输出编码器内部剩余数据
    int written = 0;
    unsigned char *out = shine_flush(enc, &written);
    if (out != NULL && written > 0) {
        fwrite(out, 1, (size_t)written, mp3);
    }

    free(pcm);
    shine_close(enc);
    fclose(mp3);
    fclose(wav);
    s_encode_progress = 100;

    // 默认只保留 MP3
    if (REC_KEEP_WAV == 0) {
        remove(s_wav_path);
    }

    ESP_LOGI(TAG, "MP3 编码完成: %s", s_mp3_path);
    return ESP_OK;
}

/* -------------------------------------------------------------------------- */
/* 录音任务                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 录音任务
 *
 * 阶段一（优先级 8）：
 *   - 循环读取 I2S RX（16KB 缓冲）并写入 WAV 数据区；
 *   - 更新已录音字节数和时长；
 *   - s_stop 置位或写文件失败时退出。
 *
 * 阶段二（优先级降到 4）：
 *   - 停止 I2S RX；
 *   - 用实际数据长度回写 WAV 头；
 *   - 调用 Shine 压缩 MP3；
 *   - 恢复 ES8388 播放通路（DAC/输出/音量/功放）；
 *   - 状态回到 IDLE。
 *
 * 录音阶段必须高优先级，压缩阶段主动让出 CPU，避免界面卡死。
 */
static void recoder_task(void *arg)
{
    (void)arg;

    uint8_t *buf = malloc(REC_BUF_SIZE);
    if (buf == NULL) {
        ESP_LOGE(TAG, "录音缓冲分配失败");
        s_stop = true;
    }

    // 循环录音：I2S RX -> WAV 文件
    while (!s_stop && buf != NULL) {
        size_t n = audio_i2s_read(buf, REC_BUF_SIZE, 1000);
        if (n == 0) {
            continue;
        }

        size_t written = fwrite(buf, 1, n, s_wav_file);
        if (written != n) {
            ESP_LOGE(TAG, "WAV 写入失败");
            break;
        }

        s_data_bytes += (uint32_t)written;
        s_duration_ms = (uint32_t)((uint64_t)s_data_bytes * 1000 / REC_BYTES_PER_SEC);
    }

    free(buf);

    // 停止 I2S RX，用实际数据长度重建 WAV 头
    audio_i2s_rx_stop();

    wav_header_t header;
    recoder_fill_wav_header(&header, s_data_bytes);
    if (s_wav_file != NULL) {
        // 回到文件开头，覆盖 44 字节头
        fseek(s_wav_file, 0, SEEK_SET);
        fwrite(&header, 1, sizeof(header), s_wav_file);
        fflush(s_wav_file);
        fclose(s_wav_file);
        s_wav_file = NULL;   // 清空句柄，避免重复关闭
    }

    ESP_LOGI(TAG, "录音结束: %u 字节, %u ms", (unsigned)s_data_bytes,
             (unsigned)s_duration_ms);

    // 压缩阶段降低优先级，避免阻塞 LVGL/UI
    s_state = RECODER_ENCODING;
    vTaskPrioritySet(NULL, REC_TASK_PRIO_ENC);

    esp_err_t enc_ret = recoder_encode_mp3();
    if (enc_ret != ESP_OK) {
        ESP_LOGE(TAG, "MP3 压缩失败，保留 WAV: %s", s_wav_path);
    }

    // 恢复播放通路：DAC 开、输出/音量/功放按用户设置恢复
    es8388_adda_cfg(1, 0);
    mp3_player_set_output(mp3_player_get_output());
    mp3_player_set_volume(mp3_player_get_volume());

    // 录音会话结束（含 MP3 压缩完成），TF 卡交还电脑
    usb_storage_return_to_host();

    s_state = RECODER_IDLE;
    s_task = NULL;
    vTaskDelete(NULL);
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 开始录音
 *
 * 前提：
 *   - TF 卡已挂载到 /udisk（MOUNT_APP）；
 *   - 当前没有 MP3 在播放；
 *   - 状态为 IDLE。
 *
 * 步骤：
 *   1. 创建 /udisk/RECORDER 与下一个 RECxxxxx 文件名；
 *   2. 写入 data_size=0 的占位 WAV 头；
 *   3. ES8388 切到 ADC + MIC 录音模式，关闭 DAC/功放；
 *   4. 使能 I2S RX；
 *   5. 创建录音任务（优先级 8）。
 *
 * 任一步失败都会关闭/删除未完成的 WAV，并恢复播放通路。
 */
esp_err_t recoder_start(void)
{
    if (s_state != RECODER_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    if (mp3_player_is_playing()) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 录音要写 /udisk，而 TF 卡默认是挂给电脑的（MOUNT_USB），
     * /udisk 根本不存在 —— 不先切到 APP 就会报 mkdir errno=2。
     * 会话结束（或任一步失败）都要切回 USB。 */
    esp_err_t mret = usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);
    if (mret != ESP_OK) {
        ESP_LOGE(TAG, "TF 卡挂到 APP 失败: %s", esp_err_to_name(mret));
        return mret;
    }

    // 创建录音目录（已存在时忽略 EEXIST）
    if (mkdir(REC_DIR, 0777) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "创建目录失败: %s (errno=%d)", REC_DIR, errno);
        usb_storage_return_to_host();
        return ESP_FAIL;
    }

    int index = recoder_next_index();
    snprintf(s_wav_path, sizeof(s_wav_path), REC_DIR "/REC%05d.wav", index);
    snprintf(s_mp3_path, sizeof(s_mp3_path), REC_DIR "/REC%05d.mp3", index);
    snprintf(s_display_name, sizeof(s_display_name), "REC%05d.mp3", index);

    s_wav_file = fopen(s_wav_path, "wb");
    if (s_wav_file == NULL) {
        ESP_LOGE(TAG, "创建 WAV 失败: %s", s_wav_path);
        usb_storage_return_to_host();
        return ESP_FAIL;
    }

    wav_header_t header;
    // 先写入 data_size=0 的占位头，录音结束后再回填实际长度
    recoder_fill_wav_header(&header, 0);
    fwrite(&header, 1, sizeof(header), s_wav_file);
    fflush(s_wav_file);

    // ES8388 切到录音模式：ADC 开、DAC 关，MIC 通道 1
    es8388_adda_cfg(0, 1);
    es8388_input_cfg(0);
    es8388_mic_gain(8);
    es8388_alc_ctrl(3, 4, 4);       // 立体声 ALC
    es8388_output_cfg(0, 0);
    es8388_spkvol_set(0);
    es8388_sai_cfg(0, 3);           // Philips, 16-bit
    xl9555_spk_enable(false);       // 录音时关闭功放，避免回授

    audio_i2s_set_sample_rate(REC_SAMPLE_RATE);
    esp_err_t ret = audio_i2s_rx_start();
    if (ret != ESP_OK) {
        fclose(s_wav_file);
        s_wav_file = NULL;
        remove(s_wav_path);
        es8388_adda_cfg(1, 0);
        mp3_player_set_output(mp3_player_get_output());
        mp3_player_set_volume(mp3_player_get_volume());
        usb_storage_return_to_host();
        return ret;
    }

    s_data_bytes = 0;
    s_duration_ms = 0;
    s_encode_progress = 0;
    s_stop = false;
    s_state = RECODER_RECORDING;

    BaseType_t recoder_tk = xTaskCreate(
        recoder_task,
        "recoder", 
        REC_TASK_STACK,     // 堆栈大小为12288
        NULL,                  
        REC_TASK_PRIO_REC,  // 优先级调整到8
        &s_task
    );

    // 状态回滚
    if (recoder_tk != pdPASS) {
        ESP_LOGE(TAG, "创建录音任务失败");
        audio_i2s_rx_stop();
        fclose(s_wav_file);
        s_wav_file = NULL;
        remove(s_wav_path);
        es8388_adda_cfg(1, 0);
        mp3_player_set_output(mp3_player_get_output());
        mp3_player_set_volume(mp3_player_get_volume());
        usb_storage_return_to_host();
        s_state = RECODER_IDLE;
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "开始录音: %s", s_wav_path);
    return ESP_OK;
}

/**
 * @brief 请求停止录音（异步）
 *
 * 仅置位 s_stop；实际收尾、回写 WAV 头和 MP3 压缩由录音任务完成。
 * 状态变化：RECORDING -> ENCODING -> IDLE，调用方应轮询 recoder_get_state()。
 */
esp_err_t recoder_stop(void)
{
    if (s_state == RECODER_RECORDING) {
        s_stop = true;
    }
    return ESP_OK;
}

// 是否处于录音阶段（不包含 MP3 压缩阶段）
bool recoder_is_recording(void)
{
    return s_state == RECODER_RECORDING;
}

// 当前状态：IDLE / RECORDING / ENCODING
recoder_state_t recoder_get_state(void)
{
    return s_state;
}

// 已录音时长（毫秒）
uint32_t recoder_get_duration_ms(void)
{
    return s_duration_ms;
}

// MP3 压缩进度 0~100
uint32_t recoder_get_encode_progress(void)
{
    return s_encode_progress;
}

/**
 * @brief 当前文件名
 *
 * 录音阶段返回正在写入的 WAV 名；编码/完成阶段返回目标 MP3 名。
 * 还没有任何录音时返回空串。
 */
const char *recoder_get_file_name(void)
{
    if (s_state == RECODER_RECORDING) {
        const char *slash = strrchr(s_wav_path, '/');
        return slash ? (slash + 1) : s_wav_path;
    }
    return s_display_name;
}
