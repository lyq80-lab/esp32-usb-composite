#include <stdio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sdkconfig.h"
#include <led_breath.h>
#include <button.h>
#include <uart_cmd.h>
// 云平台
#include <onenet_mqtt.h>
// U盘
#include <usb_storage.h>
#include <usb_core.h>
// 网络
#include "net_bridge.h"
#include "voice.h"

// 语音命令 → 动作（app_cmd.c）
void app_cmd_on_voice(voice_cmd_t cmd);
#include "net_bridge.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
// 图形
#include "lcd.h"
#include "lcd.h"
// 传感器
#include "temp_humi_sensor.h"
// 音频
#include "mp3.h"
// 菜单界面
#include "ui.h"
// 用户设置（U盘模式 / 网卡模式 / 息屏时间）
#include "app_settings.h"


// 【临时自检】启动 12 秒后向 PTT 队列注入一次"按下→2 秒→松开"，
// 走的是和真实按键完全一样的路径（ui_voice_tick → voice_start/stop）。
static void voice_selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(12000));

    QueueHandle_t q = ui_key_get_ptt_queue();
    if (q == NULL) {
        ESP_LOGE("selftest", "[自测] PTT 队列为空");
        vTaskDelete(NULL);
        return;
    }

    btn_ptt_evt_t ev = BTN_PTT_DOWN;
    ESP_LOGW("selftest", "[自测] 注入 PTT_DOWN");
    xQueueSend(q, &ev, 0);

    vTaskDelay(pdMS_TO_TICKS(2000));

    ev = BTN_PTT_UP;
    ESP_LOGW("selftest", "[自测] 注入 PTT_UP");
    xQueueSend(q, &ev, 0);

    vTaskDelete(NULL);
}

void app_main(void)
{
    // 开机先看一眼内存：内部 RAM 是 DMA/任务的硬约束，PSRAM 只给普通分配用。
    // 如果 PSRAM 那项是 0，说明 8MB 没被识别（CONFIG_SPIRAM_IGNORE_NOTFOUND=y 会掩盖失败）。
    ESP_LOGI("app", "RAM 内部: 剩余 %u B (最低 %u) | PSRAM: 剩余 %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    // ==================== USB 相关初始化 ====================
    // 顺序不能乱，原因见每一条后面的注释。

    // 0) 网络协议栈基础设施（esp_netif + 默认事件循环）
    //    【为什么单独提前】第 2 步的 usb_ncm_bridge_init() 需要它，而它本来是
    //    由 wifi_manager_init() 顺带创建的 —— 但现在 Wi-Fi 被排到了最后。
    //    两者都是幂等的：重复调用返回 ESP_ERR_INVALID_STATE，忽略即可
    //    （wifi_cfg_init() 内部本来就有同样的容错处理）。
    esp_netif_init();
    esp_event_loop_create_default();

    // 读用户设置（NVS）：U盘模式 / 网卡模式 / 息屏时间
    app_settings_init();

    // 1) 准备 MSC 存储：创建 LUN / 选择 TF 卡或后备介质
    //    必须在装驱动之前完成，否则主机枚举时看不到 U 盘。
    //    先按「U 盘模式」决定卡是否交给电脑：关 → 卡留在应用侧，电脑看不到盘符。
    usb_storage_set_host_sharing(app_settings_get()->usb_mode);
    usb_storage_init();

    // 2) 安装 TinyUSB 驱动（MSC/NCM 共用），启动 USB 栈
    esp_err_t usb_err = usb_core_init();
    if (usb_err != ESP_OK) {
        ESP_LOGE("app", "USB 驱动初始化失败: %s", esp_err_to_name(usb_err));
    }

#if !CONFIG_TINYUSB_NET_MODE_NONE
    // ---------- 以下只在开启 USB 网卡(NCM)时编译 ----------

    // 3) USB 网卡(NCM)桥接：tinyusb_net + USB netif + DHCP 服务器 + NAT
    usb_ncm_bridge_init(NULL);

    // 4) Wi-Fi 管理器：Wi-Fi STA（含配网），最慢的一步放最后
    wifi_manager_init();

    // 5) 设置里关掉了"网卡模式"：停掉 DHCP/NAPT，电脑拿不到 IP
    if (!app_settings_get()->net_mode) {
        usb_ncm_bridge_set_enabled(false);
    }
#endif

    // ==================== 云平台（OneNET MQTT） ====================
    // 内部会等 WiFi 连上、SNTP 对时完成后再建 MQTT 连接，这里不阻塞启动。
    if (onenet_mqtt_init() != ESP_OK) {
        ESP_LOGW("app", "OneNET MQTT 未启动（原因见 onenet_mqtt 的日志）");
    }

    // ==================== 音频初始化 ====================
    ESP_LOGI("app", "初始化音频...");
    if (mp3_player_init() != ESP_OK) {
        ESP_LOGE("app", "音频初始化失败");
    }

    // ==================== 离线语音（PTT 命令词） ====================
    // 放到音频之后：语音要复用 ES8388 + I2S 录音
    if (voice_init() == ESP_OK) {
        voice_set_handler(app_cmd_on_voice);
        ESP_LOGI("app", "语音命令词已就绪");
    } else {
        ESP_LOGW("app", "语音模块初始化失败，PTT 只显示遮罩不可用");
    }

    // ==================== LCD、LVGL 与菜单 ====================
    // 按键队列必须在 ui_init() 的定时器启动前创建
    ui_key_queue_init();

    ESP_LOGI("app", "初始化 LVGL...");
    if (lvgl_init() == ESP_OK) {
        ui_init();
        ESP_LOGI("app", "MP3 菜单 UI 已启动");
    } else {
        ESP_LOGE("app", "LVGL 初始化失败");
    }

    // ==================== 其它 RTOS 任务 ====================

    // 创建 LED 速度命令队列（句柄在 led_breath.c 内部）
    led_speed_queue_init();

    // 串口命令任务：沿用 LED 命令，并新增 MP3PLAY / MP3STOP / MP3STATUS
    if (xTaskCreate(uart_cmd_task, "uart_cmd_task", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE("app", "uart_cmd_task 创建失败");
    }

    xTaskCreate(
        led_breath_task,
        "led_breath_task",
        4096,               //堆栈大小
        NULL,               //传递给任务的参数
        6,                  //优先级
        NULL                //任务句柄
    );

    if (xTaskCreate(button_task, "button_task", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE("app", "button_task 创建失败（内存不足？按键将完全无响应）");
    }

    // 【暂时停用】DHT11 硬件待排查（官方例程也无法读取），
    // 避免 phase B 超时日志干扰音频调试。
    // xTaskCreatePinnedToCore(
    //     temp_humi_sensor_task,
    //     "temp_humi_task",
    //     4096,
    //     NULL,
    //     10,
    //     NULL,
    //     1
    // );


    // ==================== 内存快照 ====================
    // 启动完成后打一次，排查"任务创建失败/内部 RAM 吃紧"时对照用。
    //   总  : 该区域可分配的堆总量
    //   空闲: 当前剩余
    //   最大块: 最大连续块 —— 任务栈、DMA 缓冲要看这个，而不是总量
    ESP_LOGI("app", "内部RAM: 总 %u / 空闲 %u / 最大块 %u | "
                    "DMA: 空闲 %u / 最大块 %u | PSRAM: 总 %u / 空闲 %u",
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    // 【调试开关】置 1 时启动 12 秒后自动录 2 秒并识别，用来验证麦克风/识别链路；
    // 平时保持 0，不影响正常使用。
#define VOICE_SELFTEST 0
#if VOICE_SELFTEST
    xTaskCreate(voice_selftest_task, "voice_selftest", 4096, NULL, 3, NULL);
#endif
}
