#pragma once

/**
 * @file recoder.h
 * @brief 录音 + MP3 压缩
 *
 * 录音流程：
 *   recoder_start()  -> 创建 /udisk/RECORDER/RECxxxxx.wav，开始 I2S RX 录音
 *   recoder_stop()   -> 停止录音，回写 WAV 头，再用 Shine 编码成 .mp3
 *
 * 前提：调用前 TF 卡已挂载到 /udisk（MOUNT_APP）。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RECODER_IDLE = 0,      // 空闲，可开始新录音
    RECODER_RECORDING,     // 正在写 WAV 数据
    RECODER_ENCODING,      // 停止录音后压缩 MP3
} recoder_state_t;

/**
 * @brief 开始录音
 *
 * 前提：
 *   - /udisk 已挂载为 MOUNT_APP；
 *   - 当前没有 MP3 在播放；
 *   - 状态为 RECODER_IDLE。
 *
 * 成功后状态变为 RECODER_RECORDING，文件写入 /udisk/RECORDER。
 */
esp_err_t recoder_start(void);

/**
 * @brief 请求停止录音（异步）
 *
 * 返回后录音任务会回写 WAV 头并自动压缩 MP3。
 * 调用方轮询 recoder_get_state()：
 *   RECORDING -> ENCODING -> IDLE
 */
esp_err_t recoder_stop(void);

// 是否正在录音（不包含压缩阶段）
bool recoder_is_recording(void);

// 当前状态
recoder_state_t recoder_get_state(void);

// 已录音时长（毫秒）
uint32_t recoder_get_duration_ms(void);

// MP3 压缩进度 0~100
uint32_t recoder_get_encode_progress(void);

/**
 * @brief 当前文件名
 *
 * 录音阶段返回正在写入的 WAV 名（REC00001.wav）；
 * 编码/完成阶段返回目标 MP3 名（REC00001.mp3）；
 * 还没有任何录音时返回空串。
 */
const char *recoder_get_file_name(void);

#ifdef __cplusplus
}
#endif
