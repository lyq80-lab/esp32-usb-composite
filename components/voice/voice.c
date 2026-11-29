// 离线语音命令识别：PTT 录音 → MultiNet7 → 命令回调
//
// 【为什么不用 AFE】
//   esp-sr 的 AFE 是给"常驻麦克风实时流"设计的。实测在 PTT 这种"先录完再识别"
//   的用法下，afe->fetch() 每帧要阻塞 3 秒且 data_size 一直是 0，整条识别跑不完
//   （表现为界面停在"识别中…"）。MultiNet 本身就能对 16kHz 单声道 PCM 直接做
//   特征提取，所以这里跳过 AFE，把录音按 32ms 一帧直接喂给 detect()。
//   副作用是省掉 AFE 约 100KB 内部 RAM；代价是没有降噪，安静环境下识别率够用。
//
// 与播放的关系：
//   ES8388 只有一个 I2S 口，播放(44.1k) 和识别(16k) 不能同时。
//   UI 侧在 PTT 按下前会先暂停播放，这里只负责切采样率。
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"

// ESP-SR
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"

#include "audio.h"
#include "mp3.h"
#include "button.h"
#include "voice.h"

static const char *TAG = "VOICE";

#define VOICE_RATE          16000                       // ESP-SR 只吃 16kHz
#define VOICE_REC_RATE      44100                       // 录音用 44.1k：ES8388 的时钟寄存器是按 44.1k 配的
#define VOICE_MAX_SEC       3
#define VOICE_MAX_SAMPLES   (VOICE_RATE * VOICE_MAX_SEC)
#define VOICE_REC_SAMPLES   (VOICE_REC_RATE * VOICE_MAX_SEC)
#define VOICE_READ_FRAMES   512                         // 每次从 I2S 读多少帧（立体声）
#define VOICE_DET_THRESH    0.30f                       // 置信度阈值，低一点更容易触发
#define VOICE_TIMEOUT_MS    4000                        // 送进 MultiNet 的最长识别时长

/* -------------------------------------------------------------------------- */
/* 命令词表：中文（显示用）+ 拼音（喂给 MultiNet）                                 */
/*   - 拼音不带声调，音节间用空格隔开，与 tool/multinet_pinyin.py 的输出一致        */
/*   - 命令 ID = 数组下标 + 1（0 保留给"未识别"）                                 */
/* -------------------------------------------------------------------------- */
typedef struct {
    voice_cmd_t cmd;
    const char *text;
    const char *pinyin;
} voice_entry_t;

static const voice_entry_t s_entries[] = {
    { VOICE_CMD_VOL_LOW,       "低音量",   "di yin liang" },
    { VOICE_CMD_VOL_MID,       "中音量",   "zhong yin liang" },
    { VOICE_CMD_VOL_HIGH,      "高音量",   "gao yin liang" },
    { VOICE_CMD_VOL_UP,        "音量加大", "yin liang jia da" },
    { VOICE_CMD_VOL_DOWN,      "音量减小", "yin liang jian xiao" },

    { VOICE_CMD_USB_ON,        "打开U盘",  "da kai you pan" },
    { VOICE_CMD_USB_OFF,       "关闭U盘",  "guan bi you pan" },
    { VOICE_CMD_NET_ON,        "打开网卡", "da kai wang ka" },
    { VOICE_CMD_NET_OFF,       "关闭网卡", "guan bi wang ka" },

    { VOICE_CMD_PLAY,          "播放",     "bo fang" },
    { VOICE_CMD_PAUSE,         "暂停",     "zan ting" },
    { VOICE_CMD_NEXT,          "下一首",   "xia yi shou" },
    { VOICE_CMD_PREV,          "上一首",   "shang yi shou" },
    { VOICE_CMD_STOP,          "停止播放", "ting zhi bo fang" },

    { VOICE_CMD_GOTO_MUSIC,    "打开音乐", "da kai yin yue" },
    { VOICE_CMD_GOTO_SETTINGS, "打开设置", "da kai she zhi" },
    { VOICE_CMD_GOTO_RECORD,   "打开录音", "da kai lu yin" },
    { VOICE_CMD_GOTO_FILE,     "打开文件", "da kai wen jian" },

    { VOICE_CMD_STANDBY,       "待机",     "dai ji" },
};

#define VOICE_CMD_COUNT   (sizeof(s_entries) / sizeof(s_entries[0]))

/* -------------------------------------------------------------------------- */
/* 运行状态                                                                     */
/* -------------------------------------------------------------------------- */

static const esp_mn_iface_t     *s_mn = NULL;        // MultiNet 接口
static model_iface_data_t       *s_mn_data = NULL;
static srmodel_list_t           *s_models = NULL;

static int16_t  *s_raw = NULL;                       // 44.1k 原始录音（PSRAM，约 265KB）
static int16_t  *s_pcm = NULL;                       // 重采样后的 16k 缓冲（PSRAM，96KB）
static size_t    s_samples = 0;                      // 已录到的采样点数（单声道 16bit）

static SemaphoreHandle_t s_start_sem = NULL;
static volatile bool s_stop_req = false;
static volatile bool s_busy = false;
static voice_handler_t s_handler = NULL;

/* -------------------------------------------------------------------------- */
/* 录音 + 识别                                                                  */
/* -------------------------------------------------------------------------- */

// 把整段录音按 MultiNet 的帧长喂进去，返回识别到的命令
static voice_cmd_t voice_recognize(void)
{
    if (s_mn == NULL || s_pcm == NULL || s_mn_data == NULL) {
        return VOICE_CMD_NONE;
    }

    const int chunk = s_mn->get_samp_chunksize(s_mn_data);
    if (chunk <= 0) {
        ESP_LOGE(TAG, "MultiNet 帧长异常: %d", chunk);
        return VOICE_CMD_NONE;
    }

    s_mn->clean(s_mn_data);

    const int chunk_ms = (chunk * 1000) / VOICE_RATE;     // 32ms @512
    const int total    = (int)(s_samples / chunk);

    int64_t t_start = esp_timer_get_time();

    ESP_LOGI(TAG, "识别开始: %u 采样, %d 帧, 每帧 %d 采样 / %d ms",
             (unsigned)s_samples, total, chunk, chunk_ms);

    for (int frame = 0; frame < total; frame++) {
        // MultiNet 按 16k 单声道逐帧处理，喂完一帧让出 CPU 给 LVGL/USB
        esp_mn_state_t st = s_mn->detect(s_mn_data,
                                         s_pcm + (size_t)frame * chunk);

        if ((frame % 10) == 0) {
            ESP_LOGI(TAG, "进度 %d/%d, state=%d", frame, total, (int)st);
        }

        if (st == ESP_MN_STATE_DETECTED) {
            esp_mn_results_t *res = s_mn->get_results(s_mn_data);
            if (res != NULL && res->num > 0) {
                int id = res->phrase_id[0];
                ESP_LOGI(TAG, "识别到 id=%d prob=%.2f", id, res->prob[0]);
                if (id >= 1 && id <= (int)VOICE_CMD_COUNT) {
                    return s_entries[id - 1].cmd;
                }
            }
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(1));   // 不用 AFE 后无需按实时节奏等，只让出 CPU
    }

    ESP_LOGI(TAG, "识别结束，未命中（耗时 %lld ms）",
             (long long)((esp_timer_get_time() - t_start) / 1000));
    return VOICE_CMD_NONE;
}

// 录音直到收到停止请求或录满
static void voice_record(void)
{
    /* ES8388 的 ADC/DAC 时钟寄存器是按 44.1kHz 写死的（es8388_init），
     * 切到 16k 后 ADC 不出数据 → I2S RX 一直 ESP_ERR_TIMEOUT。
     * 所以这里保持 44.1kHz 录音（和 recoder 完全一致），录完再软件重采样到 16k。 */
    es8388_adda_cfg(0, 1);          // 只开 ADC
    /* 0x03 = ADCPOWER：bit3=1 是 MIC 偏置断电、bit0=1 是低功耗。
     * es8388_init 写的是 0x09（偏置断电），电驻极体麦克风需要偏置，改成 0x00。 */
    es8388_write_reg(0x03, 0x00);
    /* 0x0F = ADCCONTROL7：bit2=1 会静音 ADC */
    es8388_write_reg(0x0F, 0x20);
    /* 输入通道保持单端（和录音模块一致）：差分模式下若右声道没接线，
     * 左右平均会把信噪比拉低一半，识别更容易失败。 */
    es8388_input_cfg(0);
    /* 0x0C = ADCCONTROL4：ADCFORMAT=I2S(00)、ADCWL=16bit(011)，
     * 这个寄存器我们之前从没配过，默认是 24 位字长。 */
    es8388_write_reg(0x0C, 0x00 | (3 << 2));
    es8388_input_cfg(1);            // 试通道 2（很多 S3 板 MIC 接在通道 2）
    es8388_mic_gain(8);             // PGA 拉满
    /* ADC 数字音量：es8388_init 里写的是 0x00 = -96dB（静音），必须改成 0dB，
     * 否则 ADC 在跑但输出恒为 0（表现为录音峰值 0）。 */
    es8388_write_reg(0x10, 0xC0);
    es8388_write_reg(0x11, 0xC0);
    es8388_alc_ctrl(3, 7, 0);       // ALC 范围放宽（最大增益 7，最小 0）
    es8388_output_cfg(0, 0);
    es8388_spkvol_set(0);
    es8388_sai_cfg(0, 3);           // Philips, 16-bit
    xl9555_spk_enable(false);       // 关功放，避免回授

    uint8_t r02 = 0, r04 = 0, r08 = 0, r09 = 0;
    es8388_read_reg(0x02, &r02);
    es8388_read_reg(0x04, &r04);
    es8388_read_reg(0x08, &r08);
    es8388_read_reg(0x09, &r09);
    ESP_LOGI(TAG, "ES8388 reg02=%02X reg04=%02X reg08=%02X reg09=%02X",
             r02, r04, r08, r09);

    esp_err_t rx_ret = audio_i2s_rx_start();
    ESP_LOGI(TAG, "audio_i2s_rx_start -> %d", (int)rx_ret);

    static int16_t frame[VOICE_READ_FRAMES * 2];    // 立体声交错
    size_t rec_count = 0;
    int32_t peak = 0;

    while (!s_stop_req && rec_count < VOICE_REC_SAMPLES) {
        size_t got = audio_i2s_read(frame, sizeof(frame), 100);
        if (got < 2 * sizeof(int16_t)) {
            continue;
        }
        int frames = (int)(got / (2 * sizeof(int16_t)));
        for (int i = 0; i < frames && rec_count < VOICE_REC_SAMPLES; i++) {
            int32_t mix = ((int32_t)frame[2 * i] + frame[2 * i + 1]) / 2;
            if (mix > peak || -mix > peak) {
                peak = (mix > 0) ? mix : -mix;
            }
            s_raw[rec_count++] = (int16_t)mix;
        }
    }

    audio_i2s_rx_stop();

    // 恢复播放通路：DAC 开、输出/音量/功放按用户设置恢复
    es8388_adda_cfg(1, 0);
    es8388_output_cfg(1, 1);
    mp3_player_set_output(mp3_player_get_output());
    mp3_player_set_volume(mp3_player_get_volume());

    /* 峰值说明麦克风状态：
     *   < 200     → 基本没声音（MIC 没配好 / 硬件问题）
     *   200~2000  → 安静环境的底噪
     *   > 2000    → 有明显人声 */
    ESP_LOGI(TAG, "录音峰值 %d / 32767，原始 %u 采样",
             (int)peak, (unsigned)rec_count);

    // 44.1k → 16k 线性插值重采样
    s_samples = 0;
    const float step = (float)VOICE_REC_RATE / (float)VOICE_RATE;
    for (float pos = 0.0f; s_samples < VOICE_MAX_SAMPLES; pos += step) {
        size_t i = (size_t)pos;
        if (i + 1 >= rec_count) {
            break;
        }
        float frac = pos - (float)i;
        float v = (float)s_raw[i] * (1.0f - frac) + (float)s_raw[i + 1] * frac;
        s_pcm[s_samples++] = (int16_t)v;
    }

    /* 软件自动增益：
     * 麦克风出来的电平往往只有满量程的百分之几（实测峰值 1300/32767），
     * MultiNet 对音量很敏感，这里统一拉到峰值约 60% 满量程再用。 */
    if (s_samples > 0) {
        int32_t peak = 0;
        int64_t sum = 0;

        for (size_t i = 0; i < s_samples; i++) {
            int32_t v = s_pcm[i];
            if (v < 0) {
                v = -v;
            }
            if (v > peak) {
                peak = v;
            }
            sum += (int64_t)s_pcm[i] * s_pcm[i];
        }

        const int32_t target = 19660;              // 32767 的 60%
        float gain = 1.0f;

        if (peak > 0) {
            gain = (float)target / (float)peak;
            if (gain > 20.0f) {
                gain = 20.0f;                      // 最多放大 20 倍，纯噪声不会被吹起来
            }
            if (gain < 1.0f) {
                gain = 1.0f;                       // 太响就保持原样
            }
        }

        if (gain > 1.01f) {
            for (size_t i = 0; i < s_samples; i++) {
                int32_t v = (int32_t)((float)s_pcm[i] * gain);
                if (v > 32767) {
                    v = 32767;
                } else if (v < -32768) {
                    v = -32768;
                }
                s_pcm[i] = (int16_t)v;
            }
        }

        ESP_LOGI(TAG, "重采样后 %u 采样（16k），RMS=%d 峰值=%d 增益=x%.1f",
                 (unsigned)s_samples,
                 (int)sqrtf((float)(sum / (int64_t)s_samples)),
                 (int)peak, gain);
    }
}

static void voice_task(void *arg)
{
    (void)arg;

    for (;;) {
        if (xSemaphoreTake(s_start_sem, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        voice_record();

        const size_t ms = (size_t)((uint64_t)s_samples * 1000 / VOICE_RATE);
        ESP_LOGI(TAG, "录音结束: %u ms，开始识别", (unsigned)ms);

        voice_cmd_t cmd = voice_recognize();
        if (cmd != VOICE_CMD_NONE) {
            ESP_LOGI(TAG, "命令: %s", voice_cmd_text(cmd));
            if (s_handler != NULL) {
                s_handler(cmd);
            }
        } else {
            ESP_LOGW(TAG, "没有识别出命令");
        }

        s_busy = false;
    }
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

esp_err_t voice_init(void)
{
    // 1) 从 flash 的 model 分区加载模型列表
    s_models = esp_srmodel_init("model");
    if (s_models == NULL) {
        ESP_LOGE(TAG, "找不到 model 分区里的模型（分区表要有 model）");
        return ESP_ERR_NOT_FOUND;
    }

    char *mn_name = esp_srmodel_filter(s_models, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (mn_name == NULL) {
        ESP_LOGE(TAG, "模型里没有中文 MultiNet");
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "MultiNet 模型: %s", mn_name);

    // 2) 两块 PSRAM 缓冲：44.1k 原始录音（265KB）+ 16k 重采样后（96KB）
    s_raw = heap_caps_malloc(VOICE_REC_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    s_pcm = heap_caps_malloc(VOICE_MAX_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (s_raw == NULL || s_pcm == NULL) {
        ESP_LOGE(TAG, "录音缓冲分配失败");
        return ESP_ERR_NO_MEM;
    }

    // 3) MultiNet
    s_mn = esp_mn_handle_from_name(mn_name);
    if (s_mn == NULL) {
        ESP_LOGE(TAG, "MultiNet 句柄获取失败");
        return ESP_FAIL;
    }
    s_mn_data = s_mn->create(mn_name, VOICE_TIMEOUT_MS);
    if (s_mn_data == NULL) {
        ESP_LOGE(TAG, "MultiNet 创建失败");
        return ESP_FAIL;
    }
    s_mn->set_det_threshold(s_mn_data, VOICE_DET_THRESH);

    // 4) 注册命令词（拼音），ID 从 1 开始
    esp_mn_commands_alloc(s_mn, s_mn_data);
    for (size_t i = 0; i < VOICE_CMD_COUNT; i++) {
        esp_err_t err = esp_mn_commands_add((int)i + 1, s_entries[i].pinyin);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "命令词注册失败: %s", s_entries[i].pinyin);
        }
    }
    esp_mn_error_t *mn_err = esp_mn_commands_update();
    if (mn_err != NULL) {
        ESP_LOGW(TAG, "命令词表更新有告警");
    }
    ESP_LOGI(TAG, "已注册 %d 条命令词", (int)VOICE_CMD_COUNT);

    // 5) 录音任务
    s_start_sem = xSemaphoreCreateBinary();
    if (s_start_sem == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(voice_task, "voice", 8192, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "语音任务创建失败");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "语音模块就绪（离线命令词，PTT 触发）");
    ESP_LOGI(TAG, "内部 RAM 剩余 %u B，PSRAM 剩余 %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return ESP_OK;
}

void voice_set_handler(voice_handler_t h)
{
    s_handler = h;
}

esp_err_t voice_start_listen(void)
{
    if (s_start_sem == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }

    s_busy = true;
    s_stop_req = false;
    xSemaphoreGive(s_start_sem);
    return ESP_OK;
}

esp_err_t voice_stop_listen(void)
{
    if (!s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_stop_req = true;      // 录音循环看到后自己收尾并进入识别
    return ESP_OK;
}

bool voice_busy(void)
{
    return s_busy;
}

const char *voice_cmd_text(voice_cmd_t cmd)
{
    for (size_t i = 0; i < VOICE_CMD_COUNT; i++) {
        if (s_entries[i].cmd == cmd) {
            return s_entries[i].text;
        }
    }
    return "";
}
