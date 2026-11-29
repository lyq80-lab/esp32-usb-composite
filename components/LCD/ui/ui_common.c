// UI 公共：标题 / 5 行列表 / 加载动画 / 小工具
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lvgl.h"
#include "lcd.h"
#include "app_settings.h"
#include "usb_storage.h"

#include "ui_internal.h"

static lv_obj_t *s_title = NULL;
static lv_obj_t *s_spinner = NULL;
static lv_obj_t *s_rows[UI_VISIBLE_ROWS] = {0};

void ui_set_row(int idx, const char *text, bool selected)
{
    if (idx < 0 || idx >= UI_VISIBLE_ROWS || s_rows[idx] == NULL) {
        return;
    }
    lv_label_set_text(s_rows[idx], text ? text : "");
    lv_obj_set_style_bg_opa(s_rows[idx], selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

void ui_clear_rows(int from)
{
    for (int i = from; i < UI_VISIBLE_ROWS; i++) {
        ui_set_row(i, "", false);
    }
}

// 待机页图标：统一在这里设置缩放（改 SB_ICO_ZOOM 即可）

// 显示/隐藏 5 行文本布局
void ui_show_rows(bool show)
{
    for (int i = 0; i < UI_VISIBLE_ROWS; i++) {
        if (s_rows[i] == NULL) {
            continue;
        }
        if (show) {
            lv_obj_remove_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_rows[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

// 显示/隐藏主菜单滚轮

// 显示加载界面并立即刷新一帧（用于挂载点切换前的过渡）
void ui_show_loading(const char *text)
{
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(false);

    if (s_title != NULL) {
        ui_title_set(text);
    }
    for (int i = 0; i < UI_VISIBLE_ROWS; i++) {
        ui_set_row(i, "", false);
    }
    if (s_spinner != NULL) {
        lv_obj_remove_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
    }
    lv_refr_now(lv_display_get_default());
}

// 隐藏加载动画


/* -------------------------------------------------------------------------- */
/* 渲染                                                                       */
/* -------------------------------------------------------------------------- */

void ui_move_sel(int *sel, int count, int delta)
{
    if (count <= 0) {
        *sel = 0;
        return;
    }
    *sel = (*sel + delta + count) % count;
}

/**
 * @brief 按键事件分发（按当前界面状态处理）
 *
 * KEY3=上/上一首/音量+，KEY1=下/下一首/音量-，
 * KEY2=确认，KEY0=返回。
 */

/**
 * @brief 把 TF 卡交还给电脑 —— 但"U 盘模式: 关"时留在应用侧
 */
void ui_give_card_back(void)
{
    // 设置里可能刚改过 U 盘模式，这里同步一下再归还
    usb_storage_set_host_sharing(app_settings_get()->usb_mode);
    usb_storage_return_to_host();
}


// 当前选中的录音是否正在播放

void ui_title_set(const char *text)
{
    if (s_title != NULL) {
        lv_label_set_text(s_title, text);
    }
}

void ui_common_build(void)
{
    lv_obj_t *scr = lv_screen_active();
        lv_obj_set_style_bg_color(scr, lv_color_hex(0x101018), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    
        s_title = lv_label_create(scr);
        lv_obj_set_style_text_font(s_title, &lv_font_cjk_16, 0);
        lv_obj_set_style_text_color(s_title, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_pos(s_title, 4, 2);
        lv_obj_set_width(s_title, LCD_H_RES - 8);
        lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
        ui_title_set("MP3");
    
        for (int i = 0; i < UI_VISIBLE_ROWS; i++) {
            lv_obj_t *row = lv_label_create(scr);
            lv_obj_set_style_text_font(row, &lv_font_cjk_16, 0);
            lv_obj_set_style_text_color(row, lv_color_hex(0xFFFFFF), 0);
            // 横屏 160x128：标题占 0~20，5 行从 y=24 开始，每行 20px
            lv_obj_set_pos(row, 4, 24 + i * 20);
            lv_obj_set_width(row, LCD_H_RES - 8);
            lv_obj_set_height(row, 20);
            lv_obj_set_style_pad_left(row, 4, 0);
            lv_obj_set_style_pad_top(row, 0, 0);
            lv_obj_set_style_radius(row, 3, 0);
            lv_obj_set_style_bg_color(row, lv_color_hex(0x2255CC), 0);
            lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
            lv_label_set_long_mode(row, LV_LABEL_LONG_DOT);
            lv_label_set_text(row, "");
            s_rows[i] = row;
        }
    
        // 加载动画：挂载点切换/扫描期间显示，默认隐藏
        s_spinner = lv_spinner_create(scr);
        lv_obj_set_size(s_spinner, 40, 40);
        lv_obj_align(s_spinner, LV_ALIGN_CENTER, 0, 8);
        lv_obj_set_style_arc_color(s_spinner, lv_color_hex(0x2255CC), LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_spinner, lv_color_hex(0x00CCFF), LV_PART_INDICATOR);
        lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);

    // 各界面自己的控件
    ui_menu_build(scr);
    ui_record_build(scr);
    ui_standby_build(scr);
    ui_file_build(scr);
    ui_voice_build(scr);     // 必须最后建：全屏遮罩要盖在所有界面上
}

// 隐藏加载动画
void ui_hide_loading(void)
{
    if (s_spinner != NULL) {
        lv_obj_add_flag(s_spinner, LV_OBJ_FLAG_HIDDEN);
    }
}
