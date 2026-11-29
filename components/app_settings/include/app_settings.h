// 用户设置：开机画面/设置页共用，掉电保存在 NVS
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     usb_mode;      // U 盘模式：开 = TF 卡空闲时交给电脑，电脑能看到盘符
    bool     net_mode;      // USB 网卡：开 = NCM 桥接 + DHCP + NAPT
    uint32_t screen_off_s;  // 息屏时间（秒），0 = 不自动息屏
} app_settings_t;

// 息屏时间的可选档位（秒）
#define APP_SCREEN_OFF_5S      5
#define APP_SCREEN_OFF_10S     10
#define APP_SCREEN_OFF_30S     30
#define APP_SCREEN_OFF_60S     60

// 读取设置（缺省：U 盘开、网卡开、10 秒息屏）；可重复调用
void app_settings_init(void);

// 当前设置（只读，进程内唯一实例）
const app_settings_t *app_settings_get(void);

void app_settings_set_usb_mode(bool on);
void app_settings_set_net_mode(bool on);
void app_settings_set_screen_off(uint32_t seconds);
