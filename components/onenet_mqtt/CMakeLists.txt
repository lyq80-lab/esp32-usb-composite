# OneNET MQTT 接入（TLS + 固定 token）+ 曲库/播放控制
#
# onenet_mqtt.c   客户端：等 WiFi/对时 → 连接 → 上报/下发
# player.c        曲库扫描 + 串行播放（播放任务、挂载点都由它统一管理）
# onenet.pem      OneNET 的自签证书（CMIOT），用于校验服务器
#
# token 不再计算，由外部工具生成后写在 include/onenet_app_cfg.h 的 ONENET_TOKEN。
idf_component_register(
    SRCS
        "onenet_mqtt.c"
        "player.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        mqtt
        json
        mbedtls
        esp_wifi
        esp_event
        esp_netif
        net_bridge
        MP3
        LCD
        usb_storage
        recoder
        fatfs
        vfs
    EMBED_TXTFILES
        "onenet.pem"
)
