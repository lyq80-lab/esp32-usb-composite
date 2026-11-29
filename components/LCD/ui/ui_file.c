// 文件浏览器：浏览 TF 卡（/udisk）下的目录与文件
//
// 交互：
//   KEY3/KEY1  上/下移动（首尾环绕，自动翻页）
//   KEY2       目录→进入；音频→播放；其它→标题显示文件名
//   KEY0       上一级；已经在根目录则退出浏览器（并把卡按 U 盘模式归还）
//
// 布局（160×128）：
//   标题行显示当前路径，下面 5 行，每行 = 类型图标 + 文件名（含后缀）+ 大小
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dirent.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "lvgl.h"
#include "lcd.h"
#include "usb_storage.h"

#include "ui_internal.h"
#include "ui.h"

static const char *TAG = "UI_FILE";

#define FILE_MAX_ENTRIES  64          // 单个目录最多列出多少条
#define FILE_NAME_LEN     64          // 文件名最大长度（含 '\0'）
#define FILE_PATH_MAX     256         // 目录路径最大长度
#define FILE_FULL_MAX     (FILE_PATH_MAX + FILE_NAME_LEN + 2)  // 目录 + 文件名
#define FILE_STACK_DEPTH  8           // 最多回退几层
#define FILE_ROWS         UI_VISIBLE_ROWS   // 与公共列表一致：5 行

// 文件类型：只影响图标，不限制显示
typedef enum {
    FT_DIR = 0,
    FT_AUDIO,     // mp3 / wav / flac / aac / m4a
    FT_TEXT,      // txt / log / md / c / h / cpp / json
    FT_IMAGE,     // jpg / png / bmp / gif
    FT_OTHER,     // 其它，后缀照常显示
} ftype_t;

typedef struct {
    char     name[FILE_NAME_LEN];
    uint32_t size;
    uint8_t  type;
} fentry_t;

// 一行 = 容器（选中底色）+ 图标 + 名字 + 大小
typedef struct {
    lv_obj_t *box;
    lv_obj_t *icon;
    lv_obj_t *name;
    lv_obj_t *size;
} frow_t;

static fentry_t *s_entries = NULL;      // 64 × 68B ≈ 4.3KB，malloc 落 PSRAM
static int s_count = 0;
static int s_sel = 0;
static int s_top = 0;

static char s_path[FILE_PATH_MAX];      // 当前目录，形如 /udisk/music
static char s_stack[FILE_STACK_DEPTH][FILE_PATH_MAX];   // 返回上一级用
static int  s_depth = 0;

static frow_t s_row[FILE_ROWS];

/* -------------------------------------------------------------------------- */
/* 工具                                                                        */
/* -------------------------------------------------------------------------- */

// 按后缀判断类型（大小写不敏感）
static int file_type_of(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot[1] == '\0') {
        return FT_OTHER;
    }
    const char *e = dot + 1;

    if (!strcasecmp(e, "mp3") || !strcasecmp(e, "wav") ||
        !strcasecmp(e, "flac") || !strcasecmp(e, "aac") || !strcasecmp(e, "m4a")) {
        return FT_AUDIO;
    }
    if (!strcasecmp(e, "txt") || !strcasecmp(e, "log") || !strcasecmp(e, "md") ||
        !strcasecmp(e, "c") || !strcasecmp(e, "h") || !strcasecmp(e, "cpp") ||
        !strcasecmp(e, "json") || !strcasecmp(e, "csv")) {
        return FT_TEXT;
    }
    if (!strcasecmp(e, "jpg") || !strcasecmp(e, "jpeg") || !strcasecmp(e, "png") ||
        !strcasecmp(e, "bmp") || !strcasecmp(e, "gif")) {
        return FT_IMAGE;
    }
    return FT_OTHER;
}

// 目录在前，同类按名字升序
static int file_cmp(const void *a, const void *b)
{
    const fentry_t *x = (const fentry_t *)a;
    const fentry_t *y = (const fentry_t *)b;
    bool dx = (x->type == FT_DIR);
    bool dy = (y->type == FT_DIR);

    if (dx != dy) {
        return dx ? -1 : 1;
    }
    return strcasecmp(x->name, y->name);
}

// 大小格式化：512B / 12K / 4.1M
static void file_size_str(uint32_t sz, char *buf, size_t len)
{
    if (sz < 1024U) {
        snprintf(buf, len, "%uB", (unsigned)sz);
    } else if (sz < 1024U * 1024U) {
        snprintf(buf, len, "%uK", (unsigned)((sz + 512U) / 1024U));
    } else {
        snprintf(buf, len, "%u.%uM",
                 (unsigned)(sz / (1024U * 1024U)),
                 (unsigned)((sz / 1024U / 102U) % 10U));
    }
}

static const void *file_icon_of(int type)
{
    switch (type) {
    case FT_DIR:   return &ui_ficon_folder;
    case FT_AUDIO: return &ui_ficon_audio;
    case FT_TEXT:  return &ui_ficon_text;
    case FT_IMAGE: return &ui_ficon_image;
    default:       return &ui_ficon_other;
    }
}

/* -------------------------------------------------------------------------- */
/* 扫描 / 渲染                                                                 */
/* -------------------------------------------------------------------------- */

// 扫描目录，最多收 FILE_MAX_ENTRIES 条，跳过隐藏文件
static void file_scan(const char *dir)
{
    s_count = 0;

    DIR *d = opendir(dir);
    if (d == NULL) {
        ESP_LOGW(TAG, "打不开目录: %s", dir);
        return;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL && s_count < FILE_MAX_ENTRIES) {
        if (de->d_name[0] == '.') {
            continue;       // 跳过 . .. 和隐藏文件
        }

        fentry_t *e = &s_entries[s_count];
        strncpy(e->name, de->d_name, sizeof(e->name) - 1);
        e->name[sizeof(e->name) - 1] = '\0';

        char full[FILE_FULL_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir, e->name);

        struct stat st;
        if (stat(full, &st) == 0) {
            e->size = (uint32_t)st.st_size;
            e->type = S_ISDIR(st.st_mode) ? FT_DIR : file_type_of(e->name);
        } else {
            e->size = 0;
            e->type = file_type_of(e->name);
        }
        s_count++;
    }
    closedir(d);

    qsort(s_entries, s_count, sizeof(fentry_t), file_cmp);
    ESP_LOGI(TAG, "扫描 %s: %d 项", dir, s_count);
}

// 按 s_top / s_sel 刷新 5 行
static void file_render(void)
{
    ui_title_set(s_path);

    for (int i = 0; i < FILE_ROWS; i++) {
        frow_t *r = &s_row[i];
        int idx = s_top + i;

        if (r->box == NULL) {
            continue;
        }

        // 空目录（或卡没挂上）：第 1 行给个提示，避免进去一片空白
        if (s_count == 0) {
            bool first = (i == 0);
            if (first) {
                lv_obj_remove_flag(r->box, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(r->icon, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(r->name, "（空目录）");
                lv_label_set_text(r->size, "");
                lv_obj_set_style_bg_opa(r->box, LV_OPA_TRANSP, 0);
            } else {
                lv_obj_add_flag(r->box, LV_OBJ_FLAG_HIDDEN);
            }
            continue;
        }
        lv_obj_remove_flag(r->icon, LV_OBJ_FLAG_HIDDEN);

        if (idx >= s_count) {
            lv_obj_add_flag(r->box, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_remove_flag(r->box, LV_OBJ_FLAG_HIDDEN);

        fentry_t *e = &s_entries[idx];
        lv_image_set_src(r->icon, file_icon_of(e->type));
        lv_label_set_text(r->name, e->name);

        if (e->type == FT_DIR) {
            lv_label_set_text(r->size, "DIR");
        } else {
            char buf[12];
            file_size_str(e->size, buf, sizeof(buf));
            lv_label_set_text(r->size, buf);
        }

        bool sel = (idx == s_sel);
        lv_obj_set_style_bg_opa(r->box, sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

// 重新扫描当前目录并回到第一项
static void file_refresh(void)
{
    s_sel = 0;
    s_top = 0;
    file_scan(s_path);
    file_render();
}

static void file_rows_show(bool show)
{
    for (int i = 0; i < FILE_ROWS; i++) {
        if (s_row[i].box == NULL) {
            continue;
        }
        if (show) {
            lv_obj_remove_flag(s_row[i].box, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_row[i].box, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* -------------------------------------------------------------------------- */
/* 交互                                                                        */
/* -------------------------------------------------------------------------- */

static void file_move(int delta)
{
    if (s_count <= 0) {
        return;
    }
    ui_move_sel(&s_sel, s_count, delta);
    if (s_sel < s_top) {
        s_top = s_sel;
    }
    if (s_sel >= s_top + FILE_ROWS) {
        s_top = s_sel - FILE_ROWS + 1;
    }
    file_render();
}

// 进目录：路径压栈
static void file_enter_dir(const char *full)
{
    if (s_depth < FILE_STACK_DEPTH) {
        strncpy(s_stack[s_depth], s_path, sizeof(s_stack[0]) - 1);
        s_stack[s_depth][sizeof(s_stack[0]) - 1] = '\0';
        s_depth++;
    }
    strncpy(s_path, full, sizeof(s_path) - 1);
    s_path[sizeof(s_path) - 1] = '\0';
    file_refresh();
}

// 退到上级；已在根目录则退出浏览器
static void file_go_up(void)
{
    if (s_depth > 0) {
        s_depth--;
        strncpy(s_path, s_stack[s_depth], sizeof(s_path) - 1);
        s_path[sizeof(s_path) - 1] = '\0';
        file_refresh();
        return;
    }

    file_rows_show(false);
    ui_title_set("");
    ui_give_card_back();        // 按 U 盘模式把卡还给电脑或留在应用侧
    ui_render_root();
}

static void file_open(void)
{
    if (s_count <= 0) {
        return;
    }

    fentry_t *e = &s_entries[s_sel];
    char full[FILE_FULL_MAX];
    snprintf(full, sizeof(full), "%s/%s", s_path, e->name);

    if (e->type == FT_DIR) {
        file_enter_dir(full);
        return;
    }

    if (e->type == FT_AUDIO) {
        // 交给音乐模块的后台播放任务；播放器界面不切换，留在浏览器里
        if (ui_music_play_path(full)) {
            char title[96];
            snprintf(title, sizeof(title), "播放 %s", e->name);
            ui_title_set(title);
        } else {
            ui_title_set("播放失败");
        }
        return;
    }

    // 文本/图片/其它：v1 只在标题栏显示文件名，内容预览放到 v2
    char title[96];
    snprintf(title, sizeof(title), "%s (%uB)", e->name, (unsigned)e->size);
    ui_title_set(title);
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                     */
/* -------------------------------------------------------------------------- */

void ui_file_build(lv_obj_t *scr)
{
    if (s_entries == NULL) {
        s_entries = malloc(FILE_MAX_ENTRIES * sizeof(fentry_t));
        if (s_entries == NULL) {
            ESP_LOGE(TAG, "文件表分配失败");
            return;
        }
    }

    for (int i = 0; i < FILE_ROWS; i++) {
        lv_obj_t *box = lv_obj_create(scr);
        lv_obj_set_size(box, LCD_H_RES - 8, 20);
        lv_obj_set_pos(box, 4, 24 + i * 20);
        lv_obj_set_style_bg_color(box, lv_color_hex(0x2255CC), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(box, 0, 0);
        lv_obj_set_style_radius(box, 3, 0);
        lv_obj_set_style_pad_all(box, 0, 0);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(box, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *icon = lv_image_create(box);
        lv_obj_set_pos(icon, 2, 2);
        lv_image_set_src(icon, &ui_ficon_other);

        lv_obj_t *name = lv_label_create(box);
        lv_obj_set_style_text_font(name, &lv_font_cjk_16, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_pos(name, 22, 1);
        lv_obj_set_width(name, 88);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_label_set_text(name, "");

        lv_obj_t *size = lv_label_create(box);
        lv_obj_set_style_text_font(size, &lv_font_cn_16, 0);
        lv_obj_set_style_text_color(size, lv_color_hex(0x8A93A3), 0);
        lv_obj_set_pos(size, 112, 2);
        lv_obj_set_width(size, 38);
        lv_obj_set_style_text_align(size, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_text(size, "");

        s_row[i].box = box;
        s_row[i].icon = icon;
        s_row[i].name = name;
        s_row[i].size = size;
    }
}

void ui_file_enter(void)
{
    g_ui_screen = UI_SCREEN_FILE;
    ui_hide_standby_for_screen();
    ui_hide_loading();
    ui_show_carousel(false);
    ui_show_recorder_menu(false);
    ui_show_rows(false);            // 隐藏公共文本行，用文件列表自己的行

    // 读卡需要把 TF 卡挂到应用侧（和音乐/录音模块同一套约定）
    usb_storage_set_mount_point(TINYUSB_MSC_STORAGE_MOUNT_APP);

    s_depth = 0;
    strncpy(s_path, "/udisk", sizeof(s_path) - 1);
    s_path[sizeof(s_path) - 1] = '\0';

    file_rows_show(true);
    file_refresh();
}

bool ui_file_key(ui_key_t key)
{
    switch (key) {
    case UI_KEY_UP:
        file_move(-1);
        break;
    case UI_KEY_DOWN:
        file_move(+1);
        break;
    case UI_KEY_OK:
        file_open();
        break;
    case UI_KEY_BACK:
        file_go_up();
        break;
    default:
        break;
    }
    return true;
}
