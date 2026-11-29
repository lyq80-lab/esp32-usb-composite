#pragma once

/**
 * @file net_bridge.h
 * @brief 网络桥接：Wi-Fi STA 管理 + USB NCM 网卡（NAT 路由）
 *
 * 两部分的关系：
 *   - wifi_manager：连路由器 / 配网页面 / 取 WAN 侧 netif；
 *   - usb_ncm_bridge：把 ESP32-S3 做成一张 USB 网卡，并做 NAT 让电脑上网。
 *
 * 效果：
 *   1. 电脑插上 OTG 口后，多出一张免驱网卡，并自动从 ESP 侧 DHCP 拿到 192.168.7.x
 *   2. 浏览器打开 http://192.168.7.1 是配网页面（选 SSID / 输密码）
 *   3. 配网成功后，ESP 作为 NAT 路由器，电脑可通过 USB 网卡上网
 *
 * 使用顺序（在 app_main 里）：
 *   esp_netif_init();                        // 协议栈基础设施
 *   esp_event_loop_create_default();
 *   usb_storage_init();                      // 准备 MSC 存储（创建 LUN，不装驱动）
 *   usb_core_init();                         // 装 TinyUSB 驱动（MSC/NCM 共用）
 *   usb_ncm_bridge_init(NULL);               // 注册 NCM + netif/DHCP/NAPT
 *   wifi_manager_init();                     // 最后起 Wi-Fi（最慢的一步）
 *
 * 【顺序约束】usb_core_init() 必须在 usb_storage_init() 之后（枚举时 LUN 要已就绪）、
 * 在 usb_ncm_bridge_init() 之前（NCM 的 MAC 描述符要在驱动安装后设置）。
 * 详见 usb_core.h。
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* Wi-Fi 管理                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief 初始化 Wi-Fi 管理器
 *
 * 功能：
 *   1. 检查 NVS 中是否已有 Wi-Fi 凭据
 *   2. 有凭据 → 自动连接到路由器（带断线重连）
 *   3. 无凭据 → 启动 AP 配网模式，用户通过浏览器配置
 *
 * 调用后，Wi-Fi 连接状态可通过 wifi_manager_is_connected() 查询。
 */
void wifi_manager_init(void);

/**
 * @brief 查询 Wi-Fi 是否已连接并获取到 IP
 *
 * @return true  已连接且获得 IP
 * @return false 未连接
 */
bool wifi_manager_is_connected(void);

/**
 * @brief 取回 Wi-Fi STA 侧的 esp_netif 句柄（WAN 口）
 *
 * 做 NAT / 路由 / 转发时需要它，例如 USB 网卡组件要把 Wi-Fi 设为默认网卡。
 *
 * 【为什么要走这个接口】STA netif 是 thorrak/esp_wifi_config 在 wifi_cfg_init()
 * 里创建的，它的 if_key 属于那个库的内部实现细节。其它组件直接写死
 * esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") 的话，一旦库升级改了 if_key
 * 就会静默拿到 NULL（表现为「WAN 侧没配好、电脑上不了网」，且很难查）。
 * 把这个知识收拢在 wifi_manager 内部，外部组件只依赖本接口即可。
 *
 * @return netif 句柄；Wi-Fi 尚未初始化时返回 NULL
 */
esp_netif_t *wifi_manager_get_netif(void);

/**
 * @brief 获取当前连接的 SSID
 *
 * @param ssid_out  输出缓冲区
 * @param len       缓冲区长度
 * @return esp_err_t
 */
esp_err_t wifi_manager_get_ssid(char *ssid_out, size_t len);

/**
 * @brief 注册 Wi-Fi 连接成功回调
 *
 * @param cb  回调函数，在 Wi-Fi 获取到 IP 时被调用
 */
typedef void (*wifi_manager_connected_cb_t)(void);
void wifi_manager_register_connected_cb(wifi_manager_connected_cb_t cb);

/**
 * @brief 注册 Wi-Fi 断开回调
 *
 * @param cb  回调函数，在 Wi-Fi 断开时被调用
 */
typedef void (*wifi_manager_disconnected_cb_t)(void);
void wifi_manager_register_disconnected_cb(wifi_manager_disconnected_cb_t cb);

/**
 * @brief 启动自定义配网网页（wifi_manager_init 里已自动调用）
 *
 * 会接管 "/" 路径（顶掉 esp_wifi_config 自带的简陋页面），提供：
 *   GET  /          配网页面（扫描 SSID + 输入密码）
 *   POST /connect   提交并连接
 *   GET  /status    状态 JSON（前端轮询，能显示"已连接 + IP + 信号"）
 *
 * @return ESP_OK 成功；ESP_ERR_INVALID_STATE 表示拿不到 httpd
 */
esp_err_t wifi_manager_web_start(void);

// 停止配网网页并注销路由
void wifi_manager_web_stop(void);

/* -------------------------------------------------------------------------- */
/* USB NCM 网卡（NAT 路由）                                                     */
/* -------------------------------------------------------------------------- */

// USB 网卡在 esp_netif 里的接口键（if_key / ifkey）
#define USB_NCM_IFKEY   "USB_NCM"

/**
 * @brief usb_ncm_bridge_init() 的配置
 */
typedef struct {
    uint8_t mac[6];             // *< 自定义 MAC；use_custom_mac=false 时忽略此项
    bool    use_custom_mac;     // *< true=用 mac[]，false=用 eFuse 基础 MAC 自动生成
    bool    enable_dhcp_server;  // *< true=启动 DHCP 服务器，给电脑发 192.168.7.x
    bool    enable_napt;        // *< true=在 USB 网卡上开启 NAPT(NAT)，让电脑能上网
} usb_ncm_bridge_config_t;

// 默认配置：自动生成 MAC + 开 DHCP + 开 NAT
#define USB_NCM_BRIDGE_DEFAULT_CONFIG()     \
    (usb_ncm_bridge_config_t){              \
        .use_custom_mac     = false,        \
        .enable_dhcp_server = true,         \
        .enable_napt        = true,         \
    }

/**
 * @brief 初始化 USB 网卡桥接
 *
 * 内部依次完成：
 *   tinyusb_net_init() -> 创建并 attach esp_netif(glue 驱动) ->
 *   配置 DHCP 服务器 -> 拉起 netif -> 开 NAPT
 *
 * @note 配网界面由 wifi_manager 组件提供（wifi_manager_web.c）：
 *       它接管了 esp_wifi_config 自带 httpd 的 "/" 路径，换成带状态轮询的页面。
 *       该 httpd 监听 80 端口、绑定 INADDR_ANY，所以在 USB 网卡的 192.168.7.1
 *       和 SoftAP 的 192.168.4.1 上都能访问。
 *
 * @param cfg 配置；传 NULL 等价于 USB_NCM_BRIDGE_DEFAULT_CONFIG()
 * @return ESP_OK 成功；其它为失败（日志里会说明原因）
 */
esp_err_t usb_ncm_bridge_init(const usb_ncm_bridge_config_t *cfg);

/**
 * @brief 取回 USB 网卡的 esp_netif 句柄（可能在需要手动配置时用到）
 */
esp_netif_t *usb_ncm_bridge_get_netif(void);

/**
 * @brief 打印 USB 网卡的运行状态（排查「能 ping 通网关、但上不了外网」）
 *
 * Wi-Fi 每次拿到 IP（IP_EVENT_STA_GOT_IP）时会自动调用一次，无需手动触发；
 * 想在别的时机看，也可以直接调。
 *
 * 这类"只能通网关"的问题几乎都出在**转发**环节，而不是 USB 收发本身。
 * 本函数把三个决定性状态打出来，对照判据即可定位：
 *
 *   1) 默认网卡（default netif）必须是 Wi-Fi(WIFI_STA_DEF)
 *      目的地址不在任何直连网段的包（如 8.8.8.8）由默认网卡送出。
 *      若默认网卡是 USB 网卡自己，lwip 的 ip4_forward() 会命中防环规则
 *      "不要把包从入口网卡再发回去"而**静默丢弃** —— 症状正是
 *      ping 网关通、ping 外网全超时，且串口没有任何报错。★最常见
 *
 *   2) LAN 侧 lwip netif 的 napt 标志必须为 1
 *      为 0 说明 NAPT 没真正生效，转发出去的包源地址还是 192.168.7.2，
 *      上游路由器不认识这个网段，回包无处可送 —— 症状同样是只能通网关。
 *
 *   3) WAN 必须有 IP 且 link up
 *      否则 lwip 的 ip4_route_src() 选不到出口，包直接被丢。
 */
void usb_ncm_bridge_dump_state(void);

/**
 * @brief 运行时开/关 USB 网卡
 *
 * 关闭的做法：停 DHCP 服务器 + 把 netif 拉下来。电脑仍然能看到这张网卡
 * （TinyUSB 的 NCM 接口是编译期固定的），但拿不到 IP，等于上不了网；
 * 内存和中断开销同时省下。
 *
 * @note 必须在 usb_ncm_bridge_init() 之后调用，否则返回 ESP_ERR_INVALID_STATE
 */
esp_err_t usb_ncm_bridge_set_enabled(bool on);

// 当前是否处于开启状态（未初始化时返回 false）
bool usb_ncm_bridge_is_enabled(void);

#ifdef __cplusplus
}
#endif
