idf_component_register(
    SRCS 
        "temp_humi_sensor.c"
    INCLUDE_DIRS 
        "include"
    PRIV_REQUIRES 
        esp-idf-lib__dht
)