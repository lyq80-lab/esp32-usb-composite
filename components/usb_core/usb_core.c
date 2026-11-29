/**
 * @file usb_core.c
 * @brief TinyUSB 设备驱动的公共安装入口
 *
 * 这里只做一件事：把 TinyUSB 设备栈拉起来。
 * 各 USB 类（MSC / NCM）自己的存储、netif 等准备动作，分别留在各自的组件里。
 */

#include "usb_core.h"

#include "esp_log.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"

static const char *TAG = "usb_core";

/* ==========================================================================
 * USB 任务优先级
 * ==========================================================================
 *
 * TinyUSB 默认只给 USB 任务优先级 5，比应用里的 led_breath_task(6) 还低，
 * 会被它抢占。而 USB 中断事件队列只有 16 个槽
 * （CFG_TUD_TASK_QUEUE_SZ，TinyUSB 默认值），USB 任务被抢占稍久一点，
 * 中断里就可能因为队列满而丢事件。
 *
 * 丢掉的若是「传输完成」事件，NCM 的 xmit NTB 就会永久泄漏一个；6 个漏光后
 * ESP→PC 方向彻底不通且**不可恢复**（详见 usb_ncm_bridge.c 里
 * USB_NCM_TX_INFLIGHT_MAX 的说明）。
 *
 * 提到 7，确保高于所有应用任务。tud_task() 本身是阻塞等事件的，
 * 提高优先级不会饿死别的任务，只是让它更快被调度到。
 */
#define USB_CORE_TASK_PRIORITY  7

esp_err_t usb_core_init(void)
{
    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG();
    cfg.task.priority = USB_CORE_TASK_PRIORITY;

    esp_err_t err = tinyusb_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TinyUSB 驱动安装失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "TinyUSB 驱动已安装（任务优先级 %d）", USB_CORE_TASK_PRIORITY);
    return ESP_OK;
}
