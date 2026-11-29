// UI 骨架：状态、按键分发、定时器、初始化
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "lvgl.h"
#include "lcd.h"
#include "esp_lvgl_port.h"
#include "button.h"
#include "app_settings.h"

#include "ui.h"
#include "ui_internal.h"

static const char *TAG = "UI";

ui_screen_t g_ui_screen = UI_SCREEN_STANDBY;

static uint32_t s_idle_ms = 0;
static lv_timer_t *s_timer = NULL;

void ui_idle_reset(void)
{
    s_idle_ms = 0;
}

ui_screen_t ui_screen_get(void)
{
    return g_ui_screen;
}

// 按键分发：每个模块只管自己的界面
static void ui_dispatch_key(ui_key_t key)
{
    switch (g_ui_screen) {
    case UI_SCREEN_STANDBY:
        ui_standby_key(key);
        break;

    case UI_SCREEN_ROOT:
        ui_menu_key(key);
        break;

    case UI_SCREEN_MUSIC:
    case UI_SCREEN_PLAYER:
        ui_music_key(key);
        break;

    case UI_SCREEN_SETTINGS:
    case UI_SCREEN_VOLUME:
        ui_settings_key(key);
        break;

    case UI_SCREEN_RECODER_MENU:
    case UI_SCREEN_RECODER:
    case UI_SCREEN_RECORD_LIST:
    case UI_SCREEN_RECORD_ACTION:
        ui_record_key(key);
        break;

    case UI_SCREEN_FILE:
        ui_file_key(key);
        break;

    default:
        break;
    }
}

static void ui_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    QueueHandle_t key_queue = ui_key_get_queue();
    if (key_queue != NULL) {
        ui_key_t key;
        while (xQueueReceive(key_queue, &key, 0) == pdTRUE) {
            s_idle_ms = 0;

            // 息屏期间按下的第一下只负责点亮；停在待机页时顺手进菜单
            if (!xl9555_lcd_backlight_is_on()) {
                xl9555_lcd_backlight(true);
                if (g_ui_screen == UI_SCREEN_STANDBY) {
                    ui_dispatch_key(key);
                }
                continue;
            }
            // 倾听/识别期间屏蔽菜单按键，避免遮罩后面乱翻页
            if (ui_voice_active()) {
                continue;
            }
            ui_dispatch_key(key);
        }
    }

    /* 只有 XL9555 真正丢失状态时才重新初始化 LCD。
     * 不能在每次挂载切换后都调用 lcd_reinit()：ST7735 完整初始化会
     * 复位控制器并清空 GRAM，本身就会产生一次白屏。 */
    if (xl9555_take_lcd_reinit_request()) {
        ESP_LOGW(TAG, "XL9555 状态丢失，重新初始化 LCD");
        if (lcd_reinit() == ESP_OK) {
            lv_obj_invalidate(lv_scr_act());
        }
    }

    // 无操作计时：到点先回待机页，再一个周期后熄屏
    const app_settings_t *cfg = app_settings_get();
    if (ui_voice_active()) {
        s_idle_ms = 0;      // 正在倾听时不计时、不熄屏
    } else if (cfg->screen_off_s > 0) {
        uint32_t limit = cfg->screen_off_s * 1000;
        if (s_idle_ms < limit) {
            s_idle_ms += 50;
        }
        if (s_idle_ms >= limit && g_ui_screen != UI_SCREEN_STANDBY) {
            ESP_LOGI(TAG, "无操作 %lu 秒，回到待机页", (unsigned long)cfg->screen_off_s);
            ui_render_standby();
            s_idle_ms = 0;
        } else if (s_idle_ms >= limit && xl9555_lcd_backlight_is_on() &&
                   g_ui_screen == UI_SCREEN_STANDBY) {
            ESP_LOGI(TAG, "无操作 %lu 秒，熄屏", (unsigned long)cfg->screen_off_s);
            xl9555_lcd_backlight(false);
        }
    }

    // 各模块自己的刷新
    ui_voice_tick();        // PTT 事件 + 倾听遮罩
    ui_standby_tick();
    ui_music_tick();
    ui_record_tick();
}

/**
 * @brief 初始化界面
 *
 * - 曲目/录音缓冲在各自模块里 malloc（约 20KB，落到 PSRAM）；
 * - 所有 LVGL 对象创建都在 lvgl_port_lock() 内完成；
 * - 创建 50ms 定时器消费按键事件。
 */
void ui_init(void)
{
    ui_music_mem_init();
    ui_record_mem_init();

    if (!lvgl_port_lock(0)) {
        ESP_LOGE(TAG, "获取 LVGL 锁失败");
        return;
    }

    ui_common_build();

    // 开机先停在待机页
    ui_render_standby();

    if (s_timer == NULL) {
        s_timer = lv_timer_create(ui_timer_cb, 50, NULL);
    }

    lvgl_port_unlock();
    ESP_LOGI(TAG, "UI 初始化完成");
}

bool ui_in_music_screen(void)
{
    return ui_music_mount_active() || ui_record_mount_active();
}
