#include "ota_update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "psa/crypto.h"

#include "resource_manifest.h"
#include "time_sync.h"
#include "wifi_mgr.h"

#define TAG "[OTA]"
#define OTA_TASK_STACK 12288

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static ota_snapshot_t s_ss;
static volatile bool s_busy = false;

static void ota_set_state(ota_state_t st, int progress, const char *msg)
{
    taskENTER_CRITICAL(&s_mux);
    s_ss.state = st;
    s_ss.progress = progress;
    if (msg) snprintf(s_ss.message, sizeof(s_ss.message), "%s", msg);
    taskEXIT_CRITICAL(&s_mux);
}

void ota_update_init(void)
{
    psa_crypto_init();
    memset(&s_ss, 0, sizeof(s_ss));
    s_ss.state = OTA_STATE_IDLE;
    s_ss.progress = 0;
    s_busy = false;
}

bool ota_update_is_busy(void)
{
    return s_busy;
}

void ota_update_get_snapshot(ota_snapshot_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL(&s_mux);
    memcpy(out, &s_ss, sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
}

const char *ota_update_current_version(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    return (d && d->version[0]) ? d->version : "unknown";
}

static void bytes_to_hex(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char *hex = "0123456789abcdef";
    size_t k = 0;
    for (size_t i = 0; i < n && k + 2 < cap; i++) {
        out[k++] = hex[in[i] >> 4];
        out[k++] = hex[in[i] & 0xF];
    }
    out[k] = '\0';
}

static void ota_task(void *arg)
{
    res_item_t item = *(res_item_t *)arg;
    free(arg);
    char err[128] = "";
    esp_ota_handle_t handle = 0;
    bool handle_open = false;
    esp_http_client_handle_t cli = NULL;
    char *ca = NULL;
    uint8_t *chunk = NULL;
    bool sha_active = false;
    psa_hash_operation_t sha_op = psa_hash_operation_init();

    printf("%s begin target=%s cur=%s url=%s\r\n", TAG, item.version,
           ota_update_current_version(), item.url);
    char msg[128];
    snprintf(msg, sizeof(msg), "准备升级到 v%s…", item.version);
    ota_set_state(OTA_STATE_RUNNING, 0, msg);

    wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    if (!w.on || w.state != WIFI_MGR_STATE_CONNECTED || w.ip[0] == '\0') {
        snprintf(err, sizeof(err), "WiFi 未连接，无法升级");
        goto fail;
    }
    if (strcmp(item.version, ota_update_current_version()) == 0) {
        snprintf(err, sizeof(err), "当前已是最新版本 v%s", item.version);
        goto fail;
    }
    if (strncmp(item.url, "https://", 8) != 0 && strncmp(item.url, "http://", 7) != 0) {
        snprintf(err, sizeof(err), "固件地址非法");
        goto fail;
    }
    bool is_https = (strncmp(item.url, "https://", 8) == 0);
    if (is_https && !time_sync_synced()) {
        int waited = 0;
        while (!time_sync_synced() && waited < 5000) {
            vTaskDelay(pdMS_TO_TICKS(200));
            waited += 200;
        }
        if (!time_sync_synced()) {
            snprintf(err, sizeof(err), "系统时间未同步，无法校验证书");
            goto fail;
        }
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) {
        snprintf(err, sizeof(err), "无可用 OTA 备用分区");
        goto fail;
    }
    esp_err_t er = esp_ota_begin(part, OTA_SIZE_UNKNOWN, &handle);
    if (er != ESP_OK) {
        snprintf(err, sizeof(err), "写入分区开始失败：%s", esp_err_to_name(er));
        goto fail;
    }
    handle_open = true;
    printf("%s writing partition %s @0x%lx\r\n", TAG, part->label, (unsigned long)part->address);

    ca = is_https ? resource_manifest_load_ca() : NULL;
    chunk = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!chunk) chunk = (uint8_t *)malloc(4096);
    if (!chunk) {
        snprintf(err, sizeof(err), "内存不足");
        goto fail;
    }
    esp_http_client_config_t cfg = {0};
    cfg.url = item.url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 10000;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    if (is_https) {
        if (ca) cfg.cert_pem = ca;
        else cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
    cli = esp_http_client_init(&cfg);
    if (!cli) {
        snprintf(err, sizeof(err), "HTTP 客户端创建失败");
        goto fail;
    }
    er = esp_http_client_open(cli, 0);
    if (er != ESP_OK) {
        snprintf(err, sizeof(err), "下载连接失败：%s", esp_err_to_name(er));
        goto fail;
    }
    int64_t content_len = esp_http_client_fetch_headers(cli);
    int http_status = esp_http_client_get_status_code(cli);
    if (http_status != 200) {
        snprintf(err, sizeof(err), "固件服务器返回 HTTP %d", http_status);
        goto fail;
    }
    if (content_len > 0 && item.size > 0 && (uint64_t)content_len != (uint64_t)item.size) {
        snprintf(err, sizeof(err), "固件大小不符（服务器 %lld / 清单 %lu）",
                 (long long)content_len, (unsigned long)item.size);
        goto fail;
    }
    bool want_sha = (strlen(item.sha256) == 64);
    if (want_sha) {
        sha_op = psa_hash_operation_init();
        if (psa_hash_setup(&sha_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
            snprintf(err, sizeof(err), "SHA-256 初始化失败");
            goto fail;
        }
        sha_active = true;
    }
    uint64_t total = 0;
    int last_pct = -1;
    for (;;) {
        int r = esp_http_client_read(cli, (char *)chunk, 4096);
        if (r < 0) {
            snprintf(err, sizeof(err), "下载中断：%s", esp_err_to_name((esp_err_t)r));
            goto fail;
        }
        if (r == 0) break;
        er = esp_ota_write(handle, chunk, (size_t)r);
        if (er != ESP_OK) {
            snprintf(err, sizeof(err), "写入固件失败：%s", esp_err_to_name(er));
            goto fail;
        }
        if (want_sha && psa_hash_update(&sha_op, chunk, (size_t)r) != PSA_SUCCESS) {
            snprintf(err, sizeof(err), "SHA-256 计算失败");
            goto fail;
        }
        total += (uint64_t)r;
        int pct = -1;
        if (content_len > 0) pct = (int)(total * 100ULL / (uint64_t)content_len);
        else if (item.size > 0) pct = (int)(total * 100ULL / item.size);
        if (pct != last_pct) {
            last_pct = pct;
            snprintf(msg, sizeof(msg), "正在下载固件 %s (%d%%)", item.version,
                     pct < 0 ? 0 : pct);
            ota_set_state(OTA_STATE_RUNNING, pct, msg);
        }
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    cli = NULL;

    if (item.size > 0 && total != item.size) {
        snprintf(err, sizeof(err), "固件下载不完整（%llu / %lu）",
                 (unsigned long long)total, (unsigned long)item.size);
        goto fail;
    }
    if (want_sha) {
        uint8_t digest[32];
        char hex[65];
        size_t digest_len = 0;
        psa_status_t ps = psa_hash_finish(&sha_op, digest, sizeof(digest), &digest_len);
        sha_active = false;
        if (ps != PSA_SUCCESS || digest_len != 32) {
            snprintf(err, sizeof(err), "SHA-256 计算失败");
            goto fail;
        }
        bytes_to_hex(digest, 32, hex, sizeof(hex));
        if (strcasecmp(hex, item.sha256) != 0) {
            snprintf(err, sizeof(err), "固件 SHA-256 校验失败");
            goto fail;
        }
        printf("%s sha256 ok\r\n", TAG);
    }
    ota_set_state(OTA_STATE_RUNNING, 99, "校验固件镜像…");
    er = esp_ota_end(handle);
    handle_open = false;
    if (er != ESP_OK) {
        snprintf(err, sizeof(err), "固件镜像校验失败：%s", esp_err_to_name(er));
        goto fail;
    }
    er = esp_ota_set_boot_partition(part);
    if (er != ESP_OK) {
        snprintf(err, sizeof(err), "设置启动分区失败：%s", esp_err_to_name(er));
        goto fail;
    }
    if (chunk) free(chunk);
    if (ca) free(ca);
    taskENTER_CRITICAL(&s_mux);
    s_ss.state = OTA_STATE_SUCCESS;
    s_ss.progress = 100;
    snprintf(s_ss.message, sizeof(s_ss.message), "升级完成，正在重启到 v%s…", item.version);
    snprintf(s_ss.target_version, sizeof(s_ss.target_version), "%s", item.version);
    taskEXIT_CRITICAL(&s_mux);
    printf("%s success version=%s size=%llu, restarting...\r\n", TAG, item.version,
           (unsigned long long)total);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
    vTaskDelete(NULL);
    return;

fail:
    if (sha_active) {
        psa_hash_abort(&sha_op);
    }
    if (cli) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
    }
    if (handle_open) esp_ota_abort(handle);
    if (chunk) free(chunk);
    if (ca) free(ca);
    printf("%s FAIL: %s\r\n", TAG, err);
    ota_set_state(OTA_STATE_FAILED, -1, err);
    s_busy = false;
    vTaskDelete(NULL);
}

bool ota_update_start(const res_item_t *fw)
{
    if (!fw || s_busy) return false;
    if (fw->type != RES_TYPE_FIRMWARE) return false;
    res_item_t *arg = (res_item_t *)malloc(sizeof(res_item_t));
    if (!arg) return false;
    *arg = *fw;
    s_busy = true;
    snprintf(s_ss.target_version, sizeof(s_ss.target_version), "%s", fw->version);
    ota_set_state(OTA_STATE_RUNNING, 0, "准备升级…");
    if (xTaskCreate(ota_task, "ota_task", OTA_TASK_STACK, arg, 4, NULL) != pdPASS) {
        free(arg);
        s_busy = false;
        ota_set_state(OTA_STATE_FAILED, -1, "升级任务创建失败（内存不足）");
        return false;
    }
    return true;
}
