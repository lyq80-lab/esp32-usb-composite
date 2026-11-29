#pragma once

/**
 * @file voice.h
 * @brief 离线语音命令识别（ESP-SR MultiNet7 + PTT）
 *
 * 工作方式：
 *   按住 BACK（KEY0）≥1.2s → voice_start_listen() 开始录音
 *   松开                    → voice_stop_listen()  触发识别
 *   识别出命令              → 回调 voice_handler_t
 *
 * 识别是离线的（模型在 flash 的 model 分区），不需要联网；
 * 命令词用拼音写在 voice.c 的表里，随时可加，不用重新生成模型。
 */

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// 语音命令（与 voice.c 里的命令词表一一对应）
typedef enum {
    VOICE_CMD_NONE = 0,

    VOICE_CMD_VOL_LOW,      // 低音量
    VOICE_CMD_VOL_MID,      // 中音量
    VOICE_CMD_VOL_HIGH,     // 高音量
    VOICE_CMD_VOL_UP,       // 音量加大
    VOICE_CMD_VOL_DOWN,     // 音量减小

    VOICE_CMD_USB_ON,       // 打开U盘
    VOICE_CMD_USB_OFF,      // 关闭U盘
    VOICE_CMD_NET_ON,       // 打开网卡
    VOICE_CMD_NET_OFF,      // 关闭网卡

    VOICE_CMD_PLAY,         // 播放
    VOICE_CMD_PAUSE,        // 暂停
    VOICE_CMD_NEXT,         // 下一首
    VOICE_CMD_PREV,         // 上一首
    VOICE_CMD_STOP,         // 停止播放

    VOICE_CMD_GOTO_MUSIC,   // 打开音乐
    VOICE_CMD_GOTO_SETTINGS,// 打开设置
    VOICE_CMD_GOTO_RECORD,  // 打开录音
    VOICE_CMD_GOTO_FILE,    // 打开文件

    VOICE_CMD_STANDBY,      // 待机
} voice_cmd_t;

/**
 * @brief 识别结果回调（在语音任务里调用，不要在里面做耗时操作）
 */
typedef void (*voice_handler_t)(voice_cmd_t cmd);

/**
 * @brief 初始化：加载 model 分区的 MultiNet7 模型、建 AFE、注册命令词
 *
 * 失败时返回错误，语音功能整体不可用（其它功能不受影响）。
 */
esp_err_t voice_init(void);

/**
 * @brief 注册识别回调
 */
void voice_set_handler(voice_handler_t h);

/**
 * @brief PTT 按下：开始录音（把 I2S 切到 16kHz，最多录 5 秒）
 */
esp_err_t voice_start_listen(void);

/**
 * @brief PTT 松开：停止录音并在后台识别，结果走回调
 */
esp_err_t voice_stop_listen(void);

/**
 * @brief 是否正在录音或识别
 */
bool voice_busy(void);

/**
 * @brief 命令的中文名（屏幕提示用），未识别返回 ""
 */
const char *voice_cmd_text(voice_cmd_t cmd);

#ifdef __cplusplus
}
#endif
