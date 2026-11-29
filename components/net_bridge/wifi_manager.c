#include "net_bridge.h"

#include <string.h>

#include "esp_log.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "nvs_flash.h"

// thorrak/esp_wifi_config 组件的头文件
#include "esp_wifi_config.h"
// thorrak/esp_bus —— esp_wifi_config 建立在它之上，必须先初始化
#include "esp_bus.h"

static const char *TAG = "wifi_manager";

/* STA 网卡的 if_key。esp_netif_create_default_wifi_sta() 建的默认 STA 网卡用的
 * 就是这个 key，thorrak/esp_wifi_config 也是按它去查找/复用的。
 * 只在本文件出现一次：对外统一走 wifi_manager_get_netif()。 */
#define WIFI_STA_IFKEY  "WIFI_STA_DEF"

// ---------- 内部状态 ----------
static bool s_connected = false;
static char s_current_ssid[33] = {0};

/* Wi-Fi(WAN) 侧的 esp_netif 句柄缓存，见 wifi_manager_get_netif()。
 * 优先由 IP 事件（事件自带 netif 指针）填充，取不到时才按 if_key 查。 */
static esp_netif_t *s_sta_netif = NULL;

static wifi_manager_connected_cb_t    s_connected_cb    = NULL;
static wifi_manager_disconnected_cb_t s_disconnected_cb = NULL;

// ==================== 内部事件回调 ====================

/**
 * @brief 已连上 AP（WIFI_EVENT_STA_CONNECTED）
 *
 * 这里只记录 SSID；「已连接」状态在拿到 IP 后才置位（见 on_got_ip）
 */
static void on_wifi_connected(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;

    wifi_event_sta_connected_t *e = (wifi_event_sta_connected_t *)data;
    if (e == NULL) {
        return;
    }

    // ssid 不是以 '\0' 结尾的，长度看 ssid_len 
    size_t len = e->ssid_len;
    if (len >= sizeof(s_current_ssid)) {
        len = sizeof(s_current_ssid) - 1;
    }
    // 拷贝一份后自己在末尾添加'\0'
    memcpy(s_current_ssid, e->ssid, len);
    s_current_ssid[len] = '\0';

    // RSSI 要另外查 
    int8_t rssi = 0;
    wifi_ap_record_t ap = { 0 };
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        rssi = ap.rssi;
    }

    ESP_LOGI(TAG, "WiFi connected: SSID=%s, RSSI=%d", s_current_ssid, (int)rssi);
}

/**
 * @brief 获取 IP（IP_EVENT_STA_GOT_IP）
 *
 * 注意：事件数据是 ip_event_got_ip_t，不是 esp_netif_ip_info_t，IP 信息在它的 ip_info 成员里。
 */
static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;

    ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
    if (e != NULL) {
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&e->ip_info.ip));
        // 事件里直接带着 netif 句柄，不用查 if_key 
        s_sta_netif = e->esp_netif;
    }

    s_connected = true;
    if (s_connected_cb) {
        s_connected_cb();
    }
}

/**
 * @brief Wi-Fi 断开（WIFI_EVENT_STA_DISCONNECTED）
 */
static void on_wifi_disconnected(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;

    ESP_LOGW(TAG, "WiFi disconnected");
    s_connected = false;
    s_current_ssid[0] = '\0';

    if (s_disconnected_cb) {
        s_disconnected_cb();
    }
}

// ==================== 对外接口 ====================

void wifi_manager_init(void)
{
    ESP_LOGI(TAG, "Initializing WiFi manager...");

    // 0. NVS —— 配网凭据保存在 NVS 里，必须先初始化
    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要擦除后重建");
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_ret);

    // 1. esp_bus —— thorrak/esp_wifi_config 建立在它之上
    // 必须在 wifi_cfg_init() 之前调用，否则 wifi_cfg_init() 会返回 ESP_ERR_INVALID_STATE
    // 打印： E wifi_cfg: esp_bus not initialized. Call esp_bus_init() first
    esp_err_t bus_ret = esp_bus_init();
    if (bus_ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_bus_init 失败: %s", esp_err_to_name(bus_ret));
        return;
    }
    ESP_LOGI(TAG, "esp_bus 初始化完成");

    // 2. 注册标准事件回调
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED,
                               on_wifi_connected, NULL);
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                               on_wifi_disconnected, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                               on_got_ip, NULL);

    // 3. 初始化 esp_wifi_config，这一条路线是留给非usb上网路径的
    wifi_cfg_config_t cfg = {
        .provisioning_mode            = WIFI_PROV_ON_FAILURE,   // 只有在连接失败时，才启动 AP 配网模式
        .stop_provisioning_on_connect = true,                   // Wi-Fi 连上路由器后，关闭配网服务

        // 延迟两秒，以免非usb连上网后立刻断开
        .provisioning_teardown_delay_ms = 2000,

        // 配网停止后，HTTP 服务器继续保持完全运行状态
        .http_post_prov_mode            = WIFI_HTTP_FULL,

        // 允许开启 AP 模式
        .enable_ap                    = true,
        .default_ap = {
            .ssid = "ESP32",
        },
    };

    // 这里启用的 STA 模式
    esp_err_t ret = wifi_cfg_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wifi_cfg_init failed: %s", esp_err_to_name(ret));
        return;
    }

    ESP_LOGI(TAG, "WiFi 管理器已初始化，正在等待连接...");

    wifi_manager_web_start();
}

bool wifi_manager_is_connected(void)
{
    return s_connected;
}

esp_netif_t *wifi_manager_get_netif(void)
{
    if (s_sta_netif == NULL) {
        /* 兜底路径：wifi_cfg_init() 已经把 STA 网卡建好了，但 Wi-Fi 还没拿到 IP，
         * on_got_ip() 也就没跑过，缓存还是空的 —— 这时按 if_key 查一次。
         * 查到后就缓存下来，后续调用不再走字符串查找。 */
        s_sta_netif = esp_netif_get_handle_from_ifkey(WIFI_STA_IFKEY);
    }
    return s_sta_netif;
}

esp_err_t wifi_manager_get_ssid(char *ssid_out, size_t len)
{
    if (!ssid_out || len == 0) return ESP_ERR_INVALID_ARG;
    if (!s_connected) return ESP_ERR_INVALID_STATE;

    strncpy(ssid_out, s_current_ssid, len - 1);
    ssid_out[len - 1] = '\0';
    return ESP_OK;
}

void wifi_manager_register_connected_cb(wifi_manager_connected_cb_t cb)
{
    s_connected_cb = cb;
}

void wifi_manager_register_disconnected_cb(wifi_manager_disconnected_cb_t cb)
{
    s_disconnected_cb = cb;
}
