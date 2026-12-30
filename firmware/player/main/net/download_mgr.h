/* W12/W13：资源下载与离线入库（音乐/电子书/图片）
 *
 * - 单任务串行下载：HTTP(S) 流式写入临时文件 → 大小/SHA-256 校验 → 移动正式目录
 * - 入库目录：/sdcard/music（.mp3）、/sdcard/books（.txt）、/sdcard/photos（.jpg/.jpeg）
 * - 按资源 ID 去重：索引 /sdcard/config/downloads.txt 记录 id → 文件名/大小/哈希/版本
 * - 下载前暂停当前播放；完成后音乐触发曲库 rescan，电子书/相册进入页面自动重扫
 * - W13 加固：容量预检+循环复查、旧文件 .bak 保护、取消重试、残留临时文件清理、
 *   读超时分级（取消快速生效）、错误码与中文提示；测试可用 /config/dl_test_limit.txt
 *   模拟剩余空间上限（仅测试） */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "resource_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DL_STATE_IDLE = 0,
    DL_STATE_RUNNING,   /* 连接/下载中 */
    DL_STATE_VERIFY,    /* 下载完成，校验大小/哈希中 */
    DL_STATE_DONE,      /* 成功入库或重复资源跳过 */
    DL_STATE_FAILED,    /* 失败，保留错误信息 */
    DL_STATE_CANCELLED, /* W13：用户取消，临时文件已清理，可点击重试 */
} dl_state_t;

typedef struct {
    dl_state_t state;
    int        progress;        /* 0~100，-1 表示未知 */
    uint64_t   received;
    uint64_t   total;
    char       active_id[24];
    char       active_name[64];
    char       active_path[112]; /* 最终入库完整路径（成功时） */
    char       message[128];
    uint32_t   serial;          /* 每次任务结束/状态切换递增，供 UI 判断变化 */
} download_snapshot_t;

void download_mgr_init(void);
bool download_mgr_start(const res_item_t *item);
void download_mgr_cancel(void);
bool download_mgr_is_busy(void);
void download_mgr_get_snapshot(download_snapshot_t *out);
/* 按资源 ID 查询索引（仅查内存索引，不访问 SD；供 UI 150ms 刷新） */
bool download_mgr_is_downloaded(const char *id);
/* W13：剩余空间不足时给出明确原因（含所需/可用）；测试限制文件存在时按测试口径 */
bool download_mgr_space_hint(const res_item_t *item, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
