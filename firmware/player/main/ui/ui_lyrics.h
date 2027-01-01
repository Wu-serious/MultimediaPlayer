#ifndef __UI_LYRICS_H__
#define __UI_LYRICS_H__

#include <stdbool.h>
#include <stdint.h>

/* W08：滚动歌词（LRC，仅 UTF-8，与 MP3 同目录同名）
   - 解析结果放静态缓冲，不动态分配
   - 只负责解析、行查找；显示与滚动窗口由 ui.c 处理
   - 纯音乐/无 .lrc 文件返回 UI_LYRICS_NONE，界面显示“无歌词” */
#define UI_LYRIC_TEXT_MAX 96   /* 单行 UTF-8 文本上限（含结尾 NUL） */

typedef enum {
    UI_LYRICS_OK = 0,      /* 解析成功，至少一行 */
    UI_LYRICS_NONE,        /* 没有同名 .lrc 文件（纯音乐） */
    UI_LYRICS_EMPTY,       /* 文件存在但没有有效时间行（同样按“无歌词”显示） */
    UI_LYRICS_BAD_ENC,     /* 文件不是合法 UTF-8 */
} ui_lyrics_status_t;

void ui_lyrics_reset(void);

/* 加载与 mp3_path（MP3 完整路径）同目录同名的 .lrc：
   查找 <mp3 所在目录>/<base>.lrc 与 .LRC；仅接受 UTF-8（可带 BOM） */
ui_lyrics_status_t ui_lyrics_load_for_mp3(const char *mp3_path);
ui_lyrics_status_t ui_lyrics_load_lrc_path(const char *lrc_path);

int ui_lyrics_count(void);

/* 返回 pos_ms 时刻应高亮的行下标（最后一个 t_ms <= pos_ms）；
   尚未到第一行时返回 -1 */
int ui_lyrics_index_at(int pos_ms);

/* 取第 idx 行文本；越界返回 NULL */
const char *ui_lyrics_line(int idx);


/* LRC 元数据标签 [ti:歌名] / [ar:歌手]（UTF-8，未出现或加载失败时为空串） */
const char *ui_lyrics_title(void);
const char *ui_lyrics_artist(void);

#endif
