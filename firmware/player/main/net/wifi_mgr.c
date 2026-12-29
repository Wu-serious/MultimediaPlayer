#include "wifi_mgr.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/ip_addr.h"
#include "nvs.h"

#include "sd_store.h"
#include "time_sync.h"

#define TAG "[WIFI]"
#define SET_NVS_NS   "settings"
#define KEY_ON       "wifi_on"
#define KEY_SSID     "wifi_ssid"
#define KEY_PASS     "wifi_pass"

#define EV_CONNECTED   BIT0
#define EV_DISCONNECTED BIT1
#define EV_SCAN_DONE   BIT2
#define EV_CMD         BIT3

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static wifi_mgr_snapshot_t s_ss;
static EventGroupHandle_t s_evt = NULL;
static TaskHandle_t s_task = NULL;

/* 后台任务私有状态 */
static char s_pass[65];
static bool s_wifi_inited = false;
static bool s_wifi_started = false;
static bool s_connected = false;
static bool s_manual_disc = false;
static int  s_retry = 0;
static int64_t s_retry_at_us = 0;
static int  s_disc_reason = -1;
static char s_pending_ip[16];

/* 待处理命令（LVGL 任务置位，后台任务消费） */
static bool s_cmd_toggle = false;
static bool s_cmd_connect = false;
static bool s_cmd_disconnect = false;
static bool s_cmd_scan_start = false;
static bool s_cmd_scan_stop = false;

static void ss_set_state(wifi_mgr_state_t st, const char *err)
{
    taskENTER_CRITICAL(&s_mux);
    s_ss.state = st;
    if (err) {
        snprintf(s_ss.last_error, sizeof(s_ss.last_error), "%s", err);
    } else {
        s_ss.last_error[0] = '\0';
    }
    taskEXIT_CRITICAL(&s_mux);
}

static void nvs_save_on(bool on)
{
    nvs_handle_t h;
    if (nvs_open(SET_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, KEY_ON, on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void nvs_save_creds(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(SET_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, KEY_SSID, ssid);
        nvs_set_str(h, KEY_PASS, pass ? pass : "");
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool nvs_load_creds(char *ssid, size_t ssid_sz, char *pass, size_t pass_sz)
{
    nvs_handle_t h;
    if (nvs_open(SET_NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t sl = ssid_sz, pl = pass_sz;
    bool ok = (nvs_get_str(h, KEY_SSID, ssid, &sl) == ESP_OK && ssid[0] != '\0');
    if (ok) {
        if (nvs_get_str(h, KEY_PASS, pass, &pl) != ESP_OK) {
            pass[0] = '\0';
        }
    }
    nvs_close(h);
    return ok;
}

/* 读取 SD 卡 /config/wifi.txt（兼容根目录 wifi.txt），格式：第一行 SSID，第二行密码 */
static bool read_sd_wifi(const char *path, char *ssid, size_t ssid_sz, char *pass, size_t pass_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    char line[128];
    if (!fgets(line, sizeof(line), fp)) {
        fclose(fp);
        return false;
    }
    char *p = line;
    const unsigned char *u = (const unsigned char *)p;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) p += 3;
    p[strcspn(p, "\r\n")] = '\0';
    snprintf(ssid, ssid_sz, "%.*s", (int)(ssid_sz - 1), p);
    pass[0] = '\0';
    if (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        snprintf(pass, pass_sz, "%.*s", (int)(pass_sz - 1), line);
    }
    fclose(fp);
    return ssid[0] != '\0';
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (data) {
            s_disc_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        }
        if (s_evt) xEventGroupSetBits(s_evt, EV_DISCONNECTED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (s_evt) xEventGroupSetBits(s_evt, EV_SCAN_DONE);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (data) {
            const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
            snprintf(s_pending_ip, sizeof(s_pending_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        } else {
            s_pending_ip[0] = '\0';
        }
        if (s_evt) xEventGroupSetBits(s_evt, EV_CONNECTED);
    }
}

static bool net_init_once(void)
{
    if (s_wifi_inited) return true;
    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        printf("%s netif init failed: %s\r\n", TAG, esp_err_to_name(ret));
        return false;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        printf("%s event loop failed: %s\r\n", TAG, esp_err_to_name(ret));
        return false;
    }
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&wcfg);
    if (ret != ESP_OK) {
        printf("%s wifi init failed: %s\r\n", TAG, esp_err_to_name(ret));
        return false;
    }
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        wifi_event_handler, NULL, NULL);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_ps(WIFI_PS_NONE);
    s_wifi_inited = true;
    return true;
}

static void task_start_connect(void)
{
    char ssid[WIFI_MGR_SSID_LEN];
    char pass[65];
    bool on;
    taskENTER_CRITICAL(&s_mux);
    on = s_ss.on;
    snprintf(ssid, sizeof(ssid), "%s", s_ss.ssid);
    taskEXIT_CRITICAL(&s_mux);
    if (!on || ssid[0] == '\0') {
        ss_set_state(on ? WIFI_MGR_STATE_NO_CFG : WIFI_MGR_STATE_OFF, on ? "未配置 WiFi" : NULL);
        return;
    }
    snprintf(pass, sizeof(pass), "%s", s_pass);

    wifi_config_t wc = {0};
    size_t sl = strnlen(ssid, sizeof(wc.sta.ssid) - 1);
    memcpy(wc.sta.ssid, ssid, sl);
    size_t pl = strnlen(pass, sizeof(wc.sta.password) - 1);
    memcpy(wc.sta.password, pass, pl);
    wc.sta.threshold.authmode = (pass[0] == '\0') ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable = true;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (!s_wifi_started) {
        esp_err_t sr = esp_wifi_start();
        if (sr != ESP_OK) {
            printf("%s wifi start failed: %s\r\n", TAG, esp_err_to_name(sr));
            ss_set_state(WIFI_MGR_STATE_FAILED, "WiFi 启动失败");
            return;
        }
        s_wifi_started = true;
    }
    s_connected = false;
    s_retry_at_us = 0;
    ss_set_state(WIFI_MGR_STATE_CONNECTING, NULL);
    esp_err_t cr = esp_wifi_connect();
    printf("%s connect ssid=%s ret=%s\r\n", TAG, ssid, esp_err_to_name(cr));
}

static void task_stop_wifi(void)
{
    if (s_wifi_started) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_wifi_started = false;
    }
    s_connected = false;
    s_retry = 0;
    s_retry_at_us = 0;
    ss_set_state(WIFI_MGR_STATE_OFF, NULL);
    taskENTER_CRITICAL(&s_mux);
    s_ss.scanning = false;
    s_ss.ap_count = 0;
    s_ss.ip[0] = '\0';
    s_ss.rssi = 0;
    taskEXIT_CRITICAL(&s_mux);
    printf("%s off\r\n", TAG);
}

static void task_handle_connected(void)
{
    wifi_ap_record_t ap = {0};
    int rssi = 0;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) rssi = ap.rssi;
    char ssid[WIFI_MGR_SSID_LEN];
    taskENTER_CRITICAL(&s_mux);
    snprintf(ssid, sizeof(ssid), "%s", s_ss.ssid);
    snprintf(s_ss.ip, sizeof(s_ss.ip), "%s", s_pending_ip);
    s_ss.rssi = rssi;
    s_ss.state = WIFI_MGR_STATE_CONNECTED;
    s_ss.last_error[0] = '\0';
    s_ss.scanning = false;
    taskEXIT_CRITICAL(&s_mux);
    s_connected = true;
    s_retry = 0;
    s_retry_at_us = 0;
    nvs_save_creds(ssid, s_pass);
    printf("%s connected ssid=%s ip=%s rssi=%d\r\n", TAG, ssid, s_pending_ip, rssi);
    time_sync_sntp_start();
}

static void task_handle_disconnected(void)
{
    s_connected = false;
    printf("%s disconnected reason=%d\r\n", TAG, s_disc_reason);
    bool on, manual;
    char ssid[WIFI_MGR_SSID_LEN];
    taskENTER_CRITICAL(&s_mux);
    on = s_ss.on;
    snprintf(ssid, sizeof(ssid), "%s", s_ss.ssid);
    s_ss.ip[0] = '\0';
    s_ss.rssi = 0;
    taskEXIT_CRITICAL(&s_mux);
    manual = s_manual_disc;
    if (!on) return;
    if (manual) {
        ss_set_state(WIFI_MGR_STATE_FAILED, "已断开");
        return;
    }
    if (ssid[0] == '\0') {
        ss_set_state(WIFI_MGR_STATE_NO_CFG, "未配置 WiFi");
        return;
    }
    /* 自动重连：指数退避 1/2/4/8s 封顶 */
    s_retry++;
    int shift = (s_retry - 1) > 3 ? 3 : (s_retry - 1);
    int delay_s = 1 << shift;
    s_retry_at_us = esp_timer_get_time() + (int64_t)delay_s * 1000000LL;
    ss_set_state(WIFI_MGR_STATE_FAILED, "连接失败，稍后重试");
    printf("%s retry in %ds (attempt %d)\r\n", TAG, delay_s, s_retry);
}

static void task_handle_scan_done(void)
{
    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > WIFI_MGR_MAX_AP) num = WIFI_MGR_MAX_AP;
    static wifi_ap_record_t recs[WIFI_MGR_MAX_AP];
    uint16_t n = num;
    if (n > 0) {
        esp_wifi_scan_get_ap_records(&n, recs);
    }
    char saved_ssid[WIFI_MGR_SSID_LEN];
    taskENTER_CRITICAL(&s_mux);
    snprintf(saved_ssid, sizeof(saved_ssid), "%s", s_ss.ssid);
    taskEXIT_CRITICAL(&s_mux);

    wifi_mgr_ap_t list[WIFI_MGR_MAX_AP];
    int cnt = 0;
    for (int i = 0; i < (int)n; i++) {
        const char *ssid = (const char *)recs[i].ssid;
        if (!ssid || ssid[0] == '\0') continue;
        bool dup = false;
        for (int k = 0; k < cnt; k++) {
            if (strcmp(list[k].ssid, ssid) == 0) {
                if (recs[i].rssi > list[k].rssi) list[k].rssi = recs[i].rssi;
                dup = true;
                break;
            }
        }
        if (dup) continue;
        if (cnt >= WIFI_MGR_MAX_AP) break;
        snprintf(list[cnt].ssid, sizeof(list[cnt].ssid), "%s", ssid);
        list[cnt].rssi = recs[i].rssi;
        list[cnt].secure = (recs[i].authmode != WIFI_AUTH_OPEN);
        list[cnt].saved = (saved_ssid[0] && strcmp(saved_ssid, ssid) == 0);
        cnt++;
    }
    /* 按信号强弱降序 */
    for (int i = 0; i < cnt; i++) {
        for (int j = i + 1; j < cnt; j++) {
            if (list[j].rssi > list[i].rssi) {
                wifi_mgr_ap_t tmp = list[i];
                list[i] = list[j];
                list[j] = tmp;
            }
        }
    }
    taskENTER_CRITICAL(&s_mux);
    s_ss.scanning = false;
    s_ss.ap_count = cnt;
    for (int i = 0; i < cnt; i++) s_ss.aps[i] = list[i];
    taskEXIT_CRITICAL(&s_mux);
    printf("%s scan done ap=%d\r\n", TAG, cnt);
}

static void wifi_mgr_task(void *arg)
{
    (void)arg;

    if (!net_init_once()) {
        ss_set_state(WIFI_MGR_STATE_FAILED, "WiFi 初始化失败");
        vTaskDelete(NULL);
        return;
    }

    /* 凭证优先级：SD 卡 /config/wifi.txt（等待 SD 挂载最多 8s）> NVS 保存的上次网络 */
    char sd_ssid[WIFI_MGR_SSID_LEN] = "";
    char sd_pass[65] = "";
    char cfg_path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, "wifi.txt", cfg_path, sizeof(cfg_path));
    int waited = 0;
    while (!sd_store_is_mounted() && waited < 8000) {
        vTaskDelay(pdMS_TO_TICKS(100));
        waited += 100;
    }
    bool have_creds = false;
    if (sd_store_is_mounted() && read_sd_wifi(cfg_path, sd_ssid, sizeof(sd_ssid), sd_pass, sizeof(sd_pass))) {
        have_creds = true;
        printf("%s creds from SD wifi.txt ssid=%s\r\n", TAG, sd_ssid);
    } else {
        char fb_path[SD_STORE_PATH_LEN];
        sd_store_path(NULL, "wifi.txt", fb_path, sizeof(fb_path));
        if (sd_store_is_mounted() && read_sd_wifi(fb_path, sd_ssid, sizeof(sd_ssid), sd_pass, sizeof(sd_pass))) {
            have_creds = true;
            printf("%s creds from SD root wifi.txt ssid=%s\r\n", TAG, sd_ssid);
        }
    }
    if (!have_creds) {
        if (nvs_load_creds(sd_ssid, sizeof(sd_ssid), sd_pass, sizeof(sd_pass))) {
            have_creds = true;
            printf("%s creds from NVS ssid=%s\r\n", TAG, sd_ssid);
        }
    }
    if (have_creds) {
        taskENTER_CRITICAL(&s_mux);
        snprintf(s_ss.ssid, sizeof(s_ss.ssid), "%s", sd_ssid);
        taskEXIT_CRITICAL(&s_mux);
        snprintf(s_pass, sizeof(s_pass), "%s", sd_pass);
        nvs_save_creds(sd_ssid, sd_pass);
    }

    bool on;
    taskENTER_CRITICAL(&s_mux);
    on = s_ss.on;
    taskEXIT_CRITICAL(&s_mux);
    if (on) {
        if (have_creds) {
            task_start_connect();
        } else {
            ss_set_state(WIFI_MGR_STATE_NO_CFG, "未配置 WiFi");
        }
    } else {
        ss_set_state(WIFI_MGR_STATE_OFF, NULL);
    }

    for (;;) {
        EventBits_t bits = xEventGroupWaitBits(s_evt,
                                               EV_CONNECTED | EV_DISCONNECTED | EV_SCAN_DONE | EV_CMD,
                                               pdTRUE, pdFALSE, pdMS_TO_TICKS(200));

        /* 命令处理 */
        bool c_toggle, c_conn, c_disc, c_scan, c_scan_stop;
        taskENTER_CRITICAL(&s_mux);
        c_toggle = s_cmd_toggle; s_cmd_toggle = false;
        c_conn = s_cmd_connect; s_cmd_connect = false;
        c_disc = s_cmd_disconnect; s_cmd_disconnect = false;
        c_scan = s_cmd_scan_start; s_cmd_scan_start = false;
        c_scan_stop = s_cmd_scan_stop; s_cmd_scan_stop = false;
        taskEXIT_CRITICAL(&s_mux);

        if (c_toggle) {
            taskENTER_CRITICAL(&s_mux);
            on = s_ss.on;
            taskEXIT_CRITICAL(&s_mux);
            if (on) {
                s_manual_disc = false;
                s_retry = 0;
                task_start_connect();
            } else {
                s_manual_disc = false;
                task_stop_wifi();
            }
        }
        if (c_disc) {
            s_manual_disc = true;
            s_retry_at_us = 0;
            esp_wifi_disconnect();
            s_connected = false;
            taskENTER_CRITICAL(&s_mux);
            s_ss.ip[0] = '\0';
            s_ss.rssi = 0;
            s_ss.state = WIFI_MGR_STATE_FAILED;
            snprintf(s_ss.last_error, sizeof(s_ss.last_error), "已断开");
            taskEXIT_CRITICAL(&s_mux);
            printf("%s manual disconnect\r\n", TAG);
        }
        if (c_conn) {
            s_manual_disc = false;
            s_retry = 0;
            taskENTER_CRITICAL(&s_mux);
            on = s_ss.on;
            taskEXIT_CRITICAL(&s_mux);
            if (on) task_start_connect();
        }
        if (c_scan_stop) {
            if (s_wifi_started) esp_wifi_scan_stop();
            taskENTER_CRITICAL(&s_mux);
            s_ss.scanning = false;
            taskEXIT_CRITICAL(&s_mux);
        }
        if (c_scan) {
            taskENTER_CRITICAL(&s_mux);
            on = s_ss.on;
            taskEXIT_CRITICAL(&s_mux);
            if (on && s_wifi_started) {
                esp_err_t sr = esp_wifi_scan_start(NULL, false);
                printf("%s scan start ret=%s\r\n", TAG, esp_err_to_name(sr));
                if (sr != ESP_OK) {
                    taskENTER_CRITICAL(&s_mux);
                    s_ss.scanning = false;
                    taskEXIT_CRITICAL(&s_mux);
                }
            }
        }

        if (bits & EV_CONNECTED) {
            task_handle_connected();
        }
        if (bits & EV_DISCONNECTED) {
            task_handle_disconnected();
        }
        if (bits & EV_SCAN_DONE) {
            task_handle_scan_done();
        }

        /* 自动重连定时 */
        if (s_retry_at_us > 0 && esp_timer_get_time() >= s_retry_at_us) {
            taskENTER_CRITICAL(&s_mux);
            on = s_ss.on;
            taskEXIT_CRITICAL(&s_mux);
            if (on && !s_manual_disc && !s_connected) {
                printf("%s auto-reconnect\r\n", TAG);
                task_start_connect();
            } else {
                s_retry_at_us = 0;
            }
        }
    }
}

void wifi_mgr_init(void)
{
    if (s_task) return;
    memset(&s_ss, 0, sizeof(s_ss));
    s_ss.on = true;   /* 首次无 NVS 记录默认开启，保持原有对时行为 */
    s_ss.state = WIFI_MGR_STATE_OFF;

    nvs_handle_t h;
    if (nvs_open(SET_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 1;
        if (nvs_get_u8(h, KEY_ON, &v) == ESP_OK) s_ss.on = (v != 0);
        nvs_close(h);
    }

    s_evt = xEventGroupCreate();
    if (!s_evt) {
        printf("%s event group alloc failed\r\n", TAG);
        return;
    }
    if (xTaskCreate(wifi_mgr_task, "wifi_mgr", 4096, NULL, 3, &s_task) != pdPASS) {
        printf("%s task create failed\r\n", TAG);
        s_task = NULL;
    }
}

bool wifi_mgr_is_on(void)
{
    bool on;
    taskENTER_CRITICAL(&s_mux);
    on = s_ss.on;
    taskEXIT_CRITICAL(&s_mux);
    return on;
}

void wifi_mgr_set_on(bool on)
{
    taskENTER_CRITICAL(&s_mux);
    s_ss.on = on;
    s_cmd_toggle = true;
    taskEXIT_CRITICAL(&s_mux);
    nvs_save_on(on);
    printf("%s switch %s\r\n", TAG, on ? "ON" : "OFF");
    if (s_evt) xEventGroupSetBits(s_evt, EV_CMD);
}

void wifi_mgr_scan_start(void)
{
    taskENTER_CRITICAL(&s_mux);
    if (!s_ss.on) {
        taskEXIT_CRITICAL(&s_mux);
        return;
    }
    s_ss.scanning = true;
    s_ss.ap_count = 0;
    s_cmd_scan_start = true;
    taskEXIT_CRITICAL(&s_mux);
    if (s_evt) xEventGroupSetBits(s_evt, EV_CMD);
}

void wifi_mgr_scan_stop(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_cmd_scan_stop = true;
    taskEXIT_CRITICAL(&s_mux);
    if (s_evt) xEventGroupSetBits(s_evt, EV_CMD);
}

void wifi_mgr_connect_saved(void)
{
    s_cmd_connect = true;
    if (s_evt) xEventGroupSetBits(s_evt, EV_CMD);
}

void wifi_mgr_disconnect(void)
{
    s_cmd_disconnect = true;
    if (s_evt) xEventGroupSetBits(s_evt, EV_CMD);
}

void wifi_mgr_force_reconnect(void)
{
    wifi_mgr_connect_saved();
}

void wifi_mgr_get_snapshot(wifi_mgr_snapshot_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL(&s_mux);
    memcpy(out, &s_ss, sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
}
