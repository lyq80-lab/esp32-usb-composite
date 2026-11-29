/**
 * @file player.c
 * @brief 曲库扫描 + 串行播放控制（供 onenet_mqtt 下发使用）
 *
 * 线程模型：
 *   player_task 是唯一会调用 mp3_player_play_file_mounted() 的任务。
 *   外部接口只做两件事：
 *     1. 把"要播第几首"写进 s_want；
 *     2. 如果正在播，调 mp3_player_stop() 让当前曲目尽快返回。
 *   任务回来后看到 s_want 还有值，就接着播下一首，避免两个任务抢 I2S。
 *
 * 挂载点：
 *   会话开始 usb_storage_set_mount_point(APP)，会话结束切回 USB。
 *   播放期间电脑上的 U 盘会消失，这是原有播放行为，不是 bug。
 *
 * 内存：
 *   曲目全路径（/udisk/MUSIC/xxx.mp3）按需从 PSRAM 分配，最多 MAX_TRACKS 条。
 */

#include "onenet_mqtt.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "mp3.h"
#include "ui.h"
#include "usb_storage.h"

static const char *TAG = "PLAYER";

#define MUSIC_DIR   "/udisk/MUSIC"
#define MAX_TRACKS  64
#define TASK_STACK  8192  // 解码在本任务里跑，和 UI 播放任务一致
#define TASK_PRIO   8     // 与 UI 播放任务一致：解码要跟得上 I2S，低了会断流

static char *s_paths[MAX_TRACKS];  // 全路径（PSRAM）
static int   s_count;

static volatile int  s_cur;       // 1 起，0=无
static volatile bool s_playing;   // 播放会话进行中
static volatile int  s_want;      // 请求播放的序号，-1=无
static volatile bool s_stop_all;  // 要求结束会话

static TaskHandle_t s_task;

/* -------------------------------------------------------------------------- */
/* 曲库                                                                       */
/* -------------------------------------------------------------------------- */

static void free_list(void)
{
    for (int i = 0; i < s_count; i++) {
        free(s_paths[i]);
        s_paths[i] = NULL;
    }
    s_count = 0;
}

static int cmp_name(const void *a, const void *b)
{
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

// 扫描 /udisk/MUSIC 下的 mp3 文件（调用前 TF 卡必须已挂到 APP）
static int scan_dir(void)
{
    free_list();

    DIR *d = opendir(MUSIC_DIR);
    if (d == NULL) {
        ESP_LOGE(TAG, "打不开目录 %s（TF 卡未挂载或目录不存在）", MUSIC_DIR);
        return 0;
    }

    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_count < MAX_TRACKS) {
        const char *n = e->d_name;
        size_t len = strlen(n);
        if (len < 5 || strcasecmp(n + len - 4, ".mp3") != 0) {
            continue;
        }

        size_t need = sizeof(MUSIC_DIR) + len + 1;
        char *p = heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p == NULL) {
            p = malloc(need);  // PSRAM 满时退回内部 RAM
        }
        if (p == NULL) {
            ESP_LOGW(TAG, "内存不足，只收了 %d 首", s_count);
            break;
        }
        snprintf(p, need, "%s/%s", MUSIC_DIR, n);
        s_paths[s_count++] = p;
    }
    closedir(d);

    qsort(s_paths, s_count, sizeof(s_paths[0]), cmp_name);
    ESP_LOGI(TAG, "扫描到 %d 首 MP3", s_count);
    return s_count;
}

/* -------------------------------------------------------------------------- */
/* 播放任务                                                                     */
/* -------------------------------------------------------------------------- */

/**
 * 一次播放会话：
 *   TF 卡切 APP → 扫描 → 循环播放请求的曲目 → 切回 USB
 */
static void player_task(void *arg)
{
    (void)arg;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_want <= 0) {
            continue;
        }

        esp_err_t err = usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "切换挂载点失败: %s（设备可能在音乐页）", esp_err_to_name(err));
            s_want = -1;
            continue;
        }

        s_playing = true;
        if (s_count == 0) {
            scan_dir();
        }

        while (s_want > 0 && s_count > 0) {
            int idx = s_want;
            s_want = -1;
            if (idx < 1 || idx > s_count) {
                idx = 1;
            }
            s_cur = idx;

            ESP_LOGI(TAG, "播放 %d/%d: %s", idx, s_count, s_paths[idx - 1]);
            // 阻塞到播完、暂停、或外部调 mp3_player_stop()
            mp3_player_play_file_mounted(s_paths[idx - 1]);

            if (s_stop_all) {
                s_stop_all = false;
                s_want = -1;
                break;
            }
        }

        usb_storage_return_to_host();
        s_playing = false;
        ESP_LOGI(TAG, "会话结束，TF 卡已交还电脑");
    }
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

esp_err_t player_init(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    BaseType_t ok = xTaskCreate(player_task, "player", TASK_STACK, NULL, TASK_PRIO, &s_task);
    if (ok != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "播放任务已创建");
    return ESP_OK;
}

// 投递"播第 idx 首"的意图；正在播就先停当前曲目
static esp_err_t request(int idx)
{
    if (s_task == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    // 音乐页占着挂载点，这时候切走会把 UI 的播放打断
    if (ui_in_music_screen()) {
        ESP_LOGW(TAG, "设备正在音乐页，拒绝播放请求");
        return ESP_ERR_INVALID_STATE;
    }

    s_stop_all = false;
    s_want = idx <= 0 ? 1 : idx;

    if (s_playing) {
        mp3_player_stop();  // 让当前曲目尽快返回，任务循环里接着播 s_want
    } else {
        xTaskNotifyGive(s_task);
    }
    return ESP_OK;
}

esp_err_t player_play(int idx)
{
    // 不带序号、且当前是暂停：继续播，不要重头开始
    if (idx <= 0 && s_playing && mp3_player_is_paused()) {
        mp3_player_resume();
        return ESP_OK;
    }
    int target = idx > 0 ? idx : (s_cur > 0 ? s_cur : 1);
    return request(target);
}

esp_err_t player_next(void)
{
    if (s_count == 0) {
        return request(1);
    }
    int next = (s_cur > 0) ? (s_cur % s_count) + 1 : 1;
    return request(next);
}

esp_err_t player_prev(void)
{
    if (s_count == 0) {
        return request(1);
    }
    int prev = (s_cur > 1) ? s_cur - 1 : s_count;
    return request(prev);
}

esp_err_t player_pause(void)
{
    if (!s_playing) {
        return ESP_ERR_INVALID_STATE;
    }
    mp3_player_pause();
    return ESP_OK;
}

esp_err_t player_stop(void)
{
    s_stop_all = true;
    s_want = -1;
    mp3_player_resume();  // 暂停中也要能停下来
    mp3_player_stop();
    return ESP_OK;
}

bool player_is_playing(void)
{
    return s_playing;
}

bool player_is_paused(void)
{
    return mp3_player_is_paused();
}

int player_count(void)
{
    return s_count;
}

int player_index(void)
{
    return s_cur;
}

const char *player_name(int idx)
{
    if (idx < 1 || idx > s_count) {
        return "";
    }
    const char *slash = strrchr(s_paths[idx - 1], '/');
    return slash ? slash + 1 : s_paths[idx - 1];
}

const char *player_current_name(void)
{
    return player_name(s_cur);
}
