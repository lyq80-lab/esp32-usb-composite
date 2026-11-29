#pragma once

/**
 * @file mp3.h
 * @brief MP3 播放器（ES8388 + I2S + esp-libhelix-mp3 解码）+ LRC 歌词
 *
 * 已实现：
 *   - ES8388 / I2S 初始化与正弦波自检
 *   - TF 卡 MP3 文件解码播放（挂载点自动在 USB / APP 间切换）
 *   - 单声道转立体声、运行时采样率切换
 *   - 跨任务停止请求（mp3_player_stop）
 *   - 同名 LRC 歌词解析
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------- */
/* 播放器                                                                       */
/* -------------------------------------------------------------------------- */

// 播放输出方式
typedef enum {
    MP3_OUTPUT_HEADPHONE = 0,   // 耳机（通道1），功放关闭
    MP3_OUTPUT_SPEAKER   = 1,   // 扬声器（通道2），播放时使能功放
} mp3_output_t;

// 初始化 ES8388 + I2S（幂等）
esp_err_t mp3_player_init(void);

// 切换耳机/扬声器输出（可在播放中调用）
void mp3_player_set_output(mp3_output_t out);

// 读取当前输出方式
mp3_output_t mp3_player_get_output(void);

// 设置音量（0~33），立即生效并保存到 NVS
void mp3_player_set_volume(uint8_t volume);

// 读取当前音量（0~33）
uint8_t mp3_player_get_volume(void);

// 当前播放进度（毫秒）
uint32_t mp3_player_get_position_ms(void);

// 当前歌曲总时长（毫秒，按首帧码率估算）
uint32_t mp3_player_get_duration_ms(void);

// 重新初始化 ES8388（从异常/保护状态恢复）
esp_err_t mp3_player_recover_audio(void);

// 是否已就绪
bool mp3_player_is_ready(void);

/**
 * @brief 播放 MP3 文件（阻塞，直到播完或 stop）
 *
 * 内部会先把 TF 卡挂载点切到 APP（/udisk），播放结束后切回 USB。
 * 播放期间电脑上的 U 盘会暂时消失，属于正常现象。
 *
 * @param path 例如 "/udisk/test.mp3"
 */
esp_err_t mp3_player_play_file(const char *path);

/**
 * @brief 播放 MP3 文件，但假定 /udisk 已经由调用者挂载为 APP
 *
 * 播放结束不会把 TF 卡切回 USB，适合 UI 在音乐页持续浏览的场景。
 *
 * @param path 例如 "/udisk/MUSIC/xxx.mp3"
 */
esp_err_t mp3_player_play_file_mounted(const char *path);

// 请求停止当前播放（可在其它任务中调用）
void mp3_player_stop(void);

// 当前是否正在播放
bool mp3_player_is_playing(void);

/**
 * @brief 暂停 / 继续
 *
 * 暂停不销毁解码器，只在解码循环里原地等待，位置保持不变，
 * 继续播放从暂停点接着放（不是从头开始）。
 */
void mp3_player_pause(void);
void mp3_player_resume(void);
bool mp3_player_is_paused(void);

/* -------------------------------------------------------------------------- */
/* LRC 歌词                                                                     */
/*                                                                              */
/* 文件约定：与 MP3 同名、同目录，扩展名 .lrc / .LRC。                             */
/* 编码约定：UTF-8（可带 BOM），不支持 GBK。                                      */
/* -------------------------------------------------------------------------- */

#define LRC_MAX_LINES   512
#define LRC_TEXT_MAX    128

typedef struct {
    uint32_t time_ms;             // 该句歌词开始时间
    char     text[LRC_TEXT_MAX];  // UTF-8 文本
} lrc_line_t;

typedef struct {
    lrc_line_t *lines;            // malloc，通常落在 PSRAM
    int         count;
    int         offset_ms;        // [offset:xxx]
} lrc_t;

/**
 * @brief 根据 MP3 路径加载同名 LRC
 *
 * @return ESP_OK           成功
 *         ESP_ERR_NOT_FOUND 没有 LRC 文件（调用方忽略歌词即可）
 *         ESP_ERR_NO_MEM    内存不足
 */
esp_err_t lrc_load_for_mp3(const char *mp3_path, lrc_t *lrc);

// 释放歌词内存并把结构体清零
void lrc_free(lrc_t *lrc);

/**
 * @brief 根据播放进度查找当前歌词行
 * @param hint 上一次返回的索引，用于快速前进；从 -1 开始
 * @return 行索引，无歌词返回 -1
 */
int lrc_find_index(const lrc_t *lrc, uint32_t pos_ms, int hint);

#ifdef __cplusplus
}
#endif
