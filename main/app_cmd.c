// 语音命令 → 设备动作
//
// 这里只做"动作"，不碰界面内部结构：
//   - 音量 / 播放控制 → MP3 组件
//   - U 盘模式 / 网卡模式 → app_settings + usb_storage + net_bridge
//   - 界面跳转 / 待机 → ui_voice_action()（LCD 组件对外提供的入口）
#include <stdio.h>

#include "esp_log.h"

#include "app_settings.h"
#include "usb_storage.h"
#include "net_bridge.h"
#include "mp3.h"
#include "onenet_mqtt.h"     // player_next / player_prev
#include "ui.h"
#include "voice.h"

static const char *TAG = "APP_CMD";

// 音量三档（0~33）
#define VOL_LOW     8
#define VOL_MID     18
#define VOL_HIGH    33

static void volume_set(int v, const char *name)
{
    if (v < 0) {
        v = 0;
    }
    if (v > 33) {
        v = 33;
    }
    mp3_player_set_volume((uint8_t)v);
    ESP_LOGI(TAG, "%s → 音量 %d", name, v);
    ui_voice_post_result(name);
}

/**
 * @brief 语音命令的统一入口
 *
 * 由 voice 组件在识别成功后调用（在语音任务上下文），
 * 涉及 LVGL 的部分由 ui_voice_toast / ui_voice_action 自己加锁。
 */
void app_cmd_on_voice(voice_cmd_t cmd)
{
    switch (cmd) {
    case VOICE_CMD_VOL_LOW:
        volume_set(VOL_LOW, "低音量");
        break;
    case VOICE_CMD_VOL_MID:
        volume_set(VOL_MID, "中音量");
        break;
    case VOICE_CMD_VOL_HIGH:
        volume_set(VOL_HIGH, "高音量");
        break;
    case VOICE_CMD_VOL_UP:
        volume_set((int)mp3_player_get_volume() + 3, "音量加大");
        break;
    case VOICE_CMD_VOL_DOWN:
        volume_set((int)mp3_player_get_volume() - 3, "音量减小");
        break;

    case VOICE_CMD_USB_ON:
    case VOICE_CMD_USB_OFF: {
        bool on = (cmd == VOICE_CMD_USB_ON);
        app_settings_set_usb_mode(on);
        usb_storage_set_host_sharing(on);
        usb_storage_return_to_host();
        ESP_LOGI(TAG, "U 盘模式 → %s", on ? "开" : "关");
        ui_voice_post_result(on ? "U盘已开启" : "U盘已关闭");
        break;
    }

    case VOICE_CMD_NET_ON:
    case VOICE_CMD_NET_OFF: {
        bool on = (cmd == VOICE_CMD_NET_ON);
        app_settings_set_net_mode(on);
        usb_ncm_bridge_set_enabled(on);
        ESP_LOGI(TAG, "网卡模式 → %s", on ? "开" : "关");
        ui_voice_post_result(on ? "网卡已开启" : "网卡已关闭");
        break;
    }

    case VOICE_CMD_PLAY:
        mp3_player_resume();
        ui_voice_post_result("播放");
        break;
    case VOICE_CMD_PAUSE:
        mp3_player_pause();
        ui_voice_post_result("暂停");
        break;
    case VOICE_CMD_STOP:
        mp3_player_stop();
        ui_voice_post_result("停止播放");
        break;
    case VOICE_CMD_NEXT:
        player_next();
        ui_voice_post_result("下一首");
        break;
    case VOICE_CMD_PREV:
        player_prev();
        ui_voice_post_result("上一首");
        break;

    case VOICE_CMD_GOTO_MUSIC:
        ui_voice_action(UI_VOICE_GOTO_MUSIC);
        break;
    case VOICE_CMD_GOTO_SETTINGS:
        ui_voice_action(UI_VOICE_GOTO_SETTINGS);
        break;
    case VOICE_CMD_GOTO_RECORD:
        ui_voice_action(UI_VOICE_GOTO_RECORD);
        break;
    case VOICE_CMD_GOTO_FILE:
        ui_voice_action(UI_VOICE_GOTO_FILE);
        break;

    case VOICE_CMD_STANDBY:
        ui_voice_action(UI_VOICE_STANDBY);
        break;

    default:
        break;
    }
}
