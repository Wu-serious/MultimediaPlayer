#include "reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_timer.h"
#include "esp_attr.h"
#include "nvs.h"
#include "lvgl.h"
#include "ui_fonts.h"
#include "sd_store.h"

/* 阅读页正文标签几何（与 ui.c 的阅读页一致）：
 *   pos (52,126)，size 696x276，字体 16px，行距 11
 * 分页只记录每页起始的字节偏移，翻页时再按同样规则重现该页文本。 */
#define RD_TEXT_W      696
#define RD_TEXT_H      276
#define RD_LINE_SPACE  11
#define RD_SAFE_W      (RD_TEXT_W - 2)   /* 留 2px 余量，避免 LVGL 渲染时再折一次行 */
#define RD_PAGE_BUF    6144              /* 单页文本上限（含换行） */

#define BM_NVS_NS      "reader"
#define BM_KEY_BOOK    "book"
#define BM_KEY_PAGE    "page"
#define BM_DEBOUNCE_US 600000            /* 翻页后 0.6s 无新操作即落盘 */

typedef struct {
    char     title[BOOK_NAME_MAX];   /* 章节标题（UTF-8 截断） */
    uint32_t off;                    /* 章节标题行的文件偏移 */
    int      page;                   /* 章节所在页 */
} chapter_t;

static struct {
    bool      opened;
    FILE     *fp;
    uint32_t  size;
    char      name[BOOK_NAME_MAX];
    char      title[BOOK_NAME_MAX];
    uint32_t *page_off;              /* n_pages+1 项：每页起始偏移 + 文件末尾 */
    int       n_pages;
    int       page;
    int       max_w;
    int       max_lines;
    int       line_h;
    int       line_space;
    bool      ascii_w_ready;
    int16_t   ascii_w[128];
    bool      bm_dirty;
    int64_t   bm_ms;
} s;

static chapter_t s_chapters[BOOK_MAX_CHAPTERS];
static int       s_chapter_count = 0;
static EXT_RAM_BSS_ATTR char      s_page_buf[RD_PAGE_BUF];

/* ============================================================
 *  UTF-8 流读取
 * ============================================================ */
typedef struct {
    FILE    *fp;
    uint32_t pos;         /* 已消耗字节数（= 下一字节的文件偏移） */
    uint8_t  buf[2048];
    int      len;
    int      idx;
} u8_stream_t;

static int u8_getb(u8_stream_t *st)
{
    if (st->idx >= st->len) {
        st->len = (int)fread(st->buf, 1, sizeof(st->buf), st->fp);
        st->idx = 0;
        if (st->len <= 0) {
            return -1;
        }
    }
    st->pos++;
    return st->buf[st->idx++];
}

/* 读一个 UTF-8 字符：返回码点（非法字节/截断返回 U+FFFD），EOF 返回 -1 */
static int32_t u8_next(u8_stream_t *st, uint32_t *off, int *nbytes)
{
    uint32_t start = st->pos;
    int b0 = u8_getb(st);
    if (b0 < 0) {
        return -1;
    }
    int need = 0;
    uint32_t cp = 0;
    if (b0 < 0x80) {
        cp = (uint32_t)b0;
    } else if ((b0 & 0xE0) == 0xC0) {
        cp = (uint32_t)(b0 & 0x1F);
        need = 1;
    } else if ((b0 & 0xF0) == 0xE0) {
        cp = (uint32_t)(b0 & 0x0F);
        need = 2;
    } else if ((b0 & 0xF8) == 0xF0) {
        cp = (uint32_t)(b0 & 0x07);
        need = 3;
    } else {
        *off = start;
        *nbytes = 1;
        return 0xFFFD;
    }
    for (int i = 0; i < need; i++) {
        int b = u8_getb(st);
        if (b < 0 || (b & 0xC0) != 0x80) {
            *off = start;
            *nbytes = (int)(st->pos - start);
            return 0xFFFD;
        }
        cp = (cp << 6) | (uint32_t)(b & 0x3F);
    }
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        cp = 0xFFFD;
    }
    *off = start;
    *nbytes = need + 1;
    return (int32_t)cp;
}

static int utf8_enc(uint32_t cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ============================================================
 *  字宽测量：ASCII 用字体真实 advance（打开时缓存），全角/其它按 16px
 * ============================================================ */
static void metrics_prepare(void)
{
    lv_font_t *font = ui_font_cn16();
    s.line_h = (font && font->line_height > 0) ? (int)font->line_height : 20;
    s.line_space = RD_LINE_SPACE;
    s.max_w = RD_SAFE_W;
    s.max_lines = (RD_TEXT_H + s.line_space) / (s.line_h + s.line_space);
    if (s.max_lines < 1) {
        s.max_lines = 1;
    }
    if (!s.ascii_w_ready && font) {
        for (int c = 0; c < 128; c++) {
            int w = (int)lv_font_get_glyph_width(font, (uint32_t)c, 0);
            s.ascii_w[c] = (int16_t)((w > 0) ? w : 8);
        }
        s.ascii_w_ready = true;
    }
}

static int cp_width(uint32_t cp)
{
    if (cp < 128) {
        return s.ascii_w[cp] > 0 ? s.ascii_w[cp] : 8;
    }
    return 16;   /* Noto Sans SC 全角汉字/标点统一 16px 级 */
}

/* ============================================================
 *  章节识别
 * ============================================================ */
static bool is_chapter_prefix_word(const char *s, int len)
{
    static const char *const k_words[] = {
        "序章", "楔子", "引子", "序言", "前言", "尾声", "后记", "番外", "终章", "后序",
    };
    for (size_t i = 0; i < sizeof(k_words) / sizeof(k_words[0]); i++) {
        size_t wl = strlen(k_words[i]);
        if ((size_t)len >= wl && memcmp(s, k_words[i], wl) == 0) {
            return true;
        }
    }
    return false;
}

/* 字节串查找（newlib 的 memmem 需要 _GNU_SOURCE，这里自己实现避免平台差异） */
static bool find_bytes(const char *hay, int hay_len, const char *needle, int n_len)
{
    if (n_len <= 0 || hay_len < n_len) {
        return false;
    }
    for (int i = 0; i + n_len <= hay_len; i++) {
        if (memcmp(hay + i, needle, (size_t)n_len) == 0) {
            return true;
        }
    }
    return false;
}

static void check_chapter(const char *line, int len, uint32_t off)
{
    /* 去前导/尾部空白（含全角空格 E3 80 80） */
    int b = 0;
    int e = len;
    while (b < e) {
        if (line[b] == ' ' || line[b] == '\t') {
            b++;
        } else if ((unsigned char)line[b] == 0xE3 && b + 2 < e
                   && (unsigned char)line[b + 1] == 0x80 && (unsigned char)line[b + 2] == 0x80) {
            b += 3;
        } else {
            break;
        }
    }
    while (e > b && (line[e - 1] == ' ' || line[e - 1] == '\t')) {
        e--;
    }
    int l = e - b;
    if (l < 4 || l > 48) {
        return;   /* 太短或太长都不当章节标题 */
    }
    const char *p = line + b;
    /* 标题行一般不含句读 */
    static const char *const k_stops[] = { "。", "，", "；", "？", "！", ",", ";", "?", "!" };
    for (size_t i = 0; i < sizeof(k_stops) / sizeof(k_stops[0]); i++) {
        if (find_bytes(p, l, k_stops[i], (int)strlen(k_stops[i]))) {
            return;
        }
    }
    bool hit = is_chapter_prefix_word(p, l);
    if (!hit && l >= 6 && memcmp(p, "第", 3) == 0) {
        /* 「第…章/回/卷/节/部/篇/集/话」：只要标题里含这些字之一 */
        static const char *const k_units[] = { "章", "回", "卷", "节", "部", "篇", "集", "话" };
        for (size_t i = 0; i < sizeof(k_units) / sizeof(k_units[0]); i++) {
            if (find_bytes(p, l, k_units[i], (int)strlen(k_units[i]))) {
                hit = true;
                break;
            }
        }
    }
    if (!hit) {
        return;
    }
    if (s_chapter_count >= BOOK_MAX_CHAPTERS) {
        return;
    }
    chapter_t *ch = &s_chapters[s_chapter_count];
    /* 按 UTF-8 边界安全截断到 BOOK_CHAPTER_MAX-1 */
    int copy = l;
    if (copy > BOOK_CHAPTER_MAX - 1) {
        copy = BOOK_CHAPTER_MAX - 1;
        while (copy > 0 && ((unsigned char)p[copy] & 0xC0) == 0x80) {
            copy--;
        }
    }
    memcpy(ch->title, p, (size_t)copy);
    ch->title[copy] = '\0';
    ch->off = off;
    ch->page = 0;
    s_chapter_count++;
}

/* ============================================================
 *  分页
 * ============================================================ */
static bool pager_run(FILE *fp, uint32_t fsz)
{
    s_chapter_count = 0;

    /* 页偏移数组：按文件大小预估（一页最少约 16 字节），不足时动态扩容 */
    int cap = (int)(fsz / 16u) + 64;
    if (cap < 64) {
        cap = 64;
    }
    uint32_t *offs = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(cap + 1));
    if (!offs) {
        return false;
    }
    int page = 0;
    offs[0] = 0;

    u8_stream_t st;
    memset(&st, 0, sizeof(st));
    st.fp = fp;

    char line[96];
    int line_len = 0;
    bool line_has = false;
    uint32_t line_start = 0;
    int line_w = 0;
    int lines = 0;
    bool first = true;

    int32_t cp;
    uint32_t coff;
    int cbytes;
    while ((cp = u8_next(&st, &coff, &cbytes)) >= 0) {
        if (first) {
            first = false;
            if (cp == 0xFEFF) {
                continue;   /* UTF-8 BOM */
            }
        }
        if (cp == '\r') {
            continue;
        }
        if (cp == '\n') {
            if (line_has) {
                check_chapter(line, line_len, line_start);
            }
            line_len = 0;
            line_has = false;
            line_w = 0;
            lines++;
            if (lines >= s.max_lines) {
                page++;
                if (page >= cap) {
                    cap *= 2;
                    uint32_t *no = (uint32_t *)realloc(offs, sizeof(uint32_t) * (size_t)(cap + 1));
                    if (!no) {
                        free(offs);
                        return false;
                    }
                    offs = no;
                }
                offs[page] = st.pos;   /* 新页从换行后的字符开始 */
                lines = 0;
            }
            line_start = st.pos;
            continue;
        }
        if (cp == '\t') {
            cp = ' ';   /* 制表符按单个空格排版 */
        }
        int w = cp_width((uint32_t)cp);
        if (line_has && line_w + w > s.max_w) {
            /* 自动折行 */
            check_chapter(line, line_len, line_start);
            line_len = 0;
            line_has = false;
            line_w = 0;
            lines++;
            if (lines >= s.max_lines) {
                page++;
                if (page >= cap) {
                    cap *= 2;
                    uint32_t *no = (uint32_t *)realloc(offs, sizeof(uint32_t) * (size_t)(cap + 1));
                    if (!no) {
                        free(offs);
                        return false;
                    }
                    offs = no;
                }
                offs[page] = coff;
                lines = 0;
            }
        }
        if (!line_has) {
            line_start = coff;
        }
        line_has = true;
        line_w += w;
        if (line_len < (int)sizeof(line) - 4) {
            line_len += utf8_enc((uint32_t)cp, line + line_len);
        }
    }

    if (line_has) {
        check_chapter(line, line_len, line_start);
    }

    int n_pages;
    if (page > 0 && offs[page] >= fsz) {
        n_pages = page;          /* 末尾空页（文件以换行结束且刚好填满上一页）丢弃 */
    } else {
        n_pages = page + 1;
    }
    offs[n_pages] = fsz;

    s.page_off = offs;
    s.n_pages = n_pages;

    /* 章节所在页：page_off 中最大 <= chapter.off 的页下标 */
    for (int c = 0; c < s_chapter_count; c++) {
        uint32_t off = s_chapters[c].off;
        int lo = 0, hi = n_pages - 1, ans = 0;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (s.page_off[mid] <= off) {
                ans = mid;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        s_chapters[c].page = ans;
    }
    printf("[BOOK] paged %s: %u bytes -> %d pages, %d chapters (max_lines=%d max_w=%d line_h=%d)\r\n",
           s.name, (unsigned)fsz, n_pages, s_chapter_count, s.max_lines, s.max_w, s.line_h);
    return true;
}

/* ============================================================
 *  单页文本重现
 * ============================================================ */
const char *book_page_text(int page)
{
    if (!s.opened || !s.fp || page < 0 || page >= s.n_pages) {
        return "";
    }
    uint32_t start = s.page_off[page];
    uint32_t end = s.page_off[page + 1];
    if (fseek(s.fp, (long)start, SEEK_SET) != 0) {
        return "";
    }
    u8_stream_t st;
    memset(&st, 0, sizeof(st));
    st.fp = s.fp;
    st.pos = start;

    int out = 0;
    int line_w = 0;
    bool line_has = false;
    bool first = true;
    int32_t cp;
    uint32_t coff;
    int cbytes;
    while (st.pos < end && (cp = u8_next(&st, &coff, &cbytes)) >= 0) {
        if (first) {
            first = false;
            if (cp == 0xFEFF) {
                continue;
            }
        }
        if (cp == '\r') {
            continue;
        }
        if (cp == '\n') {
            if (out < RD_PAGE_BUF - 2) {
                s_page_buf[out++] = '\n';
            }
            line_w = 0;
            line_has = false;
            continue;
        }
        if (cp == '\t') {
            cp = ' ';
        }
        int w = cp_width((uint32_t)cp);
        if (line_has && line_w + w > s.max_w) {
            if (out < RD_PAGE_BUF - 2) {
                s_page_buf[out++] = '\n';
            }
            line_w = 0;
            line_has = false;
        }
        char enc[4];
        int n = utf8_enc((uint32_t)cp, enc);
        if (out + n < RD_PAGE_BUF - 1) {
            memcpy(s_page_buf + out, enc, (size_t)n);
            out += n;
        }
        line_has = true;
        line_w += w;
    }
    /* 去掉末尾多余换行 */
    while (out > 0 && s_page_buf[out - 1] == '\n') {
        out--;
    }
    s_page_buf[out] = '\0';
    return s_page_buf;
}

const char *book_page_chapter(int page)
{
    if (!s.opened) {
        return "";
    }
    int ci = book_chapter_index_for_page(page);
    if (ci >= 0) {
        return s_chapters[ci].title;
    }
    return s.title;
}

/* ============================================================
 *  章节查询
 * ============================================================ */
int book_chapter_count(void)
{
    return s.opened ? s_chapter_count : 0;
}

const char *book_chapter_title(int idx)
{
    if (idx < 0 || idx >= s_chapter_count) {
        return "";
    }
    return s_chapters[idx].title;
}

int book_chapter_page(int idx)
{
    if (idx < 0 || idx >= s_chapter_count) {
        return 0;
    }
    return s_chapters[idx].page;
}

int book_chapter_index_for_page(int page)
{
    int ans = -1;
    for (int i = 0; i < s_chapter_count; i++) {
        if (s_chapters[i].page <= page) {
            ans = i;
        } else {
            break;
        }
    }
    return ans;
}

/* ============================================================
 *  书签（NVS：reader/book + reader/page）
 * ============================================================ */
static void nvs_save_bookmark(void)
{
    if (!s.opened || !s.name[0]) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(BM_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    esp_err_t r1 = nvs_set_str(h, BM_KEY_BOOK, s.name);
    esp_err_t r2 = nvs_set_i32(h, BM_KEY_PAGE, s.page);
    esp_err_t r3 = nvs_commit(h);
    nvs_close(h);
    s.bm_dirty = false;
    if (r1 == ESP_OK && r2 == ESP_OK && r3 == ESP_OK) {
        printf("[BOOK] bookmark saved: book=%s page=%d/%d\r\n", s.name, s.page + 1, s.n_pages);
    } else {
        printf("[BOOK] bookmark save failed (%s/%s/%s)\r\n",
               esp_err_to_name(r1), esp_err_to_name(r2), esp_err_to_name(r3));
    }
}

static int nvs_load_bookmark(const char *name, int *out_page)
{
    nvs_handle_t h;
    if (nvs_open(BM_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return -1;
    }
    char book[BOOK_NAME_MAX] = "";
    size_t len = sizeof(book);
    int32_t page = -1;
    esp_err_t r1 = nvs_get_str(h, BM_KEY_BOOK, book, &len);
    esp_err_t r2 = nvs_get_i32(h, BM_KEY_PAGE, &page);
    nvs_close(h);
    if (r1 == ESP_OK && r2 == ESP_OK && strcmp(book, name) == 0) {
        *out_page = (int)page;
        return 0;
    }
    return -1;
}

void book_tick(void)
{
    if (s.opened && s.bm_dirty && (esp_timer_get_time() - s.bm_ms) >= BM_DEBOUNCE_US) {
        nvs_save_bookmark();
    }
}

void book_flush_bookmark(void)
{
    if (s.opened && s.bm_dirty) {
        nvs_save_bookmark();
    }
}

/* ============================================================
 *  打开 / 关闭 / 翻页
 * ============================================================ */
static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strnlen(src, dst_sz - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

int book_scan(book_file_t *out, int max_files)
{
    if (!out || max_files <= 0) {
        return 0;
    }
    sd_file_t files[BOOK_MAX_FILES];
    int maxf = max_files < BOOK_MAX_FILES ? max_files : BOOK_MAX_FILES;
    int n = sd_store_scan_books(files, maxf);
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        copy_str(out[i].name, sizeof(out[i].name), files[i].name);
        copy_str(out[i].path, sizeof(out[i].path), files[i].path);
        out[i].size = files[i].size;
    }
    return n;
}

bool book_open(const char *path, const char *name)
{
    book_close();
    if (!path || !*path) {
        return false;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        printf("[BOOK] open failed: %s\r\n", path);
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 0 || fsz > 32L * 1024L * 1024L) {
        printf("[BOOK] bad file size: %ld (%s)\r\n", fsz, path);
        fclose(fp);
        return false;
    }
    fseek(fp, 0, SEEK_SET);

    memset(&s, 0, sizeof(s));
    metrics_prepare();   /* 必须在 memset 之后：填充 max_w/max_lines/line_h/ascii_w */
    s.fp = fp;
    s.size = (uint32_t)fsz;
    copy_str(s.name, sizeof(s.name), name ? name : "");
    /* 书名 = 文件名去 .txt */
    copy_str(s.title, sizeof(s.title), s.name);
    size_t tl = strlen(s.title);
    if (tl > 4 && strcasecmp(s.title + tl - 4, ".txt") == 0) {
        s.title[tl - 4] = '\0';
    }

    int64_t t0 = esp_timer_get_time();
    if (!pager_run(fp, s.size)) {
        fclose(fp);
        s.fp = NULL;
        return false;
    }
    int64_t t1 = esp_timer_get_time();
    printf("[BOOK] opened %s in %lld ms\r\n", s.name, (long long)((t1 - t0) / 1000));

    /* 恢复书签：上次书同名则跳到上次页码 */
    int saved = 0;
    int page = 0;
    if (nvs_load_bookmark(s.name, &saved) == 0) {
        if (saved < 0) {
            saved = 0;
        }
        if (saved >= s.n_pages) {
            saved = s.n_pages - 1;
        }
        page = saved;
        printf("[BOOK] bookmark restored: %s page=%d/%d\r\n", s.name, page + 1, s.n_pages);
    }
    s.opened = true;
    s.page = page;
    s.bm_dirty = false;
    return true;
}

void book_close(void)
{
    if (s.opened) {
        book_flush_bookmark();
    }
    if (s.fp) {
        fclose(s.fp);
        s.fp = NULL;
    }
    if (s.page_off) {
        free(s.page_off);
        s.page_off = NULL;
    }
    s.opened = false;
    s.n_pages = 0;
    s.page = 0;
    s_chapter_count = 0;
}

bool book_is_open(void)
{
    return s.opened;
}

const book_status_t *book_get_status(void)
{
    static book_status_t st;
    memset(&st, 0, sizeof(st));
    st.opened = s.opened;
    if (s.opened) {
        copy_str(st.name, sizeof(st.name), s.name);
        copy_str(st.title, sizeof(st.title), s.title);
        st.page_count = s.n_pages;
        st.page = s.page;
        st.chapter_count = s_chapter_count;
        st.size = s.size;
    }
    return &st;
}

bool book_set_page(int page)
{
    if (!s.opened || s.n_pages <= 0) {
        return false;
    }
    if (page < 0) {
        page = 0;
    }
    if (page >= s.n_pages) {
        page = s.n_pages - 1;
    }
    if (page == s.page) {
        return false;
    }
    s.page = page;
    s.bm_dirty = true;
    s.bm_ms = esp_timer_get_time();
    return true;
}
