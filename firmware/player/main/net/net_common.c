/* W13：联网公共底座实现（清单/下载/OTA/在线音源共用） */

#include "net_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"

#include "sd_store.h"
#include "time_sync.h"
#include "wifi_mgr.h"

#define TAG "[NET]"

bool net_require_online(char *err, size_t err_sz)
{
    wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    if (!w.on) {
        if (err && err_sz) snprintf(err, err_sz, "WiFi 未开启，无法联网");
        return false;
    }
    if (w.state != WIFI_MGR_STATE_CONNECTED) {
        if (err && err_sz) snprintf(err, err_sz, "WiFi 未连接，无法联网");
        return false;
    }
    if (w.ip[0] == '\0') {
        if (err && err_sz) snprintf(err, err_sz, "WiFi 未获取到 IP，无法联网");
        return false;
    }
    return true;
}

bool net_time_ready(uint32_t wait_ms, char *err, size_t err_sz)
{
    if (time_sync_synced()) return true;
    uint32_t waited = 0;
    while (!time_sync_synced() && waited < wait_ms) {
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
    }
    if (!time_sync_synced()) {
        if (err && err_sz) snprintf(err, err_sz, "系统时间未同步，暂时无法校验证书");
        return false;
    }
    return true;
}

char *net_load_ca(void)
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

void net_http_config_with_ca(esp_http_client_config_t *cfg, char **ca_out)
{
    if (!cfg) return;
    char *ca = net_load_ca();
    if (ca) {
        cfg->cert_pem = ca;
        if (ca_out) *ca_out = ca;
        else free(ca);
    } else {
        cfg->crt_bundle_attach = esp_crt_bundle_attach;
    }
}