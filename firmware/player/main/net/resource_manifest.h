/* W11：HTTPS 资源清单拉取与校验（OSS/静态服务器 JSON）
 *
 * 清单地址：SD 卡 /config/online.txt 第一行（UTF-8，可带 BOM），为空时用默认地址
 * 证书校验：默认 esp_crt_bundle_attach；若 SD 卡存在 /config/ca.pem 则用该 CA
 * 清单格式：
 * {"version":1,"items":[
 *   {"id":"music_001","type":"music","name":"示例歌曲","url":"https://...","size":123456,
 *    "sha256":"...","version":"1"}
 * ]}
 *   type ∈ music / book / photo / firmware；url 必须为 https；
 *   id/type/name/url/size 必填，size>0，id 不可重复；firmware 项必须带 version。 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RES_MANIFEST_MAX_ITEMS 32
#define RES_MANIFEST_MAX_BYTES (64u * 1024u)
#define RES_MANIFEST_URL_DEFAULT "https://example.com/manifest.json"

typedef enum {
    RES_TYPE_UNKNOWN = 0,
    RES_TYPE_MUSIC,
    RES_TYPE_BOOK,
    RES_TYPE_PHOTO,
    RES_TYPE_FIRMWARE,
} res_type_t;

typedef struct {
    char       id[24];
    res_type_t type;
    char       type_name[12];
    char       name[64];
    char       url[256];
    uint32_t   size;
    char       sha256[65];
    char       version[24];
} res_item_t;

typedef enum {
    RES_OK = 0,
    RES_ERR_NO_NET,     /* WiFi 未连接 */
    RES_ERR_TIME,       /* 系统时间未同步，无法校验证书 */
    RES_ERR_URL,        /* 未配置/非法 URL */
    RES_ERR_CONNECT,    /* 连接失败/超时 */
    RES_ERR_HTTP,       /* HTTP 非 200 */
    RES_ERR_TLS,        /* HTTPS 证书/协议错误 */
    RES_ERR_JSON,       /* JSON 语法错误 */
    RES_ERR_FIELD,      /* 字段缺失/类型非法/id 重复 */
    RES_ERR_EMPTY,      /* items 为空 */
    RES_ERR_TOO_MANY,   /* 项数超过上限 */
    RES_ERR_TOO_LARGE,  /* 清单响应超过 64KB */
    RES_ERR_NOMEM,
    RES_ERR_BUSY,
} res_status_t;

void resource_manifest_init(void);
void resource_manifest_refresh(void);

bool        resource_manifest_is_busy(void);
res_status_t resource_manifest_last_status(void);
const char *resource_manifest_last_error(void);
int         resource_manifest_count(void);
uint32_t    resource_manifest_version(void);
uint32_t    resource_manifest_serial(void);   /* 每次拉取完成 +1，供 UI 判断重建 */
bool        resource_manifest_get_item(int idx, res_item_t *out);
const char *resource_manifest_url(void);

/* 共用：读取 SD /config/ca.pem（不存在返回 NULL，调用方 heap_caps_free） */
char *resource_manifest_load_ca(void);

#ifdef __cplusplus
}
#endif
