// 待机页：5 张卡片 + 上滑退场动画
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lvgl.h"
#include "lcd.h"
#include "esp_wifi.h"
#include "net_bridge.h"
#include "ui.h"

#include "ui_internal.h"

// 本文件内部函数的前置声明（static，定义在后面）
static void ui_show_standby(bool show);
static void ui_enter_root_with_anim(void);
static void ui_update_standby(void);

/* 待机页调参：图标缩放 = 倍数 × 256（源图 24×24）
 *   128 → 12px / 171 → 16px / 256 → 24px / 320 → 30px */
#define SB_ICO_ZOOM_TEMP   256      // 温度计
#define SB_ICO_ZOOM_HUMI   256      // 水滴
#define SB_ICO_ZOOM_SIG    171      // 信号格
#define SB_ICO_ZOOM_USB    171      // U 盘
#define SB_ICO_ZOOM_WIFI   171      // WiFi

#define SB_FONT_VALUE      (&lv_font_montserrat_20)   // 大数字
#define SB_FONT_UNIT       (&lv_font_cn_16)           // 符号：℃  %  dBm  USB
#define SB_FONT_CN         (&lv_font_cn_12)           // 中文小字：网卡 开 关

static lv_obj_t *s_standby = NULL;
static lv_obj_t *s_sb_temp = NULL;
static lv_obj_t *s_sb_humi = NULL;
static lv_obj_t *s_sb_sig = NULL;
static lv_obj_t *s_sb_usb_val = NULL;
static lv_obj_t *s_sb_net_val = NULL;
static lv_obj_t *s_sb_ico_sig = NULL;
static const void *s_sb_sig_src = NULL;

static uint32_t s_sb_col_temp, s_sb_col_humi, s_sb_col_sig;
static uint32_t s_sb_col_usb, s_sb_col_net;

static bool s_standby_animating = false;

// 待机页图标：统一在这里设置缩放（改 SB_ICO_ZOOM 即可）
static lv_obj_t *ui_sb_icon(lv_obj_t *parent, const lv_image_dsc_t *src,
                            int x, int y, int zoom)
{
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, src);
    lv_image_set_scale(img, (uint32_t)zoom);
    lv_obj_set_pos(img, x, y);
    return img;
}

// 待机页文字：统一用 SB_FONT_* 宏指定的字体

// 待机页文字：统一用 SB_FONT_* 宏指定的字体
static lv_obj_t *ui_sb_label(lv_obj_t *parent, const lv_font_t *font,
                             int x, int y, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(UI_COL_DIM), 0);
    lv_obj_set_pos(l, x, y);
    lv_label_set_text(l, text);
    return l;
}

/**
 * @brief 创建固定布局：标题 + 5 行文本
 *
 * 屏幕 128x160：标题 y=2，5 行每行 22px（y=24..132）。
 * 每行同时用于菜单项、歌曲名、时长/进度等，通过 ui_set_row() 更新。
 */

// 待机页与加载遮罩互相调用，先声明


// 文本没变就不刷新，避免每秒一次无谓重绘
static void ui_sb_set(lv_obj_t *label, const char *text)
{
    if (label == NULL) {
        return;
    }
    const char *cur = lv_label_get_text(label);
    if (cur != NULL && strcmp(cur, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

// 颜色没变就不设置，避免每秒触发一次重绘

// 颜色没变就不设置，避免每秒触发一次重绘
static void ui_sb_color(lv_obj_t *label, uint32_t *cache, uint32_t color)
{
    if (label == NULL || *cache == color) {
        return;
    }
    *cache = color;
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
}

// 刷新待机页：三块卡片的数值与配色




static void ui_standby_slide_done(lv_anim_t *a)
{
    (void)a;
    ui_show_standby(false);
}

/**
 * @brief 待机页上滑退场，露出下面的功能选择页
 *
 * 先把主菜单画好（暂不隐藏待机页），再让待机页从 y=0 滑到 y=-屏高。
 */


void ui_standby_build(lv_obj_t *scr)
{
    /* 背景必须不透明：滑出动画时若透明，会把下面那页透出来，看起来像两页重叠 */
    s_standby = lv_obj_create(scr);
    lv_obj_set_size(s_standby, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_standby, 0, 0);
    lv_obj_set_style_bg_color(s_standby, lv_color_hex(0x0C0C14), 0);
    lv_obj_set_style_bg_opa(s_standby, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_standby, 0, 0);
    lv_obj_set_style_radius(s_standby, 0, 0);
    lv_obj_set_style_pad_all(s_standby, 0, 0);
    lv_obj_remove_flag(s_standby, LV_OBJ_FLAG_SCROLLABLE);

    // 外边框：贴着屏幕边缘的圆角方框
    lv_obj_t *frame = lv_obj_create(s_standby);
    lv_obj_set_size(frame, LCD_H_RES - 4, LCD_V_RES - 4);
    lv_obj_set_pos(frame, 2, 2);
    lv_obj_set_style_bg_opa(frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(frame, 2, 0);
    lv_obj_set_style_border_color(frame, lv_color_hex(0x2A3A55), 0);
    lv_obj_set_style_radius(frame, 8, 0);
    lv_obj_set_style_pad_all(frame, 0, 0);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);

    // 卡片：温度 / 湿度 / 信号 / USB / 网卡
    static const struct { int x, y, w, h; } cards[5] = {
        {  8,  8,  71, 40 },   // 温度
        { 82,  8,  71, 40 },   // 湿度
        {  8, 52, 145, 29 },   // 信号
        {  8, 85,  71, 32 },   // USB
        { 82, 85,  71, 32 },   // 网卡
    };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *c = lv_obj_create(s_standby);
        lv_obj_set_size(c, cards[i].w, cards[i].h);
        lv_obj_set_pos(c, cards[i].x, cards[i].y);
        lv_obj_set_style_bg_color(c, lv_color_hex(UI_CARD_BG), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(c, 1, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(UI_CARD_BD), 0);
        lv_obj_set_style_radius(c, 6, 0);
        lv_obj_set_style_pad_all(c, 0, 0);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    }

    /* ---- 卡片 1：温度（图标 + 数值 + 右上角单位） ---- */
    ui_sb_icon(s_standby, &ui_icon_thermo, 11, 16, SB_ICO_ZOOM_TEMP);

    s_sb_temp = ui_sb_label(s_standby, SB_FONT_VALUE, 36, 16, "--");
    // 注意：数值变成真实值后（"25.3" 约 42px 宽）会压到 x=56 的 ℃，
    // 到时把单位挪到图标下方 (13, 34)，或把 SB_FONT_VALUE 换成 montserrat_14
    ui_sb_label(s_standby, SB_FONT_UNIT, 56, 18, "℃");

    /* ---- 卡片 2：湿度 ---- */
    ui_sb_icon(s_standby, &ui_icon_drop, 85, 16, SB_ICO_ZOOM_HUMI);

    s_sb_humi = ui_sb_label(s_standby, SB_FONT_VALUE, 110, 16, "--");
    ui_sb_label(s_standby, SB_FONT_UNIT, 130, 18, "%");

    /* ---- 卡片 3：信号 ---- */
    s_sb_ico_sig = ui_sb_icon(s_standby, &ui_icon_bars_mid, 11, 55, SB_ICO_ZOOM_SIG);
    s_sb_sig_src = &ui_icon_bars_mid;

    s_sb_sig = ui_sb_label(s_standby, SB_FONT_VALUE, 36, 55, "--");
    ui_sb_label(s_standby, SB_FONT_UNIT, 72, 57, "dBm");

    /* ---- 卡片 4：USB ---- */
    ui_sb_icon(s_standby, &ui_icon_usb, 10, 88, SB_ICO_ZOOM_USB);
    ui_sb_label(s_standby, SB_FONT_CN, 33, 95, "USB");
    s_sb_usb_val = ui_sb_label(s_standby, SB_FONT_CN, 58, 95, "开");

    /* ---- 卡片 5：网卡 ---- */
    ui_sb_icon(s_standby, &ui_icon_wifi, 83, 86, SB_ICO_ZOOM_WIFI);
    ui_sb_label(s_standby, SB_FONT_CN, 104, 95, "网卡");
    s_sb_net_val = ui_sb_label(s_standby, SB_FONT_CN, 131, 95, "开");

    lv_obj_add_flag(s_standby, LV_OBJ_FLAG_HIDDEN);
}

bool ui_standby_key(ui_key_t key)
{
    (void)key;
    ui_enter_root_with_anim();     // 任意键：上滑退场进菜单
    return true;
}

void ui_standby_tick(void)
{
    static uint32_t last_tick = 0;
    if (g_ui_screen != UI_SCREEN_STANDBY) {
        return;
    }
    if (xTaskGetTickCount() - last_tick >= pdMS_TO_TICKS(1000)) {
        last_tick = xTaskGetTickCount();
        ui_update_standby();
    }
}

// 显示 / 隐藏待机页
static void ui_show_standby(bool show)
{
    if (s_standby == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(s_standby, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_standby, LV_OBJ_FLAG_HIDDEN);
    }
}

// 切到别的界面时收起待机页；滑出动画进行中不打断
void ui_hide_standby_for_screen(void)
{
    if (s_standby_animating) {
        return;
    }
    ui_show_standby(false);
}

// 滑出动画的 y 坐标回调
static void ui_anim_y_cb(void *var, int32_t value)
{
    lv_obj_set_y((lv_obj_t *)var, value);
}

/**
 * @brief 待机页上滑退场，露出下面的功能选择页
 *
 * 先把主菜单画好（暂不隐藏待机页），再让待机页从 y=0 滑到 y=-屏高。
 */
static void ui_enter_root_with_anim(void)
{
    if (s_standby_animating || s_standby == NULL) {
        return;
    }
    s_standby_animating = true;
    g_root_sel = 0;
    ui_render_root();
    s_standby_animating = false;

    lv_anim_delete(s_standby, ui_anim_y_cb);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_standby);
    lv_anim_set_exec_cb(&a, ui_anim_y_cb);
    lv_anim_set_values(&a, 0, -LCD_V_RES);
    lv_anim_set_duration(&a, 320);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, ui_standby_slide_done);
    lv_anim_start(&a);
}

// 刷新待机页：数值与配色
static void ui_update_standby(void)
{
    const app_settings_t *cfg = app_settings_get();
    char buf[16];

    /* 传感器（DHT11）暂时不可用：只占位显示 --，不去读传感器，
       否则读失败会刷日志并导致频繁重绘 */
    ui_sb_set(s_sb_temp, "--");
    ui_sb_color(s_sb_temp, &s_sb_col_temp, UI_COL_DIM);
    ui_sb_set(s_sb_humi, "--");
    ui_sb_color(s_sb_humi, &s_sb_col_humi, UI_COL_DIM);

    // 信号：>= -60 绿 / -75 ~ -61 黄 / < -75 红
    wifi_ap_record_t ap;
    if (wifi_manager_is_connected() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snprintf(buf, sizeof(buf), "%d", ap.rssi);
        ui_sb_set(s_sb_sig, buf);

        uint32_t color = (ap.rssi >= -60) ? UI_COL_GOOD
                       : (ap.rssi >= -75) ? UI_COL_MID : UI_COL_BAD;
        ui_sb_color(s_sb_sig, &s_sb_col_sig, color);

        const void *src = (color == UI_COL_GOOD) ? (const void *)&ui_icon_bars_good
                        : (color == UI_COL_MID)  ? (const void *)&ui_icon_bars_mid
                                                 : (const void *)&ui_icon_bars_bad;
        if (src != s_sb_sig_src) {
            s_sb_sig_src = src;
            lv_image_set_src(s_sb_ico_sig, src);
        }
    } else {
        ui_sb_set(s_sb_sig, "--");
        ui_sb_color(s_sb_sig, &s_sb_col_sig, UI_COL_DIM);
    }

    // 模式状态：开=绿，关=红
    ui_sb_set(s_sb_usb_val, cfg->usb_mode ? "开" : "关");
    ui_sb_color(s_sb_usb_val, &s_sb_col_usb,
                cfg->usb_mode ? UI_COL_GOOD : UI_COL_BAD);
    ui_sb_set(s_sb_net_val, cfg->net_mode ? "开" : "关");
    ui_sb_color(s_sb_net_val, &s_sb_col_net,
                cfg->net_mode ? UI_COL_GOOD : UI_COL_BAD);
}

/**
 * @brief 切到待机页
 *
 * 开机默认页；长时间无操作后也会回到这里。没有标题和操作提示。
 */
void ui_render_standby(void)
{
    g_ui_screen = UI_SCREEN_STANDBY;
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(false);

    // 从待机页滑出后 y 还停在 -屏高，回来时要复位
    if (s_standby != NULL) {
        lv_anim_delete(s_standby, ui_anim_y_cb);
        lv_obj_set_y(s_standby, 0);
    }
    ui_show_standby(true);
    ui_title_set("");
    ui_update_standby();
}
