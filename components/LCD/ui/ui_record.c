// 录音：子菜单 / 录音中 / 文件列表 / 播放删除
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
#include "recoder.h"
#include "usb_storage.h"
#include "mp3.h"

#include "ui_internal.h"


// 本文件内部函数的前置声明（static，定义在后面）
static void ui_update_recoder_ui(bool force);
static void ui_render_recorder_menu(void);
static void ui_render_record_list(void);
static void ui_update_record_status(bool force);
static void ui_update_rec_menu(void);
static const char *TAG = "UI_REC";

static bool s_recoder_mount_owned = false;
static bool s_recoder_exit_pending = false;
static bool s_recoder_leave_pending = false;
static recoder_state_t s_rec_last_state = RECODER_IDLE;
static uint32_t s_rec_last_dur_sec = 0xFFFFFFFF;
static uint32_t s_rec_last_progress = 0xFFFFFFFF;

static int s_rec_menu_sel = 0;
static char (*s_rec_files)[UI_PATH_LEN] = NULL;
static int s_rec_count = 0;
static int s_rec_sel = 0;
static int s_rec_top = 0;
static int s_rec_action_sel = 0;
static int s_rec_pending_play = -1;
static int s_rec_pending_delete = -1;
static uint32_t s_rec_last_pos_sec = 0xFFFFFFFF;
static bool s_rec_last_playing = false;

static lv_obj_t *s_rec_menu = NULL;
static lv_obj_t *s_rec_btn[2] = {0};
static lv_obj_t *s_rec_btn_icon[2] = {0};
static lv_obj_t *s_rec_btn_text[2] = {0};

// 显示/隐藏录音子菜单
void ui_show_recorder_menu(bool show)
{
    if (s_rec_menu == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(s_rec_menu, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_rec_menu, LV_OBJ_FLAG_HIDDEN);
    }
}

// 显示/隐藏待机页

// 当前选中的录音是否正在播放
static bool ui_recording_selected_playing(void)
{
    if (!(ui_music_playing_active() || mp3_player_is_playing())) {
        return false;
    }
    if (s_rec_count <= 0 || s_rec_sel < 0 || s_rec_sel >= s_rec_count) {
        return false;
    }
    return strcmp(ui_music_current_path(), s_rec_files[s_rec_sel]) == 0;
}

/** @brief 更新两个按钮的图标、文字和选中背景
 *
 * 同一组按钮在两个场景复用：
 *   - 录音子菜单：录音 / 录音文件
 *   - 文件操作：播放(或停止) / 删除
 */

/** @brief 更新两个按钮的图标、文字和选中背景
 *
 * 同一组按钮在两个场景复用：
 *   - 录音子菜单：录音 / 录音文件
 *   - 文件操作：播放(或停止) / 删除
 */
static void ui_update_rec_menu(void)
{
    bool action = (g_ui_screen == UI_SCREEN_RECORD_ACTION);
    int sel = action ? s_rec_action_sel : s_rec_menu_sel;

    bool playing = ui_recording_selected_playing();
    const char *icon0 = action ? (playing ? LV_SYMBOL_STOP : LV_SYMBOL_PLAY)
                               : LV_SYMBOL_SAVE;
    const char *icon1 = action ? LV_SYMBOL_TRASH : LV_SYMBOL_DIRECTORY;
    const char *text0 = action ? (playing ? "停止" : "播放") : "录音";
    const char *text1 = action ? "删除" : "录音文件";

    if (s_rec_btn_icon[0] != NULL) lv_label_set_text(s_rec_btn_icon[0], icon0);
    if (s_rec_btn_icon[1] != NULL) lv_label_set_text(s_rec_btn_icon[1], icon1);
    if (s_rec_btn_text[0] != NULL) lv_label_set_text(s_rec_btn_text[0], text0);
    if (s_rec_btn_text[1] != NULL) lv_label_set_text(s_rec_btn_text[1], text1);

    for (int i = 0; i < 2; i++) {
        if (s_rec_btn[i] == NULL) {
            continue;
        }
        lv_obj_set_style_bg_color(
            s_rec_btn[i],
            (i == sel) ? lv_color_hex(0x2255CC) : lv_color_hex(0x303040),
            0);
    }
}

// 根据 g_root_sel 刷新当前项及两侧预览图标

// 显示“录音中/压缩中/已保存”界面
static void ui_render_recoder(void)
{
    g_ui_screen = UI_SCREEN_RECODER;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("录音");

    // 强制刷新一次
    s_rec_last_state = (recoder_state_t)0xFF;
    s_rec_last_dur_sec = 0xFFFFFFFF;
    s_rec_last_progress = 0xFFFFFFFF;
    ui_update_recoder_ui(true);
}

// 显示录音模块的两按钮菜单（录音 / 录音文件）

// 显示录音模块的两按钮菜单（录音 / 录音文件）
static void ui_render_recorder_menu(void)
{
    g_ui_screen = UI_SCREEN_RECODER_MENU;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_rows(false);
    ui_show_recorder_menu(true);
    s_rec_pending_play = -1;
    s_rec_pending_delete = -1;
    ui_title_set("录音");
    ui_update_rec_menu();
}

// 从主菜单进入录音模块：只切挂载点并显示两个按钮，不自动录音

// 从主菜单进入录音模块：只切挂载点并显示两个按钮，不自动录音
void ui_enter_recorder_module(void)
{
    ui_show_loading("正在准备录音");

    if (ui_music_playing_active() || mp3_player_is_playing()) {
        mp3_player_stop();
    }

    esp_err_t ret = usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);
    if (ret != ESP_OK) {
        ui_give_card_back();
        ui_render_root_error("无法挂载 TF 卡", "");
        return;
    }

    // setter 可能在内部挂载失败时仍返回 OK，用 opendir 验证
    DIR *d = NULL;
    for (int retry = 0; retry < 5; retry++) {
        d = opendir("/udisk");
        if (d != NULL) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (d == NULL) {
        ui_give_card_back();
        ui_render_root_error("无法读取 /udisk", "");
        return;
    }
    closedir(d);

    s_recoder_mount_owned = true;
    s_recoder_exit_pending = false;
    s_recoder_leave_pending = false;
    s_rec_menu_sel = 0;
    ui_render_recorder_menu();
}

// 录音子菜单左按钮：开始录音

// 录音子菜单左按钮：开始录音
static void ui_start_recording(void)
{
    if (recoder_get_state() != RECODER_IDLE) {
        return;
    }

    ui_show_loading("正在开始录音");
    if (recoder_start() != ESP_OK) {
        ui_render_recorder_menu();
        return;
    }

    s_recoder_exit_pending = false;
    ui_render_recoder();
}

// 录音界面返回：停止/压缩完成后回到录音子菜单（保持 APP 挂载）

// 录音界面返回：停止/压缩完成后回到录音子菜单（保持 APP 挂载）
static void ui_exit_recoder(void)
{
    recoder_state_t st = recoder_get_state();

    if (st == RECODER_RECORDING) {
        recoder_stop();
        s_recoder_exit_pending = true;
        ui_show_loading("正在保存");
        return;
    }

    if (st == RECODER_ENCODING) {
        s_recoder_exit_pending = true;
        ui_show_loading("正在压缩");
        return;
    }

    s_recoder_exit_pending = false;
    ui_render_recorder_menu();
}

/* -------------------------------------------------------------------------- */
/* 录音文件列表                                                               */
/* -------------------------------------------------------------------------- */

#define UI_REC_VISIBLE_ROWS 4

// 取录音文件路径的文件名部分

// 取录音文件路径的文件名部分
static const char *ui_rec_name(int idx)
{
    const char *slash = strrchr(s_rec_files[idx], '/');
    return slash ? (slash + 1) : s_rec_files[idx];
}

// qsort 比较器：文件名倒序，最新录音排在最前

// qsort 比较器：文件名倒序，最新录音排在最前
static int ui_rec_cmp(const void *a, const void *b)
{
    // 固定 5 位序号，字典序倒序即最新文件在前
    return strcmp((const char *)b, (const char *)a);
}

/**
 * @brief 扫描 /udisk/RECORDER 下的 .mp3 文件
 *
 * 结果写入 s_rec_files，数量写入 s_rec_count，并按文件名倒序排列。
 * 目录不存在时 s_rec_count = 0。
 */

/**
 * @brief 扫描 /udisk/RECORDER 下的 .mp3 文件
 *
 * 结果写入 s_rec_files，数量写入 s_rec_count，并按文件名倒序排列。
 * 目录不存在时 s_rec_count = 0。
 */
static void ui_scan_recordings(void)
{
    s_rec_count = 0;
    if (s_rec_files == NULL) {
        return;
    }

    DIR *d = opendir("/udisk/RECORDER");
    if (d == NULL) {
        return;
    }

    struct dirent *e;
    while ((e = readdir(d)) != NULL && s_rec_count < UI_MAX_TRACKS) {
        size_t len = strlen(e->d_name);
        if (len < 5 || strcasecmp(e->d_name + len - 4, ".mp3") != 0) {
            continue;
        }
        snprintf(s_rec_files[s_rec_count], UI_PATH_LEN,
                 "/udisk/RECORDER/%s", e->d_name);
        s_rec_count++;
    }
    closedir(d);

    if (s_rec_count > 1) {
        qsort(s_rec_files, s_rec_count, UI_PATH_LEN, ui_rec_cmp);
    }
}

/**
 * @brief 刷新录音文件列表第 4 行的播放状态/时间
 * @param force true 时忽略缓存，强制刷新
 */

/**
 * @brief 刷新录音文件列表第 4 行的播放状态/时间
 * @param force true 时忽略缓存，强制刷新
 */
static void ui_update_record_status(bool force)
{
    bool playing = (ui_music_playing_active() || mp3_player_is_playing());
    uint32_t pos = mp3_player_get_position_ms();
    uint32_t sec = pos / 1000;

    if (!force && playing == s_rec_last_playing && sec == s_rec_last_pos_sec) {
        return;
    }
    s_rec_last_playing = playing;
    s_rec_last_pos_sec = sec;

    if (s_rec_count == 0) {
        ui_set_row(4, "", false);
        return;
    }

    if (playing) {
        char t[16];
        char buf[32];
        ui_format_time(pos, t, sizeof(t));
        snprintf(buf, sizeof(buf), "播放中: %s", t);
        ui_set_row(4, buf, false);
    } else {
        ui_set_row(4, "已停止", false);
    }
}

// 显示录音文件列表（4 个文件 + 底部播放状态）

// 显示录音文件列表（4 个文件 + 底部播放状态）
static void ui_render_record_list(void)
{
    g_ui_screen = UI_SCREEN_RECORD_LIST;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("录音文件");

    if (s_rec_count == 0) {
        ui_set_row(0, "无录音文件", false);
        ui_clear_rows(1);
        s_rec_last_playing = false;
        s_rec_last_pos_sec = 0xFFFFFFFF;
        return;
    }

    for (int i = 0; i < UI_REC_VISIBLE_ROWS; i++) {
        int idx = s_rec_top + i;
        if (idx < s_rec_count) {
            ui_set_row(i, ui_rec_name(idx), idx == s_rec_sel);
        } else {
            ui_set_row(i, "", false);
        }
    }

    s_rec_last_pos_sec = 0xFFFFFFFF;
    ui_update_record_status(true);
}

// 扫描录音目录并进入录音文件列表

// 扫描录音目录并进入录音文件列表
static void ui_enter_record_list(void)
{
    ui_show_loading("正在读取录音");
    ui_scan_recordings();
    s_rec_sel = 0;
    s_rec_top = 0;
    s_rec_pending_play = -1;
    s_rec_pending_delete = -1;
    ui_render_record_list();
}

/**
 * @brief 播放当前选中的录音（假定 /udisk 已挂载）
 *
 * 内部创建 ui_play_task，使用 mp3_player_play_file_mounted()，
 * 不切换挂载点；播放状态由 ui_music_playing_active() 表示。
 */

/**
 * @brief 播放当前选中的录音（假定 /udisk 已挂载）
 *
 * 内部创建 ui_play_task，使用 mp3_player_play_file_mounted()，
 * 不切换挂载点；播放状态由 ui_music_playing_active() 表示。
 */
static void ui_play_recording(void)
{
    if (s_rec_count <= 0 || ui_music_playing_active() || mp3_player_is_playing()) {
        return;
    }
    if (!ui_music_start_play(s_rec_files[s_rec_sel])) {
        ESP_LOGE(TAG, "创建录音播放任务失败");
    }
}

/**
 * @brief 删除指定录音文件并刷新列表
 * @param idx s_rec_files 中的下标
 *
 * 删除后重新扫描目录，并把选中项/滚动位置修正到合法范围。
 */

/**
 * @brief 删除指定录音文件并刷新列表
 * @param idx s_rec_files 中的下标
 *
 * 删除后重新扫描目录，并把选中项/滚动位置修正到合法范围。
 */
static void ui_delete_recording(int idx)
{
    if (idx < 0 || idx >= s_rec_count) {
        return;
    }

    ESP_LOGI(TAG, "删除录音: %s", s_rec_files[idx]);
    if (remove(s_rec_files[idx]) != 0) {
        ESP_LOGW(TAG, "删除失败 (errno=%d): %s", errno, s_rec_files[idx]);
    }

    ui_scan_recordings();

    if (s_rec_count == 0) {
        s_rec_sel = 0;
        s_rec_top = 0;
    } else {
        if (s_rec_sel >= s_rec_count) {
            s_rec_sel = s_rec_count - 1;
        }
        if (s_rec_sel < s_rec_top) {
            s_rec_top = s_rec_sel;
        }
        if (s_rec_sel >= s_rec_top + UI_REC_VISIBLE_ROWS) {
            s_rec_top = s_rec_sel - UI_REC_VISIBLE_ROWS + 1;
        }
    }

    ui_render_record_list();
}

// 选中文件后的操作窗口：播放(或停止) / 删除 两个按钮

// 选中文件后的操作窗口：播放(或停止) / 删除 两个按钮
static void ui_render_record_action(void)
{
    g_ui_screen = UI_SCREEN_RECORD_ACTION;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_rows(false);
    ui_show_recorder_menu(true);

    ui_title_set(
                      (s_rec_count > 0) ? ui_rec_name(s_rec_sel) : "录音文件");
    ui_update_rec_menu();
}

/* -------------------------------------------------------------------------- */
/* 挂载与播放                                                                 */
/* -------------------------------------------------------------------------- */

/**
 * @brief 切换到 APP 挂载点并扫描 /udisk/MUSIC
 *
 * 注意：
 *   - usb_storage_set_mount_point() 即使内部挂载失败也可能返回 ESP_OK，
 *     所以必须用 opendir() 验证，并做几次重试；
 *   - 扫描完成后立即 closedir()，绝不能让 DIR* 跨过播放/挂载切换；
 *   - 路径直接使用 readdir 返回的 d_name（UTF-8 长文件名）。
 */

/**
 * @brief 刷新录音界面的状态、时长、文件名和压缩进度
 * @param force true 时忽略缓存，强制刷新
 */
static void ui_update_recoder_ui(bool force)
{
    recoder_state_t st = recoder_get_state();
    uint32_t dur_ms = recoder_get_duration_ms();
    uint32_t dur_sec = dur_ms / 1000;
    uint32_t progress = recoder_get_encode_progress();

    if (!force && st == s_rec_last_state && dur_sec == s_rec_last_dur_sec &&
        progress == s_rec_last_progress) {
        return;
    }
    s_rec_last_state = st;
    s_rec_last_dur_sec = dur_sec;
    s_rec_last_progress = progress;

    char t[16];
    char buf[48];

    switch (st) {
    case RECODER_RECORDING:
        ui_set_row(0, "录音中", false);
        ui_format_time(dur_ms, t, sizeof(t));
        snprintf(buf, sizeof(buf), "时长: %s", t);
        ui_set_row(1, buf, false);
        ui_set_row(2, recoder_get_file_name(), false);
        ui_clear_rows(3);
        break;
    case RECODER_ENCODING:
        ui_set_row(0, "压缩中...", false);
        snprintf(buf, sizeof(buf), "进度: %u%%", (unsigned)progress);
        ui_set_row(1, buf, false);
        ui_set_row(2, recoder_get_file_name(), false);
        ui_clear_rows(3);
        break;
    default: {
        const char *name = recoder_get_file_name();
        if (name != NULL && name[0] != '\0') {
            ui_set_row(0, "已保存", false);
            if (dur_sec > 0) {
                ui_format_time(dur_ms, t, sizeof(t));
                snprintf(buf, sizeof(buf), "时长: %s", t);
                ui_set_row(1, buf, false);
            } else {
                ui_set_row(1, "", false);
            }
            ui_set_row(2, name, false);
            ui_clear_rows(3);
        } else {
            ui_set_row(0, "就绪", false);
            ui_clear_rows(1);
        }
        break;
    }
    }
}

// 显示“录音中/压缩中/已保存”界面

void ui_record_mem_init(void)
{
    if (s_rec_files == NULL) {
        s_rec_files = malloc(32 * UI_PATH_LEN);
        if (s_rec_files == NULL) {
            ESP_LOGE(TAG, "录音文件缓冲分配失败");
        }
    }
}

bool ui_record_mount_active(void)
{
    return s_recoder_mount_owned || s_recoder_exit_pending;
}

void ui_record_build(lv_obj_t *scr)
{
    s_rec_menu = lv_obj_create(scr);
    lv_obj_set_size(s_rec_menu, LCD_H_RES, LCD_V_RES - 20);
    lv_obj_set_pos(s_rec_menu, 0, 20);
    lv_obj_set_style_bg_opa(s_rec_menu, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_rec_menu, 0, 0);
    lv_obj_set_style_pad_all(s_rec_menu, 0, 0);
    lv_obj_remove_flag(s_rec_menu, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 2; i++) {
        lv_obj_t *btn = lv_obj_create(s_rec_menu);
        lv_obj_set_size(btn, 66, 78);
        lv_obj_set_pos(btn, (i == 0) ? 10 : 84, 12);
        lv_obj_set_style_radius(btn, 6, 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x303040), 0);
        lv_obj_set_style_pad_all(btn, 0, 0);   // 去掉默认内边距，避免图标/文字重叠
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *icon = lv_label_create(btn);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_40, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(icon, (i == 0) ? LV_SYMBOL_SAVE : LV_SYMBOL_DIRECTORY);
        lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 6);

        lv_obj_t *text = lv_label_create(btn);
        lv_obj_set_style_text_font(text, &lv_font_cjk_16, 0);
        lv_obj_set_style_text_color(text, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_width(text, 64);
        lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(text, (i == 0) ? "录音" : "录音文件");
        lv_obj_align(text, LV_ALIGN_BOTTOM_MID, 0, -4);   // 文字下移

        s_rec_btn[i] = btn;
        s_rec_btn_icon[i] = icon;
        s_rec_btn_text[i] = text;
    }

    lv_obj_add_flag(s_rec_menu, LV_OBJ_FLAG_HIDDEN);

    lv_obj_add_flag(s_rec_menu, LV_OBJ_FLAG_HIDDEN);
}

bool ui_record_key(ui_key_t key)
{
    switch (g_ui_screen) {
    case UI_SCREEN_RECODER_MENU:
        switch (key) {
        case UI_KEY_UP:
            ui_move_sel(&s_rec_menu_sel, 2, -1);
            ui_update_rec_menu();
            break;
        case UI_KEY_DOWN:
            ui_move_sel(&s_rec_menu_sel, 2, +1);
            ui_update_rec_menu();
            break;
        case UI_KEY_OK:
            if (s_rec_menu_sel == 0) {
                ui_start_recording();
            } else {
                ui_enter_record_list();
            }
            break;
        case UI_KEY_BACK:
            if (s_recoder_leave_pending) {
                break;
            }
            // 离开录音模块：若还有录音在播放，先停止并等任务退出再切 USB
            if (ui_music_playing_active() || mp3_player_is_playing()) {
                mp3_player_stop();
                s_recoder_leave_pending = true;
                ui_show_loading("正在停止");
            } else {
                ui_give_card_back();
                s_recoder_mount_owned = false;
                g_root_sel = 2;
                ui_render_root();
            }
            break;
        }
        break;

    case UI_SCREEN_RECODER:
        if (key == UI_KEY_OK) {
            recoder_state_t st = recoder_get_state();
            if (st == RECODER_IDLE) {
                if (recoder_start() == ESP_OK) {
                    ui_render_recoder();
                } else {
                    ui_update_recoder_ui(true);
                }
            } else if (st == RECODER_RECORDING) {
                recoder_stop();
                ui_update_recoder_ui(true);
            }
        } else if (key == UI_KEY_BACK) {
            ui_exit_recoder();
        }
        break;

    case UI_SCREEN_RECORD_LIST:
        switch (key) {
        case UI_KEY_UP:
            ui_move_sel(&s_rec_sel, s_rec_count, -1);
            if (s_rec_sel < s_rec_top) {
                s_rec_top = s_rec_sel;
            }
            ui_render_record_list();
            break;
        case UI_KEY_DOWN:
            ui_move_sel(&s_rec_sel, s_rec_count, +1);
            if (s_rec_sel >= s_rec_top + UI_REC_VISIBLE_ROWS) {
                s_rec_top = s_rec_sel - UI_REC_VISIBLE_ROWS + 1;
            }
            ui_render_record_list();
            break;
        case UI_KEY_OK:
            if (s_rec_count > 0) {
                s_rec_action_sel = 0;
                ui_render_record_action();
            }
            break;
        case UI_KEY_BACK:
            if (ui_music_playing_active() || mp3_player_is_playing()) {
                mp3_player_stop();
            }
            ui_render_recorder_menu();
            break;
        }
        break;

    case UI_SCREEN_RECORD_ACTION:
        switch (key) {
        case UI_KEY_UP:
            ui_move_sel(&s_rec_action_sel, 2, -1);
            ui_update_rec_menu();
            break;
        case UI_KEY_DOWN:
            ui_move_sel(&s_rec_action_sel, 2, +1);
            ui_update_rec_menu();
            break;
        case UI_KEY_OK: {
            bool playing = ui_recording_selected_playing();
            bool deleted_now = false;

            if (s_rec_action_sel == 0) {
                // 播放 / 停止
                if (playing) {
                    mp3_player_stop();
                    s_rec_pending_play = -1;
                } else if (ui_music_playing_active() || mp3_player_is_playing()) {
                    // 正在播放别的文件：先停，等任务退出后再切
                    mp3_player_stop();
                    s_rec_pending_play = s_rec_sel;
                    s_rec_pending_delete = -1;
                } else {
                    s_rec_pending_play = -1;
                    ui_play_recording();
                }
            } else {
                // 删除
                if (ui_music_playing_active() || mp3_player_is_playing()) {
                    mp3_player_stop();
                    s_rec_pending_delete = s_rec_sel;
                    s_rec_pending_play = -1;
                } else {
                    s_rec_pending_delete = -1;
                    ui_delete_recording(s_rec_sel);
                    deleted_now = true;
                }
            }

            if (!deleted_now) {
                ui_render_record_list();
            }
            break;
        }
        case UI_KEY_BACK:
            ui_render_record_list();
            break;
        }
        break;

    default:
        return false;
    }
    return true;
}

void ui_record_tick(void)
{
    switch (g_ui_screen) {
    case UI_SCREEN_RECODER:
        if (s_recoder_exit_pending) {
            if (recoder_get_state() == RECODER_IDLE) {
                s_recoder_exit_pending = false;
                ui_render_recorder_menu();
            }
        } else {
            ui_update_recoder_ui(false);
        }
        break;

    case UI_SCREEN_RECORD_LIST:
        if (s_rec_pending_play >= 0 &&
            !ui_music_playing_active() && !mp3_player_is_playing()) {
            int idx = s_rec_pending_play;
            s_rec_pending_play = -1;
            s_rec_sel = idx;
            ui_play_recording();
            ui_render_record_list();
        }
        if (s_rec_pending_delete >= 0 &&
            !ui_music_playing_active() && !mp3_player_is_playing()) {
            int idx = s_rec_pending_delete;
            s_rec_pending_delete = -1;
            ui_delete_recording(idx);
        }
        ui_update_record_status(false);
        break;

    case UI_SCREEN_RECORD_ACTION:
        ui_update_rec_menu();
        break;

    case UI_SCREEN_RECODER_MENU:
        if (s_recoder_leave_pending &&
            !ui_music_playing_active() && !mp3_player_is_playing()) {
            s_recoder_leave_pending = false;
            ui_give_card_back();
            s_recoder_mount_owned = false;
            ui_render_root();
        }
        break;

    default:
        break;
    }
}
