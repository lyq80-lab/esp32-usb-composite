idf_component_register(
    SRCS
        "main.c"
        "app_cmd.c"
    INCLUDE_DIRS
        "."
    REQUIRES voice key_button led_breath uart_cmd usb_storage usb_core net_bridge LCD MP3 temp_humi onenet_mqtt app_settings
)
