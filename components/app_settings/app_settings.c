#include "app_settings.h"

#include <stddef.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";

#define NVS_NAMESPACE   "app"
#define KEY_USB         "usb"
#define KEY_NET         "net"
#define KEY_OFF_S       "off_s"

// 默认值：U 盘开、网卡开、10 秒息屏
static app_settings_t s_cfg = {
    .usb_mode = true,
    .net_mode = true,
    .screen_off_s = APP_SCREEN_OFF_10S,
};

static bool s_ready = false;

static void settings_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;     // 第一次上电还没这个命名空间，保持默认值
    }

    uint8_t u8 = 0;
    uint32_t u32 = 0;
    if (nvs_get_u8(h, KEY_USB, &u8) == ESP_OK) {
        s_cfg.usb_mode = (u8 != 0);
    }
    if (nvs_get_u8(h, KEY_NET, &u8) == ESP_OK) {
        s_cfg.net_mode = (u8 != 0);
    }
    if (nvs_get_u32(h, KEY_OFF_S, &u32) == ESP_OK) {
        s_cfg.screen_off_s = u32;
    }
    nvs_close(h);
}

static void settings_save_u8(const char *key, bool v)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打开失败，%s 只在本次运行有效", key);
        return;
    }
    nvs_set_u8(h, key, v ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

void app_settings_init(void)
{
    if (s_ready) {
        return;
    }

    // 其它组件也会调 nvs_flash_init()，重复调用返回 ESP_ERR_INVALID_STATE，忽略即可
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要擦除重建");
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "NVS 初始化失败(%s)，使用默认设置", esp_err_to_name(err));
    }

    settings_load();
    s_ready = true;

    ESP_LOGI(TAG, "设置: U盘=%d 网卡=%d 息屏=%lus",
             (int)s_cfg.usb_mode, (int)s_cfg.net_mode,
             (unsigned long)s_cfg.screen_off_s);
}

const app_settings_t *app_settings_get(void)
{
    return &s_cfg;
}

void app_settings_set_usb_mode(bool on)
{
    if (s_cfg.usb_mode == on) {
        return;
    }
    s_cfg.usb_mode = on;
    settings_save_u8(KEY_USB, on);
    ESP_LOGI(TAG, "U盘模式 -> %s", on ? "开" : "关");
}

void app_settings_set_net_mode(bool on)
{
    if (s_cfg.net_mode == on) {
        return;
    }
    s_cfg.net_mode = on;
    settings_save_u8(KEY_NET, on);
    ESP_LOGI(TAG, "网卡模式 -> %s", on ? "开" : "关");
}

void app_settings_set_screen_off(uint32_t seconds)
{
    if (s_cfg.screen_off_s == seconds) {
        return;
    }
    s_cfg.screen_off_s = seconds;

    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, KEY_OFF_S, seconds);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "息屏时间 -> %lus", (unsigned long)seconds);
}
