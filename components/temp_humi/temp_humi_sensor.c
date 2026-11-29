#include "temp_humi_sensor.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "dht.h"  // esp-idf-lib 的头文件

static const char *TAG = "TEMP_HUMI";

// 根据你的开发板，1WIRE_DQ 对应 IO0
#define SENSOR_GPIO GPIO_NUM_0

/**
 * @brief DHT11 引脚预处理
 *
 * esp-idf-lib 的 dht 驱动内部只调用 gpio_set_direction(GPIO_MODE_OUTPUT_OD)，
 * 没有启用内部上拉。正点原子的例程使用：
 *     GPIO_MODE_INPUT_OUTPUT_OD + GPIO_PULLUP_ENABLE
 * 配合模块上的 4.7K 外部上拉，释放总线后电平更可靠。
 *
 * 注意：驱动内部的 gpio_set_direction() 只改方向、不改上拉配置，
 *       所以这里设置的上拉会一直保留。
 */
static void dht_gpio_prepare(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << SENSOR_GPIO,
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
}

// 只在本文件内保存，外部通过 getter 读取
static float s_temperature = 0.0f;
static float s_humidity = 0.0f;

float temp_humi_get_temperature(void)
{
    return s_temperature;
}

float temp_humi_get_humidity(void)
{
    return s_humidity;
}

void temp_humi_sensor_task(void *pvParameter)
{
    ESP_LOGI(TAG, "DHT11 任务启动，引脚: IO%d", SENSOR_GPIO);

    // 先配置引脚：开漏输入输出 + 内部上拉（见函数注释）
    dht_gpio_prepare();

    // 等待传感器上电稳定（DHT11 手册要求上电后等待 1 秒以上）
    vTaskDelay(pdMS_TO_TICKS(2000));

    while (1) {
        float temperature = 0.0f;
        float humidity = 0.0f;

        // 调用 esp-idf-lib 的 API 读取数据
        esp_err_t ret = dht_read_float_data(DHT_TYPE_DHT11, SENSOR_GPIO, &humidity, &temperature);

        if (ret == ESP_OK) {
            // 更新本文件内的缓存，外部通过 getter 读取
            s_temperature = temperature;
            s_humidity = humidity;

            ESP_LOGI(TAG, "读取成功 -> 温度: %.1f °C, 湿度: %.1f %%",
                     s_temperature, s_humidity);
            
            // 注：这里不要去直接操作 LVGL。LVGL 会由它自己的任务去读取这两个变量并刷新屏幕。
        } else {
            ESP_LOGE(TAG, "读取失败: %s", esp_err_to_name(ret));
        }

        // DHT11 建议间隔 2 秒读取一次
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}