#pragma once

/**
 * @file usb_core.h
 * @brief TinyUSB 设备驱动的公共安装入口（MSC / NCM 共用）
 *
 * 为什么单独抽出来：
 *   MSC（U盘）和 NCM（USB网卡）共用同一个 TinyUSB 设备栈，驱动只需要装一次。
 *   以前这段代码放在 usb_storage_init() 里，带来三个问题：
 *     1. usb_storage 组件承担了不属于它的职责；
 *     2. usb_ncm_bridge 隐式依赖 usb_storage 先被调用，否则 tinyusb_net_init() 失败；
 *     3. 只想用 NCM 时也必须调用 usb_storage_init()。
 *   抽出来后，依赖关系在 main() 里显式可见。
 */

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 安装 TinyUSB 设备驱动，启动 USB 栈（主机开始枚举）
 *
 * @note **调用顺序有硬约束**（两条都来自 TinyUSB / esp_tinyusb 的内部行为）：
 *
 *   1. 必须在 `usb_storage_init()`（创建 MSC LUN）**之后**。
 *      主机枚举时会来问 MSC 的容量，那时 LUN 必须已经注册好，
 *      否则盘会异常（没有介质 / 容量为 0）。
 *
 *   2. 必须在 `usb_ncm_bridge_init()` **之前**。
 *      后者内部的 `tinyusb_net_init()` 负责把 NCM 的 MAC 地址字符串描述符
 *      从默认的空串 `""` 填成真值；而本函数内部的
 *      `tinyusb_descriptors_set()` 会 `memcpy` **覆盖整个字符串描述符数组**。
 *      所以 NCM 的注册只能放在驱动安装**之后**，提前设置会被覆盖掉。
 *
 * 推荐顺序：
 * @code
 *   usb_storage_init();      // 1. 准备 MSC LUN（不碰 USB 栈）
 *   usb_core_init();         // 2. 装驱动，启动枚举
 *   usb_ncm_bridge_init();   // 3. 注册 NCM + netif/DHCP/NAPT
 * @endcode
 *
 * @return ESP_OK 成功；其它为 `tinyusb_driver_install()` 返回的错误码。
 */
esp_err_t usb_core_init(void);

#ifdef __cplusplus
}
#endif
