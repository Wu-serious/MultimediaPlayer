#ifndef __MP3_META_H__
#define __MP3_META_H__

#include <stdbool.h>
#include <stddef.h>

/* W08：读取 MP3 内的歌名/歌手标签
   - 优先 ID3v2.3 / v2.4 的 TIT2（歌名）与 TPE1（歌手），兼容 ID3v2.2 的 TT2 / TP1
   - 文本帧编码只接受可可靠解码的：ASCII、UTF-16（带 BOM）、UTF-16BE、合法 UTF-8
     （中文文件里常见的「标成 UTF-8 实际是 GBK」「标成 ISO-8859-1 实际是 GBK」一律丢弃，
       由上层回退到 LRC [ti:]/[ar:] 或文件名，避免显示乱码）
   - 没有 ID3v2 时回退到文件末尾 ID3v1（只接受纯 ASCII 文本）
   - 结果统一为 UTF-8，写入调用者缓冲；失败时字段为空串 */

#define MP3_META_TEXT_MAX 64

typedef struct {
    char title[MP3_META_TEXT_MAX];   /* 歌名 */
    char artist[MP3_META_TEXT_MAX];  /* 歌手 */
} mp3_meta_t;

/* 读取 file_path 的标签；至少解析到一个字段返回 true，并保证 out 已初始化 */
bool mp3_meta_read(const char *file_path, mp3_meta_t *out);

#endif
