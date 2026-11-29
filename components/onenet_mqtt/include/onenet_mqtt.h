#pragma once

/**
 * @file onenet_mqtt.h
 * @brief OneNET 接入：设备配置 + MQTT 上报 + 云端播放会话
 *
 * 用法：
 *   onenet_mqtt_init();   // 放到 main() 里，WiFi 初始化之后
 *
 * init 只做参数检查，然后起一个内部任务：
 *   等 WiFi → SNTP 对时 → 拼主题 → 建 MQTT 客户端 → 连接
 *   → 连上后订阅 set / post/reply、上报一次状态 → 之后整包 30 秒、进度 1 秒
 *
 * 上报内容见 onenet_mqtt.c 的 publish_state()；
 * 温湿度在传感器可用之前**故意不报**，平台侧没有值，网页会显示红色「异常」。
 */

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* 设备配置                                                                     */
/* -------------------------------------------------------------------------- */

#define ONENET_PID    "bJuFMqN4qX"      // 设备ID
#define ONENET_DEV    "ESP-S3-TEST"     // 设备名称

/**
 * 整串 token，示例：
 * version=2018-10-31&res=products%2FbJuFMqN4qX%2Fdevices%2FESP-S3-TEST&et=2070000000&method=sha1&sign=xxxxxxxx
 */
#define ONENET_TOKEN  "version=2018-10-31&res=products%2FbJuFMqN4qX%2Fdevices%2FESP-S3-TEST&et=2078656474&method=md5&sign=SOkA%2B3cRVzjO4QHUw1TNDw%3D%3D"

#define ONENET_FW     "0.4.0"   // 固件版本

/* -------------------------------------------------------------------------- */
/* MQTT 上报                                                                    */
/* -------------------------------------------------------------------------- */

// 初始化（非阻塞，连接过程在内部任务里完成）
esp_err_t onenet_mqtt_init(void);

/* -------------------------------------------------------------------------- */
/* 曲库 + 播放控制（云端下发用）                                                  */
/*                                                                              */
/* 为什么收口在这里：                                                             */
/*   播放是阻塞的（mp3_player_play_file_mounted 一直跑到曲终），                   */
/*   UI、串口、云端三处都想"放歌/切歌"，如果各自起任务会互相打断。                  */
/*   所以只保留一个播放任务，外部只投递"要播第几首"的意图。                         */
/*                                                                              */
/* TF 卡挂载点也由这里统一管理：                                                   */
/*   一次播放会话 = 切到 APP（电脑上的 U 盘暂时消失）→ 扫描/播放 → 结束切回 USB。   */
/*                                                                              */
/* 限制：                                                                        */
/*   设备 UI 停在音乐页时（它自己占着挂载点），这里会返回 ESP_ERR_INVALID_STATE。   */
/* -------------------------------------------------------------------------- */

// 创建播放任务（不扫描，第一次播放时才扫曲库）
esp_err_t player_init(void);

// 播放第 idx 首（1 起）；idx=0 表示当前首/第一首，暂停中则继续
esp_err_t player_play(int idx);

// 下一首 / 上一首（未播放时从第一首开始）
esp_err_t player_next(void);
esp_err_t player_prev(void);

// 暂停（继续播放走 player_play(0)）
esp_err_t player_pause(void);

// 停止播放（结束会话，TF 卡交还电脑）
esp_err_t player_stop(void);

// 是否处于播放会话中（暂停也算，音频通路还开着）
bool player_is_playing(void);

// 是否已暂停（暂停点在解码循环里）
bool player_is_paused(void);

// 曲目总数（0 表示还没扫描过）
int player_count(void);

// 当前/最后一首的序号（1 起，0 表示无）
int player_index(void);

// 序号对应的文件名（不含路径），越界返回空串
const char *player_name(int idx);

// 当前曲目名（无则空串）
const char *player_current_name(void);

#ifdef __cplusplus
}
#endif
