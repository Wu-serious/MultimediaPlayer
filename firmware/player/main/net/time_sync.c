#include "time_sync.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_sntp.h"

/* 同步成功判定阈值：2023-11-14 之后的时间才算拿到真实时间 */
#define TIME_MIN_VALID_EPOCH 1700000000

static volatile bool s_synced = false;
static bool s_sntp_started = false;

static void sntp_sync_cb(struct timeval *tv)
{
    if (!tv || tv->tv_sec < TIME_MIN_VALID_EPOCH) {
        return;
    }
    s_synced = true;
    time_t now = tv->tv_sec + 8 * 3600;   /* UTC+8 */
    struct tm tmv;
    gmtime_r(&now, &tmv);
    printf("[TIME] synced: %04d-%02d-%02d %02d:%02d:%02d (UTC+8)\r\n",
           tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
           tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

/* 由 wifi_mgr 在拿到 IP 后调用；可重复调用，只启动一次 SNTP */
void time_sync_sntp_start(void)
{
    if (s_sntp_started) {
        return;
    }
    s_sntp_started = true;
    printf("[TIME] starting SNTP...\r\n");
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_set_time_sync_notification_cb(sntp_sync_cb);
    esp_sntp_init();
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
