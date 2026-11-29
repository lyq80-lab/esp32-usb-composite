idf_component_register(
    SRCS 
        "button.c"
    INCLUDE_DIRS    #暴露 include 目录
        "include"
    REQUIRES        #声明依赖
        led_breath  driver
)
