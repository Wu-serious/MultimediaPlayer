#ifndef __SD_STORE_H__
#define __SD_STORE_H__

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

/* W03/W09：SD 卡挂载 + 分类子目录资源扫描（只读）
   目录结构（均为一级子目录，目录名用纯 ASCII 避免编码变量）：
     /sdcard/music/    MP3 + 同名 LRC
     /sdcard/books/    TXT 小说（W09）
     /sdcard/photos/   JPEG 图片（W10）
     /sdcard/config/   wifi.txt 等配置
   兼容：子目录不存在或为空时回退扫描根目录，素材尚未归位也能继续用 */
#define SD_STORE_MOUNT_POINT  "/sdcard"
#define SD_STORE_DIR_MUSIC    "music"
#define SD_STORE_DIR_BOOKS    "books"
#define SD_STORE_DIR_PHOTOS   "photos"
#define SD_STORE_DIR_CONFIG   "config"

#define SD_STORE_MAX_FILES    32      /* 每个类别最多登记资源数 */
#define SD_STORE_NAME_LEN     48      /* 文件名缓冲（含结尾 NUL） */
#define SD_STORE_PATH_LEN     112     /* 完整路径缓冲（挂载点+子目录+文件名） */

typedef struct {
    char     name[SD_STORE_NAME_LEN]; /* 文件名（不含路径） */
    char     path[SD_STORE_PATH_LEN]; /* 完整路径，如 /sdcard/music/xxx.mp3 */
    uint32_t size;                    /* 文件字节数，0 表示取不到 */
} sd_file_t;

/* 挂载 / 卸载 SD 卡（SDMMC 4 线，FATFS，挂载点 /sdcard） */
esp_err_t sd_store_mount(void);
void      sd_store_unmount(void);
bool      sd_store_is_mounted(void);

/* 拼接完整路径：<mount>/<subdir>/<name>；subdir 为 NULL/空时 <mount>/<name> */
void sd_store_path(const char *subdir, const char *name, char *out, size_t out_sz);

/* 确保子目录存在（不存在则 mkdir；已存在视为成功） */
esp_err_t sd_store_ensure_dir(const char *subdir);

/* 按当前音乐实际所在目录（music/ 或回退根目录）拼出完整路径，供 UI 读 ID3/LRC */
void sd_store_music_path(const char *name, char *out, size_t out_sz);

/* 扫描指定子目录下匹配 ext1（及可选 ext2）的文件，按文件名排序写入 out；
   子目录不存在或为空时回退扫描根目录。返回文件数，条目 name/path/size 均已填好，
   ID = 下标 + 1。 */
int sd_store_scan_dir(const char *subdir, const char *ext1, const char *ext2,
                      sd_file_t *out, int max_files);

/* 分类便捷入口 */
int sd_store_scan_music (sd_file_t *out, int max_files);  /* .mp3 */
int sd_store_scan_books (sd_file_t *out, int max_files);  /* .txt */
int sd_store_scan_photos(sd_file_t *out, int max_files);  /* .jpg / .jpeg */

/* 兼容旧调用 */
int sd_store_scan_media(sd_file_t *out, int max_files);
int sd_store_scan_wav  (sd_file_t *out, int max_files);

#endif
