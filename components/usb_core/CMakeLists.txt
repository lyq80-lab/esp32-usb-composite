# USB 核心：只负责安装 TinyUSB 设备驱动（MSC / NCM 共用）
idf_component_register(
    SRCS
        "usb_core.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        esp_tinyusb
)
