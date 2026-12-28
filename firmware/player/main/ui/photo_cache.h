/* ============================================================
 *  W10：相册照片缓存（纯逻辑 + PSRAM 解码槽，无 LVGL 控件）
 *    从 SD 卡读取 JPEG 整文件 → esp_new_jpeg 解码并缩放到
 *    不超过 800×480 的 RGB565 → 放入 3 个固定 PSRAM 槽（LRU 淘汰）。
 *    LVGL lv_image 直接引用槽内 lv_image_dsc_t / 缓冲区（变量源不进
 *    LVGL 图像缓存），因此槽内缓冲可安全复用。
 * ============================================================ */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "sd_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PHOTO_SLOTS      3
#define PHOTO_MAX_W      800
#define PHOTO_MAX_H      480
#define PHOTO_SLOT_BYTES ((uint32_t)PHOTO_MAX_W * PHOTO_MAX_H * 2u)

typedef enum {
    PHOTO_OK = 0,
    PHOTO_ERR_MISSING,     /* 文件不存在/打不开 */
    PHOTO_ERR_CORRUPT,     /* 不是有效 JPEG 或解码失败 */
    PHOTO_ERR_TOO_LARGE,   /* 文件过大/超大分辨率，超出现有内存上限 */
    PHOTO_ERR_NOMEM,       /* PSRAM 不足 */
} photo_status_t;

typedef struct {
    uint8_t       *buf;       /* 槽缓冲（PSRAM，16 字节对齐），常驻 */
    uint32_t       w;         /* 解码后宽（≤800，8 的倍数） */
    uint32_t       h;         /* 解码后高（≤480，8 的倍数） */
    uint32_t       src_w;     /* 原图宽 */
    uint32_t       src_h;     /* 原图高 */
    lv_image_dsc_t dsc;       /* 给 lv_image_set_src 用的描述符 */
    int            photo;     /* 占用的照片下标，-1=空槽 */
    char           path[SD_STORE_PATH_LEN];
    uint32_t       stamp;     /* LRU 时间戳 */
} photo_slot_t;

/* 懒分配 3 个槽（每次 768KB PSRAM）。失败不保留半成品，可重试 */
bool photo_cache_init(void);

/* 取第 i 个槽（0..PHOTO_SLOTS-1），越界返回 NULL */
photo_slot_t *photo_cache_get(int i);

/* 文件是否仍存在且为普通文件（用于检测已删照片） */
bool photo_cache_file_exists(const char *path);

/* 把第 photo 张（path）加载到槽：
 *   - 同一 photo+path 已命中 → touch 后直接返回；
 *   - 否则选空槽，或最久未用且 photo 不在 protect[0..nprotect-1] 里的槽；
 *   - 被淘汰槽的旧照片下标通过 evicted_photo 返回（-1=无淘汰）。
 * 失败时返回错误码，*out_slot=NULL，旧槽内容已作废。 */
photo_status_t photo_cache_load(int photo, const char *path,
                                const int *protect, int nprotect,
                                photo_slot_t **out_slot, int *evicted_photo);

/* 作废某张照片占用的槽（页面失效/重试时用） */
void photo_cache_forget(int photo);

/* 生成相册目录用缩略图：解码 path 并缩到 tw×th RGB565（dst 由调用方提供，tw*th*2 字节）。
 * 硬解优先（整张输出 ≤5MB），否则用最深 2 的幂次缩放软解再最近邻缩小 */
photo_status_t photo_cache_make_thumb(const char *path, uint16_t *dst,
                                      uint32_t tw, uint32_t th);

#ifdef __cplusplus
}
#endif
