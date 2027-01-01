/*
 * W07：蓝牙耳机输出整合 —— 蓝牙栈封装（扫描 / 连接 / 状态快照）
 *
 * 初始化链路与 W02 T3 已验证的 examples/bt_audio 一致：
 *   esp_bt_controller_init/enable(ESP_BT_MODE_CLASSIC_BT)
 *   -> esp_bt_audio_init(Bluedroid host + A2DP Source role)
 *   -> esp_bt_audio_classic_set_scan_mode(true, false)
 * 事件回调在 BT 任务上下文，仅更新受自旋锁保护的快照，不直接操作 UI。
 */
#include "bt_ctrl.h"
#include "audio.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_bt.h"
#include "esp_gap_bt_api.h"
#include "esp_bt_audio.h"
#include "esp_bt_audio_classic.h"
#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_event.h"
#include "esp_bt_audio_host.h"
#include "esp_bt_audio_media.h"
#include "esp_bt_audio_vol.h"
#include "nvs.h"

#define BT_TAG "[BT]"

#define BT_NVS_NS       "settings"
#define BT_KEY_ON       "bt_on"
#define BT_KEY_SAVED    "bt_saved"
#define BT_AUTO_STACK   3072

typedef struct {
    uint8_t addr[6];
    char    name[BT_DEV_NAME_LEN];
} bt_saved_dev_t;

typedef struct {
    uint8_t        count;
    uint8_t        last[6];
    bt_saved_dev_t dev[BT_SAVED_MAX];
} bt_saved_store_t;

static bt_snapshot_t  s_snap;
static portMUX_TYPE   s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool           s_inited = false;
static bool           s_power_on = true;       /* 设置页蓝牙开关（NVS 持久化，默认开） */
static bool           s_manual_disc = false;   /* 主动断开：不触发掉线自动回连 */
static bool           s_auto_busy = false;
static int            s_auto_rounds = 0;      /* 连续未连上的自动回连轮数（连上或手动操作清零） */
static bool           s_ever_connected = false; /* 当前链路是否真正建立过（区分连接失败与已连接掉线） */
#define BT_AUTO_MAX_ROUNDS 3                   /* 耳机不在线时最多尝试 3 轮（每轮 3 次），避免无限寻呼干扰 WiFi */
static bt_saved_store_t s_saved;

/* W07：无名远端设备名称主动查询记录（最多跟踪 16 个地址） */
static struct {
    bool      used;
    uint8_t   bda[6];
    uint8_t   tries;
    TickType_t last_try;
} s_name_req[16];

/* W07：A2DP Source 媒体流（连接后由 media_start 产生，供 gmf io_bt 绑定） */
static esp_bt_audio_stream_handle_t       s_a2dp_stream = NULL;
static esp_bt_audio_stream_codec_info_t   s_a2dp_codec;
static bool                               s_a2dp_codec_valid = false;
static bt_route_cb_t                      s_route_cb = NULL;
static void                              *s_route_ctx = NULL;
static void                             (*s_guard_cb)(void) = NULL; /* 同步停蓝牙 GMF 管线保护回调 */
static volatile int                       s_vol_notify = -1;        /* 耳机端上报的新音量（0~100），-1 无新值 */

static void fmt_addr(const uint8_t addr[6], char *out, size_t sz)
{
    snprintf(out, sz, "%02x:%02x:%02x:%02x:%02x:%02x",
             addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
}

static bool addr_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

/* ---------- 开关状态与已配对设备持久化（NVS namespace "settings"） ---------- */

static void bt_nvs_save_on(bool on)
{
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, BT_KEY_ON, on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void saved_load(void)
{
    memset(&s_saved, 0, sizeof(s_saved));
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_saved);
    if (nvs_get_blob(h, BT_KEY_SAVED, &s_saved, &len) == ESP_OK) {
        if (s_saved.count > BT_SAVED_MAX) s_saved.count = BT_SAVED_MAX;
    } else {
        memset(&s_saved, 0, sizeof(s_saved));
    }
    nvs_close(h);
}

static void saved_save(void)
{
    bt_saved_store_t tmp;
    portENTER_CRITICAL(&s_mux);
    tmp = s_saved;
    portEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, BT_KEY_SAVED, &tmp, sizeof(tmp));
        nvs_commit(h);
        nvs_close(h);
    }
}

/* 连接成功后记录到已配对列表（按 MAC 去重，最近连接的置为 last） */
static void saved_remember(const uint8_t addr[6], const char *name)
{
    portENTER_CRITICAL(&s_mux);
    int slot = -1;
    for (int i = 0; i < s_saved.count; i++) {
        if (addr_eq(s_saved.dev[i].addr, addr)) { slot = i; break; }
    }
    if (slot < 0) {
        if (s_saved.count < BT_SAVED_MAX) {
            slot = s_saved.count++;
        } else {
            slot = BT_SAVED_MAX - 1;
            /* 淘汰最旧（把最后一项往后移，新设备放尾部）——保持简单：覆盖最后一项 */
        }
    }
    memcpy(s_saved.dev[slot].addr, addr, 6);
    /* 占位名「蓝牙设备」不算有效名字：不覆盖已保存的真名，也不据此写死 */
    if (name && name[0] && strcmp(name, "蓝牙设备") != 0) {
        snprintf(s_saved.dev[slot].name, sizeof(s_saved.dev[slot].name), "%s", name);
    } else if (s_saved.dev[slot].name[0] == '\0') {
        snprintf(s_saved.dev[slot].name, sizeof(s_saved.dev[slot].name), "蓝牙设备");
    }
    memcpy(s_saved.last, addr, 6);
    s_snap.generation++;
    portEXIT_CRITICAL(&s_mux);
    saved_save();
}

static esp_err_t bt_connect_addr(uint8_t addr[6])
{
    char addr_s[18];
    fmt_addr(addr, addr_s, sizeof(addr_s));
    printf("%s CONNECT addr=%s\r\n", BT_TAG, addr_s);
    s_manual_disc = false;
    return esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, addr);
}

static void bt_auto_connect_task(void *arg)
{
    int delay_ms = (int)(intptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    for (int round = 0; round < BT_AUTO_MAX_ROUNDS; round++) {
        for (int attempt = 0; attempt < 3; attempt++) {
            bool on, conn;
            uint8_t addr[6] = {0};
            char name[BT_DEV_NAME_LEN] = "";
            portENTER_CRITICAL(&s_mux);
            on = s_power_on && s_inited;
            conn = s_snap.connected;
            if (s_saved.count > 0) {
                int idx = -1;
                for (int i = 0; i < s_saved.count; i++) {
                    if (addr_eq(s_saved.dev[i].addr, s_saved.last)) { idx = i; break; }
                }
                if (idx < 0) idx = s_saved.count - 1;
                memcpy(addr, s_saved.dev[idx].addr, 6);
                snprintf(name, sizeof(name), "%s", s_saved.dev[idx].name);
            }
            portEXIT_CRITICAL(&s_mux);
            if (!on || conn || addr[0] == 0) goto done;
            /* W14：在线流式播放（扬声器输出）期间暂停主动寻呼——每次寻呼/SDP 都会抢 2.4G 射频，
             * 实测让正在播放的 WiFi 音频断供 0.3~1.8s（听感就是歌曲卡顿/一顿一顿）。
             * 播放期间只等耳机主动回连（手机端/耳机端发起配对重连不受影响）；暂停或停播后自动继续重试。 */
            while (audio_wifi_stream_active()) {
                portENTER_CRITICAL(&s_mux);
                bool still = s_power_on && s_inited && !s_snap.connected;
                portEXIT_CRITICAL(&s_mux);
                if (!still) break;
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            portENTER_CRITICAL(&s_mux);
            on = s_power_on && s_inited;
            conn = s_snap.connected;
            portEXIT_CRITICAL(&s_mux);
            if (!on || conn) goto done;
            char addr_s[18];
            fmt_addr(addr, addr_s, sizeof(addr_s));
            printf("%s AUTO CONNECT %s (%s) round=%d attempt=%d\r\n",
                   BT_TAG, name, addr_s, round + 1, attempt + 1);
            bt_connect_addr(addr);
            vTaskDelay(pdMS_TO_TICKS(4000));
        }
        /* 一轮 3 次均未连上：退避后再试，最多 BT_AUTO_MAX_ROUNDS 轮后停止，避免持续寻呼占用射频影响 WiFi */
        int next_round = round + 1;
        s_auto_rounds = next_round;
        if (next_round < BT_AUTO_MAX_ROUNDS) {
            int backoff_ms = (next_round == 1) ? 10000 : 30000;
            printf("%s auto connect backoff %d ms before round %d\r\n",
                   BT_TAG, backoff_ms, next_round + 1);
            vTaskDelay(pdMS_TO_TICKS(backoff_ms));
        }
    }
    printf("%s auto connect paused after %d rounds (toggle BT or connect manually to retry)\r\n",
           BT_TAG, s_auto_rounds);
done:
    portENTER_CRITICAL(&s_mux);
    s_auto_busy = false;
    portEXIT_CRITICAL(&s_mux);
    vTaskDelete(NULL);
}

static void bt_auto_connect_schedule(int delay_ms)
{
    portENTER_CRITICAL(&s_mux);
    if (s_auto_busy || !s_power_on || !s_inited || s_snap.connected || s_saved.count <= 0) {
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    s_auto_busy = true;
    portEXIT_CRITICAL(&s_mux);
    if (xTaskCreate(bt_auto_connect_task, "bt_auto", BT_AUTO_STACK,
                    (void *)(intptr_t)delay_ms, 3, NULL) != pdPASS) {
        portENTER_CRITICAL(&s_mux);
        s_auto_busy = false;
        portEXIT_CRITICAL(&s_mux);
    }
}

/* 按 MAC 去重：已存在则更新名称与 RSSI，否则追加。
   注意：协议栈分多次上报同一设备（远端名称请求异步返回），后续空名/rssi=0 残包
   不得覆盖已学到的非空名称，否则界面名称会退化为 (unknown)。 */
static void device_collect(const uint8_t addr[6], const char *name, int32_t rssi)
{
    static const uint8_t zero_bda[6] = {0};
    if (!addr || memcmp(addr, zero_bda, 6) == 0) {
        return;
    }
    bool saved_changed = false;
    portENTER_CRITICAL(&s_mux);
    int slot = -1;
    for (int i = 0; i < s_snap.dev_count; i++) {
        if (addr_eq(s_snap.devs[i].addr, addr)) {
            slot = i;
            break;
        }
    }
    if (slot < 0 && s_snap.dev_count < BT_MAX_DEVICES) {
        slot = s_snap.dev_count++;
        s_snap.devs[slot].name[0] = '\0';
        s_snap.devs[slot].rssi = rssi;
    }
    if (slot >= 0) {
        memcpy(s_snap.devs[slot].addr, addr, 6);
        if (name && name[0] != '\0') {
            snprintf(s_snap.devs[slot].name, BT_DEV_NAME_LEN, "%s", name);
        }
        if (rssi != 0) {
            s_snap.devs[slot].rssi = rssi;
        }
        /* 真名到达时回填已配对列表（占位名/空名→真名）与当前连接设备名 */
        if (name && name[0] != '\0' && strcmp(name, "蓝牙设备") != 0) {
            for (int i = 0; i < s_saved.count; i++) {
                if (addr_eq(s_saved.dev[i].addr, addr)) {
                    if (s_saved.dev[i].name[0] == '\0' || strcmp(s_saved.dev[i].name, "蓝牙设备") == 0) {
                        snprintf(s_saved.dev[i].name, sizeof(s_saved.dev[i].name), "%s", name);
                        saved_changed = true;
                    }
                    break;
                }
            }
            if (s_snap.connected && addr_eq(s_snap.conn_bda, addr) &&
                (s_snap.conn_name[0] == '\0' || strcmp(s_snap.conn_name, "蓝牙设备") == 0)) {
                snprintf(s_snap.conn_name, sizeof(s_snap.conn_name), "%s", name);
            }
        }
        s_snap.generation++;
    }
    portEXIT_CRITICAL(&s_mux);
    if (saved_changed) {
        saved_save();
    }
}

static void bt_audio_event_cb(esp_bt_audio_event_t event, void *event_data, void *user_data)
{
    (void)user_data;
    switch (event) {
    case ESP_BT_AUDIO_EVENT_DISCOVERY_STATE_CHG: {
        esp_bt_audio_event_discovery_st_t *d = (esp_bt_audio_event_discovery_st_t *)event_data;
        portENTER_CRITICAL(&s_mux);
        s_snap.discovering = d->discovering;
        s_snap.generation++;
        portEXIT_CRITICAL(&s_mux);
        printf("%s DISCOVERY %s\r\n", BT_TAG, d->discovering ? "started" : "stopped");
        break;
    }
    case ESP_BT_AUDIO_EVENT_DEVICE_DISCOVERED: {
        esp_bt_audio_event_device_discovered_t *d = (esp_bt_audio_event_device_discovered_t *)event_data;
        if (d->tech != ESP_BT_AUDIO_TECH_CLASSIC) {
            break;   /* 只显示经典蓝牙耳机（A2DP） */
        }
        char addr[18];
        fmt_addr(d->addr, addr, sizeof(addr));
        printf("%s FOUND name=%s addr=%s rssi=%ld cod=0x%06x\r\n",
               BT_TAG, d->name, addr, (long)d->rssi,
               (unsigned)d->disc_data.classic.cod);
        device_collect(d->addr, d->name, d->rssi);

        /* W07：EIR 未携带名字的设备（远端名称异步返回时协议栈不回填到后续同名包），
           主动发 Read Remote Name 查询一次；成功后组件回填 DEVICE_DISCOVERED 补全名称。
           加 3s 间隔与最多 4 次尝试限制，避免扫描上报刷屏或高频冲突。 */
        if (d->name[0] == '\0') {
            TickType_t now = xTaskGetTickCount();
            int slot = -1;
            for (int i = 0; i < 16; i++) {
                if (s_name_req[i].used && addr_eq(s_name_req[i].bda, d->addr)) {
                    slot = i;
                    break;
                }
            }
            if (slot < 0) {
                for (int i = 0; i < 16; i++) {
                    if (!s_name_req[i].used) {
                        slot = i;
                        s_name_req[i].used = true;
                        memcpy(s_name_req[i].bda, d->addr, 6);
                        s_name_req[i].tries = 0;
                        s_name_req[i].last_try = 0;
                        break;
                    }
                }
            }
            if (slot >= 0 && s_name_req[slot].tries < 4 &&
                (s_name_req[slot].last_try == 0 || now - s_name_req[slot].last_try >= pdMS_TO_TICKS(3000))) {
                s_name_req[slot].last_try = now;
                esp_err_t nr = esp_bt_gap_read_remote_name((uint8_t *)d->addr);
                printf("%s READ NAME req addr=%s ret=%s\r\n", BT_TAG, addr, esp_err_to_name(nr));
                if (nr == ESP_OK) {
                    s_name_req[slot].tries++;
                }
            }
        }
        break;
    }
    case ESP_BT_AUDIO_EVENT_CONNECTION_STATE_CHG: {
        esp_bt_audio_event_connection_st_t *c = (esp_bt_audio_event_connection_st_t *)event_data;
        char addr[18];
        fmt_addr(c->addr, addr, sizeof(addr));
        printf("%s CONN %s addr=%s tech=%d\r\n",
               BT_TAG, c->connected ? "connected" : "disconnected", addr, (int)c->tech);
        char saved_name[BT_DEV_NAME_LEN] = "";
        portENTER_CRITICAL(&s_mux);
        s_snap.connected = c->connected;
        if (c->connected) {
            memcpy(s_snap.conn_bda, c->addr, 6);
            snprintf(s_snap.conn_addr, sizeof(s_snap.conn_addr), "%s", addr);
            /* 从已发现列表或已配对列表回填设备名 */
            s_snap.conn_name[0] = '\0';
            for (int i = 0; i < s_snap.dev_count; i++) {
                if (addr_eq(s_snap.devs[i].addr, c->addr)) {
                    snprintf(s_snap.conn_name, sizeof(s_snap.conn_name), "%s",
                             s_snap.devs[i].name);
                    break;
                }
            }
            if (s_snap.conn_name[0] == '\0') {
                for (int i = 0; i < s_saved.count; i++) {
                    if (addr_eq(s_saved.dev[i].addr, c->addr)) {
                        snprintf(s_snap.conn_name, sizeof(s_snap.conn_name), "%s",
                                 s_saved.dev[i].name);
                        break;
                    }
                }
            }
            snprintf(saved_name, sizeof(saved_name), "%s", s_snap.conn_name);
            s_manual_disc = false;
        } else {
            s_snap.conn_addr[0] = '\0';
            s_snap.conn_name[0] = '\0';
        }
        s_snap.generation++;
        bool was_connected = s_ever_connected;
        if (c->connected) {
            s_ever_connected = true;
            s_auto_rounds = 0;
        } else {
            s_ever_connected = false;
        }
        bool was_manual = s_manual_disc;
        bool was_on = s_power_on;
        portEXIT_CRITICAL(&s_mux);
        if (c->connected) {
            if (saved_name[0] || s_saved.count < BT_SAVED_MAX) {
                saved_remember(c->addr, saved_name);
            }
            /* 名字为空或仍是占位名：主动向对端读一次名称，回来后经 DEVICE_DISCOVERED
               事件回填已配对列表与当前连接名（组件会把 READ_REMOTE_NAME_EVT 转发过来） */
            if (saved_name[0] == '\0' || strcmp(saved_name, "蓝牙设备") == 0) {
                esp_err_t nr = esp_bt_gap_read_remote_name((uint8_t *)c->addr);
                printf("%s READ NAME on connect addr=%s ret=%s\r\n", BT_TAG, addr, esp_err_to_name(nr));
            }
            /* A2DP 链路建立后主动启动媒体通道，触发 SOURCE/MEDIA stream 分配 */
            esp_err_t mr = esp_bt_audio_media_start(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, NULL);
            printf("%s media_start ret=%s\r\n", BT_TAG, esp_err_to_name(mr));
        } else {
            /* 断连：先同步停蓝牙管线，再清掉旧 stream，通知 audio 层暂停并切回扬声器 */
            if (s_guard_cb) {
                s_guard_cb();
            }
            s_a2dp_stream = NULL;
            s_a2dp_codec_valid = false;
            if (s_route_cb) {
                s_route_cb(BT_ROUTE_DISCONNECTED, s_route_ctx);
            }
            if (was_on && !was_manual && was_connected) {
                /* 仅已建立链路的意外掉线才做 3s 掉线回连；连接未成功（耳机不在线）交给
                 * bt_auto_connect_task 的有限轮次+退避处理，避免两个循环叠加 */
                s_auto_rounds = 0;
                printf("%s link lost, auto reconnect in 3s\r\n", BT_TAG);
                bt_auto_connect_schedule(3000);
            }
        }
        break;
    }
    case ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG: {
        esp_bt_audio_event_stream_st_t *st = (esp_bt_audio_event_stream_st_t *)event_data;
        esp_bt_audio_stream_handle_t h = st->stream_handle;
        esp_bt_audio_stream_dir_t dir = ESP_BT_AUDIO_STREAM_DIR_UNKNOWN;
        esp_bt_audio_stream_profile_t profile = ESP_BT_AUDIO_STREAM_PROFILE_UNKNOWN;
        uint32_t context = 0;
        esp_bt_audio_stream_get_dir(h, &dir);
        esp_bt_audio_stream_get_profile(h, &profile);
        esp_bt_audio_stream_get_context(h, &context);
        printf("%s STREAM state=%d dir=%d profile=%d ctx=%lu\r\n",
               BT_TAG, (int)st->state, (int)dir, (int)profile, (unsigned long)context);
        if (dir == ESP_BT_AUDIO_STREAM_DIR_SOURCE
            && profile == ESP_BT_AUDIO_STREAM_PROFILE_CLASSIC_A2DP
            && context == ESP_BT_AUDIO_STREAM_CONTEXT_MEDIA) {
            if (st->state == ESP_BT_AUDIO_STREAM_STATE_ALLOCATED) {
                esp_bt_audio_stream_codec_info_t ci = {0};
                esp_err_t cr = esp_bt_audio_stream_get_codec_info(h, &ci);
                s_a2dp_stream = h;
                s_a2dp_codec_valid = (cr == ESP_OK);
                if (s_a2dp_codec_valid) {
                    s_a2dp_codec = ci;
                    printf("%s A2DP codec type=%d sr=%lu ch=0x%lx bits=%lu\r\n",
                           BT_TAG, (int)ci.codec_type, (unsigned long)ci.sample_rate,
                           (unsigned long)ci.channels, (unsigned long)ci.bits);
                }
            } else if (st->state == ESP_BT_AUDIO_STREAM_STATE_STOPPED
                       || st->state == ESP_BT_AUDIO_STREAM_STATE_RELEASED) {
                /* 关键保护：协议栈释放 stream 之前先同步停掉 GMF 蓝牙管线，
                   避免 aud_enc 继续 release_write 访问已释放 stream 的自旋锁（中断看门狗重启根因）。 */
                if (s_guard_cb) {
                    s_guard_cb();
                }
                s_a2dp_stream = NULL;
                s_a2dp_codec_valid = false;
                /* 对端主动停流时 ACL 可能尚未断开（晚十几秒才断），通知 audio 立即冻结进度防 pos 空走；
                   STOPPED 每次停流只到一次（RELEASED 随后紧跟且走断连分支兜底），仅在 STOPPED 投递避免重复。 */
                if (st->state == ESP_BT_AUDIO_STREAM_STATE_STOPPED && s_route_cb) {
                    s_route_cb(BT_ROUTE_STREAM_STOPPED, s_route_ctx);
                }
            }
            /* STARTED 时通知 audio 层切到蓝牙输出；DISCONNECTED 分支处理断连 */
            if (st->state == ESP_BT_AUDIO_STREAM_STATE_STARTED && s_route_cb) {
                s_route_cb(BT_ROUTE_CONNECTED, s_route_ctx);
            }
        }
        break;
    }
    case ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE: {
        esp_bt_audio_event_vol_absolute_t *v = (esp_bt_audio_event_vol_absolute_t *)event_data;
        if (v) {
            s_vol_notify = (int)v->vol;
            printf("%s VOL sync from headset: %d\r\n", BT_TAG, (int)v->vol);
        }
        break;
    }
    case ESP_BT_AUDIO_EVENT_CONNECTION_FAILED: {
        esp_bt_audio_event_connection_failed_t *f = (esp_bt_audio_event_connection_failed_t *)event_data;
        printf("%s CONN FAILED tech=%d reason=0x%02x\r\n", BT_TAG, (int)f->tech, f->reason);
        break;
    }
    default:
        break;
    }
}

esp_err_t bt_ctrl_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    /* 读取 NVS：蓝牙开关状态（默认开）与已配对设备 */
    nvs_handle_t h;
    uint8_t on_v = 1;
    if (nvs_open(BT_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, BT_KEY_ON, &on_v) != ESP_OK) on_v = 1;
        nvs_close(h);
    }
    s_power_on = (on_v != 0);
    saved_load();

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_err_t ret = esp_bt_controller_init(&bt_cfg);
    if (ret != ESP_OK) {
        printf("%s controller init failed: %s\r\n", BT_TAG, esp_err_to_name(ret));
        return ret;
    }
    ret = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
    if (ret != ESP_OK) {
        printf("%s controller enable failed: %s\r\n", BT_TAG, esp_err_to_name(ret));
        return ret;
    }

    esp_bt_audio_host_bluedroid_cfg_t host_cfg = ESP_BT_AUDIO_HOST_BLUEDROID_CFG_DEFAULT();
    snprintf(host_cfg.dev_name, sizeof(host_cfg.dev_name), "%s", "S31-Player");

    esp_bt_audio_config_t bt_config = {
        .host_config    = &host_cfg,
        .event_cb       = bt_audio_event_cb,
        .event_user_ctx = NULL,
        .classic = {
            .roles                     = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC | ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT,
            .a2dp_src_send_task_core_id = 1,
            .a2dp_src_send_task_prio    = 10,
            .a2dp_src_send_task_stack_size = 4096,
        },
    };
    ret = esp_bt_audio_init(&bt_config);
    if (ret != ESP_OK) {
        printf("%s esp_bt_audio_init failed: %s\r\n", BT_TAG, esp_err_to_name(ret));
        return ret;
    }

    s_inited = true;
    portENTER_CRITICAL(&s_mux);
    s_snap.power_on = s_power_on;
    s_snap.generation++;
    portEXIT_CRITICAL(&s_mux);

    /* A2DP Source：开关打开时可连接、不被发现；关闭时软关闭（不可连接、停扫描/断连） */
    ret = esp_bt_audio_classic_set_scan_mode(s_power_on, false);
    if (ret != ESP_OK) {
        printf("%s set_scan_mode failed: %s\r\n", BT_TAG, esp_err_to_name(ret));
    }

    printf("%s init OK (A2DP Source, dev=S31-Player, power=%d, saved=%d)\r\n",
           BT_TAG, s_power_on ? 1 : 0, (int)s_saved.count);
    if (s_power_on && s_saved.count > 0) {
        bt_auto_connect_schedule(2500);
    }
    return ESP_OK;
}

esp_err_t bt_ctrl_scan_start(void)
{
    if (!s_inited || !s_power_on) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_mux);
    s_snap.dev_count = 0;
    s_snap.generation++;
    portEXIT_CRITICAL(&s_mux);
    printf("%s SCAN start\r\n", BT_TAG);
    return esp_bt_audio_classic_discovery_start();
}

esp_err_t bt_ctrl_scan_stop(void)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    printf("%s SCAN stop\r\n", BT_TAG);
    return esp_bt_audio_classic_discovery_stop();
}

esp_err_t bt_ctrl_connect(int idx)
{
    if (!s_inited || !s_power_on) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_mux);
    if (idx < 0 || idx >= s_snap.dev_count) {
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t addr[6];
    char    name[BT_DEV_NAME_LEN];
    memcpy(addr, s_snap.devs[idx].addr, 6);
    snprintf(name, sizeof(name), "%s", s_snap.devs[idx].name);
    portEXIT_CRITICAL(&s_mux);

    char addr_s[18];
    fmt_addr(addr, addr_s, sizeof(addr_s));
    printf("%s CONNECT idx=%d name=%s addr=%s\r\n", BT_TAG, idx, name, addr_s);
    s_manual_disc = false;
    return esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, addr);
}

esp_err_t bt_ctrl_disconnect(void)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_mux);
    if (!s_snap.connected) {
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t addr[6];
    memcpy(addr, s_snap.conn_bda, 6);
    char addr_s[18];
    fmt_addr(addr, addr_s, sizeof(addr_s));
    portEXIT_CRITICAL(&s_mux);
    printf("%s DISCONNECT addr=%s\r\n", BT_TAG, addr_s);
    s_manual_disc = true;
    /* 先同步停掉蓝牙 GMF 管线，确保协议栈释放 stream 时没有任何 GMF 任务在写入 */
    if (s_guard_cb) {
        s_guard_cb();
    }
    if (s_route_cb) {
        s_route_cb(BT_ROUTE_DISCONNECTED, s_route_ctx);
    }
    return esp_bt_audio_classic_disconnect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, addr);
}

void bt_ctrl_get_snapshot(bt_snapshot_t *out)
{
    if (!out) {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    memcpy(out, &s_snap, sizeof(*out));
    out->power_on = s_power_on;
    out->saved_count = s_saved.count;
    for (int i = 0; i < s_saved.count && i < BT_SAVED_MAX; i++) {
        memset(&out->saved[i], 0, sizeof(out->saved[i]));
        memcpy(out->saved[i].addr, s_saved.dev[i].addr, 6);
        snprintf(out->saved[i].name, sizeof(out->saved[i].name), "%s", s_saved.dev[i].name);
    }
    portEXIT_CRITICAL(&s_mux);
}

bool bt_ctrl_is_on(void)
{
    bool on;
    portENTER_CRITICAL(&s_mux);
    on = s_power_on;
    portEXIT_CRITICAL(&s_mux);
    return on;
}

esp_err_t bt_ctrl_set_power(bool on)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (s_power_on == on) {
        return ESP_OK;
    }
    s_power_on = on;
    portENTER_CRITICAL(&s_mux);
    s_snap.power_on = on;
    s_snap.generation++;
    portEXIT_CRITICAL(&s_mux);
    bt_nvs_save_on(on);
    printf("%s switch %s\r\n", BT_TAG, on ? "ON" : "OFF");

    if (!on) {
        s_manual_disc = true;
        if (s_snap.discovering) {
            bt_ctrl_scan_stop();
        }
        if (s_snap.connected) {
            bt_ctrl_disconnect();
        }
        esp_bt_audio_classic_set_scan_mode(false, false);
        portENTER_CRITICAL(&s_mux);
        s_snap.discovering = false;
        s_snap.dev_count = 0;
        s_snap.generation++;
        portEXIT_CRITICAL(&s_mux);
    } else {
        s_manual_disc = false;
        s_auto_rounds = 0;
        esp_err_t ret = esp_bt_audio_classic_set_scan_mode(true, false);
        if (ret != ESP_OK) {
            printf("%s set_scan_mode(true) failed: %s\r\n", BT_TAG, esp_err_to_name(ret));
        }
        bt_auto_connect_schedule(500);
    }
    return ESP_OK;
}

esp_err_t bt_ctrl_connect_saved(int idx)
{
    if (!s_inited || !s_power_on) return ESP_ERR_INVALID_STATE;
    uint8_t addr[6];
    char name[BT_DEV_NAME_LEN] = "";
    bool connected = false;
    uint8_t conn_bda[6] = {0};
    portENTER_CRITICAL(&s_mux);
    if (idx < 0 || idx >= s_saved.count) {
        portEXIT_CRITICAL(&s_mux);
        return ESP_ERR_INVALID_ARG;
    }
    s_auto_rounds = 0;
    memcpy(addr, s_saved.dev[idx].addr, 6);
    snprintf(name, sizeof(name), "%s", s_saved.dev[idx].name);
    connected = s_snap.connected;
    memcpy(conn_bda, s_snap.conn_bda, 6);
    portEXIT_CRITICAL(&s_mux);
    if (connected && addr_eq(conn_bda, addr)) {
        return bt_ctrl_disconnect();
    }
    char addr_s[18];
    fmt_addr(addr, addr_s, sizeof(addr_s));
    printf("%s CONNECT saved idx=%d name=%s addr=%s\r\n", BT_TAG, idx, name, addr_s);
    memcpy(s_saved.last, addr, 6);
    saved_save();
    return bt_connect_addr(addr);
}

void bt_ctrl_set_route_cb(bt_route_cb_t cb, void *ctx)
{
    s_route_cb = cb;
    s_route_ctx = ctx;
}

esp_bt_audio_stream_handle_t bt_ctrl_get_a2dp_stream(esp_bt_audio_stream_codec_info_t *codec_info)
{
    if (codec_info) {
        memset(codec_info, 0, sizeof(*codec_info));
        if (s_a2dp_codec_valid) {
            *codec_info = s_a2dp_codec;
        }
    }
    return s_a2dp_stream;
}

esp_err_t bt_ctrl_media_start(void)
{
    return esp_bt_audio_media_start(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, NULL);
}

esp_err_t bt_ctrl_media_stop(void)
{
    return esp_bt_audio_media_stop(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC);
}

esp_err_t bt_ctrl_set_volume(int vol)
{
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    return esp_bt_audio_vol_set_absolute((uint32_t)vol);
}

int bt_ctrl_take_vol_notify(void)
{
    portENTER_CRITICAL(&s_mux);
    int v = s_vol_notify;
    s_vol_notify = -1;
    portEXIT_CRITICAL(&s_mux);
    return v;
}

void bt_ctrl_set_stream_guard_cb(void (*cb)(void))
{
    s_guard_cb = cb;
}
