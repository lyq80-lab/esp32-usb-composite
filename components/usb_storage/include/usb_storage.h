#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "sdkconfig.h"

#if CONFIG_TINYUSB_MSC_ENABLED
#include "tinyusb_msc.h"
#endif

/**
 * @brief 初始化 USB 复合设备（MSC U盘 + CDC 虚拟串口）
 *
 * 调用后：
 *   1. 挂载 SPI Flash 上的 FAT 分区（带磨损均衡）
 *   2. 创建 MSC 存储实例，并在 ESP32 端演示一次文件读写
 *   3. 安装 TinyUSB 驱动
 *   4. 初始化 CDC ACM，注册接收回调和线路状态回调
 *
 * 插上 OTG 口后，电脑会同时看到：
 *   - 一个可移动磁盘（U盘）
 *   - 一个虚拟串口（CDC）
 */
void usb_storage_init(void);

#if CONFIG_TINYUSB_MSC_ENABLED
/**
 * @brief 取回 MSC 存储句柄（用于切换挂载点等）
 */
tinyusb_msc_storage_handle_t usb_storage_get_handle(void);

/**
 * @brief 切换 TF 卡的挂载点
 *
 * @param mp TINYUSB_MSC_STORAGE_MOUNT_USB（电脑读写）
 *           或 TINYUSB_MSC_STORAGE_MOUNT_APP（ESP 本地 /udisk）
 *
 * @note 两者互斥：挂给 APP 时电脑上的 U 盘会消失，切回 USB 后恢复。
 */
esp_err_t usb_storage_set_mount_point(tinyusb_msc_mount_point_t mp);

/**
 * @brief 设置「U 盘模式」：空闲时是否把 TF 卡交给电脑
 *
 * @param on true（默认）= 交给电脑；false = 卡始终留在应用侧，
 *           电脑上的盘符消失（设备本身仍被识别，但显示「无介质」）
 *
 * @note 开机时的初始挂载点也取这个值，所以要在 usb_storage_init() 之前调用。
 */
void usb_storage_set_host_sharing(bool on);

/**
 * @brief 读当前「U 盘模式」
 */
bool usb_storage_get_host_sharing(void);

/**
 * @brief 把卡「归还」：按 U 盘模式决定切到 USB 还是留在 /udisk
 *
 * 播放、录音、MQTT 下载等临时占用 TF 卡的场景结束后调用它。
 * 不要直接写死 MOUNT_USB，否则「U 盘模式: 关」会被绕过。
 */
esp_err_t usb_storage_return_to_host(void);
#endif