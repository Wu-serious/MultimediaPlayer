#ifndef __SD_STORE_H__
#define __SD_STORE_H__

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* W03：SD 卡挂载 + 根目录 WAV 资源扫描（只读） */
#define SD_STORE_MOUNT_POINT  "/sdcard"
#define SD_STORE_MAX_FILES    32      /* 最多登记资源数（W04 支持 20+ 文件） */
#define SD_STORE_NAME_LEN     48      /* 文件名缓冲（含结尾 NUL） */

typedef struct {
    char     name[SD_STORE_NAME_LEN]; /* 文件名（不含路径） */
    uint32_t size;                    /* 文件字节数，0 表示取不到 */
} sd_file_t;

/* 挂载 / 卸载 SD 卡（SDMMC 4 线，FATFS，挂载点 /sdcard） */
esp_err_t sd_store_mount(void);
void      sd_store_unmount(void);
bool      sd_store_is_mounted(void);

/* 扫描根目录下 .wav（不区分大小写），按文件名排序后写入 out。
   返回扫描到的文件数（0 表示无卡/无目录/无文件）；每个条目的 ID = 下标 + 1。 */
int sd_store_scan_wav(sd_file_t *out, int max_files);

/* W04：扫描根目录下 .wav 与 .mp3（不区分大小写），按文件名排序后写入 out。
   返回扫描到的文件数（0 表示无卡/无目录/无文件）；每个条目的 ID = 下标 + 1。 */
int sd_store_scan_media(sd_file_t *out, int max_files);

#endif
