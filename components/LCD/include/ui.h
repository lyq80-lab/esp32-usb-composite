#pragma once

/**
 * @file ui.h
 * @brief UI 对外接口 + 图标资源声明
 *
 * 其它组件（main / onenet_mqtt / uart_cmd）只需要 ui_init() 和
 * ui_in_music_screen()；模块之间的内部约定在 ui/ui_internal.h。
 *
 * 图标声明也收在这里：待机页 7 个 + 文件浏览器 5 个，
 * 数据定义在 font/ui_icons.c、font/ui_file_icons.c，由 tmp 下的 gen_*.py 生成。
 */

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

// 初始化主菜单（需在 lvgl_init() 之后调用）
void ui_init(void);

// 当前是否在音乐页（音乐页拥有 /udisk 的 APP 挂载权）
bool ui_in_music_screen(void);

/* -------------------------------------------------------------------------- */
/* 语音交互（给 main/app_cmd.c 用）                                             */
/* -------------------------------------------------------------------------- */

// 语音命令要跳转的目标界面
typedef enum {
    UI_VOICE_GOTO_MUSIC = 0,
    UI_VOICE_GOTO_SETTINGS,
    UI_VOICE_GOTO_RECORD,
    UI_VOICE_GOTO_FILE,
    UI_VOICE_STANDBY,
} ui_voice_action_t;

/**
 * @brief 执行一次界面跳转（可在非 LVGL 任务里调用，内部会加锁）
 */
void ui_voice_action(ui_voice_action_t act);

/**
 * @brief 在屏幕顶部弹一条提示（1.2 秒后自动消失，内部加锁）
 */
void ui_voice_toast(const char *text);

/**
 * @brief 投递一条识别结果，由 UI 定时器在 LVGL 上下文里显示
 *
 * 任何任务都可以调用（不碰 LVGL），比 ui_voice_toast 安全：
 * ui_voice_toast 需要立刻抢 LVGL 锁，语音任务经常抢不到。
 */
void ui_voice_post_result(const char *text);

/* -------------------------------------------------------------------------- */
/* 待机页图标（24x24 ARGB8888）—— 定义在 font/ui_icons.c                          */
/* -------------------------------------------------------------------------- */

extern const lv_image_dsc_t ui_icon_thermo;
extern const lv_image_dsc_t ui_icon_drop;
extern const lv_image_dsc_t ui_icon_bars_good;
extern const lv_image_dsc_t ui_icon_bars_mid;
extern const lv_image_dsc_t ui_icon_bars_bad;
extern const lv_image_dsc_t ui_icon_usb;
extern const lv_image_dsc_t ui_icon_wifi;

/* -------------------------------------------------------------------------- */
/* 文件浏览器类型图标（16x16 ARGB8888）—— 定义在 font/ui_file_icons.c             */
/* -------------------------------------------------------------------------- */

extern const lv_image_dsc_t ui_ficon_folder;
extern const lv_image_dsc_t ui_ficon_audio;
extern const lv_image_dsc_t ui_ficon_text;
extern const lv_image_dsc_t ui_ficon_image;
extern const lv_image_dsc_t ui_ficon_other;

#ifdef __cplusplus
}
#endif
