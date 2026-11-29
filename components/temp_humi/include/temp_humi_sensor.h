#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// 读取最近一次采集的温度（°C）
float temp_humi_get_temperature(void);

// 读取最近一次采集的湿度（%）
float temp_humi_get_humidity(void);

/**
 * @brief 温湿度传感器采集任务
 * 
 * @param pvParameter 未使用
 */
void temp_humi_sensor_task(void *pvParameter);