// 功能选择：主菜单滚轮
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lvgl.h"
#include "lcd.h"

#include "ui_internal.h"

int g_root_sel = 0;

static const char *s_root_icons[UI_ROOT_ITEMS] = {
    LV_SYMBOL_AUDIO, LV_SYMBOL_SETTINGS, LV_SYMBOL_SAVE, LV_SYMBOL_DIRECTORY
};
static const char *s_root_texts[UI_ROOT_ITEMS] = {
    "音乐", "设置", "录音", "文件"
};

static lv_obj_t *s_carousel = NULL;
static lv_obj_t *s_car_icon = NULL;
static lv_obj_t *s_car_text = NULL;
static lv_obj_t *s_car_side_l = NULL;
static lv_obj_t *s_car_side_r = NULL;
static lv_obj_t *s_car_arrow_l = NULL;
static lv_obj_t *s_car_arrow_r = NULL;

// 显示/隐藏主菜单滚轮
void ui_show_carousel(bool show)
{
    if (s_carousel == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(s_carousel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_carousel, LV_OBJ_FLAG_HIDDEN);
    }
}

// 显示/隐藏录音子菜单

// 根据 g_root_sel 刷新当前项及两侧预览图标
static void ui_update_carousel(void)
{
    int cur  = g_root_sel % UI_ROOT_ITEMS;
    int prev = (cur + UI_ROOT_ITEMS - 1) % UI_ROOT_ITEMS;
    int next = (cur + 1) % UI_ROOT_ITEMS;

    lv_label_set_text(s_car_icon, s_root_icons[cur]);
    lv_label_set_text(s_car_text, s_root_texts[cur]);
    lv_label_set_text(s_car_side_l, s_root_icons[prev]);
    lv_label_set_text(s_car_side_r, s_root_icons[next]);
}

// 显示加载界面并立即刷新一帧（用于挂载点切换前的过渡）


// 读取音乐失败时，用普通列表显示错误信息
void ui_render_root_error(const char *line2, const char *line3)
{
    g_ui_screen = UI_SCREEN_ROOT;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_title_set("MP3");
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_set_row(0, "音乐", false);
    ui_set_row(1, "设置", false);
    ui_set_row(2, line2, false);
    ui_set_row(3, line3, false);
    ui_clear_rows(4);
}

void ui_menu_build(lv_obj_t *scr)
{
    s_carousel = lv_obj_create(scr);
    lv_obj_set_size(s_carousel, LCD_H_RES, LCD_V_RES - 20);
    lv_obj_set_pos(s_carousel, 0, 20);
    lv_obj_set_style_bg_opa(s_carousel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_carousel, 0, 0);
    lv_obj_set_style_pad_all(s_carousel, 0, 0);
    lv_obj_remove_flag(s_carousel, LV_OBJ_FLAG_SCROLLABLE);

    // 文字在上方
    s_car_text = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_text, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(s_car_text, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_width(s_car_text, LCD_H_RES);
    lv_obj_set_style_text_align(s_car_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_car_text, LV_ALIGN_TOP_MID, 0, 6);

    // 当前图标：放大到 Montserrat 28，放在容器中间
    s_car_icon = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_icon, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_car_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_car_icon, LV_ALIGN_CENTER, 0, 12);

    // 左右箭头：贴近当前图标（中心 ±30px）
    s_car_arrow_l = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_arrow_l, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_car_arrow_l, lv_color_hex(0x00CCFF), 0);
    lv_label_set_text(s_car_arrow_l, LV_SYMBOL_LEFT);
    lv_obj_align(s_car_arrow_l, LV_ALIGN_CENTER, -40, 12);

    s_car_arrow_r = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_arrow_r, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_car_arrow_r, lv_color_hex(0x00CCFF), 0);
    lv_label_set_text(s_car_arrow_r, LV_SYMBOL_RIGHT);
    lv_obj_align(s_car_arrow_r, LV_ALIGN_CENTER, 40, 12);

    // 上一项/下一项的小图标：放在箭头外侧
    s_car_side_l = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_side_l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_car_side_l, lv_color_hex(0x666666), 0);
    lv_obj_align(s_car_side_l, LV_ALIGN_LEFT_MID, 6, 12);

    s_car_side_r = lv_label_create(s_carousel);
    lv_obj_set_style_text_font(s_car_side_r, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_car_side_r, lv_color_hex(0x666666), 0);
    lv_obj_align(s_car_side_r, LV_ALIGN_RIGHT_MID, -6, 12);

    lv_obj_add_flag(s_carousel, LV_OBJ_FLAG_HIDDEN);
}

bool ui_menu_key(ui_key_t key)
{
    switch (key) {
    case UI_KEY_UP:
        ui_move_sel(&g_root_sel, UI_ROOT_ITEMS, -1);
        ui_render_root();
        break;
    case UI_KEY_DOWN:
        ui_move_sel(&g_root_sel, UI_ROOT_ITEMS, +1);
        ui_render_root();
        break;
    case UI_KEY_OK:
        switch (g_root_sel) {
        case 0:
            ui_enter_music();
            break;
        case 1:
            g_settings_sel = 0;     // 默认停在"输出"这一项
            ui_render_settings();
            break;
        case 2:
            ui_enter_recorder_module();
            break;
        default:
            ui_file_enter();
            break;
        }
        break;
    case UI_KEY_BACK:
        // 返回键回待机页（不用干等超时）
        ui_render_standby();
        break;
    }
    return true;
}


// 切到功能选择（主菜单滚轮）
void ui_render_root(void)
{
    g_ui_screen = UI_SCREEN_ROOT;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_rows(false);
    ui_show_recorder_menu(false);
    ui_show_carousel(true);
    ui_title_set("MP3");
    ui_update_carousel();
}
