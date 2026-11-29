/**
 * @file lrc.c
 * @brief LRC 歌词解析实现
 *
 * 支持：
 *   [mm:ss] [mm:ss.xx] [mm:ss.xxx] [mm:ss:xx]
 *   一行多个时间戳：[00:12.34][00:15.67]同一句
 *   [offset:+500] 时间偏移
 *   [ti:] [ar:] [al:] [by:] 等元数据自动跳过
 */

#include "mp3.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"

static const char *TAG = "LRC";

/* -------------------------------------------------------------------------- */
/* 解析工具                                                                   */
/* -------------------------------------------------------------------------- */

// 解析一个 [mm:ss.xx] 时间戳；成功返回毫秒，失败返回 UINT32_MAX
static uint32_t lrc_parse_stamp(const char *s, const char **end)
{
    if (s == NULL || *s != '[') {
        return UINT32_MAX;
    }

    const char *p = s + 1;
    char *ep = NULL;

    long minute = strtol(p, &ep, 10);
    if (ep == p || *ep != ':') {
        return UINT32_MAX;
    }

    p = ep + 1;
    long second = strtol(p, &ep, 10);
    if (ep == p) {
        return UINT32_MAX;
    }
    p = ep;

    long ms = 0;
    if (*p == '.' || *p == ':') {
        p++;
        int digits = 0;
        long frac = 0;
        while (isdigit((unsigned char)*p) && digits < 3) {
            frac = frac * 10 + (*p - '0');
            p++;
            digits++;
        }
        if (digits == 1) {
            frac *= 100;
        } else if (digits == 2) {
            frac *= 10;
        }
        ms = frac;
    }

    if (*p != ']') {
        return UINT32_MAX;
    }

    *end = p + 1;
    return (uint32_t)((minute * 60 + second) * 1000 + ms);
}

// 安全截断 UTF-8 字符串，避免把多字节字符切成半个
static void lrc_copy_text(char *dst, size_t dst_len, const char *src)
{
    size_t n = strlen(src);
    if (n >= dst_len) {
        n = dst_len - 1;
        // 回退到 UTF-8 字符起始字节
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

// 去掉行首空白
static char *lrc_skip_spaces(char *p)
{
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    return p;
}

// 去掉行尾 \r \n
static void lrc_strip_eol(char *p)
{
    size_t n = strlen(p);
    while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == '\n')) {
        p[--n] = '\0';
    }
}

static int lrc_cmp_time(const void *a, const void *b)
{
    const lrc_line_t *x = (const lrc_line_t *)a;
    const lrc_line_t *y = (const lrc_line_t *)b;
    if (x->time_ms < y->time_ms) return -1;
    if (x->time_ms > y->time_ms) return 1;
    return 0;
}

static void lrc_add_line(lrc_t *lrc, uint32_t time_ms, const char *text)
{
    if (lrc->count >= LRC_MAX_LINES) {
        return;
    }
    lrc->lines[lrc->count].time_ms = time_ms;
    lrc_copy_text(lrc->lines[lrc->count].text, LRC_TEXT_MAX, text);
    lrc->count++;
}

// 把 xxx.mp3 替换成 xxx.lrc；没有扩展名则直接追加
static void lrc_make_path(const char *mp3_path, char *out, size_t out_len,
                          const char *ext)
{
    snprintf(out, out_len, "%s", mp3_path);

    char *dot = strrchr(out, '.');
    char *slash = strrchr(out, '/');
    if (dot != NULL && (slash == NULL || dot > slash)) {
        snprintf(dot, out_len - (size_t)(dot - out), "%s", ext);
    } else {
        strlcat(out, ext, out_len);
    }
}

/* -------------------------------------------------------------------------- */
/* 对外接口                                                                   */
/* -------------------------------------------------------------------------- */

esp_err_t lrc_load_for_mp3(const char *mp3_path, lrc_t *lrc)
{
    if (mp3_path == NULL || lrc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(lrc, 0, sizeof(*lrc));

    char path[320];
    FILE *f = NULL;

    lrc_make_path(mp3_path, path, sizeof(path), ".lrc");
    f = fopen(path, "rb");
    if (f == NULL) {
        lrc_make_path(mp3_path, path, sizeof(path), ".LRC");
        f = fopen(path, "rb");
    }
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;   // 没有配套歌词，忽略
    }

    lrc->lines = malloc(LRC_MAX_LINES * sizeof(lrc_line_t));
    if (lrc->lines == NULL) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }

    char buf[512];
    bool first_line = true;

    while (fgets(buf, sizeof(buf), f) != NULL) {
        char *p = buf;

        // UTF-8 BOM
        if (first_line) {
            if ((unsigned char)p[0] == 0xEF &&
                (unsigned char)p[1] == 0xBB &&
                (unsigned char)p[2] == 0xBF) {
                p += 3;
            }
            first_line = false;
        }

        lrc_strip_eol(p);
        p = lrc_skip_spaces(p);
        if (*p == '\0') {
            continue;
        }

        // [offset:+500]
        if (strncasecmp(p, "[offset:", 8) == 0) {
            lrc->offset_ms = atoi(p + 8);
            continue;
        }

        // [ti:] [ar:] [al:] [by:] 等元数据：不是数字开头的时间戳
        if (p[0] == '[' && !isdigit((unsigned char)p[1])) {
            continue;
        }

        // 一行可能有多个时间戳
        uint32_t stamps[16];
        int stamp_count = 0;
        const char *q = p;

        while (*q == '[' && stamp_count < 16) {
            const char *end = NULL;
            uint32_t t = lrc_parse_stamp(q, &end);
            if (t == UINT32_MAX) {
                break;
            }
            stamps[stamp_count++] = t;
            q = end;
        }

        if (stamp_count == 0) {
            continue;
        }

        const char *text = q;
        for (int i = 0; i < stamp_count; i++) {
            lrc_add_line(lrc, stamps[i], text);
        }
    }

    fclose(f);

    if (lrc->count == 0) {
        lrc_free(lrc);
        return ESP_ERR_NOT_FOUND;
    }

    // 应用 offset 并排序
    if (lrc->offset_ms != 0) {
        for (int i = 0; i < lrc->count; i++) {
            int64_t t = (int64_t)lrc->lines[i].time_ms + lrc->offset_ms;
            lrc->lines[i].time_ms = (t < 0) ? 0 : (uint32_t)t;
        }
    }
    qsort(lrc->lines, lrc->count, sizeof(lrc_line_t), lrc_cmp_time);

    ESP_LOGI(TAG, "已加载歌词: %s，%d 行，offset=%d ms",
             path, lrc->count, lrc->offset_ms);
    return ESP_OK;
}

void lrc_free(lrc_t *lrc)
{
    if (lrc == NULL) {
        return;
    }
    if (lrc->lines != NULL) {
        free(lrc->lines);
    }
    memset(lrc, 0, sizeof(*lrc));
}

int lrc_find_index(const lrc_t *lrc, uint32_t pos_ms, int hint)
{
    if (lrc == NULL || lrc->count <= 0) {
        return -1;
    }

    int idx = (hint >= 0 && hint < lrc->count) ? hint : 0;

    while (idx + 1 < lrc->count && lrc->lines[idx + 1].time_ms <= pos_ms) {
        idx++;
    }
    while (idx > 0 && lrc->lines[idx].time_ms > pos_ms) {
        idx--;
    }
    return idx;
}
