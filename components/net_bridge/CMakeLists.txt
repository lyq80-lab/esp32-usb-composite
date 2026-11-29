# 网络桥接组件：把「USB 网卡(NCM/LAN)」和「Wi-Fi(WAN) + 配网」放在一起。
#
# 文件职责（保持独立，便于阅读）：
#   usb_ncm_bridge.c   —— USB NCM 收发桥接、USB netif、DHCP 服务器、NAPT
#   wifi_manager.c     —— Wi-Fi STA 连接状态、事件回调、WAN netif 获取
#   wifi_manager_web.c —— 自定义配网网页（接管 httpd 的 "/" 路径）
#
# 这两部分本来就是同一个功能的两半：USB 网卡做 LAN，Wi-Fi 做 WAN，
# 中间靠 NAPT 转发。合并成一个组件后，依赖关系在组件内部解决，
# 不再需要在 CMake 里声明 wifi_manager 依赖。
idf_component_register(
    SRCS
        "usb_ncm_bridge.c"
        "wifi_manager.c"
        "wifi_manager_web.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_netif
        esp_tinyusb
        lwip
        esp_wifi
        esp_event
        nvs_flash
    PRIV_REQUIRES
        esp_hw_support
        esp_wifi_config
        esp_bus
        esp_http_server
)
