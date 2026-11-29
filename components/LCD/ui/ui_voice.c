// 语音交互的界面部分：倾听遮罩 + 三层呼吸圆动画 + 结果提示
//
// 与语音组件的分工：
//   ui_voice.c     只负责"看起来怎样"：按下显示遮罩、松开显示识别中、出结果显示命令
//   voice.c        只负责"听清什么"：录音 → AFE → MultiNet → 命令回调
//   main/app_cmd.c 只负责"做什么"：音量、模式、播放、跳转
//
// 界面：
//     ┌──────────────────────┐
//     │      ((( ● )))       │  三层同心圆，从中心向外扩散并淡出
//     │       正在倾听…       │
//     └──────────────────────┘
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_lvgl_port.h"

#include "lvgl.h"
#include "lcd.h"
#include "mp3.h"
#include "voice.h"

#include "ui.h"
#include "ui_internal.h"

static const char *TAG = "UI_VOICE";

#define VOICE_RINGS       3       // 同心圆个数
#define VOICE_RING_MIN    36      // 起始直径
#define VOICE_RING_MAX    84      // 扩散到多大（不超出 128 高的屏幕）
#define VOICE_RING_MS     900     // 单圈耗时
#define VOICE_RING_GAP    300     // 相邻两圈相位差

#define VOICE_CLOSE_TICKS 24      // 结果/识别中多久自动关（× 50ms = 1.2s）
#define VOICE_WAIT_TICKS  60      // 松开后最多等识别结果多久（3 秒）
#define VOICE_MAX_TICKS   200     // 兜底：按住超过 10s 自动关

typedef enum {
    VOICE_PHASE_IDLE = 0,
    VOICE_PHASE_LISTEN,     // 正在录音
    VOICE_PHASE_THINK,      // 正在识别
    VOICE_PHASE_RESULT,     // 已出结果，倒计时关闭
} voice_phase_t;

static lv_obj_t *s_overlay = NULL;
static lv_obj_t *s_ring[VOICE_RINGS] = {0};
static lv_obj_t *s_text = NULL;

static bool s_active = false;
static voice_phase_t s_phase = VOICE_PHASE_IDLE;
static int s_close_countdown = 0;
static int s_hold_ticks = 0;

static bool s_resume_after = false;   // 录音前暂停了播放，结束后恢复

// 跨任务投递：语音任务只写这三个变量，显示/跳转都在 LVGL 任务里做
static char s_result[64];
static volatile bool s_result_pending = false;
static volatile int  s_pending_action = -1;

/* -------------------------------------------------------------------------- */
/* 动画                                                                        */
/* -------------------------------------------------------------------------- */

// 圆环扩散：直径 36→84，同时边框由不透明渐隐到透明
static void voice_ring_anim_cb(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;

    lv_obj_set_size(o, v, v);
    lv_obj_align(o, LV_ALIGN_CENTER, 0, -22);

    int32_t opa = 200 - (v - VOICE_RING_MIN) * 200 / (VOICE_RING_MAX - VOICE_RING_MIN);
    if (opa < 0) {
        opa = 0;
    }
    lv_obj_set_style_border_opa(o, (lv_opa_t)opa, 0);
}

static void voice_anim_start(void)
{
    for (int i = 0; i < VOICE_RINGS; i++) {
        if (s_ring[i] == NULL) {
            continue;
        }
        lv_anim_delete(s_ring[i], voice_ring_anim_cb);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_ring[i]);
        lv_anim_set_exec_cb(&a, voice_ring_anim_cb);
        lv_anim_set_values(&a, VOICE_RING_MIN, VOICE_RING_MAX);
        lv_anim_set_duration(&a, VOICE_RING_MS);
        lv_anim_set_delay(&a, i * VOICE_RING_GAP);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
}

static void voice_anim_stop(void)
{
    for (int i = 0; i < VOICE_RINGS; i++) {
        if (s_ring[i] != NULL) {
            lv_anim_delete(s_ring[i], voice_ring_anim_cb);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

void ui_voice_build(lv_obj_t *scr)
{
    // 全屏半透明遮罩：放在最后创建，保证盖在所有界面之上
    s_overlay = lv_obj_create(scr);
    lv_obj_set_size(s_overlay, LCD_H_RES, LCD_V_RES);
    lv_obj_set_pos(s_overlay, 0, 0);
    lv_obj_set_style_bg_color(s_overlay, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_overlay, 180, 0);
    lv_obj_set_style_border_width(s_overlay, 0, 0);
    lv_obj_set_style_radius(s_overlay, 0, 0);
    lv_obj_set_style_pad_all(s_overlay, 0, 0);
    lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);

    // 三层同心圆
    for (int i = 0; i < VOICE_RINGS; i++) {
        lv_obj_t *ring = lv_obj_create(s_overlay);
        lv_obj_set_size(ring, VOICE_RING_MIN, VOICE_RING_MIN);
        lv_obj_align(ring, LV_ALIGN_CENTER, 0, -22);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(ring, 2, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(0x00CCFF), 0);
        lv_obj_set_style_border_opa(ring, 200, 0);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_all(ring, 0, 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
        s_ring[i] = ring;
    }

    // 中心点
    lv_obj_t *dot = lv_obj_create(s_overlay);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_align(dot, LV_ALIGN_CENTER, 0, -22);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0x00CCFF), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(dot, 0, 0);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);

    // 提示文字
    s_text = lv_label_create(s_overlay);
    lv_obj_set_style_text_font(s_text, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(s_text, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_width(s_text, LCD_H_RES);
    lv_obj_set_style_text_align(s_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_text, LV_ALIGN_CENTER, 0, 36);
    lv_label_set_text(s_text, "正在倾听…");
}

void ui_voice_overlay(bool on, const char *text)
{
    if (s_overlay == NULL) {
        return;
    }

    if (on) {
        if (text != NULL) {
            lv_label_set_text(s_text, text);
        }
        lv_obj_remove_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        if (!s_active) {
            s_active = true;
            voice_anim_start();
        }
    } else {
        if (s_active) {
            s_active = false;
            voice_anim_stop();
        }
        lv_obj_add_flag(s_overlay, LV_OBJ_FLAG_HIDDEN);
        s_phase = VOICE_PHASE_IDLE;
        s_close_countdown = 0;
        s_hold_ticks = 0;
    }
}

bool ui_voice_active(void)
{
    return s_active;
}

void ui_voice_post_result(const char *text)
{
    // 线程安全：只写一个静态缓冲，由 ui_voice_tick 在 LVGL 上下文里显示
    if (text == NULL) {
        return;
    }
    strncpy(s_result, text, sizeof(s_result) - 1);
    s_result[sizeof(s_result) - 1] = '\0';
    s_result_pending = true;
}

void ui_voice_toast(const char *text)
{
    // 兼容旧接口：现在也走投递，不再从别的任务抢 LVGL 锁
    ui_voice_post_result(text);
}

void ui_voice_action(ui_voice_action_t act)
{
    // 线程安全：只记下请求，由 ui_voice_tick 在 LVGL 上下文里执行
    s_pending_action = (int)act;
}

// 真正执行界面跳转（只在 LVGL 任务里调用）
static void ui_voice_apply_action(ui_voice_action_t act)
{
    switch (act) {
    case UI_VOICE_GOTO_MUSIC:
        ui_enter_music();
        break;
    case UI_VOICE_GOTO_SETTINGS:
        g_settings_sel = 0;
        ui_render_settings();
        break;
    case UI_VOICE_GOTO_RECORD:
        ui_enter_recorder_module();
        break;
    case UI_VOICE_GOTO_FILE:
        ui_file_enter();
        break;
    case UI_VOICE_STANDBY:
        ui_render_standby();
        xl9555_lcd_backlight(false);
        break;
    default:
        break;
    }
}

void ui_voice_tick(void)
{
    // 0) 先处理别的任务投递过来的"跳转请求"和"识别结果"——
    //    它们不碰 LVGL，所以语音任务里可以安全调用。
    if (s_pending_action >= 0) {
        ui_voice_action_t act = (ui_voice_action_t)s_pending_action;
        s_pending_action = -1;
        ui_voice_apply_action(act);
    }

    if (s_result_pending) {
        s_result_pending = false;
        s_phase = VOICE_PHASE_RESULT;
        ui_voice_overlay(true, s_result);
        s_close_countdown = VOICE_CLOSE_TICKS;
        ESP_LOGI(TAG, "显示结果: %s", s_result);
    }

    // 1) 消费 PTT 事件
    QueueHandle_t q = ui_key_get_ptt_queue();
    if (q != NULL) {
        btn_ptt_evt_t ev;
        while (xQueueReceive(q, &ev, 0) == pdTRUE) {
            ui_idle_reset();

            if (ev == BTN_PTT_DOWN) {
                // 上一次还没识别完：提示稍候，不要去抢 I2S
                if (voice_busy()) {
                    s_phase = VOICE_PHASE_RESULT;
                    s_close_countdown = VOICE_CLOSE_TICKS;
                    ui_voice_overlay(true, "正在识别，请稍候");
                    continue;
                }

                s_phase = VOICE_PHASE_LISTEN;
                s_hold_ticks = 0;
                s_close_countdown = 0;

                // 播放中先暂停，避免 16k 录音和 44.1k 播放抢同一个 I2S
                // 【A/B 测试】暂时不暂停播放，看是否影响录音
                s_resume_after = false;

                ui_voice_overlay(true, "正在倾听…");
                if (voice_start_listen() != ESP_OK) {
                    ESP_LOGW(TAG, "语音模块未就绪");
                    s_phase = VOICE_PHASE_RESULT;
                    s_close_countdown = VOICE_CLOSE_TICKS;
                    ui_voice_overlay(true, "语音模块未就绪");
                }
            } else {
                voice_stop_listen();
                s_phase = VOICE_PHASE_THINK;
                s_close_countdown = VOICE_WAIT_TICKS;
                ui_voice_overlay(true, "识别中…");
            }
        }
    }

    if (!s_active) {
        return;
    }

    // 2) 兜底：一直没松手（按键卡住）也不能一直挡着
    if (s_phase == VOICE_PHASE_LISTEN) {
        if (++s_hold_ticks > VOICE_MAX_TICKS) {
            ESP_LOGW(TAG, "PTT 按住超过 10 秒，自动关闭");
            voice_stop_listen();
            ui_voice_overlay(false, NULL);
        }
        return;
    }

    // 3) 识别结束但没收到结果 → 明确告诉用户"未识别"
    if (s_phase == VOICE_PHASE_THINK && !voice_busy() && !s_result_pending) {
        s_phase = VOICE_PHASE_RESULT;
        s_close_countdown = VOICE_CLOSE_TICKS;
        ui_voice_overlay(true, "未识别，请再说一次");
        ESP_LOGW(TAG, "未识别到命令");
    }

    // 4) 倒计时关闭
    if (s_close_countdown > 0) {
        if (--s_close_countdown == 0) {
            ui_voice_overlay(false, NULL);
            if (s_resume_after) {
                s_resume_after = false;
                mp3_player_resume();
            }
        }
    }
}
