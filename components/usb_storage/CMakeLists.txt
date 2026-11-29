# 依赖说明：
#   esp_tinyusb 放在 REQUIRES（公开依赖），因为 usb_storage.h 公开 include 了
#   tinyusb_msc.h（get_handle / set_mount_point 接口用到了
#   tinyusb_msc_storage_handle_t），依赖 usb_storage 的组件也需要能解析这个头文件。
idf_component_register(
    SRCS
       "usb_storage.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        driver
        led_breath
        esp_tinyusb
    PRIV_REQUIRES
        fatfs
        wear_levelling
        esp_partition
        esp_driver_sdmmc
        esp_netif
        lwip
)
