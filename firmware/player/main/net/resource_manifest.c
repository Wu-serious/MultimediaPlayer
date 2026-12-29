#include "resource_manifest.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#include "sd_store.h"
#include "time_sync.h"
#include "wifi_mgr.h"

#define TAG "[RES]"
#define MANIFEST_TASK_STACK 10240

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static res_item_t *s_items = NULL;
static int         s_count = 0;
static uint32_t    s_version = 0;
static uint32_t    s_serial = 0;
static res_status_t s_status = RES_OK;
static char        s_error[128] = "";
static volatile bool s_busy = false;
static char        s_url[256] = RES_MANIFEST_URL_DEFAULT;

static bool read_sd_text(const char *name, char *out, size_t cap, size_t max_bytes)
{
    char path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, name, path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        sd_store_path(NULL, name, path, sizeof(path));
        fp = fopen(path, "rb");
    }
    if (!fp) return false;
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    if (n == 0 || n > max_bytes) return false;
    buf[n] = '\0';
    char *p = buf;
    const unsigned char *u = (const unsigned char *)p;
    if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) p += 3;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    char *e = p;
    while (*e && *e != '\r' && *e != '\n') e++;
    *e = '\0';
    if (!*p) return false;
    snprintf(out, cap, "%.*s", (int)(cap - 1), p);
    return true;
}

char *resource_manifest_load_ca(void)
{
    char path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, "ca.pem", path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        sd_store_path(NULL, "ca.pem", path, sizeof(path));
        fp = fopen(path, "rb");
    }
    if (!fp) {
        printf("%s ca.pem not found\r\n", TAG);
        return NULL;
    }
    char *pem = (char *)heap_caps_malloc(8193, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pem) pem = (char *)malloc(8193);
    if (!pem) {
        fclose(fp);
        return NULL;
    }
    size_t rd = fread(pem, 1, 8192, fp);
    fclose(fp);
    if (rd == 0) {
        free(pem);
        printf("%s ca.pem empty\r\n", TAG);
        return NULL;
    }
    pem[rd] = '\0';
    printf("%s ca.pem loaded %u bytes\r\n", TAG, (unsigned)rd);
    return pem;
}

const char *resource_manifest_url(void)
{
    /* 仅返回缓存值（SD 上的 online.txt 由 manifest_task 在刷新时读取），
     * 避免 UI 每 150ms 刷新时反复访问 SD 卡 */
    return s_url;
}

void resource_manifest_init(void)
{
    if (!s_items) {
        s_items = heap_caps_calloc(RES_MANIFEST_MAX_ITEMS, sizeof(res_item_t),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    s_count = 0;
    s_version = 0;
    s_status = RES_OK;
    s_error[0] = '\0';
    s_busy = false;
}

bool resource_manifest_is_busy(void)
{
    return s_busy;
}

res_status_t resource_manifest_last_status(void)
{
    return s_status;
}

const char *resource_manifest_last_error(void)
{
    return s_error;
}

int resource_manifest_count(void)
{
    return s_count;
}

uint32_t resource_manifest_version(void)
{
    return s_version;
}

uint32_t resource_manifest_serial(void)
{
    return s_serial;
}

bool resource_manifest_get_item(int idx, res_item_t *out)
{
    bool ok = false;
    if (!out || idx < 0) return false;
    taskENTER_CRITICAL(&s_mux);
    if (s_items && idx < s_count) {
        memcpy(out, &s_items[idx], sizeof(*out));
        ok = true;
    }
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

/* ---------- HTTP 响应收集 ---------- */

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    bool     overflow;
} http_buf_t;

static esp_err_t manifest_http_evt(esp_http_client_event_t *e)
{
    http_buf_t *s = (http_buf_t *)e->user_data;
    if (!s) return ESP_OK;
    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        if (s->len + (size_t)e->data_len + 1 > s->cap) {
            s->overflow = true;
            return ESP_FAIL;
        }
        memcpy(s->buf + s->len, e->data, (size_t)e->data_len);
        s->len += (size_t)e->data_len;
    }
    return ESP_OK;
}

static res_type_t parse_type(const char *t, const char **cn)
{
    if (strcmp(t, "music") == 0) { *cn = "音乐"; return RES_TYPE_MUSIC; }
    if (strcmp(t, "book") == 0) { *cn = "电子书"; return RES_TYPE_BOOK; }
    if (strcmp(t, "photo") == 0) { *cn = "图片"; return RES_TYPE_PHOTO; }
    if (strcmp(t, "firmware") == 0) { *cn = "固件"; return RES_TYPE_FIRMWARE; }
    return RES_TYPE_UNKNOWN;
}

static bool json_str(const cJSON *obj, const char *key, char *out, size_t cap)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(it) || !it->valuestring || it->valuestring[0] == '\0') return false;
    snprintf(out, cap, "%s", it->valuestring);
    return true;
}

static res_status_t parse_manifest(const char *text, res_item_t *items, int *out_count,
                                   uint32_t *out_ver, char *err, size_t err_sz)
{
    cJSON *root = cJSON_Parse(text);
    if (!root) {
        snprintf(err, err_sz, "资源清单格式错误（JSON 解析失败）");
        return RES_ERR_JSON;
    }
    res_status_t st = RES_OK;
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    if (!cJSON_IsNumber(ver) || ver->valuedouble < 0 || !cJSON_IsArray(arr)) {
        snprintf(err, err_sz, "资源清单格式错误（缺少 version/items 字段）");
        st = RES_ERR_JSON;
        goto done;
    }
    int n = cJSON_GetArraySize(arr);
    if (n <= 0) {
        snprintf(err, err_sz, "资源清单为空（items 没有内容）");
        st = RES_ERR_EMPTY;
        goto done;
    }
    if (n > RES_MANIFEST_MAX_ITEMS) {
        snprintf(err, err_sz, "资源清单项数过多（%d > %d）", n, RES_MANIFEST_MAX_ITEMS);
        st = RES_ERR_TOO_MANY;
        goto done;
    }
    int idx = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsObject(it)) {
            snprintf(err, err_sz, "资源清单格式错误（第 %d 项不是对象）", idx + 1);
            st = RES_ERR_FIELD;
            goto done;
        }
        res_item_t *dst = &items[idx];
        memset(dst, 0, sizeof(*dst));
        char type_s[16];
        const char *type_cn = NULL;
        if (!json_str(it, "id", dst->id, sizeof(dst->id)) ||
            !json_str(it, "type", type_s, sizeof(type_s)) ||
            !json_str(it, "name", dst->name, sizeof(dst->name)) ||
            !json_str(it, "url", dst->url, sizeof(dst->url))) {
            snprintf(err, err_sz, "资源清单格式错误（第 %d 项缺少 id/type/name/url）", idx + 1);
            st = RES_ERR_FIELD;
            goto done;
        }
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(it, "size");
        if (!cJSON_IsNumber(sz) || sz->valuedouble <= 0) {
            snprintf(err, err_sz, "资源清单格式错误（第 %d 项 size 非法）", idx + 1);
            st = RES_ERR_FIELD;
            goto done;
        }
        dst->type = parse_type(type_s, &type_cn);
        if (dst->type == RES_TYPE_UNKNOWN) {
            snprintf(err, err_sz, "资源清单格式错误（第 %d 项类型非法：%s）", idx + 1, type_s);
            st = RES_ERR_FIELD;
            goto done;
        }
        snprintf(dst->type_name, sizeof(dst->type_name), "%s", type_cn);
        dst->size = (uint32_t)sz->valuedouble;
        if (strncmp(dst->url, "https://", 8) != 0) {
            snprintf(err, err_sz, "资源清单格式错误（第 %d 项 url 不是 https）", idx + 1);
            st = RES_ERR_FIELD;
            goto done;
        }
        const cJSON *sh = cJSON_GetObjectItemCaseSensitive(it, "sha256");
        if (cJSON_IsString(sh) && sh->valuestring) {
            snprintf(dst->sha256, sizeof(dst->sha256), "%s", sh->valuestring);
        }
        const cJSON *iv = cJSON_GetObjectItemCaseSensitive(it, "version");
        if (cJSON_IsString(iv) && iv->valuestring) {
            snprintf(dst->version, sizeof(dst->version), "%s", iv->valuestring);
        }
        if (dst->type == RES_TYPE_FIRMWARE && dst->version[0] == '\0') {
            snprintf(err, err_sz, "资源清单格式错误（固件项缺少 version）");
            st = RES_ERR_FIELD;
            goto done;
        }
        for (int k = 0; k < idx; k++) {
            if (strcmp(items[k].id, dst->id) == 0) {
                snprintf(err, err_sz, "资源清单格式错误（id 重复：%s）", dst->id);
                st = RES_ERR_FIELD;
                goto done;
            }
        }
        idx++;
    }
    *out_count = idx;
    *out_ver = (uint32_t)ver->valuedouble;
done:
    cJSON_Delete(root);
    return st;
}

static bool wifi_ready(void)
{
    wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    return w.on && w.state == WIFI_MGR_STATE_CONNECTED && w.ip[0] != '\0';
}

static void manifest_task(void *arg)
{
    (void)arg;
    char err[128] = "";
    res_status_t st = RES_OK;
    char url[256];
    char sd_url[256];
    if (read_sd_text("online.txt", sd_url, sizeof(sd_url), 200) &&
        (strncmp(sd_url, "http://", 7) == 0 || strncmp(sd_url, "https://", 8) == 0)) {
        snprintf(url, sizeof(url), "%s", sd_url);
        taskENTER_CRITICAL(&s_mux);
        snprintf(s_url, sizeof(s_url), "%s", sd_url);
        taskEXIT_CRITICAL(&s_mux);
    } else {
        taskENTER_CRITICAL(&s_mux);
        snprintf(url, sizeof(url), "%s", s_url);
        taskEXIT_CRITICAL(&s_mux);
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        st = RES_ERR_URL;
        snprintf(err, sizeof(err), "未配置资源清单地址（config/online.txt）");
        goto finish;
    }
    printf("%s fetch url=%s\r\n", TAG, url);
    if (!wifi_ready()) {
        st = RES_ERR_NO_NET;
        snprintf(err, sizeof(err), "WiFi 未连接，无法获取清单");
        goto finish;
    }
    bool is_https = (strncmp(url, "https://", 8) == 0);
    if (is_https && !time_sync_synced()) {
        int waited = 0;
        while (!time_sync_synced() && waited < 8000) {
            vTaskDelay(pdMS_TO_TICKS(200));
            waited += 200;
        }
        if (!time_sync_synced()) {
            st = RES_ERR_TIME;
            snprintf(err, sizeof(err), "系统时间未同步，暂时无法校验证书");
            goto finish;
        }
    }

    uint8_t *buf = (uint8_t *)heap_caps_malloc(RES_MANIFEST_MAX_BYTES,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        st = RES_ERR_NOMEM;
        snprintf(err, sizeof(err), "内存不足");
        goto finish;
    }
    char *ca = is_https ? resource_manifest_load_ca() : NULL;
    http_buf_t sink = { buf, 0, RES_MANIFEST_MAX_BYTES, false };
    esp_http_client_config_t cfg = {0};
    cfg.url = url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 8000;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    cfg.event_handler = manifest_http_evt;
    cfg.user_data = &sink;
    if (is_https) {
        if (ca) cfg.cert_pem = ca;
        else cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) {
        free(ca);
        heap_caps_free(buf);
        st = RES_ERR_NOMEM;
        snprintf(err, sizeof(err), "HTTP 客户端创建失败");
        goto finish;
    }
    esp_err_t er = esp_http_client_perform(cli);
    int http_status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);
    free(ca);
    if (er != ESP_OK) {
        heap_caps_free(buf);
        if (sink.overflow) {
            st = RES_ERR_TOO_LARGE;
            snprintf(err, sizeof(err), "资源清单过大（超过 %u KB）",
                     (unsigned)(RES_MANIFEST_MAX_BYTES / 1024));
        } else if (is_https) {
            st = RES_ERR_TLS;
            snprintf(err, sizeof(err), "HTTPS 请求失败（网络/证书/证书时间）：%s",
                     esp_err_to_name(er));
        } else {
            st = RES_ERR_CONNECT;
            snprintf(err, sizeof(err), "网络请求失败：%s", esp_err_to_name(er));
        }
        goto finish;
    }
    if (http_status != 200) {
        heap_caps_free(buf);
        st = RES_ERR_HTTP;
        snprintf(err, sizeof(err), "资源清单服务器返回 HTTP %d", http_status);
        goto finish;
    }
    if (sink.overflow) {
        heap_caps_free(buf);
        st = RES_ERR_TOO_LARGE;
        snprintf(err, sizeof(err), "资源清单过大（超过 %u KB）",
                 (unsigned)(RES_MANIFEST_MAX_BYTES / 1024));
        goto finish;
    }
    buf[sink.len] = '\0';

    res_item_t *tmp = (res_item_t *)heap_caps_calloc(RES_MANIFEST_MAX_ITEMS, sizeof(res_item_t),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) {
        heap_caps_free(buf);
        st = RES_ERR_NOMEM;
        snprintf(err, sizeof(err), "内存不足");
        goto finish;
    }
    int n = 0;
    uint32_t ver = 0;
    st = parse_manifest((const char *)buf, tmp, &n, &ver, err, sizeof(err));
    heap_caps_free(buf);
    if (st != RES_OK) {
        heap_caps_free(tmp);
        goto finish;
    }
    res_item_t *old = NULL;
    taskENTER_CRITICAL(&s_mux);
    old = s_items;
    s_items = tmp;
    s_count = n;
    s_version = ver;
    s_serial++;
    s_status = RES_OK;
    s_error[0] = '\0';
    taskEXIT_CRITICAL(&s_mux);
    if (old) heap_caps_free(old);
    printf("%s manifest ok items=%d ver=%lu\r\n", TAG, n, (unsigned long)ver);

finish:
    if (st != RES_OK) {
        taskENTER_CRITICAL(&s_mux);
        s_status = st;
        snprintf(s_error, sizeof(s_error), "%s", err[0] ? err : "获取失败");
        taskEXIT_CRITICAL(&s_mux);
        printf("%s manifest ERR st=%d: %s\r\n", TAG, (int)st, err);
    }
    s_busy = false;
    vTaskDelete(NULL);
}

void resource_manifest_refresh(void)
{
    if (s_busy) return;
    if (!s_items) resource_manifest_init();
    s_busy = true;
    taskENTER_CRITICAL(&s_mux);
    s_error[0] = '\0';
    taskEXIT_CRITICAL(&s_mux);
    if (xTaskCreate(manifest_task, "res_fetch", MANIFEST_TASK_STACK, NULL, 3, NULL) != pdPASS) {
        s_busy = false;
        taskENTER_CRITICAL(&s_mux);
        s_status = RES_ERR_NOMEM;
        snprintf(s_error, sizeof(s_error), "任务创建失败（内存不足）");
        taskEXIT_CRITICAL(&s_mux);
    }
}
