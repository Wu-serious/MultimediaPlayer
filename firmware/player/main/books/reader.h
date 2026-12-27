#ifndef __BOOK_READER_H__
#define __BOOK_READER_H__

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* W09：TXT 电子书阅读引擎（分页阅读）
   - 扫描 SD 卡 books/ 下 .txt（子目录为空回退根目录）
   - 打开时按当前正文字体（16px + 行距 11）与页面尺寸（696x276）流式分页，
     只记录每页文件偏移，1MB 级文件分块读取、不整本进内存
   - 自动识别常见章节标题行（第X章/回/卷/节/部/篇…）供目录浮层跳转
   - 书签：NVS 保存「上次阅读的书 + 页码」，再次打开自动恢复，翻页后防抖落盘 */

#define BOOK_NAME_MAX     48
#define BOOK_PATH_MAX     112
#define BOOK_MAX_FILES    32
#define BOOK_MAX_CHAPTERS 64
#define BOOK_CHAPTER_MAX  64    /* 章节标题 UTF-8 字节上限（含 NUL） */

typedef struct {
    char     name[BOOK_NAME_MAX];   /* 文件名（含 .txt） */
    char     path[BOOK_PATH_MAX];   /* 完整路径 */
    uint32_t size;                  /* 文件字节数 */
} book_file_t;

/* 扫描 books/ 目录（子目录为空/缺失时回退根目录），返回书籍数量 */
int book_scan(book_file_t *out, int max_files);

/* 打开并分页；会按文件名恢复 NVS 书签（上次页码）。成功返回 true */
bool book_open(const char *path, const char *name);
void book_close(void);
bool book_is_open(void);

/* 取当前书状态快照（书名、页数、当前页、章节数） */
typedef struct {
    bool opened;
    char name[BOOK_NAME_MAX];
    char title[BOOK_NAME_MAX];     /* 去 .txt 的标题 */
    int  page_count;
    int  page;                      /* 当前页（0 起） */
    int  chapter_count;
    uint32_t size;
} book_status_t;

const book_status_t *book_get_status(void);

/* 当前页正文（已按页面宽度断行，可直接交给 16px + 行距 11 的 696x276 标签） */
const char *book_page_text(int page);

/* 指定页页眉：所属章节标题；无章节时返回书名 */
const char *book_page_chapter(int page);

/* 翻页（自动 clamp）；成功移动返回 true */
bool book_set_page(int page);

/* 章节列表（目录浮层） */
int  book_chapter_count(void);
const char *book_chapter_title(int idx);
int  book_chapter_page(int idx);
/* 当前页所在章节下标，-1 表示无章节 */
int  book_chapter_index_for_page(int page);

/* 书签：翻页后延迟落盘，由 UI 周期调用 book_tick()；退出前可主动 flush */
void book_tick(void);
void book_flush_bookmark(void);

#endif
