# 用户设置（NVS 持久化）
#
# app_settings.c  开机画面、设置页、USB 网卡开关共用的一份小配置
idf_component_register(
    SRCS
        "app_settings.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        nvs_flash
)
