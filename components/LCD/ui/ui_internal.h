// UI 内部共享头
//
// 只给 components/LCD/ui/*.c 之间用；对外接口（main / onenet_mqtt / uart_cmd）
// 在 include/ui.h，那里只有 ui_init() 和 ui_in_music_screen()。
//
// 约定：
//   - 模块之间只通过本文件交互，互相不 include 对方的 .c；
//   - 只在本模块内用的函数一律 static，不进这里；
//   - 某个界面自己的 lv_obj_t* 也都是各模块的 static，别的模块拿不到。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "button.h"          // ui_key_t
#include "app_settings.h"

/* ------------------------------------------------------------------------- */
/* 字体：定义在 font/ 下，用 lv_font_conv 生成                                    */
/* ------------------------------------------------------------------------- */
LV_FONT_DECLARE(lv_font_cjk_16);          // 16px 中文（GB2312 一级常用字）
LV_FONT_DECLARE(lv_font_cn_12);           // 12px 中文小字（ASCII + 网卡开关）
LV_FONT_DECLARE(lv_font_cn_16);           // 16px 符号（ASCII + 网卡开关℃）
LV_FONT_DECLARE(lv_font_montserrat_20);   // 20px 数字 / 符号
LV_FONT_DECLARE(lv_font_montserrat_32);   // 32px 数字 / 符号

/* ------------------------------------------------------------------------- */
/* 界面状态                                                                     */
/* ------------------------------------------------------------------------- */
typedef enum {
    UI_SCREEN_STANDBY = 0,    // 待机页（开机默认，久无操作回这里）
    UI_SCREEN_ROOT,           // 功能选择（主菜单滚轮）
    UI_SCREEN_MUSIC,          // 歌曲列表
    UI_SCREEN_PLAYER,         // 播放器（含歌词）
    UI_SCREEN_SETTINGS,       // 设置
    UI_SCREEN_VOLUME,         // 音量
    UI_SCREEN_RECODER_MENU,   // 录音子菜单
    UI_SCREEN_RECODER,        // 录音进行中
    UI_SCREEN_RECORD_LIST,    // 录音文件列表
    UI_SCREEN_RECORD_ACTION,  // 选中录音后：播放 / 删除
    UI_SCREEN_FILE,           // 文件浏览器（浏览 TF 卡）
} ui_screen_t;

/* ------------------------------------------------------------------------- */
/* 公共常量                                                                     */
/* ------------------------------------------------------------------------- */
#define UI_PATH_LEN      300     // 单个路径最大长度
#define UI_VISIBLE_ROWS  5       // 5 行文本列表的可见行数
#define UI_MAX_TRACKS    32      // 曲目 / 录音文件上限
#define UI_ROOT_ITEMS    4       // 主菜单项数：音乐 / 设置 / 录音 / 文件

// 数值三档配色（与 web 端、MQTT 上报使用同一套阈值）
#define UI_COL_GOOD   0x4CD137   // 绿：正常
#define UI_COL_MID    0xFFC000   // 黄：一般
#define UI_COL_BAD    0xFF4545   // 红：异常
#define UI_COL_DIM    0x8A93A3   // 灰：无数据 / 次要文字
#define UI_COL_TEXT   0xFFFFFF   // 白：主要文字
#define UI_CARD_BG    0x181D2A   // 待机页卡片底色
#define UI_CARD_BD    0x2C3850   // 待机页卡片描边

/* ------------------------------------------------------------------------- */
/* 跨模块共享状态                                                               */
/*   定义分别在 ui.c（当前界面）、ui_menu.c、ui_settings.c                          */
/* ------------------------------------------------------------------------- */
extern ui_screen_t g_ui_screen;   // 当前界面，各模块据此决定要不要干活
extern int g_root_sel;            // 主菜单选中项，返回主菜单时用它定位
extern int g_settings_sel;        // 设置页选中行

/* ------------------------------------------------------------------------- */
/* 公共控件 —— ui_common.c                                                      */
/*   标题 / 5 行文本列表 / 加载动画，所有界面共用                                   */
/* ------------------------------------------------------------------------- */

/**
 * @brief 设置标题栏文字（传 "" 表示不显示标题）
 */
void ui_title_set(const char *text);

/**
 * @brief 更新第 idx 行文本
 * @param idx      0 ~ UI_VISIBLE_ROWS-1
 * @param text     内容，NULL 当空串处理
 * @param selected true 画选中背景
 */
void ui_set_row(int idx, const char *text, bool selected);

/**
 * @brief 清空从 from 到最后一行的文本
 */
void ui_clear_rows(int from);

/**
 * @brief 显示 / 隐藏整个 5 行列表
 */
void ui_show_rows(bool show);

/**
 * @brief 显示加载动画，可带一行提示文字
 * @param text 提示文字，NULL 表示不显示文字
 *
 * 用于挂载点切换、扫描 TF 卡等需要几百毫秒的场景。
 */
void ui_show_loading(const char *text);

/**
 * @brief 隐藏加载动画
 */
void ui_hide_loading(void);

/**
 * @brief 把选中项按 delta 循环移动（列表首尾环绕）
 * @param sel   选中下标，原地修改
 * @param count 列表长度，<=0 时归零
 * @param delta +1 下一项，-1 上一项
 */
void ui_move_sel(int *sel, int count, int delta);

/**
 * @brief 把 TF 卡交还给电脑 —— 但"U 盘模式: 关"时留在应用侧
 *
 * 退出音乐 / 录音、停止播放后调用，避免 MQTT、网页正在用卡时被拔走。
 */
void ui_give_card_back(void);

/**
 * @brief 建公共控件（标题 / 5 行 / spinner），再依次建各模块自己的控件
 *
 * 只在 ui_init() 里调用一次，且必须在 LVGL 锁内。
 */
void ui_common_build(void);

/* ------------------------------------------------------------------------- */
/* 待机页 —— ui_standby.c                                                       */
/* ------------------------------------------------------------------------- */

/**
 * @brief 建待机页的 5 张卡片（由 ui_common_build 调用）
 */
void ui_standby_build(lv_obj_t *scr);

/**
 * @brief 切到待机页（开机默认页，也是息屏前的最后一页）
 */
void ui_render_standby(void);

/**
 * @brief 收起待机页 —— 其它界面切进来时调用
 *
 * 上滑动画进行中会直接返回，避免把正在滑出的待机页提前藏掉。
 */
void ui_hide_standby_for_screen(void);

/**
 * @brief 待机页按键：任意键都上滑退场进主菜单
 * @return 恒为 true（按键已消费）
 */
bool ui_standby_key(ui_key_t key);

/**
 * @brief 待机页定时刷新（1 秒一次，只在待机页时生效）
 *
 * 刷新温湿度、信号强度、两个模式开关的状态与配色。
 */
void ui_standby_tick(void);

/* ------------------------------------------------------------------------- */
/* 功能选择（主菜单滚轮）—— ui_menu.c                                            */
/* ------------------------------------------------------------------------- */

/**
 * @brief 建主菜单滚轮的控件（由 ui_common_build 调用）
 */
void ui_menu_build(lv_obj_t *scr);

/**
 * @brief 切到主菜单
 */
void ui_render_root(void);

/**
 * @brief 显示"没有内容"之类的两行提示（例如 U 盘里没有音乐）
 * @param line2 第 2 行文字
 * @param line3 第 3 行文字，传 "" 只看一行
 */
void ui_render_root_error(const char *line2, const char *line3);

/**
 * @brief 显示 / 隐藏主菜单滚轮
 */
void ui_show_carousel(bool show);

/**
 * @brief 主菜单按键：左右切换功能项，确认进入
 */
bool ui_menu_key(ui_key_t key);

/* ------------------------------------------------------------------------- */
/* 设置 / 音量 —— ui_settings.c                                                 */
/* ------------------------------------------------------------------------- */

/**
 * @brief 切到设置页（输出 / 音量 / USB 模式 / 网卡模式 / 息屏时间）
 */
void ui_render_settings(void);

/**
 * @brief 设置页与音量页的按键处理（两页共用，按 g_ui_screen 分流）
 */
bool ui_settings_key(ui_key_t key);

/* ------------------------------------------------------------------------- */
/* 音乐 / 播放器 —— ui_music.c                                                  */
/* ------------------------------------------------------------------------- */

/**
 * @brief 分配曲目路径缓冲（约 9.6KB，malloc 会落到 PSRAM）
 */
void ui_music_mem_init(void);

/**
 * @brief 从主菜单进入音乐：挂载 TF 卡、扫描 /udisk、进列表
 */
void ui_enter_music(void);

/**
 * @brief 歌曲列表与播放器两个界面的按键处理
 */
bool ui_music_key(ui_key_t key);

/**
 * @brief 音乐模块定时刷新：切歌、退出等待、播放器进度与歌词
 */
void ui_music_tick(void);

/**
 * @brief 当前是否有播放任务在跑（含"正在播放"标志）
 *
 * 切歌 / 删除 / 退出都要等它变成 false 再动 TF 卡。
 */
bool ui_music_playing_active(void);

/**
 * @brief 音乐模块是否持有 TF 卡的 APP 侧挂载权（含正在切回电脑的过程）
 */
bool ui_music_mount_active(void);

/**
 * @brief 用指定路径启动一次后台播放（录音文件播放复用）
 * @param path 以 /udisk 开头的文件路径
 * @return true 任务创建成功；false 已有播放任务或创建失败
 */
bool ui_music_start_play(const char *path);

/**
 * @brief 当前播放任务的路径（没有播放时返回空串）
 */
const char *ui_music_current_path(void);

/**
 * @brief 毫秒数格式化成 mm:ss
 */
void ui_format_time(uint32_t ms, char *buf, size_t len);

/**
 * @brief 播放指定路径的文件（文件浏览器用，不需要曲库）
 * @param path 以 /udisk 开头的完整路径
 * @return true 已排队；等当前播放任务退出后自动开始
 *
 * 若正在播放别的文件，会先 stop，再由 ui_music_tick() 启动新文件。
 */
bool ui_music_play_path(const char *path);

/* ------------------------------------------------------------------------- */
/* 录音 —— ui_record.c                                                          */
/* ------------------------------------------------------------------------- */

/**
 * @brief 建录音子菜单的两个按钮（由 ui_common_build 调用）
 */
void ui_record_build(lv_obj_t *scr);

/**
 * @brief 进入录音子菜单：挂载 /udisk、扫描已有录音
 */
void ui_enter_recorder_module(void);

/**
 * @brief 显示 / 隐藏录音子菜单的两个按钮
 */
void ui_show_recorder_menu(bool show);

/**
 * @brief 录音相关 4 个界面的按键处理（按 g_ui_screen 分流）
 */
bool ui_record_key(ui_key_t key);

/**
 * @brief 录音模块定时刷新：录音状态、文件列表、按钮文字
 */
void ui_record_tick(void);

/**
 * @brief 分配录音文件路径缓冲
 */
void ui_record_mem_init(void);

/**
 * @brief 录音模块是否持有 TF 卡的 APP 侧挂载权
 */
bool ui_record_mount_active(void);

/* ------------------------------------------------------------------------- */
/* 文件浏览器 —— ui_file.c                                                       */
/* ------------------------------------------------------------------------- */

/**
 * @brief 建文件列表的 5 行（图标 + 文件名 + 大小），由 ui_common_build 调用
 */
void ui_file_build(lv_obj_t *scr);

/**
 * @brief 进入文件浏览器：把 TF 卡挂到 /udisk，从根目录开始列
 */
void ui_file_enter(void);

/**
 * @brief 文件浏览器按键：上下移动 / 确认进入或播放 / 返回上一级
 */
bool ui_file_key(ui_key_t key);

/* ------------------------------------------------------------------------- */
/* 语音交互界面 —— ui_voice.c                                                   */
/*   阶段 2：只做倾听遮罩 + 呼吸动画；录音/识别在阶段 3 接入 components/voice      */
/* ------------------------------------------------------------------------- */

/**
 * @brief 建倾听遮罩（全屏半透明 + 三层同心圆 + 提示文字），由 ui_common_build 调用
 */
void ui_voice_build(lv_obj_t *scr);

/**
 * @brief 显示 / 关闭倾听遮罩
 * @param on   true 显示（自动播放入场动画）
 * @param text 提示文字，NULL 表示保持上次的文字
 */
void ui_voice_overlay(bool on, const char *text);

/**
 * @brief 遮罩当前是否显示（UI 用它决定要不要屏蔽按键、要不要暂停息屏计时）
 */
bool ui_voice_active(void);

/**
 * @brief 每 50ms 调一次：消费 PTT 事件队列，驱动遮罩状态机
 */
void ui_voice_tick(void);

/* ------------------------------------------------------------------------- */
/* 骨架 —— ui.c                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * @brief 清零无操作计时（改了息屏时间后调用，避免立刻熄屏）
 */
void ui_idle_reset(void);
