#include "uart_cmd.h"
#include "led_breath.h"
#include "mp3.h"
#include "button.h"
#include "lcd.h"
#include "ui.h"
#include <string.h>
#include <stdio.h>
#include "freertos/task.h"
#include "driver/uart.h"

#define UART_PORT       UART_NUM_0
#define UART_BUF_SIZE   256
#define UART_LINE_MAX   64

/* -------------------------------------------------------------------------- */
/* MP3 播放任务                                                                 */
/* -------------------------------------------------------------------------- */

// 播放是阻塞的，放到独立任务里，UART 任务才能继续接收 MP3STOP。
static TaskHandle_t s_mp3_task = NULL;
static char         s_mp3_path[UART_LINE_MAX];

static void mp3_play_task(void *arg)
{
    const char *path = (const char *)arg;

    esp_err_t ret = mp3_player_play_file(path);
    if (ret != ESP_OK) {
        printf("[MP3] 播放失败: %s\n", esp_err_to_name(ret));
    }

    s_mp3_task = NULL;
    vTaskDelete(NULL);
}

/**
 * @brief 处理 MP3 相关命令
 * @return true 表示命令已被处理，false 表示不是 MP3 命令
 */
static bool handle_mp3_command(const char *line)
{
    if (strcmp(line, "LCDRESET") == 0) {
        printf("[LCD] 重新初始化面板...\n");
        xl9555_lcd_reset();
        lvgl_lcd_reinit();
        printf("[LCD] 完成\n");
        return true;
    }

    if (strcmp(line, "AUDIORESET") == 0) {
        printf("[MP3] 重新初始化 ES8388...\n");
        esp_err_t r = mp3_player_recover_audio();
        printf("[MP3] AUDIORESET: %s\n", esp_err_to_name(r));
        return true;
    }

    if (strcmp(line, "MP3STOP") == 0) {
        if (s_mp3_task != NULL) {
            mp3_player_stop();
            printf("[MP3] 已请求停止\n");
        } else {
            printf("[MP3] 当前没有播放\n");
        }
        return true;
    }

    if (strcmp(line, "MP3STATUS") == 0) {
        printf("[MP3] ready=%d playing=%d\n",
               (int)mp3_player_is_ready(),
               (int)mp3_player_is_playing());
        return true;
    }

    if (strncmp(line, "MP3PLAY ", 8) == 0) {
        const char *path = line + 8;

        if (*path == '\0') {
            printf("[MP3] 用法: MP3PLAY /udisk/xxx.mp3\n");
            return true;
        }
        if (!mp3_player_is_ready()) {
            printf("[MP3] 播放器未初始化（先调用 mp3_player_init）\n");
            return true;
        }
        if (ui_in_music_screen()) {
            printf("[MP3] 音乐界面正在占用 TF 卡，请先按 KEY0 返回主菜单\n");
            return true;
        }
        if (s_mp3_task != NULL) {
            printf("[MP3] 正在播放，先发送 MP3STOP\n");
            return true;
        }

        // 复制到独立缓冲：line 位于 uart 任务的栈上，任务创建后不能依赖它
        strncpy(s_mp3_path, path, sizeof(s_mp3_path) - 1);
        s_mp3_path[sizeof(s_mp3_path) - 1] = '\0';

        if (xTaskCreate(mp3_play_task, "mp3_play", 8192, s_mp3_path, 5,
                        &s_mp3_task) != pdPASS) {
            s_mp3_task = NULL;
            printf("[MP3] 创建播放任务失败\n");
        } else {
            printf("[MP3] 开始播放: %s\n", s_mp3_path);
        }
        return true;
    }

    return false;
}

static int parse_command(const char *line,led_cmd_t *out)
{
    if(strcmp(line,"START") == 0){
        *out = CMD_START;
        return 0;
    }
    if (strcmp(line,"STOP") == 0){
        *out = CMD_STOP;
        return 0;
    }
    if (strcmp(line, "FAST") == 0) {
        *out = CMD_FAST;
        return 0; 
    }
    if (strcmp(line, "SLOW") == 0) {
        *out = CMD_SLOW;
        return 0; 
    }
    if (strcmp(line, "STATUS") == 0) {
        *out = CMD_STATUS;
        return 0; 
    }

    return -1;   
}

void uart_cmd_task(void *pvParameter)
{
    //配置 UART 参数
    uart_config_t uart_cfg = {
        .baud_rate  =   115200,
        .data_bits  =   UART_DATA_8_BITS,
        .parity     =   UART_PARITY_DISABLE,    //无校验
        .stop_bits  =   UART_STOP_BITS_1,       //1位停止位
        .flow_ctrl  =   UART_HW_FLOWCTRL_DISABLE,//无硬件流控
        .source_clk =   UART_SCLK_DEFAULT,      //默认时钟源
    };
    uart_param_config(UART_PORT,&uart_cfg);

    //安装 UART 驱动
    //   rx_buffer_size: 接收缓冲区（*2 是惯例，给突发数据留余量）
    //   tx_buffer_size: 0 表示不使用发送缓冲区（printf 直接写硬件）
    //   queue_size/queue: 不使用事件队列
    //   intr_alloc_flags: 0，使用默认中断标志
    uart_driver_install(UART_PORT,UART_BUF_SIZE*2,0,0,NULL,0);

    // ---------- 3. 打印使用提示 ----------
    printf("\n===== UART 命令就绪 =====\n");
    printf("LED : START / STOP / FAST / SLOW / STATUS\n");
    printf("MP3 : MP3PLAY /udisk/xxx.mp3\n");
    printf("      MP3STOP / MP3STATUS / AUDIORESET\n");
    printf("LCD : LCDRESET（白屏后重新初始化面板）\n");
    printf("==========================\n");

    //循环接收与解析
    uint8_t buf[UART_BUF_SIZE];
    char line[UART_LINE_MAX];
    int pos = 0;

    while (1)
    {
        // 从驱动缓冲区读取，最多等 20ms 就返回
        int len = uart_read_bytes(UART_PORT,buf,sizeof(buf),pdMS_TO_TICKS(20));

        //  逐个字符处理
        for (int i = 0; i < len; i++)
        {
            char c = (char)buf[i];

            // 遇到行尾：如果这一行有内容，就解析
            if(c == '\r' || c == '\n'){
                if(pos>0){
                    line[pos]='\0';// 补上字符串结束符

                    if (handle_mp3_command(line)) {
                        // MP3 命令已在内部处理
                    } else {
                        led_cmd_t cmd;
                        if(parse_command(line,&cmd) == 0){
                            QueueHandle_t q = led_speed_get_queue();
                            if (q != NULL) {
                                xQueueSend(q, &cmd, 0);
                            }
                        }else{
                            // 未知命令，打印提示
                            printf("[UART] 未知命令: %s\n", line);
                        }
                    }
                }

                pos = 0;    // 清空行缓冲，准备接收下一行
            }else if(pos<UART_LINE_MAX-1){
                // 普通字符，累积到 line 里（保留最后一个位置放 '\0'）
                line[pos++] = c;
            }
            // 如果 pos 已达上限，超出部分丢弃，防止缓冲区溢出
        }
        
    }
    
}

