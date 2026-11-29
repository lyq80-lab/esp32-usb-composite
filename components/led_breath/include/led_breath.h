#pragma once    //防止头文件被重复包含

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum{
    CMD_START,
    CMD_STOP,
    CMD_FAST,
    CMD_SLOW,
    CMD_STATUS,
}led_cmd_t;

// 创建 LED 速度命令队列（任务启动前调用）
void led_speed_queue_init(void);

// 获取 LED 速度命令队列
QueueHandle_t led_speed_get_queue(void);

void led_breath_task(void *pvParameter);