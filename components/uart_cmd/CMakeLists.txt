idf_component_register(
    SRCS 
        "uart_cmd.c"
    INCLUDE_DIRS 
        "include"
    REQUIRES
        driver led_breath MP3 key_button LCD
)
