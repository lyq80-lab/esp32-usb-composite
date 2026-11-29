#include <led_breath.h>
#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/ledc.h>

#define LED_GPIO 1

#define SPEED_MIN_MS    12
#define SPEED_MAX_MS    80
#define SPEED_STEP_MS   8

// 队列句柄只在本文件内可见，外部通过 led_speed_get_queue() 访问
static QueueHandle_t s_speed_queue = NULL;

void led_speed_queue_init(void)
{
    if (s_speed_queue == NULL) {
        s_speed_queue = xQueueCreate(3, sizeof(led_cmd_t));
    }
}

QueueHandle_t led_speed_get_queue(void)
{
    return s_speed_queue;
}

//任务内部状态
static bool g_running = true;
static int g_speed_ms = 20;

static void handle_cmd(led_cmd_t cmd)
{
    switch (cmd)
    {
    case CMD_START:
        g_running = true;
        printf("[LED]启动呼吸\n");
        break;
    case CMD_STOP:
        g_running = false;
        ledc_set_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0,0);
        ledc_update_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0);
        printf("[LED]停止呼吸\n");
        break;
    case CMD_FAST:
        if (g_speed_ms>SPEED_MIN_MS){
            g_speed_ms -=SPEED_STEP_MS;
            if (g_speed_ms<SPEED_MIN_MS){
                g_speed_ms=SPEED_MIN_MS;
                printf("速度已达最快\n");
            }
        }
        printf("[LED]加速，当前周期为：%d ms\n",g_speed_ms);
        break;
    case CMD_SLOW:
        if(g_speed_ms<SPEED_MAX_MS){
            g_speed_ms+=SPEED_STEP_MS;
            if(g_speed_ms>SPEED_MAX_MS){
                g_speed_ms=SPEED_MAX_MS;
                printf("速度已达最慢\n");
            }
        }
        printf("[LED]减速，当前周期：%d ms\n",g_speed_ms);
        break;
    case CMD_STATUS:
        printf("[LED]当前状态：%s ,周期：%d ms\n",g_running?"运行":"停止",g_speed_ms);
        break;
    }
}

void led_breath_task(void *pvParameter)
{
    ledc_timer_config_t timer_cfg={
        .speed_mode     =LEDC_LOW_SPEED_MODE,
        .timer_num      =LEDC_TIMER_0,
        .duty_resolution=LEDC_TIMER_10_BIT,
        .freq_hz        =5000,
        .clk_cfg        =LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer_cfg);

    ledc_channel_config_t ch_cfg={
        .gpio_num   =LED_GPIO,
        .speed_mode =LEDC_LOW_SPEED_MODE,
        .channel    =LEDC_CHANNEL_0,
        .timer_sel  =LEDC_TIMER_0,
        .duty       =0,
        .hpoint     =0,//高电平起始点，用于调整波形的相位
    };
    ledc_channel_config(&ch_cfg);

    int duty = 0;
    int direction =1;

    while(1){
        // ---- 1. 处理队列里的所有命令 ----
        led_cmd_t cmd;
        while(xQueueReceive(s_speed_queue,&cmd,0) == pdTRUE){
            handle_cmd(cmd);
        }

        // ---- 2. 更新 PWM ----
        if(g_running){
            ledc_set_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0,duty);
            ledc_update_duty(LEDC_LOW_SPEED_MODE,LEDC_CHANNEL_0);

            duty += direction * 10;
            if (duty >= 1023) { duty = 1023; direction = -1; }
            if (duty <= 0)    { duty = 0;    direction = 1; }
        }

        // ---- 3. 用 g_speed_ms 作为周期 ----
        vTaskDelay(pdMS_TO_TICKS(g_speed_ms));
    }
}
