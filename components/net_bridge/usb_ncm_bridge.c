#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_check.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_netif.h"

// dhcps_lease_t：设置 DHCP 地址池时要用到（lwip 把 include/apps 暴露为公共头目录）
#include "dhcpserver/dhcpserver.h"

#include "tinyusb_net.h"
#include "net_bridge.h"
// WAN(Wi-Fi) 侧 netif 统一由 wifi_manager 提供，本组件不再自己按 if_key 去查
#include "net_bridge.h"

// 运行状态诊断用：拿到底层 lwip netif，读 link 状态和 napt 标志
#include "esp_netif_net_stack.h"
#include "lwip/netif.h"


// 检查 CONFIG_TINYUSB_NET_MODE_NONE 这个宏是否被定义，并且它的值是否为真。
// 如果 TinyUSB 的网络模式选成了 None（即不使用网卡功能），这个宏就会变成 1
#if defined(CONFIG_TINYUSB_NET_MODE_NONE) && CONFIG_TINYUSB_NET_MODE_NONE
#define USB_NCM_BRIDGE_ENABLED 0        // 不启用
#else
#define USB_NCM_BRIDGE_ENABLED 1        // 启用
#endif

#if USB_NCM_BRIDGE_ENABLED

// NAPT 没开也能编译，只是 esp_netif_napt_enable() 运行时会返回不支持
#if !defined(CONFIG_LWIP_IPV4_NAPT) || !CONFIG_LWIP_IPV4_NAPT
#warning "CONFIG_LWIP_IPV4_NAPT 未开启，USB 网卡将无法做 NAT，电脑上不了网。"
#endif
#if !defined(CONFIG_LWIP_IP_FORWARD) || !CONFIG_LWIP_IP_FORWARD
#warning "CONFIG_LWIP_IP_FORWARD 未开启，lwip 不会在两个网卡间转发数据包。"
#endif

static const char *TAG = "usb_ncm";

/* ==========================================================================
 * 常量
 * ========================================================================== */

// USB 网卡(LAN 侧)的静态地址：电脑会把它当作网关
#define USB_NCM_IP          ESP_IP4TOADDR(192, 168, 7, 1)
#define USB_NCM_NETMASK     ESP_IP4TOADDR(255, 255, 255, 0)
// 下发给电脑的 DHCP 地址池：192.168.7.2 ~ 192.168.7.11
#define USB_NCM_LEASE_START ESP_IP4TOADDR(192, 168, 7, 2)
#define USB_NCM_LEASE_END   ESP_IP4TOADDR(192, 168, 7, 11)
// Wi-Fi 连上之前的兜底 DNS（连上后会被刷新成 WAN 侧真实 DNS）
#define USB_NCM_FALLBACK_DNS ESP_IP4TOADDR(8, 8, 8, 8)

// 静态 IP 必须放在长期有效的内存里：netif 的 base.ip_info 会保存它的地址
static esp_netif_ip_info_t s_usb_ip_info = {
    .ip      = { .addr = USB_NCM_IP },      
    .gw      = { .addr = USB_NCM_IP },      // 网关
    .netmask = { .addr = USB_NCM_NETMASK }, // 子网掩码
};

/**
 * @brief netif 驱动 glue 对象
 *
 * @note base 必须放在第一个字段！esp_netif_attach() 会把传进去的指针
 *       直接当成 esp_netif_driver_base_t* 用。
 */
typedef struct {
    esp_netif_driver_base_t base;   
    esp_netif_t            *esp_netif;
    uint8_t                 mac[6];
} usb_ncm_glue_t;

static usb_ncm_glue_t *s_glue      = NULL;
static esp_netif_t    *s_usb_netif = NULL;

/* --------------------------------------------------------------------------
 * 运行状态计数：
 * （见 usb_ncm_bridge_dump_state 的说明）
 * -------------------------------------------------------------------------- */
static volatile uint32_t s_rx_pkts  = 0;   // PC → ESP 收到的帧数
static volatile uint32_t s_rx_fail  = 0;   // 收包后交给 lwip 失败的次数
static volatile uint32_t s_tx_pkts  = 0;   // lwip → PC 尝试发送的帧数
static volatile uint32_t s_tx_fail  = 0;   // 未能入队（USB 未挂载/内存不足）
static volatile uint32_t s_tx_drop  = 0;   // 被本文件的背压主动丢掉
static esp_err_t s_napt_ret = ESP_ERR_INVALID_STATE;  // NAPT 开启的返回值
static bool s_enabled = false;                        // 运行时可开关，见 set_enabled()

// 用于防止NTB泄露
#define USB_NCM_TX_INFLIGHT_MAX  8 //背压上限数

// 原子性-在飞包数
static volatile int32_t s_tx_inflight = 0;

/* ==========================================================================
 * 1) tinyusb_net <-> esp_netif 的收发桥接
 * ========================================================================== */

/**
 * @brief TX 缓冲释放回调（tinyusb_net_config_t.free_tx_buffer）
 *
 * 释放 tinyusb_net_send_async(frame, (uint16_t)len, frame); 里面的frame
 */
static void usb_ncm_free_tx_buffer(void *buffer, void *ctx)
{
    (void)ctx;
    __atomic_sub_fetch(&s_tx_inflight, 1, __ATOMIC_SEQ_CST);    // 原子操作，对在飞包数-1
    free(buffer);
}

/**
 * @brief 驱动发送函数（esp_netif_driver_ifconfig_t.transmit）
 *
 * lwip 要往电脑发一个以太网帧时会调到这里（运行在 lwip/TCP-IP 任务上下文）。
 *
 * @param h    注册时填的 handle（这里是 glue）
 * @param data 连续的以太网帧；本函数返回后这块内存即被 lwip 回收
 * @param len  帧长度
 */
static esp_err_t usb_ncm_transmit(void *h, void *data, size_t len)
{
    (void)h;

    // 异常处理
    if (data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG; // 无效参数
    }

    s_tx_pkts++;    // lwip → PC 尝试发送的帧数

    // 在飞包超过上限，直接丢包
    if (__atomic_load_n(&s_tx_inflight, __ATOMIC_SEQ_CST) >= USB_NCM_TX_INFLIGHT_MAX) {
        s_tx_drop++;    // 主动丢包数
        return ESP_ERR_NO_MEM;  // 内存不足（这里指的是NTB池已满）
    }
    
    void *frame = malloc(len);
    if (frame == NULL) {
        ESP_LOGE(TAG, "transmit: 内存不足(%u 字节)", (unsigned)len);
        return ESP_ERR_NO_MEM;  // 内存不足
    }

    // 因为tinyusb_net_send_async() 是异步的，入队后本函数立刻返回被lwip回收
    // 所以要拷贝一份数据
    memcpy(frame, data, len);

    // 先进行原子操作，对在飞包数+1，不然后面的 free_tx_buffer 回调把它减回去
    __atomic_add_fetch(&s_tx_inflight, 1, __ATOMIC_SEQ_CST);

    esp_err_t err = tinyusb_net_send_async(frame, (uint16_t)len, frame);
    // 没成功入队（例如 USB 还没挂载），不会再有回调了，必须自己回收
    if (err != ESP_OK) {
        // 原子操作，对在飞包数-1   
        __atomic_sub_fetch(&s_tx_inflight, 1, __ATOMIC_SEQ_CST);
        s_tx_fail++;
        free(frame);
    }
    return err;
}

/**
 * @brief 释放 lwip 用完的接收缓冲（esp_netif_driver_ifconfig_t.driver_free_rx_buffer）
 * 
 * 释放 esp_netif_receive(glue->esp_netif, frame, len, NULL); 里面的frame
 */
static void usb_ncm_free_rx_buffer(void *h, void *buffer)
{
    (void)h;
    free(buffer);
}

/**
 * @brief 接收回调（tinyusb_net_config_t.on_recv_callback）
 *
 * tinyusb_net 收到电脑发来的以太网帧时调用。
 */

static esp_err_t usb_ncm_rx_callback(void *buffer, uint16_t len, void *ctx)
{
    usb_ncm_glue_t *glue = (usb_ncm_glue_t *)ctx;

    // 异常处理
    if (glue == NULL || glue->esp_netif == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG; // 无效参数
    }
    void *frame = malloc(len);
    if (frame == NULL) {
        ESP_LOGE(TAG, "rx: 内存不足(%u 字节)", (unsigned)len);
        return ESP_ERR_NO_MEM;  // 内存不足
    }

    // 因为tud_network_recv_cb()会调用tud_network_recv_renew()复用 src 缓冲，会导致buffer立即失效
    // 所以需要拷贝buffer缓冲区里的数据到frame
    memcpy(frame, buffer, len);

    // 发送的帧数
    s_rx_pkts++;

    // 发送给lwip
    esp_err_t err = esp_netif_receive(glue->esp_netif, frame, len, NULL);
    // 失败则需要手动释放frame
    if (err != ESP_OK) {
        s_rx_fail++;    // 交给lwip的失败次数
        free(frame);
    }
    return err;
}

/**
 * @brief attach 之后绑定驱动（esp_netif_driver_base_t.post_attach）
 *
 * esp_netif_attach() 内部会回调本函数，此时才把收发函数和 MAC 交给 esp_netif。
 * 顺序仿照 IDF 自带的 esp_eth_netif_glue.c。
 */
static esp_err_t usb_ncm_post_attach(esp_netif_t *netif, void *args)
{
    usb_ncm_glue_t *glue = (usb_ncm_glue_t *)args;

    glue->base.netif = netif;
    glue->esp_netif  = netif;

    esp_netif_driver_ifconfig_t driver_cfg = {
        .handle                = glue,                    // 会作为 h 传给下面两个函数
        .transmit              = usb_ncm_transmit,        // lwip 发包出口
        .driver_free_rx_buffer = usb_ncm_free_rx_buffer,  // 释放收包缓冲
    };
    ESP_RETURN_ON_ERROR(esp_netif_set_driver_config(netif, &driver_cfg),
                        TAG, "设置设备配置失败(esp_netif_set_driver_config )");
    ESP_RETURN_ON_ERROR(esp_netif_set_mac(netif, glue->mac),
                        TAG, "设置mac地址失败(esp_netif_set_mac)");

    ESP_LOGI(TAG, "USB netif 已挂载, mac=" MACSTR, MAC2STR(glue->mac));
    return ESP_OK;
}

/* ==========================================================================
 * 2) DHCP 服务器（给电脑发 IP 和 DNS）
 * ========================================================================== */

/**
 * @brief 设置下发给电脑的 DNS 地址
 * 
 * 需要设置CONFIG_LWIP_DHCPS_ADD_DNS=y
 */
static void usb_ncm_set_offered_dns(esp_netif_t *netif, uint32_t dns_addr)
{
    // DNS地址信息
    esp_netif_dns_info_t dns = { 0 };
    dns.ip.type            = ESP_IPADDR_TYPE_V4;    // ipv4类型
    dns.ip.u_addr.ip4.addr = dns_addr;              // ipv4地址

    // 设置下发的DNS地址
    // 注意：ESP_NETIF_DOMAIN_NAME_SERVER 那个选项只是“要不要下发 DNS”的开关
    // DNS 地址要用本函数设置
    esp_err_t err = esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置下发 DNS 失败: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 配置 DHCP 服务器：地址池 + 下发 DNS 开关 + DNS 地址
 *
 * 参考官方案例 examples/wifi/softap_sta 的 softap_set_dns_addr()
 * 
 * esp_netif->dhcps 这个句柄是在 esp_netif_action_start() 内部
 * （esp_netif_lwip_add()）才被 dhcps_new() 创建出来的。所以：
 *   - 在 action_start 之前调 esp_netif_dhcps_option()，只会得到
 *     ESP_ERR_ESP_NETIF_IF_NOT_READY（因为 dhcps 还是 NULL）；
 *   - 正确做法与 IDF 官方 examples/wifi/softap_sta 的 softap_set_dns_addr() 一致：
 *     先让 netif 起来 → 停掉 DHCP 服务器 → 改配置 → 再启动。
 * 因此本函数必须在 esp_netif_action_start() 之后调用。
 */
static void usb_ncm_configure_dhcp_server(esp_netif_t *netif)
{

    // 先停掉 DHCP 服务器,否则返回 ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED
    esp_err_t err = esp_netif_dhcps_stop(netif);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "esp_netif_dhcps_stop: %s", esp_err_to_name(err));
    }

    // 设置地址池：电脑能拿到的 IP 范围是 192.168.7.2 到 192.168.7.11
    dhcps_lease_t lease = {
        .enable   = true,
        .start_ip = { .addr = USB_NCM_LEASE_START },    // 起始
        .end_ip   = { .addr = USB_NCM_LEASE_END },      // 终止
    };

    // esp_netif_dhcps_option(ESP_NETIF_OP_SET)在未启用时才可以写入，前面已经停止
    err = esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET,
                                 ESP_NETIF_REQUESTED_IP_ADDRESS,
                                 &lease, sizeof(lease));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置 DHCP 地址池失败(%s)，将使用 lwip 默认池",
                 esp_err_to_name(err));
    }

    // 打开“下发 DNS”开关
    uint8_t offer_dns = 1;
    err = esp_netif_dhcps_option(netif, ESP_NETIF_OP_SET,
                                 ESP_NETIF_DOMAIN_NAME_SERVER,
                                 &offer_dns, sizeof(offer_dns));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "打开下发 DNS 开关失败: %s", esp_err_to_name(err));
    }

    // 公共 DNS 兜底，Wi-Fi 连上后 usb_ncm_on_wifi_got_ip() 会刷新成 WAN 侧真实 DNS
    usb_ncm_set_offered_dns(netif, USB_NCM_FALLBACK_DNS);

    // 改完配置重新启动
    err = esp_netif_dhcps_start(netif);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_dhcps_start 失败: %s", esp_err_to_name(err));
    }
}

/* ==========================================================================
 * 3) Wi-Fi(WAN) 侧：默认网卡 / NAT / DNS 刷新
 * ========================================================================== */

// 取回 Wi-Fi(WAN) 的 esp_netif（Wi-Fi 起来之前返回 NULL）
static esp_netif_t *usb_ncm_get_wifi_netif(void)
{
    return wifi_manager_get_netif();
}

/**
 * @brief Wi-Fi 拿到 IP 后的处理：设默认网卡 + 把 WAN 的 DNS 抄给 DHCP 服务器
 *
 * - default netif 决定“目的地址不在本网段的包”从哪个网卡出去，必须是 Wi-Fi，
 *   否则从 USB 网卡进来的上网数据包会被原样送回电脑，形成死循环。
 * - 把 Wi-Fi 的 DNS 抄过来，电脑才能正常解析域名（DNS 查询会被 NAPT 转发出去）。
 */
static void usb_ncm_on_wifi_got_ip(void *arg, esp_event_base_t base,
                                   int32_t event_id, void *event_data)
{
    (void)arg; (void)base; (void)event_id; (void)event_data;

    esp_netif_t *wifi = usb_ncm_get_wifi_netif();
    if (wifi == NULL || s_usb_netif == NULL) {
        return;
    }

    // WAN 侧设为默认网卡
    esp_netif_set_default_netif(wifi);

    // 把 Wi-Fi 的 DNS 抄给 USB 侧 DHCP 服务器，覆盖之前的兜底 DNS
    esp_netif_dns_info_t dns;
    if (esp_netif_get_dns_info(wifi, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        !ESP_IP_IS_ANY(dns.ip)) {
        if (esp_netif_set_dns_info(s_usb_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK) {
            ESP_LOGI(TAG, "下发 DNS 已更新为 Wi-Fi 侧 DNS");
        }
    }

    // 查看状态
    usb_ncm_bridge_dump_state();
}

/**
 * @brief 开启 NAT(NAPT) 并确保 Wi-Fi 是默认网卡
 *
 * sdkconfig：CONFIG_LWIP_IP_FORWARD=y + CONFIG_LWIP_IPV4_NAPT=y。
 */
static esp_err_t usb_ncm_enable_napt(void)
{
    /* 有 Wi-Fi 就先把它设成默认网卡；Wi-Fi 还没起来时，
     * 后续 usb_ncm_on_wifi_got_ip() 会补上。 */
    esp_netif_t *wifi = usb_ncm_get_wifi_netif();
    if (wifi != NULL) {
        esp_netif_set_default_netif(wifi);
    }

    esp_err_t err = esp_netif_napt_enable(s_usb_netif);
    s_napt_ret = err;   // 供 usb_ncm_bridge_dump_state() 显示
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_napt_enable 失败(%s)。请确认 sdkconfig 已开启 "
                      "CONFIG_LWIP_IP_FORWARD 和 CONFIG_LWIP_IPV4_NAPT",
                 esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "NAPT 已在 USB 网卡上开启");
    return ESP_OK;
}

/* ==========================================================================
 * 4) 对外接口
 * ========================================================================== */

/**
 * @brief 用 eFuse 基础 MAC 生成一个“本地管理”地址的 MAC
 *
 * 置上本地管理位(bit1)、清掉组播位(bit0)，避免全 0（主机会拒绝）或与真实设备冲突。
 */
static void usb_ncm_make_mac(uint8_t mac[6])
{
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    mac[0] = (uint8_t)((mac[0] | 0x02) & 0xFE);
}

esp_err_t usb_ncm_bridge_init(const usb_ncm_bridge_config_t *cfg)
{
    usb_ncm_bridge_config_t conf = cfg ? *cfg : USB_NCM_BRIDGE_DEFAULT_CONFIG();

    ESP_LOGI(TAG, "=== USB NCM Bridge 初始化开始 ===");

    // 当发送NTB被填满时，会报 WARN：(xxxxx) tusb_net: Packet cannot be accepted on USB interface, dropping
    // 这种WARN极大拖慢 USB 任务，且会覆盖有用的日志
    // 将日志级别设为ERROR，保留真正有用的日志
    esp_log_level_set("tusb_net", ESP_LOG_ERROR);

    ESP_RETURN_ON_FALSE(s_glue == NULL, ESP_ERR_INVALID_STATE, TAG,
                        "usb_ncm_bridge 已经初始化过了");

/* -------------------------------------------------------------------------- */
/* 1. 创建 glue（netif 驱动胶水对象）                                                 */
/* -------------------------------------------------------------------------- */
    usb_ncm_glue_t *glue = calloc(1, sizeof(usb_ncm_glue_t));
    ESP_RETURN_ON_FALSE(glue != NULL, ESP_ERR_NO_MEM, TAG, "glue 内存分配失败");

    glue->base.post_attach = usb_ncm_post_attach;
    if (conf.use_custom_mac) {
        memcpy(glue->mac, conf.mac, sizeof(glue->mac));
    } else {
        usb_ncm_make_mac(glue->mac);
    }

/* -------------------------------------------------------------------------- */
/* 2. 注册 tinyusb_net（必须在 tinyusb_driver_install 之后）                         */
/* -------------------------------------------------------------------------- */
    tinyusb_net_config_t net_cfg = { 0 };
    // 将glue的mac地址取出放进net_cfg.mac_addr
    memcpy(net_cfg.mac_addr, glue->mac, sizeof(net_cfg.mac_addr));
    net_cfg.on_recv_callback = usb_ncm_rx_callback;     // USB -> lwip
    net_cfg.free_tx_buffer   = usb_ncm_free_tx_buffer;  // 发送完释放缓冲
    net_cfg.user_context     = glue;                    // 回调里拿回 glue

    esp_err_t err = tinyusb_net_init(&net_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_net_init 失败(%s)。请确认已开启 "
                      "CONFIG_TINYUSB_NET_MODE_NCM，且本函数在 "
                      "tinyusb_driver_install() 之后调用",
                 esp_err_to_name(err));
        free(glue);
        return err;
    }

/* -------------------------------------------------------------------------- */
/* 3. 创建 USB 网卡对应的 esp_netif                                                */
/* -------------------------------------------------------------------------- */
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base.if_key  = USB_NCM_IFKEY;
    base.if_desc = "usb_ncm";

    /* - ESP是“服务器”角色：静态 IP + 给电脑发 IP。
     * - ESP_NETIF_DHCP_SERVER：表明本网卡跑 DHCP 服务器（不是客户端）
     * - ESP_NETIF_FLAG_AUTOUP：netif 一起来就 UP，并顺带把 DHCP 服务器启动起来
     * - ESP_NETIF_DEFAULT_ARP_FLAGS: 开启默认的 ARP（地址解析协议）*/
    base.flags         = (esp_netif_flags_t)(ESP_NETIF_DHCP_SERVER
                                             | ESP_NETIF_FLAG_AUTOUP
                                             | ESP_NETIF_DEFAULT_ARP_FLAGS);
    base.ip_info       = &s_usb_ip_info;   // 静态 IP 192.168.7.1/24 
    // get和lost都是客户端用的，所以设置为0
    base.get_ip_event  = 0;                // 获取 IP 成功事件广播（客户端）
    base.lost_ip_event = 0;                // 获取 IP 丢失事件广播（客户端）
    base.route_prio    = 10;               // USB网卡 优先级要低于 Wi-Fi网卡

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();  // 用 lwip 以太网协议栈
    netif_cfg.base   = &base;
    netif_cfg.driver = NULL;   // 驱动等到 attach 时再绑定

    esp_netif_t *netif = esp_netif_new(&netif_cfg);
    if (netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_new 失败");
        tinyusb_net_deinit();
        free(glue);
        return ESP_FAIL;
    }
    s_glue      = glue;
    s_usb_netif = netif;

/* -------------------------------------------------------------------------- */
/* 4. attach（内部回调 usb_ncm_post_attach 绑定收发函数和 MAC）                          */
/* -------------------------------------------------------------------------- */
    err = esp_netif_attach(netif, glue);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_attach 失败: %s", esp_err_to_name(err));
        esp_netif_destroy(netif);
        tinyusb_net_deinit();
        s_glue = NULL;
        s_usb_netif = NULL;
        free(glue);
        return err;
    }

/* -------------------------------------------------------------------------- */
/* 5. 拉起 netif：UP + 自动创建并启动 DHCP 服务器                                        */
/* -------------------------------------------------------------------------- */
    esp_netif_action_start(netif, NULL, 0, NULL);

/* -------------------------------------------------------------------------- */
/* 6. 调整 DHCP 服务器配置                                                         */
/* -------------------------------------------------------------------------- */
    // 必须在上面 action_start 之后
    if (conf.enable_dhcp_server) {
        usb_ncm_configure_dhcp_server(netif);
    }
    ESP_LOGI(TAG, "USB 网卡已启动: 192.168.7.1/24, DHCP 池 192.168.7.2-11");

/* -------------------------------------------------------------------------- */
/* 7. 监听 Wi-Fi 拿到 IP：设默认网卡 + 刷新 DNS                                         */
/* -------------------------------------------------------------------------- */
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                               usb_ncm_on_wifi_got_ip, NULL);

/* -------------------------------------------------------------------------- */
/* 8. 开 NAT，让电脑能通过 Wi-Fi 上网                                                 */
/* -------------------------------------------------------------------------- */
    if (conf.enable_napt) {
        usb_ncm_enable_napt();
    }

    ESP_LOGI(TAG, "=== USB NCM Bridge 初始化完成 ===");
    s_enabled = true;
    return ESP_OK;
}

esp_err_t usb_ncm_bridge_set_enabled(bool on)
{
    if (s_usb_netif == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (on == s_enabled) {
        return ESP_OK;
    }

    if (on) {
        s_enabled = true;
        esp_netif_action_start(s_usb_netif, NULL, 0, NULL);
        usb_ncm_configure_dhcp_server(s_usb_netif);
        usb_ncm_enable_napt();
        ESP_LOGI(TAG, "USB 网卡已开启（电脑可重新拿到 IP）");
    } else {
        s_enabled = false;
        esp_netif_dhcps_stop(s_usb_netif);
        esp_netif_action_stop(s_usb_netif, NULL, 0, NULL);
        ESP_LOGW(TAG, "USB 网卡已关闭（DHCP 停止、netif down，电脑拿不到 IP）");
    }
    return ESP_OK;
}

bool usb_ncm_bridge_is_enabled(void)
{
    return s_enabled && (s_usb_netif != NULL);
}

esp_netif_t *usb_ncm_bridge_get_netif(void)
{
    return s_usb_netif;
}

void usb_ncm_bridge_dump_state(void)
{
    ESP_LOGI(TAG, "========== USB 网卡运行状态 ==========");

/* -------------------------------------------------------------------------- */
/* LAN 侧：USB 网卡                                                             */
/* -------------------------------------------------------------------------- */
    struct netif *lan_lwip = NULL;
    if (s_usb_netif != NULL) {
        lan_lwip = (struct netif *)esp_netif_get_netif_impl(s_usb_netif);
        esp_netif_ip_info_t ip = { 0 };
        esp_netif_get_ip_info(s_usb_netif, &ip);
        ESP_LOGI(TAG, "LAN  %-12s ip=" IPSTR " up=%d link=%d napt=%d",
                 esp_netif_get_ifkey(s_usb_netif), IP2STR(&ip.ip),
                 (int)esp_netif_is_netif_up(s_usb_netif),
                 lan_lwip ? (int)netif_is_link_up(lan_lwip) : -1,
                 lan_lwip ? (int)lan_lwip->napt : -1);
    }

/* -------------------------------------------------------------------------- */
/* WAN 侧：Wi-Fi                                                              */
/* -------------------------------------------------------------------------- */
    esp_netif_t *wan = usb_ncm_get_wifi_netif();
    if (wan != NULL) {
        struct netif *wan_lwip = (struct netif *)esp_netif_get_netif_impl(wan);
        esp_netif_ip_info_t ip = { 0 };
        esp_netif_get_ip_info(wan, &ip);
        ESP_LOGI(TAG, "WAN  %-12s ip=" IPSTR " up=%d link=%d",
                 esp_netif_get_ifkey(wan), IP2STR(&ip.ip),
                 (int)esp_netif_is_netif_up(wan),
                 wan_lwip ? (int)netif_is_link_up(wan_lwip) : -1);
    } else {
        ESP_LOGW(TAG, "WAN  (NULL) —— Wi-Fi 还没初始化");
    }

/* -------------------------------------------------------------------------- */
/* 默认网卡：决定外网包从哪出去                                                           */
/* -------------------------------------------------------------------------- */
    esp_netif_t *def = esp_netif_get_default_netif();
    ESP_LOGI(TAG, "默认网卡: %s", def ? esp_netif_get_ifkey(def) : "(NULL)");
    if (def != NULL && def == s_usb_netif) {
        ESP_LOGE(TAG, "★ 默认网卡是 USB 网卡自己！发往外网的包会被 lwip 的防环规则"
                      "（ip4_forward: 不把包从入口网卡再发回去）静默丢弃，"
                      "症状就是「只能 ping 通 192.168.7.1，外网全超时且串口无报错」。");
    }

/* -------------------------------------------------------------------------- */
/* NAPT                                                                     */
/* -------------------------------------------------------------------------- */
    ESP_LOGI(TAG, "NAPT 开启返回值: %s", esp_err_to_name(s_napt_ret));
    if (lan_lwip != NULL) {
        ESP_LOGI(TAG, "（LAN 的 lwip napt 标志应为 1，为 0 说明 NAPT 实际没生效："
                      "转发出去的包源地址仍是 192.168.7.2，会被上游路由器丢弃）");
    }

/* -------------------------------------------------------------------------- */
/* 收发计数                                                                     */
/* -------------------------------------------------------------------------- */
    ESP_LOGI(TAG, "计数: PC→ESP %u(失败 %u), ESP→PC %u(入队失败 %u)",
             (unsigned)s_rx_pkts, (unsigned)s_rx_fail,
             (unsigned)s_tx_pkts, (unsigned)s_tx_fail);
    ESP_LOGI(TAG, "发送在飞 %d/%d, 背压丢弃 %u%s",
             (int)__atomic_load_n(&s_tx_inflight, __ATOMIC_SEQ_CST),
             USB_NCM_TX_INFLIGHT_MAX, (unsigned)s_tx_drop,
             s_tx_drop ? "  ← 有背压丢弃，说明 NCM 侧一直在堵" : "");
    ESP_LOGI(TAG, "======================================");
}

#else  // !USB_NCM_BRIDGE_ENABLED —— 未开启 NCM，提供空实现以保证接口可链接

esp_err_t usb_ncm_bridge_init(const usb_ncm_bridge_config_t *cfg)
{
    (void)cfg;
    ESP_LOGW("usb_ncm", "CONFIG_TINYUSB_NET_MODE_NCM 未开启，USB 网卡功能不可用");
    return ESP_ERR_NOT_SUPPORTED;
}

esp_netif_t *usb_ncm_bridge_get_netif(void)
{
    return NULL;
}

void usb_ncm_bridge_dump_state(void)
{
    // 未启用 NCM，无状态可打
}

#endif  // USB_NCM_BRIDGE_ENABLED
