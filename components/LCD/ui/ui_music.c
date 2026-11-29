// 音乐：曲库扫描 / 列表 / 播放器 / 歌词
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lvgl.h"
#include "lcd.h"
#include "mp3.h"
#include "mp3.h"
#include "usb_storage.h"

#include "ui_internal.h"


// 本文件内部函数的前置声明（static，定义在后面）
static void ui_play_task(void *arg);
static void ui_render_music(void);
static void ui_start_track(int idx);
static const char *TAG = "UI_MUSIC";

static int s_track_sel = 0;
static int s_track_top = 0;
static int s_track_count = 0;

static char (*s_tracks)[UI_PATH_LEN] = NULL;

static bool s_music_mount_owned = false;
static bool s_pending_exit = false;
static TickType_t s_exit_tick = 0;

static volatile bool s_ui_play_active = false;
static char s_play_path[UI_PATH_LEN];

static int s_pending_track = -1;

// 文件浏览器点播：先记路径，等当前播放任务退出后由 tick 启动
static char s_pending_path[UI_PATH_LEN];
static bool s_pending_path_play = false;
static uint32_t s_last_pos_sec = 0xFFFFFFFF;
static uint32_t s_last_dur_sec = 0xFFFFFFFF;

static lrc_t s_lrc;
static int   s_lrc_idx = -1;

static bool s_was_playing = false;

static const char *ui_track_name(int idx)
{
    const char *slash = strrchr(s_tracks[idx], '/');
    return slash ? (slash + 1) : s_tracks[idx];
}

static void ui_render_music(void)
{
    g_ui_screen = UI_SCREEN_MUSIC;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("音乐");

    for (int i = 0; i < UI_VISIBLE_ROWS; i++) {
        int idx = s_track_top + i;
        if (idx < s_track_count) {
            ui_set_row(i, ui_track_name(idx), idx == s_track_sel);
        } else {
            ui_set_row(i, "", false);
        }
    }
}

void ui_format_time(uint32_t ms, char *buf, size_t len)
{
    uint32_t total = ms / 1000;
    snprintf(buf, len, "%02u:%02u",
             (unsigned)(total / 60), (unsigned)(total % 60));
}

/**
 * @brief 刷新三行歌词：上一句 / 当前句（高亮）/ 下一句
 * @param idx 当前歌词索引；-1 表示还没到第一句
 * @param pos 当前播放位置
 */
static void ui_render_lyrics(int idx, uint32_t pos)
{
    const char *prev = "";
    const char *cur  = "";
    const char *next = "";

    if (s_lrc.count > 0) {
        if (idx < 0) {
            idx = 0;
        }
        if (idx >= s_lrc.count) {
            idx = s_lrc.count - 1;
        }

        if (pos >= s_lrc.lines[idx].time_ms) {
            cur = s_lrc.lines[idx].text;
            if (idx > 0) {
                prev = s_lrc.lines[idx - 1].text;
            }
            if (idx + 1 < s_lrc.count) {
                next = s_lrc.lines[idx + 1].text;
            }
        } else {
            // 还没到第一句：当前行为空，下一句提示第一句
            next = s_lrc.lines[idx].text;
        }
    }

    ui_set_row(1, prev, false);
    ui_set_row(2, cur, cur[0] != '\0');   // 当前句用蓝底高亮
    ui_set_row(3, next, false);
}

/**
 * @brief 播放器界面
 *
 * 有 LRC：第 1~3 行显示歌词，第 4 行显示时间；
 * 无 LRC：只显示歌名、总长、当前时间（歌词功能自动忽略）。
 */

/**
 * @brief 播放器界面
 *
 * 有 LRC：第 1~3 行显示歌词，第 4 行显示时间；
 * 无 LRC：只显示歌名、总长、当前时间（歌词功能自动忽略）。
 */
static void ui_render_player(void)
{
    g_ui_screen = UI_SCREEN_PLAYER;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("播放");

    if (s_track_count > 0) {
        ui_set_row(0, ui_track_name(s_track_sel), false);
    } else {
        ui_set_row(0, "", false);
    }

    uint32_t pos = mp3_player_get_position_ms();
    uint32_t dur = mp3_player_get_duration_ms();
    char t[16];
    char buf[48];

    if (s_lrc.count > 0) {
        int idx = lrc_find_index(&s_lrc, pos, -1);
        s_lrc_idx = idx;
        ui_render_lyrics(idx, pos);

        ui_format_time(pos, t, sizeof(t));
        if (dur == 0) {
            snprintf(buf, sizeof(buf), "%s / --:--", t);
        } else {
            char t2[16];
            ui_format_time(dur, t2, sizeof(t2));
            snprintf(buf, sizeof(buf), "%s / %s", t, t2);
        }
        ui_set_row(4, buf, false);
    } else {
        if (dur == 0) {
            ui_set_row(1, "总长: --:--", false);
        } else {
            ui_format_time(dur, t, sizeof(t));
            snprintf(buf, sizeof(buf), "总长: %s", t);
            ui_set_row(1, buf, false);
        }

        ui_format_time(pos, t, sizeof(t));
        snprintf(buf, sizeof(buf), "当前: %s", t);
        ui_set_row(2, buf, false);
        ui_clear_rows(3);
    }

    s_last_pos_sec = pos / 1000;
    s_last_dur_sec = dur / 1000;
}

/* -------------------------------------------------------------------------- */
/* 录音界面                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 刷新录音界面的状态、时长、文件名和压缩进度
 * @param force true 时忽略缓存，强制刷新
 */

/**
 * @brief 切换到 APP 挂载点并扫描 /udisk/MUSIC
 *
 * 注意：
 *   - usb_storage_set_mount_point() 即使内部挂载失败也可能返回 ESP_OK，
 *     所以必须用 opendir() 验证，并做几次重试；
 *   - 扫描完成后立即 closedir()，绝不能让 DIR* 跨过播放/挂载切换；
 *   - 路径直接使用 readdir 返回的 d_name（UTF-8 长文件名）。
 */
static bool ui_mount_and_scan(void)
{
    esp_err_t err = usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "切换到 APP 挂载点失败: %s", esp_err_to_name(err));
        return false;
    }

    // setter 即使内部挂载失败也可能返回 OK，所以用 opendir 验证并重试
    DIR *d = NULL;
    for (int retry = 0; retry < 5; retry++) {
        d = opendir("/udisk/MUSIC");
        if (d != NULL) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (d == NULL) {
        ESP_LOGE(TAG, "打开 /udisk/MUSIC 失败");
        return false;
    }

    s_track_count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_track_count < UI_MAX_TRACKS) {
        if (e->d_name[0] == '.') {
            continue;
        }
        size_t len = strlen(e->d_name);
        if (len < 5 || strcasecmp(e->d_name + len - 4, ".mp3") != 0) {
            continue;
        }
        snprintf(s_tracks[s_track_count], UI_PATH_LEN,
                 "/udisk/MUSIC/%s", e->d_name);
        s_track_count++;
    }
    closedir(d);

    ESP_LOGI(TAG, "找到 %d 首歌曲", s_track_count);
    return true;
}

void ui_enter_music(void)
{
    // 先显示加载动画，再执行耗时的挂载/目录扫描
    ui_show_loading("正在加载");

    if (s_tracks == NULL || !ui_mount_and_scan()) {
        ui_give_card_back();
        s_music_mount_owned = false;
        g_root_sel = 0;
        ui_render_root_error("无法读取", "MUSIC 文件夹");
        return;
    }

    s_music_mount_owned = true;

    if (s_track_count == 0) {
        ui_give_card_back();
        s_music_mount_owned = false;
        g_root_sel = 0;
        ui_render_root_error("无音乐文件", "");
        return;
    }

    s_track_sel = 0;
    s_track_top = 0;
    ui_render_music();
}

// 播放任务（定义在后文，录音列表也会复用）

// 待机页与加载遮罩互相调用，先声明

/**
 * @brief 启动一次后台播放任务
 *
 * 路径复制到静态缓冲 s_play_path，任务优先级 8，
 * 高于 TinyUSB(7)，避免 I2S DMA 被抢占后断流。
 */
static void ui_launch_playback(int idx)
{
    if (idx < 0 || idx >= s_track_count) {
        return;
    }

    strncpy(s_play_path, s_tracks[idx], sizeof(s_play_path) - 1);
    s_play_path[sizeof(s_play_path) - 1] = '\0';

    s_ui_play_active = true;
    // 优先级高于 TinyUSB(7)，保证 I2S 不断流
    if (xTaskCreate(ui_play_task, "ui_play", 8192, s_play_path, 8, NULL) != pdPASS) {
        s_ui_play_active = false;
        ESP_LOGE(TAG, "创建播放任务失败");
        return;
    }

    ESP_LOGI(TAG, "开始播放: %s", s_play_path);
}

// 切到指定曲目：刷新播放器界面并启动播放

// 切到指定曲目：刷新播放器界面并启动播放
static void ui_start_track(int idx)
{
    if (idx < 0 || idx >= s_track_count) {
        return;
    }
    s_track_sel = idx;
    s_last_pos_sec = 0xFFFFFFFF;
    s_last_dur_sec = 0xFFFFFFFF;

    // 加载同名 LRC；没有歌词文件时 count=0，播放器自动只显示歌曲信息
    lrc_free(&s_lrc);
    s_lrc_idx = -1;
    if (lrc_load_for_mp3(s_tracks[idx], &s_lrc) != ESP_OK) {
        memset(&s_lrc, 0, sizeof(s_lrc));
        ESP_LOGD(TAG, "无歌词文件: %s", s_tracks[idx]);
    }

    ui_render_player();
    ui_launch_playback(idx);
}

/**
 * @brief 上一首 / 下一首
 *
 * 播放任务不能强制杀死，所以不能立即启动新曲目：
 * 先 mp3_player_stop()，把目标曲目存到 s_pending_track，
 * 由 ui_timer_cb() 等旧任务退出后再启动。
 */

/**
 * @brief 上一首 / 下一首
 *
 * 播放任务不能强制杀死，所以不能立即启动新曲目：
 * 先 mp3_player_stop()，把目标曲目存到 s_pending_track，
 * 由 ui_timer_cb() 等旧任务退出后再启动。
 */
static void ui_switch_track(int delta)
{
    if (s_track_count <= 0) {
        return;
    }
    int idx = (s_track_sel + delta + s_track_count) % s_track_count;

    if (s_ui_play_active || mp3_player_is_playing()) {
        mp3_player_stop();
        s_pending_track = idx;
        ui_set_row(4, "切换中...", false);
    } else {
        ui_start_track(idx);
    }
}

// 从播放器返回歌曲列表（保持 APP 挂载点）

// 从播放器返回歌曲列表（保持 APP 挂载点）
static void ui_exit_player(void)
{
    s_pending_track = -1;
    if (s_ui_play_active || mp3_player_is_playing()) {
        mp3_player_stop();
    }

    lrc_free(&s_lrc);
    s_lrc_idx = -1;

    ui_render_music();
}

// 在歌曲列表按 KEY2：进入播放器并播放选中曲目

// 在歌曲列表按 KEY2：进入播放器并播放选中曲目
static void ui_play_selected(void)
{
    if (s_track_count <= 0) {
        return;
    }

    // 从列表确认：进入播放器界面并开始播放
    if (s_ui_play_active || mp3_player_is_playing()) {
        mp3_player_stop();
        s_pending_track = s_track_sel;
        ui_render_player();
        ui_set_row(4, "切换中...", false);
        return;
    }

    ui_start_track(s_track_sel);
}

/**
 * @brief 离开音乐模块，回到主菜单
 *
 * 若仍在播放，先请求停止；等播放任务退出后由定时器切回 USB。
 * 这样不会在播放任务还持有 FILE* 时卸载 FATFS。
 */

/**
 * @brief 离开音乐模块，回到主菜单
 *
 * 若仍在播放，先请求停止；等播放任务退出后由定时器切回 USB。
 * 这样不会在播放任务还持有 FILE* 时卸载 FATFS。
 */
static void ui_exit_music(void)
{
    lrc_free(&s_lrc);
    s_lrc_idx = -1;

    if (s_ui_play_active || mp3_player_is_playing()) {
        mp3_player_stop();
        s_pending_exit = true;
        s_exit_tick = xTaskGetTickCount();
        ui_show_loading("正在停止");
        return;
    }

    ui_show_loading("正在返回");
    ui_give_card_back();
    s_music_mount_owned = false;
    g_root_sel = 0;
    ui_render_root();
}

/* -------------------------------------------------------------------------- */
/* 按键处理                                                                   */
/* -------------------------------------------------------------------------- */

void ui_music_mem_init(void)
{
    if (s_tracks == NULL) {
        s_tracks = malloc(32 * UI_PATH_LEN);
        if (s_tracks == NULL) {
            ESP_LOGE(TAG, "曲目缓冲分配失败");
        }
    }
}

bool ui_music_play_path(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    strncpy(s_pending_path, path, sizeof(s_pending_path) - 1);
    s_pending_path[sizeof(s_pending_path) - 1] = '\0';
    s_pending_path_play = true;

    if (s_ui_play_active || mp3_player_is_playing()) {
        mp3_player_stop();      // tick 里等任务退出后再起新文件
    }
    return true;
}

const char *ui_music_current_path(void)
{
    return s_play_path;
}

bool ui_music_start_play(const char *path)
{
    if (path == NULL || s_ui_play_active || mp3_player_is_playing()) {
        return false;
    }
    strncpy(s_play_path, path, sizeof(s_play_path) - 1);
    s_play_path[sizeof(s_play_path) - 1] = '\0';

    s_ui_play_active = true;
    if (xTaskCreate(ui_play_task, "ui_play", 8192, s_play_path, 8, NULL) != pdPASS) {
        s_ui_play_active = false;
        return false;
    }
    return true;
}

bool ui_music_playing_active(void)
{
    return s_ui_play_active || mp3_player_is_playing();
}

bool ui_music_mount_active(void)
{
    return s_music_mount_owned || s_pending_exit;
}

bool ui_music_key(ui_key_t key)
{
    switch (g_ui_screen) {
    case UI_SCREEN_MUSIC:
        switch (key) {
        case UI_KEY_UP:
            ui_move_sel(&s_track_sel, s_track_count, -1);
            if (s_track_sel < s_track_top) {
                s_track_top = s_track_sel;
            }
            ui_render_music();
            break;
        case UI_KEY_DOWN:
            ui_move_sel(&s_track_sel, s_track_count, +1);
            if (s_track_sel >= s_track_top + UI_VISIBLE_ROWS) {
                s_track_top = s_track_sel - UI_VISIBLE_ROWS + 1;
            }
            ui_render_music();
            break;
        case UI_KEY_OK:
            ui_play_selected();
            break;
        case UI_KEY_BACK:
            ui_exit_music();
            break;
        }
        break;

    case UI_SCREEN_PLAYER:
        switch (key) {
        case UI_KEY_UP:
            ui_switch_track(-1);       // KEY3 = 上一首
            break;
        case UI_KEY_DOWN:
            ui_switch_track(+1);       // KEY1 = 下一首
            break;
        case UI_KEY_BACK:
            ui_exit_player();
            break;
            break;
        default:
            break;
        }
        break;

    default:
        return false;
    }
    return true;
}

void ui_music_tick(void)
{
    bool playing = (s_ui_play_active || mp3_player_is_playing());

    // 文件浏览器点播：等上一次播放任务退出后启动
    if (s_pending_path_play && !playing) {
        s_pending_path_play = false;
        ui_music_start_play(s_pending_path);
        playing = (s_ui_play_active || mp3_player_is_playing());
    }

    if (s_pending_track >= 0 && !playing && !s_pending_exit) {
        int idx = s_pending_track;
        s_pending_track = -1;
        ui_start_track(idx);
        playing = true;
    }

    if (s_pending_exit && !playing) {
        ui_show_loading("正在返回");
        ui_give_card_back();
        s_music_mount_owned = false;
        s_pending_exit = false;
        ui_render_root();
        ESP_LOGI(TAG, "已停止播放，TF 卡切回 USB");
    } else if (s_pending_exit &&
               (xTaskGetTickCount() - s_exit_tick) > pdMS_TO_TICKS(8000)) {
        ESP_LOGW(TAG, "停止播放超时，强制切回 USB");
        ui_show_loading("正在返回");
        ui_give_card_back();
        s_music_mount_owned = false;
        s_pending_exit = false;
        ui_render_root();
    }

    if (g_ui_screen != UI_SCREEN_PLAYER) {
        s_was_playing = playing;
        return;
    }

    uint32_t pos = mp3_player_get_position_ms();
    uint32_t dur = mp3_player_get_duration_ms();
    uint32_t ps = pos / 1000;
    uint32_t ds = dur / 1000;

    if (s_lrc.count > 0) {
        int idx = lrc_find_index(&s_lrc, pos, s_lrc_idx);
        if (idx != s_lrc_idx) {
            s_lrc_idx = idx;
            ui_render_lyrics(idx, pos);
        }
        if (ps != s_last_pos_sec || ds != s_last_dur_sec) {
            char t[16];
            char t2[16];
            char buf[48];
            ui_format_time(pos, t, sizeof(t));
            if (dur == 0) {
                snprintf(buf, sizeof(buf), "%s / --:--", t);
            } else {
                ui_format_time(dur, t2, sizeof(t2));
                snprintf(buf, sizeof(buf), "%s / %s", t, t2);
            }
            ui_set_row(4, buf, false);
            s_last_pos_sec = ps;
            s_last_dur_sec = ds;
        }
    } else if (ps != s_last_pos_sec || ds != s_last_dur_sec) {
        char t[16];
        char buf[48];
        if (dur == 0) {
            ui_set_row(1, "总长: --:--", false);
        } else {
            ui_format_time(dur, t, sizeof(t));
            snprintf(buf, sizeof(buf), "总长: %s", t);
            ui_set_row(1, buf, false);
        }
        ui_format_time(pos, t, sizeof(t));
        snprintf(buf, sizeof(buf), "当前: %s", t);
        ui_set_row(2, buf, false);
        s_last_pos_sec = ps;
        s_last_dur_sec = ds;
    }

    if (s_was_playing && !playing && s_pending_track < 0) {
        ui_set_row(4, "已停止", false);
    }
    s_was_playing = playing;
}

// 后台播放任务：阻塞到本次播放结束，再清掉"正在播放"标志
static void ui_play_task(void *arg)
{
    const char *path = (const char *)arg;

    esp_err_t err = mp3_player_play_file_mounted(path);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "播放失败: %s", path);
    }
    s_ui_play_active = false;
    vTaskDelete(NULL);
}
