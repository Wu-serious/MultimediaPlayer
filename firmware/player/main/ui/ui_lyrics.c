#include "ui_lyrics.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sd_store.h"
#include "esp_attr.h"

/* 典型歌曲歌词 40~80 行，留一倍余量 */
#define LYRIC_MAX_LINES   160
#define LYRIC_TAG_MAX     8      /* 一行最多同时挂几个时间标签 */
#define LYRIC_LINE_BUF    1024   /* 读取单行缓冲（多时间标签 + 长文本） */

typedef struct {
    int32_t t_ms;
    char    text[UI_LYRIC_TEXT_MAX];
} lyric_line_t;

static EXT_RAM_BSS_ATTR lyric_line_t s_lines[LYRIC_MAX_LINES];   /* 16KB，放 PSRAM 省内部 RAM */
static int          s_count = 0;
static char         s_meta_title[64]  = "";
static char         s_meta_artist[64] = "";

void ui_lyrics_reset(void)
{
    s_count = 0;
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';
}

int ui_lyrics_count(void)
{
    return s_count;
}

const char *ui_lyrics_line(int idx)
{
    if (idx < 0 || idx >= s_count) {
        return NULL;
    }
    return s_lines[idx].text;
}

const char *ui_lyrics_title(void)
{
    return s_meta_title;
}

const char *ui_lyrics_artist(void)
{
    return s_meta_artist;
}

/* 合法 UTF-8 校验（拒绝过长编码、代理区与超范围码点） */
static bool utf8_valid(const unsigned char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        int need;
        unsigned char lo = 0x80, hi = 0xBF;
        if (c >= 0xC2 && c <= 0xDF) {
            need = 1;
        } else if (c == 0xE0) {
            need = 2; lo = 0xA0;
        } else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) {
            need = 2;
        } else if (c == 0xED) {
            need = 2; hi = 0x9F;
        } else if (c == 0xF0) {
            need = 3; lo = 0x90;
        } else if (c >= 0xF1 && c <= 0xF3) {
            need = 3;
        } else if (c == 0xF4) {
            need = 3; hi = 0x8F;
        } else {
            return false;
        }
        if (i + (size_t)need >= len) {
            return false;
        }
        if (s[i + 1] < lo || s[i + 1] > hi) {
            return false;
        }
        for (int k = 2; k <= need; k++) {
            if (s[i + k] < 0x80 || s[i + k] > 0xBF) {
                return false;
            }
        }
        i += (size_t)need + 1;
    }
    return true;
}

/* 按 UTF-8 字符边界安全截断拷贝 */
static void copy_utf8(char *dst, size_t dst_sz, const char *src)
{
    size_t len = strlen(src);
    if (len >= dst_sz) {
        len = dst_sz - 1;
        /* len 位置可能是多字节字符的中间字节，回退到字符起始处 */
        while (len > 0 && (((unsigned char)src[len] & 0xC0) == 0x80)) {
            len--;
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* 解析时间标签 [mm:ss.xx] / [mm:ss:xx] / [mm:ss]；非时间标签返回 false */
static bool parse_time_tag(const char *tag, int32_t *out_ms)
{
    const char *p = tag;
    if (!isdigit((unsigned char)*p)) {
        return false;
    }
    long min = 0;
    int mdig = 0;
    while (isdigit((unsigned char)*p) && mdig < 4) {
        min = min * 10 + (*p - '0');
        p++;
        mdig++;
    }
    if (*p != ':' || mdig == 0) {
        return false;
    }
    p++;
    int sec = 0;
    int sdig = 0;
    while (isdigit((unsigned char)*p) && sdig < 2) {
        sec = sec * 10 + (*p - '0');
        p++;
        sdig++;
    }
    if (sdig == 0 || sec >= 60) {
        return false;
    }
    int frac_ms = 0;
    if (*p == '.' || *p == ':') {
        p++;
        int fdig = 0;
        int val = 0;
        while (isdigit((unsigned char)*p)) {
            if (fdig < 3) {
                val = val * 10 + (*p - '0');
            }
            fdig++;
            p++;
        }
        if (fdig == 0) {
            return false;
        }
        if (fdig == 1) {
            val *= 100;
        } else if (fdig == 2) {
            val *= 10;
        }
        frac_ms = val;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '\0') {
        return false;
    }
    *out_ms = (int32_t)((min * 60 + sec) * 1000 + frac_ms);
    return true;
}

static ui_lyrics_status_t parse_lrc_at(char *path, size_t path_cap, const char *base_only);

static ui_lyrics_status_t parse_lrc_at(char *path, size_t path_cap, const char *base_only)
{
    (void)base_only;
    size_t base_len = strlen(path);
    (void)base_len; (void)path_cap;
    FILE *fp = fopen(path, "rb");
    if (!fp && base_only) {
        snprintf(path, SD_STORE_PATH_LEN + 8, "%s.LRC", base_only);
        fp = fopen(path, "rb");
    }
    if (!fp) {
        return UI_LYRICS_NONE;
    }

    bool bad_enc = false;
    bool first = true;
    int offset_ms = 0;
    char buf[LYRIC_LINE_BUF];

    while (fgets(buf, sizeof(buf), fp)) {
        char *line = buf;
        if (first) {
            first = false;
            const unsigned char *u = (const unsigned char *)line;
            if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
                line += 3;   /* UTF-8 BOM */
            }
        }
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0) {
            continue;
        }
        if (!utf8_valid((const unsigned char *)line, len)) {
            bad_enc = true;
            break;
        }

        /* 行首连续时间标签（顺手识别 [offset:]；[ti:]/[ar:] 等直接跳过该行） */
        int32_t times[LYRIC_TAG_MAX];
        int nt = 0;
        char *p = line;
        while (*p == '[') {
            char *close = strchr(p + 1, ']');
            if (!close) {
                break;
            }
            size_t tlen = (size_t)(close - (p + 1));
            if (tlen >= 48) {
                break;
            }
            char tag[48];
            memcpy(tag, p + 1, tlen);
            tag[tlen] = '\0';

            if (strncasecmp(tag, "offset:", 7) == 0) {
                offset_ms = atoi(tag + 7);
            } else if (strncasecmp(tag, "ti:", 3) == 0 || strncasecmp(tag, "ar:", 3) == 0) {
                /* 歌名/歌手元数据标签：记录后继续看本行还有没有时间标签 */
                bool is_title = (strncasecmp(tag, "ti:", 3) == 0);
                char *v = tag + 3;
                while (*v == ' ' || *v == '\t') {
                    v++;
                }
                char *ve = v + strlen(v);
                while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) {
                    *--ve = '\0';
                }
                if (*v) {
                    copy_utf8(is_title ? s_meta_title : s_meta_artist,
                              sizeof(s_meta_title), v);
                }
            } else {
                int32_t t = 0;
                if (parse_time_tag(tag, &t)) {
                    if (nt < LYRIC_TAG_MAX) {
                        times[nt++] = t;
                    }
                } else {
                    break;   /* 其他元数据标签，本行不是歌词 */
                }
            }
            p = close + 1;
        }
        if (nt == 0) {
            continue;
        }

        while (*p == ' ' || *p == '\t') {
            p++;
        }
        char *end = p + strlen(p);
        while (end > p && (end[-1] == ' ' || end[-1] == '\t')) {
            *--end = '\0';
        }
        if (*p == '\0') {
            continue;   /* 只有时间没有文字：按空行跳过，不打断上一行 */
        }

        for (int k = 0; k < nt && s_count < LYRIC_MAX_LINES; k++) {
            s_lines[s_count].t_ms = times[k];
            copy_utf8(s_lines[s_count].text, sizeof(s_lines[s_count].text), p);
            s_count++;
        }
    }
    fclose(fp);

    if (bad_enc) {
        s_count = 0;
        s_meta_title[0] = '\0';
        s_meta_artist[0] = '\0';
        printf("[LYRIC] %s is not valid UTF-8\r\n", path);
        return UI_LYRICS_BAD_ENC;
    }
    if (s_count == 0) {
        return UI_LYRICS_EMPTY;
    }

    /* 应用全局 offset（正值提前显示）并钳到 0 以上 */
    for (int i = 0; i < s_count; i++) {
        int32_t t = s_lines[i].t_ms - offset_ms;
        s_lines[i].t_ms = (t < 0) ? 0 : t;
    }
    /* 按时间升序插入排序（多标签行可能乱序） */
    for (int i = 1; i < s_count; i++) {
        lyric_line_t tmp = s_lines[i];
        int j = i - 1;
        while (j >= 0 && s_lines[j].t_ms > tmp.t_ms) {
            s_lines[j + 1] = s_lines[j];
            j--;
        }
        s_lines[j + 1] = tmp;
    }

    printf("[LYRIC] loaded %s: %d lines offset=%dms t0=%d t_last=%d\r\n",
           path, s_count, offset_ms, (int)s_lines[0].t_ms,
           (int)s_lines[s_count - 1].t_ms);
    return UI_LYRICS_OK;
}

ui_lyrics_status_t ui_lyrics_load_lrc_path(const char *lrc_path_in)
{
    s_count = 0;
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';
    if (!lrc_path_in || !*lrc_path_in) return UI_LYRICS_NONE;
    char path[SD_STORE_PATH_LEN + 8];
    snprintf(path, sizeof(path), "%s", lrc_path_in);
    return parse_lrc_at(path, sizeof(path), NULL);
}

ui_lyrics_status_t ui_lyrics_load_for_mp3(const char *mp3_name)
{
    s_count = 0;
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';
    if (!mp3_name || !*mp3_name) return UI_LYRICS_NONE;
    char path[SD_STORE_PATH_LEN + 8];
    snprintf(path, sizeof(path), "%s", mp3_name);
    char *slash = strrchr(path, '/');
    char *dot = strrchr(path, '.');
    if (dot && (!slash || dot > slash)) *dot = '\0';
    char base_only[SD_STORE_PATH_LEN + 8];
    snprintf(base_only, sizeof(base_only), "%.*s.lrc", (int)(sizeof(base_only) - 5), path);
    return parse_lrc_at(base_only, sizeof(base_only), base_only);
}

int ui_lyrics_index_at(int pos_ms)
{
    int lo = 0, hi = s_count - 1, ans = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (s_lines[mid].t_ms <= pos_ms) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans;
}

