#pragma once

#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// 菜单按键事件（XL9555 上的 4 个按键，低电平有效）
typedef enum {
    UI_KEY_UP,    // KEY3 = P1.4
    UI_KEY_DOWN,  // KEY1 = P1.6
    UI_KEY_OK,    // KEY2 = P1.5
    UI_KEY_BACK,  // KEY0 = P1.7
} ui_key_t;

/**
 * @brief PTT（语音按键）事件
 *
 * 长按 KEY0 ≥1.2 秒触发：达到阈值时发 DOWN，松开发 UP。
 * 短按 KEY0 仍然只产生 UI_KEY_BACK，不影响菜单"返回"。
 */
typedef enum {
    BTN_PTT_DOWN,   // 长按达到阈值（开始录音）
    BTN_PTT_UP,     // 松开（结束录音，开始识别）
} btn_ptt_evt_t;

/**
 * @brief 取 PTT 事件队列
 *
 * 与 ui_key_get_queue() 分开：UI 只关心"返回"，语音只关心 PTT，
 * 以后换按钮/加唤醒按钮只改 button.c 的映射。
 */
QueueHandle_t ui_key_get_ptt_queue(void);

// 创建按键队列（启动任务和 UI 之前调用）
void ui_key_queue_init(void);

// 获取按键队列（UI 定时器读取）
QueueHandle_t ui_key_get_queue(void);

void button_task(void *pvParamter);

/**
 * @brief 通过 XL9555 的 SLCD_RST（P1.2）对 LCD 做一次硬件复位
 *
 * 注意：调用前应确保 button_task 已经初始化过 I2C 和 XL9555。
 */
void xl9555_lcd_reset(void);

// 功放 MD8002A 使能（P0.2，低电平有效）
void xl9555_spk_enable(bool on);

// 背光开关（P1.0，高电平点亮）：息屏/唤醒用
void xl9555_lcd_backlight(bool on);
bool xl9555_lcd_backlight_is_on(void);

/**
 * @brief 取走“LCD 需要重新初始化”的请求
 *
 * XL9555 状态丢失（供电波动导致配置寄存器复位）时置位。
 * UI 定时器读取后调用 lvgl_lcd_reinit()。
 */
bool xl9555_take_lcd_reinit_request(void);
