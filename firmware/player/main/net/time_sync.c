#include "time_sync.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_wifi.h"

#include "sd_store.h"

#define WIFI_CONNECTED_BIT   BIT0
#define WIFI_FAIL_BIT        BIT1
#define TIME_WIFI_TRIES      3
#define TIME_WIFI_TIMEOUT_MS 12000
#define TIME_SD_WAIT_MS      15000
#define TIME_SNTP_TIMEOUT_MS 10000
/* 同步成功判定阈值：2023-11-14 之后的时间才算拿到真实时间 */
#define TIME_MIN_VALID_EPOCH 1700000000

static EventGroupHandle_t s_evt = NULL;
static volatile bool s_synced = false;
static volatile int s_disc_reason = -1;

static bool read_wifi_cfg(char *ssid, size_t ssid_sz, char *pass, size_t pass_sz)
{
    char path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, "wifi.txt", path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        /* 兼容未归位：回退根目录 */
        sd_store_path(NULL, "wifi.txt", path, sizeof(path));
        fp = fopen(path, "rb");
    }
    if (!fp) {
        printf("[TIME] wifi.txt not found (config/ or root), clock stays --:--\r\n");
        return false;
    }
    char line[128];
    if (!fgets(line, sizeof(line), fp)) {
        fclose(fp);
        printf("[TIME] wifi.txt empty\r\n");
        return false;
    }
    char *p = line;
    const unsigned char *u = (const unsigned char *)p;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
        p += 3;   /* UTF-8 BOM */
    }
    /* 去掉行尾 \r\n（名称保留中间空格，密码原样保留） */
    p[strcspn(p, "\r\n")] = '\0';
    size_t sl = strnlen(p, ssid_sz - 1);
    memcpy(ssid, p, sl);
    ssid[sl] = '\0';

    pass[0] = '\0';
    if (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        size_t pl = strnlen(line, pass_sz - 1);
        memcpy(pass, line, pl);
        pass[pl] = '\0';
    }
    fclose(fp);
    if (ssid[0] == '\0') {
        printf("[TIME] wifi.txt has empty SSID\r\n");
        return false;
    }
    return true;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (data) {
            s_disc_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        }
        if (s_evt) {
            xEventGroupSetBits(s_evt, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (s_evt) {
            xEventGroupSetBits(s_evt, WIFI_CONNECTED_BIT);
        }
    }
}

static void time_sync_task(void *arg)
{
    (void)arg;

    /* 等 SD 卡挂载（audio 任务异步挂载并扫描） */
    int waited = 0;
    while (!sd_store_is_mounted() && waited < TIME_SD_WAIT_MS) {
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
    }
    if (!sd_store_is_mounted()) {
        printf("[TIME] SD not mounted, clock stays --:--\r\n");
        goto done;
    }

    char ssid[64];
    char pass[64];
    if (!read_wifi_cfg(ssid, sizeof(ssid), pass, sizeof(pass))) {
        goto done;
    }

    s_evt = xEventGroupCreate();
    if (!s_evt) {
        printf("[TIME] no memory for event group\r\n");
        goto done;
    }

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        printf("[TIME] netif init failed: %s\r\n", esp_err_to_name(ret));
        goto done;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        printf("[TIME] event loop failed: %s\r\n", esp_err_to_name(ret));
        goto done;
    }
    esp_netif_create_default_wifi_sta();

    printf("[TIME] heap before wifi: int_free=%u int_max=%u dma_free=%u psram_free=%u\r\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&wcfg);
    if (ret != ESP_OK) {
        printf("[TIME] wifi init failed: %s\r\n", esp_err_to_name(ret));
        goto done;
    }
    printf("[TIME] heap after wifi: int_free=%u int_max=%u dma_free=%u psram_free=%u\r\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        wifi_event_handler, NULL, NULL);

    wifi_config_t wc = {0};
    size_t ssid_len = strnlen(ssid, sizeof(wc.sta.ssid) - 1);
    memcpy(wc.sta.ssid, ssid, ssid_len);
    size_t pass_len = strnlen(pass, sizeof(wc.sta.password) - 1);
    memcpy(wc.sta.password, pass, pass_len);
    wc.sta.threshold.authmode = (pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;

    ret = esp_wifi_set_mode(WIFI_MODE_STA);
    printf("[TIME] set_mode=%s\r\n", esp_err_to_name(ret));
    ret = esp_wifi_set_config(WIFI_IF_STA, &wc);
    printf("[TIME] set_config=%s (ssid_len=%u pass_len=%u)\r\n",
           esp_err_to_name(ret), (unsigned)ssid_len, (unsigned)pass_len);
    esp_wifi_set_ps(WIFI_PS_NONE);
    ret = esp_wifi_start();
    printf("[TIME] wifi_start=%s\r\n", esp_err_to_name(ret));

    printf("[TIME] connecting WiFi SSID=%s ...\r\n", ssid);
    bool connected = false;
    for (int try = 0; try < TIME_WIFI_TRIES && !connected; try++) {
        s_disc_reason = -1;
        xEventGroupClearBits(s_evt, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
        ret = esp_wifi_connect();
        printf("[TIME] connect()=%s\r\n", esp_err_to_name(ret));
        EventBits_t bits = xEventGroupWaitBits(s_evt,
                                               WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                               pdTRUE, pdFALSE,
                                               pdMS_TO_TICKS(TIME_WIFI_TIMEOUT_MS));
        if (bits & WIFI_CONNECTED_BIT) {
            connected = true;
            break;
        }
        printf("[TIME] WiFi connect attempt %d failed (reason=%d)\r\n", try + 1, s_disc_reason);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (!connected) {
        printf("[TIME] WiFi connect failed (SSID=%s), scan AP list:\r\n", ssid);
        ret = esp_wifi_scan_start(NULL, true);
        if (ret == ESP_OK) {
            uint16_t ap_num = 0;
            esp_wifi_scan_get_ap_num(&ap_num);
            static wifi_ap_record_t recs[20];
            uint16_t n = ap_num > 20 ? 20 : ap_num;
            if (n > 0 && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
                for (int i = 0; i < n; i++) {
                    printf("[TIME] AP ssid=\"%s\" ch=%u rssi=%d auth=%d\r\n",
                           (const char *)recs[i].ssid, (unsigned)recs[i].primary,
                           (int)recs[i].rssi, (int)recs[i].authmode);
                }
            }
            printf("[TIME] scan done: ap_num=%u\r\n", (unsigned)ap_num);
        } else {
            printf("[TIME] scan_start failed: %s\r\n", esp_err_to_name(ret));
        }
        esp_wifi_disconnect();
        esp_wifi_stop();
        goto done;
    }

    printf("[TIME] WiFi connected, starting SNTP...\r\n");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_init();

    bool got_time = false;
    for (int i = 0; i < TIME_SNTP_TIMEOUT_MS / 200; i++) {
        if (time(NULL) >= TIME_MIN_VALID_EPOCH) {
            got_time = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (got_time) {
        s_synced = true;
        time_t now = time(NULL) + 8 * 3600;   /* UTC+8 */
        struct tm tmv;
        gmtime_r(&now, &tmv);
        printf("[TIME] synced: %04d-%02d-%02d %02d:%02d:%02d (UTC+8)\r\n",
               tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
               tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    } else {
        printf("[TIME] SNTP timeout, clock stays --:--\r\n");
    }

    /* 对时结束就关闭 WiFi：后续不再需要网络，避免与蓝牙 A2DP 音频争抢共存时隙 */
    esp_sntp_stop();
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_wifi_deinit();
    printf("[TIME] WiFi stopped\r\n");

done:
    if (s_evt) {
        vEventGroupDelete(s_evt);
        s_evt = NULL;
    }
    printf("[TIME] task exit (synced=%d)\r\n", s_synced ? 1 : 0);
    vTaskDelete(NULL);
}

void time_sync_start(void)
{
    xTaskCreate(time_sync_task, "time_sync", 4096, NULL, 3, NULL);
}

bool time_sync_synced(void)
{
    return s_synced;
}

void time_sync_get_clock(char *buf, size_t buf_sz)
{
    if (!buf || buf_sz == 0) {
        return;
    }
    if (!s_synced) {
        snprintf(buf, buf_sz, "--:--");
        return;
    }
    time_t now = time(NULL) + 8 * 3600;
    struct tm tmv;
    gmtime_r(&now, &tmv);
    snprintf(buf, buf_sz, "%02d:%02d", tmv.tm_hour, tmv.tm_min);
}

/* W09：桌面大时钟用，带秒 "HH:MM:SS"；未同步返回 "--:--:--" */
void time_sync_get_clock_ss(char *buf, size_t buf_sz)
{
    if (!buf || buf_sz == 0) {
        return;
    }
    if (!s_synced) {
        snprintf(buf, buf_sz, "--:--:--");
        return;
    }
    time_t now = time(NULL) + 8 * 3600;
    struct tm tmv;
    gmtime_r(&now, &tmv);
    snprintf(buf, buf_sz, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}
