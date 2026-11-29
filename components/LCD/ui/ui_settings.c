// 设置页 + 音量调节
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lvgl.h"
#include "mp3.h"
#include "net_bridge.h"

#include "ui_internal.h"

int g_settings_sel = 0;

void ui_render_settings(void)
{
    g_ui_screen = UI_SCREEN_SETTINGS;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("设置");

    const app_settings_t *cfg = app_settings_get();
    char buf[48];

    // 0 输出：耳机/扬声器合并成一项，按确认键切换（否则 6 项放不进 5 行）
    bool hp = (mp3_player_get_output() == MP3_OUTPUT_HEADPHONE);
    snprintf(buf, sizeof(buf), "%s输出: %s", (g_settings_sel == 0) ? "> " : "  ",
             hp ? "耳机" : "扬声器");
    ui_set_row(0, buf, g_settings_sel == 0);

    // 1 音量
    snprintf(buf, sizeof(buf), "%s音量: %u", (g_settings_sel == 1) ? "> " : "  ",
             (unsigned)mp3_player_get_volume());
    ui_set_row(1, buf, g_settings_sel == 1);

    // 2 U 盘模式
    snprintf(buf, sizeof(buf), "%sUSB模式: %s", (g_settings_sel == 2) ? "> " : "  ",
             cfg->usb_mode ? "开" : "关");
    ui_set_row(2, buf, g_settings_sel == 2);

    // 3 网卡模式
    snprintf(buf, sizeof(buf), "%s网卡模式: %s", (g_settings_sel == 3) ? "> " : "  ",
             cfg->net_mode ? "开" : "关");
    ui_set_row(3, buf, g_settings_sel == 3);

    // 4 息屏时间：5 / 10 / 30 秒 / 1 分钟
    const char *off_txt;
    switch (cfg->screen_off_s) {
    case APP_SCREEN_OFF_5S:  off_txt = "5秒";  break;
    case APP_SCREEN_OFF_30S: off_txt = "30秒"; break;
    case APP_SCREEN_OFF_60S: off_txt = "1分";  break;
    default:                 off_txt = "10秒"; break;
    }
    snprintf(buf, sizeof(buf), "%s息屏: %s", (g_settings_sel == 4) ? "> " : "  ", off_txt);
    ui_set_row(4, buf, g_settings_sel == 4);
}

static void ui_render_volume(void)
{
    g_ui_screen = UI_SCREEN_VOLUME;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(true);
    ui_title_set("音量");

    uint8_t vol = mp3_player_get_volume();
    char buf[48];

    snprintf(buf, sizeof(buf), "音量: %u/33", (unsigned)vol);
    ui_set_row(0, buf, false);

    int fill = (vol * 10 + 16) / 33;
    char bar[16];
    for (int i = 0; i < 10; i++) {
        bar[i] = (i < fill) ? '#' : '-';
    }
    bar[10] = '\0';
    snprintf(buf, sizeof(buf), "[%s]", bar);
    ui_set_row(1, buf, false);

    ui_clear_rows(2);
}

/**
 * @brief 刷新三行歌词：上一句 / 当前句（高亮）/ 下一句
 * @param idx 当前歌词索引；-1 表示还没到第一句
 * @param pos 当前播放位置
 */

bool ui_settings_key(ui_key_t key)
{
    switch (g_ui_screen) {
    case UI_SCREEN_SETTINGS:
        switch (key) {
        case UI_KEY_UP:
            ui_move_sel(&g_settings_sel, 5, -1);
            ui_render_settings();
            break;
        case UI_KEY_DOWN:
            ui_move_sel(&g_settings_sel, 5, +1);
            ui_render_settings();
            break;
        case UI_KEY_OK: {
            const app_settings_t *cfg = app_settings_get();
            switch (g_settings_sel) {
            case 0:     // 输出：耳机 ⇄ 扬声器
                mp3_player_set_output((mp3_player_get_output() == MP3_OUTPUT_HEADPHONE)
                                      ? MP3_OUTPUT_SPEAKER : MP3_OUTPUT_HEADPHONE);
                break;
            case 1:     // 音量：进二级页
                ui_render_volume();
                return true;
            case 2:     // U 盘模式：关掉时立刻把 TF 卡收回应用侧
                app_settings_set_usb_mode(!cfg->usb_mode);
                if (!cfg->usb_mode) {
                    ui_give_card_back();   // 内部按新设置选 MOUNT_APP
                }
                break;
            case 3:     // USB 网卡：停/启 DHCP + netif
                app_settings_set_net_mode(!cfg->net_mode);
                usb_ncm_bridge_set_enabled(cfg->net_mode);
                break;
            case 4: {   // 息屏时间：5 → 10 → 30 → 60 秒
                uint32_t next;
                switch (cfg->screen_off_s) {
                case APP_SCREEN_OFF_5S:  next = APP_SCREEN_OFF_10S; break;
                case APP_SCREEN_OFF_10S: next = APP_SCREEN_OFF_30S; break;
                case APP_SCREEN_OFF_30S: next = APP_SCREEN_OFF_60S; break;
                case APP_SCREEN_OFF_60S: next = APP_SCREEN_OFF_5S;  break;
                default:                 next = APP_SCREEN_OFF_10S; break;
                }
                app_settings_set_screen_off(next);
                ui_idle_reset();
                break;
            }
            default:
                break;
            }
            ui_render_settings();
            break;
        }
        case UI_KEY_BACK:
            g_root_sel = 1;
            ui_render_root();
            break;
        }
        break;

    case UI_SCREEN_VOLUME:
        switch (key) {
        case UI_KEY_UP: {
            uint8_t v = mp3_player_get_volume();
            if (v < 33) {
                mp3_player_set_volume(v + 1);
            }
            ui_render_volume();
            break;
        default:
            break;
        }
        case UI_KEY_DOWN: {
            uint8_t v = mp3_player_get_volume();
            if (v > 0) {
                mp3_player_set_volume(v - 1);
            }
            ui_render_volume();
            break;
        }
        case UI_KEY_BACK:
            g_settings_sel = 2;
            ui_render_settings();
            break;
        }
        break;

    default:
        return false;
    }
    return true;
}
