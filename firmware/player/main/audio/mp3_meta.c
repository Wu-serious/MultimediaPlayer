#include "mp3_meta.h"

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define META_FRAME_MAX_READ  512     /* 单个文本帧最多读这么多字节 */
#define META_MAX_FRAMES      128     /* 防止坏标签死循环 */
#define META_TAG_MAX_BYTES   (32u * 1024u * 1024u)  /* 标签区上限（含专辑图时可到几 MB） */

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

/* 常见下载器/系统写入的占位垃圾标签，不当歌词歌名显示 */
static bool junk_value(const char *s)
{
    static const char *const junk[] = {
        "kuwo", "unknown", "unknown artist", "unknown title",
        "various artists", "unknown_artist", "未知", "未知歌手", "未知曲目",
    };
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
        if (strcasecmp(s, junk[i]) == 0) {
            return true;
        }
    }
    return false;
}

/* 拒绝双重乱码：原 GBK 中文标题被当作 Latin-1 再编码成 UTF-16/UTF-8 时，
 * 会出现连续多个 U+0080~U+00FF 字符（如 "Õ¾³¤ËØ²Ä"）；正常欧美标题不会连续出现 */
static bool looks_mojibake_latin1(const char *s)
{
    const unsigned char *q = (const unsigned char *)s;
    int run = 0, latin1 = 0, visible = 0;
    while (*q) {
        uint32_t cp = 0;
        int len = 1;
        if (*q < 0x80) {
            cp = *q;
        } else if ((*q & 0xE0) == 0xC0 && q[1]) {
            cp = ((uint32_t)(q[0] & 0x1F) << 6) | (uint32_t)(q[1] & 0x3F);
            len = 2;
        } else if ((*q & 0xF0) == 0xE0 && q[1] && q[2]) {
            cp = ((uint32_t)(q[0] & 0x0F) << 12) | ((uint32_t)(q[1] & 0x3F) << 6) |
                 (uint32_t)(q[2] & 0x3F);
            len = 3;
        } else if ((*q & 0xF8) == 0xF0 && q[1] && q[2] && q[3]) {
            cp = ((uint32_t)(q[0] & 0x07) << 18) | ((uint32_t)(q[1] & 0x3F) << 12) |
                 ((uint32_t)(q[2] & 0x3F) << 6) | (uint32_t)(q[3] & 0x3F);
            len = 4;
        } else {
            cp = *q;
        }
        if (cp >= 0x80 && cp <= 0xFF) {
            latin1++;
            run++;
            if (run >= 4) return true;
        } else if (cp > 0x20) {
            run = 0;
            visible++;
        }
        q += len;
    }
    return latin1 >= 4 && latin1 * 2 >= visible;
}

static void utf8_put(char *out, size_t out_sz, size_t *pos, uint32_t cp)
{
    if (cp < 0x80) {
        if (*pos + 1 < out_sz) {
            out[(*pos)++] = (char)cp;
        }
    } else if (cp < 0x800) {
        if (*pos + 2 < out_sz) {
            out[(*pos)++] = (char)(0xC0 | (cp >> 6));
            out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp < 0x10000) {
        if (*pos + 3 < out_sz) {
            out[(*pos)++] = (char)(0xE0 | (cp >> 12));
            out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
        }
    } else if (cp <= 0x10FFFF) {
        if (*pos + 4 < out_sz) {
            out[(*pos)++] = (char)(0xF0 | (cp >> 18));
            out[(*pos)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[(*pos)++] = (char)(0x80 | (cp & 0x3F));
        }
    }
}

/* 解一个文本帧 body（首字节为编码）→ out（UTF-8，已去首尾空白）。失败返回 false */
static bool decode_frame_text(const uint8_t *body, size_t len, char *out, size_t out_sz)
{
    if (len < 1 || out_sz < 2) {
        return false;
    }
    uint8_t enc = body[0];
    const uint8_t *p = body + 1;
    size_t n = len - 1;
    char tmp[256];
    size_t tp = 0;

    if (enc == 0) {
        /* ISO-8859-1：中文文件常把 GBK 误标成 0，出现高位字节就不信这个帧 */
        for (size_t i = 0; i < n && p[i] != 0; i++) {
            if (p[i] >= 0x80 || p[i] < 0x20) {
                return false;
            }
            if (tp + 1 < sizeof(tmp)) {
                tmp[tp++] = (char)p[i];
            }
        }
    } else if (enc == 3) {
        /* UTF-8：必须通过校验，否则说明是误标的 GBK 等 */
        for (size_t i = 0; i < n && p[i] != 0; i++) {
            if (tp + 1 < sizeof(tmp)) {
                tmp[tp++] = (char)p[i];
            }
        }
        if (tp > 0 && !utf8_valid((const unsigned char *)tmp, tp)) {
            return false;
        }
    } else if (enc == 1 || enc == 2) {
        bool le = false;
        size_t i = 0;
        if (enc == 1) {
            if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
                le = true;
                i = 2;
            } else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
                le = false;
                i = 2;
            } else {
                return false;   /* 无 BOM 不猜字节序 */
            }
        }
        while (i + 1 < n) {
            uint32_t u = le ? (uint32_t)(p[i] | ((uint32_t)p[i + 1] << 8))
                            : (uint32_t)(((uint32_t)p[i] << 8) | p[i + 1]);
            i += 2;
            if (u == 0) {
                break;
            }
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < n) {
                uint32_t lo = le ? (uint32_t)(p[i] | ((uint32_t)p[i + 1] << 8))
                                 : (uint32_t)(((uint32_t)p[i] << 8) | p[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    i += 2;
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                }
            }
            if (u < 0x20) {
                continue;
            }
            utf8_put(tmp, sizeof(tmp), &tp, u);
        }
    } else {
        return false;
    }
    tmp[tp] = '\0';

    char *s = tmp;
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    size_t sl = strlen(s);
    while (sl > 0 && (s[sl - 1] == ' ' || s[sl - 1] == '\t'
                      || s[sl - 1] == '\r' || s[sl - 1] == '\n')) {
        s[--sl] = '\0';
    }
    if (sl == 0 || junk_value(s) || looks_mojibake_latin1(s)) {
        return false;
    }
    if (sl >= out_sz) {
        sl = out_sz - 1;
        while (sl > 0 && (((unsigned char)s[sl] & 0xC0) == 0x80)) {
            sl--;
        }
    }
    memcpy(out, s, sl);
    out[sl] = '\0';
    return true;
}

static size_t syncsafe32(const uint8_t *b)
{
    return ((size_t)(b[0] & 0x7F) << 21) | ((size_t)(b[1] & 0x7F) << 14)
           | ((size_t)(b[2] & 0x7F) << 7) | (size_t)(b[3] & 0x7F);
}

static void parse_id3v2(FILE *fp, const uint8_t hdr[10], mp3_meta_t *out)
{
    int ver = hdr[3];
    if (ver != 2 && ver != 3 && ver != 4) {
        return;   /* 只认 ID3v2.2 / v2.3 / v2.4 */
    }
    uint8_t flags = hdr[5];
    size_t tag_size = syncsafe32(hdr + 6);
    if (tag_size < 6 || tag_size > META_TAG_MAX_BYTES) {
        return;
    }
    long pos = 10;
    long limit = 10 + (long)tag_size;

    /* 扩展头（TAG_ALTER_FLAG 0x40）：跳过，不解析里面的内容 */
    if (flags & 0x40) {
        uint8_t eb[4];
        if (fseek(fp, pos, SEEK_SET) != 0 || fread(eb, 1, 4, fp) != 4) {
            return;
        }
        if (ver == 3) {
            size_t esz = ((size_t)eb[0] << 24) | ((size_t)eb[1] << 16)
                         | ((size_t)eb[2] << 8) | eb[3];
            pos += 4 + (long)esz;
        } else if (ver == 4) {
            size_t esz = syncsafe32(eb);   /* v2.4 扩展头长度含自身 */
            pos += (esz >= 4) ? (long)esz : 4;
        }
    }

    for (int fi = 0; fi < META_MAX_FRAMES && pos + 6 < limit; fi++) {
        uint8_t fh[10];
        size_t hlen = (ver == 2) ? 6 : 10;
        if (fseek(fp, pos, SEEK_SET) != 0 || fread(fh, 1, hlen, fp) != hlen) {
            break;
        }
        char id[5] = {0};
        size_t fsz;
        if (ver == 2) {
            memcpy(id, fh, 3);
            fsz = ((size_t)fh[3] << 16) | ((size_t)fh[4] << 8) | fh[5];
        } else {
            memcpy(id, fh, 4);
            if (ver == 4) {
                fsz = syncsafe32(fh + 4);
            } else {
                fsz = ((size_t)fh[4] << 24) | ((size_t)fh[5] << 16)
                      | ((size_t)fh[6] << 8) | fh[7];
            }
        }
        if (id[0] == '\0') {
            break;
        }
        bool id_ok = true;
        for (int k = 0; id[k]; k++) {
            if (!isalnum((unsigned char)id[k])) {
                id_ok = false;
                break;
            }
        }
        if (!id_ok) {
            break;   /* 已到填充/尾部数据 */
        }
        long body_pos = pos + (long)hlen;
        if (fsz == 0) {
            pos = body_pos;
            continue;
        }
        if (body_pos + (long)fsz > limit + 16) {
            break;
        }

        bool is_title = (strcmp(id, "TIT2") == 0 || strcmp(id, "TT2") == 0);
        bool is_artist = (strcmp(id, "TPE1") == 0 || strcmp(id, "TP1") == 0);
        if ((is_title && out->title[0] == '\0') || (is_artist && out->artist[0] == '\0')) {
            uint8_t body[META_FRAME_MAX_READ];
            size_t want = (fsz < sizeof(body)) ? fsz : sizeof(body);
            if (fseek(fp, body_pos, SEEK_SET) == 0 && fread(body, 1, want, fp) == want) {
                char text[MP3_META_TEXT_MAX];
                if (decode_frame_text(body, want, text, sizeof(text))) {
                    if (is_title) {
                        snprintf(out->title, sizeof(out->title), "%s", text);
                    } else {
                        snprintf(out->artist, sizeof(out->artist), "%s", text);
                    }
                }
            }
        }
        pos = body_pos + (long)fsz;
        if (out->title[0] && out->artist[0]) {
            break;
        }
    }

    /* 少数下载器把歌名和歌手填成同一个值，这时不显示歌手 */
    if (out->title[0] && out->artist[0] && strcasecmp(out->title, out->artist) == 0) {
        out->artist[0] = '\0';
    }
}

/* ID3v1（文件末尾 128 字节）：只接受纯 ASCII，中文 GBK 尾标签丢弃 */
static void parse_id3v1(FILE *fp, mp3_meta_t *out)
{
    if (fseek(fp, 0, SEEK_END) != 0) {
        return;
    }
    long fsize = ftell(fp);
    if (fsize < 128) {
        return;
    }
    uint8_t tag[128];
    if (fseek(fp, fsize - 128, SEEK_SET) != 0 || fread(tag, 1, 128, fp) != 128) {
        return;
    }
    if (memcmp(tag, "TAG", 3) != 0) {
        return;
    }
    static const struct {
        int off;
        int len;
        size_t dst_off;
    } fields[2] = {
        { 3, 30, offsetof(mp3_meta_t, title) },
        { 33, 30, offsetof(mp3_meta_t, artist) },
    };
    for (int f = 0; f < 2; f++) {
        char *dst = (char *)out + fields[f].dst_off;
        if (dst[0] != '\0') {
            continue;
        }
        const uint8_t *src = tag + fields[f].off;
        int len = fields[f].len;
        while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == '\0')) {
            len--;
        }
        char tmp[32];
        bool ascii_ok = true;
        for (int i = 0; i < len; i++) {
            if (src[i] < 0x20 || src[i] >= 0x7F) {
                ascii_ok = false;
                break;
            }
            tmp[i] = (char)src[i];
        }
        if (!ascii_ok || len <= 0) {
            continue;
        }
        tmp[len] = '\0';
        while (len > 0 && tmp[len - 1] == ' ') {
            tmp[--len] = '\0';
        }
        if (len > 0 && !junk_value(tmp)) {
            snprintf(dst, MP3_META_TEXT_MAX, "%s", tmp);
        }
    }
}

bool mp3_meta_read(const char *file_path, mp3_meta_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!file_path || !*file_path) {
        return false;
    }
    FILE *fp = fopen(file_path, "rb");
    if (!fp) {
        return false;
    }
    uint8_t hdr[10];
    if (fread(hdr, 1, 10, fp) == 10 && hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3') {
        parse_id3v2(fp, hdr, out);
    }
    parse_id3v1(fp, out);
    fclose(fp);
    return out->title[0] != '\0' || out->artist[0] != '\0';
}
