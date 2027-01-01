/* W14：网易云在线音源服务模块实现（自建 API 中间件 + 设备端 HTTPS 客户端） */

#include "online_music.h"
#include "audio.h"
#include "gmf_backend.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_crt_bundle.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "cJSON.h"

#include "net_common.h"
#include "sd_store.h"
#include "wifi_mgr.h"

/* 本地未入库编译默认（token 绝不写进 git 仓库；由 tools/gen_om_local_cfg.py 生成） */
#if defined(__has_include)
#if __has_include("om_local_cfg.h")
#include "om_local_cfg.h"
#endif
#endif
#ifndef OM_LOCAL_DEFAULT_BASE
#define OM_LOCAL_DEFAULT_BASE ""
#endif
#ifndef OM_LOCAL_DEFAULT_TOKEN
#define OM_LOCAL_DEFAULT_TOKEN ""
#endif

#define OM_TAG           "[OM]"
#define OM_NVSD_NS       "om_cfg"
#define OM_NVSD_CK_NS    "om_ck"
#define OM_HTTP_TIMEOUT  12000
#define OM_JSON_CAP      (256 * 1024)
#define OM_TASK_STACK    12288
#define OM_AUDIO_DIR     SD_STORE_MOUNT_POINT "/online/audio"
#define OM_LRC_DIR       SD_STORE_MOUNT_POINT "/online/lrc"
#define OM_COVER_DIR     SD_STORE_MOUNT_POINT "/online/cover"
#define OM_IDX_FILE      SD_STORE_MOUNT_POINT "/online/cache.txt"
#define OM_HIST_FILE     SD_STORE_MOUNT_POINT "/online/search_hist.txt"
#define OM_RECENT_FILE   SD_STORE_MOUNT_POINT "/online/recent.txt"
#define OM_COV_Q_MAX     224    /* W14 分页：整列表 200 首封面可一次排队（放 PSRAM） */
#define OM_LIKED_MAX     200
#define OM_PAGE_SIZE     30     /* W14 分页加载：每页请求/追加的歌曲数 */
#define OM_HEALTH_OK_MS  10000
#define OM_HEALTH_ERR_MS 3000

typedef enum {
    OM_MSG_QR_START = 1,
    OM_MSG_QR_CANCEL,
    OM_MSG_LOGOUT,
    OM_MSG_CHECK_ACCT,
    OM_MSG_SEARCH,
    OM_MSG_PLAYLISTS,
    OM_MSG_OPEN_PL,
    OM_MSG_HOT,
    OM_MSG_CACHED,
    OM_MSG_PLAY_IDX,
    OM_MSG_STOP_SESSION,
    OM_MSG_STREAM_FIN,
    OM_MSG_STREAM_ERR,
    OM_MSG_DAILY,
    OM_MSG_LIKED,
    OM_MSG_HISTORY,
    OM_MSG_HOME,
    OM_MSG_ARTIST,
    OM_MSG_LIKE_TOGGLE,
    OM_MSG_CACHE_ALL,
    OM_MSG_RETRY_LRC,
    OM_MSG_PROBE_NET,
    OM_MSG_HIST_ADD,
    OM_MSG_HIST_CLEAR,
    OM_MSG_CACHE_ONE,
    OM_MSG_TOP_PLAYLISTS,
    OM_MSG_LOAD_MORE,
    OM_MSG_RESUME,      /* W14：蓝牙路由切换后从当前进度无缝续播（刷新直链，重试计数清零） */
} om_msg_type_t;

typedef struct {
    int  type;
    int  arg;
    char text[64];
    char text2[96];
} om_msg_t;

static EXT_RAM_BSS_ATTR om_snapshot_t s_snap;   /* 含 30 首歌/歌单/历史等约 20KB，放 PSRAM */
static portMUX_TYPE   s_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_api_mtx = NULL;
static QueueHandle_t  s_q = NULL;
static TaskHandle_t   s_task_hdl = NULL;
static void         (*s_job_cb)(void) = NULL;  /* 通知 audio_task 取 job 播放 */

static char s_base[192]  = OM_LOCAL_DEFAULT_BASE;
static char s_token[128] = OM_LOCAL_DEFAULT_TOKEN;
static char s_cookie[1600] = "";       /* MUSIC_U=...; __csrf=... */
static char s_qr_key[64] = "";
static char s_qr_url[256] = "";
static int  s_qr_polls = 0;
static char s_keywords[64] = "";
static char s_open_pl_id[24] = "";

/* S4：喜欢歌曲 ID 集合（om_work 单线程访问） */
static char s_liked_ids[OM_LIKED_MAX][OM_ID_LEN];
static int  s_liked_cnt = 0;

/* S1：封面下载队列（由列表加载/起播填入，om_work 空闲时逐张下载） */
typedef struct {
    char key[32];               /* "s<id>" / "p<id>" / "a<id>" / "u<uid>" */
    char url[OM_URL_LEN];
} om_cov_job_t;
static EXT_RAM_BSS_ATTR om_cov_job_t s_cov_q[OM_COV_Q_MAX];
static int s_cov_cnt = 0;
static portMUX_TYPE s_cov_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_cov_task_hdl = NULL;   /* P0：封面下载独立任务，不阻塞用户命令 */

/* S3：健康探测时间戳（ms tick，om_work 单线程访问） */
/* W14：登录态保护——网关/上游暂不可达时不清登录态，等网关恢复后自动补一次校验 */
static bool s_acct_retry = false;
static uint32_t s_last_health_ms = 0;
static bool     s_health_once = false;
static int      s_last_health_latency = 0;

/* S1：当前曲目歌词状态及最近曲目缓存（避免重复请求） */
typedef struct {
    char id[OM_ID_LEN];
    uint8_t state;              /* om_lrc_state_t */
} om_lrc_memo_t;
static om_lrc_memo_t s_lrc_memo[8];
static int s_lrc_memo_n = 0;

/* 播放会话状态（om_work_task 单线程维护） */
static EXT_RAM_BSS_ATTR om_song_t s_list_songs[OM_MAX_SONGS];   /* 放 PSRAM，省内部 RAM */
/* W14 分页加载状态（om_work_task 单线程访问） */
enum { OM_PAGE_NONE = 0, OM_PAGE_LIKED, OM_PAGE_PLAYLIST };
static uint8_t s_page_kind = OM_PAGE_NONE;
static char    s_page_pl_id[24] = "";
static int       s_list_cnt = 0;
static int       s_play_idx = -1;
static bool      s_session = false;
static int       s_cur_pos_ms = 0;
static bool      s_cur_playing_flag = false;
static uint32_t  s_pos_tick = 0;
static int       s_stream_retries = 0;
static uint64_t  s_last_total_bytes = 0;
static om_play_job_t s_pending_job;
static volatile bool s_job_pending = false;
/* W14 P1：快照版本号——任何写快照的入口递增，UI 轮询先比版本，未变则免去 25KB memcpy */
static volatile uint32_t s_snap_ver = 1;

/* 缓存条目 */
typedef struct {
    char id[OM_ID_LEN];
    char name[OM_TITLE_LEN];
    char artist[OM_ARTIST_LEN];
    char file[64];   /* 仅文件名 <id>.<ext>，位于 OM_AUDIO_DIR */
    int  dur_ms;
} cache_entry_t;

/* om_work_task 专用暂存（放 PSRAM）：歌曲/歌单/缓存条目数组较大，
 * 不能压在 12KB 工作线程栈上（W14 实机点击网易云图标曾因此栈溢出重启） */
static om_song_t     *s_w_songs = NULL;   /* OM_MAX_SONGS */
static om_playlist_t *s_w_pls   = NULL;   /* OM_MAX_PLAYLISTS */
static EXT_RAM_BSS_ATTR om_hot_t s_w_hot[OM_HOT_MAX];
static EXT_RAM_BSS_ATTR om_playlist_t s_w_rec[OM_REC_PL_MAX];
static EXT_RAM_BSS_ATTR om_artist_t s_w_artist[OM_ARTIST_MAX];
static cache_entry_t *s_w_cache = NULL;   /* OM_CACHE_MAX：cache_find_file/cache_upsert/do_cached_list 共用 */
#define OM_CACHE_MAX 128

static void set_msg(const char *msg)
{
    portENTER_CRITICAL(&s_mux);
    if (msg) snprintf(s_snap.msg, sizeof(s_snap.msg), "%s", msg);
    else s_snap.msg[0] = '\0';
    s_snap.msg_serial++;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
    printf("%s %s\r\n", OM_TAG, msg ? msg : "");
}

static void set_stage(const char *st)
{
    portENTER_CRITICAL(&s_mux);
    snprintf(s_snap.stage, sizeof(s_snap.stage), "%s", st ? st : "");
    s_snap.stage_serial++;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

static void set_busy(bool b)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.busy = b;
    if (!b) { s_snap.busy_kind = OM_TASK_NONE; s_snap.progress_pct = -1; }
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

static void set_busy_kind(om_task_kind_t k)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.busy = true;
    s_snap.busy_kind = (uint8_t)k;
    s_snap.progress_pct = -1;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

static void set_progress(int pct)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.progress_pct = pct;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

static void set_net_state(om_net_state_t st, bool wifi, int latency_ms)
{
    portENTER_CRITICAL(&s_mux);
    if (s_snap.net_state != (uint8_t)st || s_snap.net_wifi != wifi ||
        (latency_ms >= 0 && s_snap.net_latency_ms != latency_ms)) {
        s_snap.net_state = (uint8_t)st;
        s_snap.net_wifi = wifi;
        if (latency_ms >= 0) s_snap.net_latency_ms = latency_ms;
        s_snap.net_serial++;
        s_snap_ver++;
    }
    portEXIT_CRITICAL(&s_mux);
}

static void set_lrc_state(uint8_t st)
{
    portENTER_CRITICAL(&s_mux);
    if (s_snap.lrc_state != st) {
        s_snap.lrc_state = st;
        s_snap.lrc_serial++;
        s_snap_ver++;
    }
    portEXIT_CRITICAL(&s_mux);
}

static void bump_cover(void)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.cover_serial++;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

static void bump_meta(void)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.meta_version++;
    s_snap_ver++;
    portEXIT_CRITICAL(&s_mux);
}

/* W14：封面落地通知队列（om_cov 任务 push，UI 主任务 take） */
#define OM_COV_DONE_Q 8
static char s_cov_done[OM_COV_DONE_Q][24];
static volatile uint8_t s_cov_done_w = 0;
static volatile uint8_t s_cov_done_r = 0;

static void cov_done_push(const char *key)
{
    if (!key || !key[0]) return;
    portENTER_CRITICAL(&s_mux);
    uint8_t w = s_cov_done_w;
    uint8_t nxt = (uint8_t)((w + 1) % OM_COV_DONE_Q);
    if (nxt != s_cov_done_r) {
        snprintf(s_cov_done[w], sizeof(s_cov_done[w]), "%.20s", key);
        s_cov_done_w = nxt;
    }
    portEXIT_CRITICAL(&s_mux);
}

bool online_music_take_cover_done(char *key, size_t cap)
{
    if (!key || cap == 0) return false;
    bool ok = false;
    portENTER_CRITICAL(&s_mux);
    if (s_cov_done_r != s_cov_done_w) {
        snprintf(key, cap, "%s", s_cov_done[s_cov_done_r]);
        s_cov_done_r = (uint8_t)((s_cov_done_r + 1) % OM_COV_DONE_Q);
        ok = true;
    }
    portEXIT_CRITICAL(&s_mux);
    return ok;
}

static void cover_path(const char *key, char *out, size_t cap)
{
    snprintf(out, cap, OM_COVER_DIR "/%s.jpg", key ? key : "");
}

/* 校验文件是否为 JPEG（FFD8 开头）；图床个别 PNG/损坏缓存会导致解码器报错 */
static bool file_is_jpeg(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    unsigned char m[2] = {0, 0};
    size_t n = fread(m, 1, 2, fp);
    fclose(fp);
    return (n == 2 && m[0] == 0xFF && m[1] == 0xD8);
}

static bool cover_file_exists(const char *key)
{
    char p[OM_PATH_LEN];
    cover_path(key, p, sizeof(p));
    struct stat st;
    if (stat(p, &st) != 0 || st.st_size <= 512) return false;
    return file_is_jpeg(p);   /* P0：坏缓存（PNG/截断）视为不存在，允许重新下载自愈 */
}

/* 入队一张封面（去重：已在队列或文件已存在则跳过）；prio=true 插到队首（当前播放曲目优先） */
static void cover_enqueue(const char *key, const char *url, bool prio)
{
    if (!key || !key[0] || !url || !url[0]) return;
    if (cover_file_exists(key)) return;
    bool added = false;
    portENTER_CRITICAL(&s_cov_mux);
    bool dup = false;
    for (int i = 0; i < s_cov_cnt; i++) {
        if (strcmp(s_cov_q[i].key, key) == 0) { dup = true; break; }
    }
    if (!dup && s_cov_cnt < OM_COV_Q_MAX) {
        int pos = prio ? 0 : s_cov_cnt;
        if (prio && s_cov_cnt > 0)
            memmove(&s_cov_q[1], &s_cov_q[0], sizeof(s_cov_q[0]) * (size_t)s_cov_cnt);
        snprintf(s_cov_q[pos].key, sizeof(s_cov_q[pos].key), "%s", key);
        snprintf(s_cov_q[pos].url, sizeof(s_cov_q[pos].url), "%s", url);
        s_cov_cnt++;
        added = true;
    }
    portEXIT_CRITICAL(&s_cov_mux);
    if (added && s_cov_task_hdl) xTaskNotifyGive(s_cov_task_hdl);
}

static bool song_liked(const char *id)
{
    for (int i = 0; i < s_liked_cnt; i++) {
        if (strcmp(s_liked_ids[i], id) == 0) return true;
    }
    return false;
}

static void song_liked_set(const char *id, bool on)
{
    int found = -1;
    for (int i = 0; i < s_liked_cnt; i++) {
        if (strcmp(s_liked_ids[i], id) == 0) { found = i; break; }
    }
    if (on && found < 0 && s_liked_cnt < OM_LIKED_MAX) {
        snprintf(s_liked_ids[s_liked_cnt], OM_ID_LEN, "%s", id);
        s_liked_cnt++;
    } else if (!on && found >= 0) {
        s_liked_ids[found][0] = '\0';
        for (int i = found; i < s_liked_cnt - 1; i++) memcpy(s_liked_ids[i], s_liked_ids[i + 1], OM_ID_LEN);
        s_liked_cnt--;
    }
    portENTER_CRITICAL(&s_mux);
    s_snap.liked_count = s_liked_cnt;
    portEXIT_CRITICAL(&s_mux);
}

static bool om_post(int type, int arg, const char *t1, const char *t2)
{
    om_msg_t m = {.type = type, .arg = arg};
    if (t1) snprintf(m.text, sizeof(m.text), "%s", t1);
    if (t2) snprintf(m.text2, sizeof(m.text2), "%s", t2);
    return s_q && xQueueSend(s_q, &m, 0) == pdTRUE;
}

/* ---------------- 工具函数 ---------------- */

static void utf8_trunc(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    /* 回退到 UTF-8 字符边界，避免半个汉字花屏 */
    while (n > 0) {
        unsigned char c = (unsigned char)src[n];
        if ((c & 0xC0) == 0x80) { n--; continue; }
        if ((c & 0x80) && (c & 0xE0) == 0xC0 && n + 1 > (cap - 1)) { n--; continue; }
        break;
    }
    /* 更稳妥做法：逐字符拷贝直到下一个完整字符放不进去 */
    size_t pos = 0;
    while (src[pos]) {
        unsigned char c = (unsigned char)src[pos];
        int len = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : 4;
        if (pos + len > n || pos + len >= cap) break;
        pos += len;
    }
    memcpy(dst, src, pos);
    dst[pos] = '\0';
}

static void cover_url_norm(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src || !src[0]) return;
    if (strncmp(src, "http://", 7) == 0) snprintf(dst, cap, "https://%.*s", (int)cap - 9, src + 7);
    else snprintf(dst, cap, "%.*s", (int)cap - 1, src);
}

static void make_disp_name(const char *title, const char *artist, char *out, size_t cap)
{
    /* 显示名尽量保留完整歌名（48 字节），超长按 UTF-8 边界截断，供本地 names 兼容展示 */
    char tmp[160];
    if (artist && artist[0]) snprintf(tmp, sizeof(tmp), "%s - %s", title, artist);
    else snprintf(tmp, sizeof(tmp), "%s", title);
    /* 本地快照 names 上限 48 字节，超长只截后缀，保留前 45 字节完整汉字 */
    utf8_trunc(tmp, 48, tmp);
    snprintf(out, cap, "%.*s", (int)(cap > 0 ? cap - 1 : 0), tmp);
}

static void url_encode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 3 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[j++] = (char)c;
        } else {
            out[j++] = '%';
            out[j++] = hex[c >> 4];
            out[j++] = hex[c & 15];
        }
    }
    out[j] = '\0';
}

static void ensure_dir(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        mkdir(path, 0755);
    }
}

static void ensure_online_dirs(void)
{
    char base[128];
    sd_store_path(NULL, "online", base, sizeof(base));
    /* sd_store_path(NULL, ...) 拼根目录，统一直接用 OM_* 绝对路径 */
    (void)base;
    ensure_dir(SD_STORE_MOUNT_POINT "/online");
    ensure_dir(OM_AUDIO_DIR);
    ensure_dir(OM_LRC_DIR);
    ensure_dir(OM_COVER_DIR);
}

static void nvs_load_cfg(void)
{
    nvs_handle_t h;
    if (nvs_open(OM_NVSD_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_base);
        if (nvs_get_str(h, "base", s_base, &len) == ESP_OK) { /* ok */ }
        len = sizeof(s_token);
        if (nvs_get_str(h, "token", s_token, &len) == ESP_OK) { /* ok */ }
        nvs_close(h);
    }
    if (nvs_open(OM_NVSD_CK_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_cookie);
        if (nvs_get_str(h, "ck", s_cookie, &len) == ESP_OK && strstr(s_cookie, "MUSIC_U=")) {
            portENTER_CRITICAL(&s_mux);
            s_snap.has_cookie = true;
            portEXIT_CRITICAL(&s_mux);
            printf("%s cookie loaded from NVS (%u bytes)\r\n", OM_TAG, (unsigned)strlen(s_cookie));
        }
        nvs_close(h);
    }
    /* SD /config/online_music.txt（base=... token=...）优先级高于 NVS */
    char cfgp[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, "online_music.txt", cfgp, sizeof(cfgp));
    FILE *fp = fopen(cfgp, "rb");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            char *p = line;
            while (*p == ' ' || *p == '\r' || *p == '\n') p++;
            char *end = p + strlen(p);
            while (end > p && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) *--end = '\0';
            if (strncmp(p, "base=", 5) == 0 && strlen(p + 5) > 7) {
                snprintf(s_base, sizeof(s_base), "%.*s", (int)sizeof(s_base) - 1, p + 5);
            } else if (strncmp(p, "token=", 6) == 0) {
                snprintf(s_token, sizeof(s_token), "%.*s", (int)sizeof(s_token) - 1, p + 6);
            }
        }
        fclose(fp);
        printf("%s config from SD online_music.txt\r\n", OM_TAG);
    }
    /* 去掉 base 末尾 '/' */
    size_t bl = strlen(s_base);
    while (bl > 0 && s_base[bl - 1] == '/') s_base[--bl] = '\0';
    if (s_base[0] == '\0') {
        snprintf(s_base, sizeof(s_base), "https://192.168.43.130:8444");
    }
}

static void save_cookie_nvs(const char *ck)
{
    if (!ck || !*ck) return;
    nvs_handle_t h;
    if (nvs_open(OM_NVSD_CK_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "ck", ck);
        nvs_commit(h);
        nvs_close(h);
    }
}

/* 从原始 cookie 串提取 MUSIC_U / __csrf 压缩保存，忽略其他统计字段（避免超长触发 HTTP 头溢出） */
static bool compact_cookie(const char *raw, char *out, size_t cap)
{
    if (!raw) return false;
    char m_u[1200] = "", csrf[128] = "";
    char *copy = strdup(raw);
    if (!copy) return false;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ";", &save); tok; tok = strtok_r(NULL, ";", &save)) {
        while (*tok == ' ' || *tok == '\t') tok++;
        if (strncmp(tok, "MUSIC_U=", 8) == 0 && !m_u[0]) {
            size_t n = strlen(tok);
            if (n >= sizeof(m_u)) n = sizeof(m_u) - 1;
            memcpy(m_u, tok, n); m_u[n] = '\0';
            /* 截掉换行 */
            char *nl = strpbrk(m_u, "\r\n"); if (nl) *nl = '\0';
        } else if (strncmp(tok, "__csrf=", 7) == 0 && !csrf[0]) {
            size_t n = strlen(tok);
            if (n >= sizeof(csrf)) n = sizeof(csrf) - 1;
            memcpy(csrf, tok, n); csrf[n] = '\0';
        }
    }
    free(copy);
    if (!m_u[0]) return false;
    if (csrf[0]) snprintf(out, cap, "%s; %s", m_u, csrf);
    else snprintf(out, cap, "%s", m_u);
    return true;
}

/* ---------------- S4：搜索历史 / 最近播放本地持久化 ---------------- */

static void hist_save(void)
{
    FILE *fp = fopen(OM_HIST_FILE, "wb");
    if (!fp) return;
    for (int i = 0; i < s_snap.history_count; i++) fprintf(fp, "%s\n", s_snap.history[i]);
    fclose(fp);
}

static void hist_add(const char *kw)
{
    if (!kw || !kw[0]) return;
    char k[40];
    utf8_trunc(k, sizeof(k), kw);
    if (!k[0]) return;
    portENTER_CRITICAL(&s_mux);
    int w = 0;
    for (int i = 0; i < s_snap.history_count; i++) {
        if (strcmp(s_snap.history[i], k) == 0) continue;
        if (w != i) memcpy(s_snap.history[w], s_snap.history[i], sizeof(s_snap.history[0]));
        w++;
    }
    int n = w;
    if (n >= OM_HIST_MAX) n = OM_HIST_MAX - 1;
    if (n > 0) memmove(&s_snap.history[1], &s_snap.history[0], sizeof(s_snap.history[0]) * (size_t)n);
    snprintf(s_snap.history[0], sizeof(s_snap.history[0]), "%s", k);
    s_snap.history_count = n + 1;
    portEXIT_CRITICAL(&s_mux);
    hist_save();
    bump_meta();
}

static void hist_clear(void)
{
    portENTER_CRITICAL(&s_mux);
    s_snap.history_count = 0;
    portEXIT_CRITICAL(&s_mux);
    unlink(OM_HIST_FILE);
    bump_meta();
}

static void recent_save(void)
{
    FILE *fp = fopen(OM_RECENT_FILE, "wb");
    if (!fp) return;
    for (int i = 0; i < s_snap.recent_count; i++) {
        fprintf(fp, "%s\t%s\t%s\n", s_snap.recent[i].id, s_snap.recent[i].name, s_snap.recent[i].artist);
    }
    fclose(fp);
}

static void recent_add(const om_song_t *s)
{
    if (!s || !s->id[0]) return;
    portENTER_CRITICAL(&s_mux);
    int w = 0;
    for (int i = 0; i < s_snap.recent_count; i++) {
        if (strcmp(s_snap.recent[i].id, s->id) == 0) continue;
        if (w != i) s_snap.recent[w] = s_snap.recent[i];
        w++;
    }
    int n = w;
    if (n >= OM_RECENT_MAX) n = OM_RECENT_MAX - 1;
    if (n > 0) memmove(&s_snap.recent[1], &s_snap.recent[0], sizeof(s_snap.recent[0]) * (size_t)n);
    memset(&s_snap.recent[0], 0, sizeof(s_snap.recent[0]));
    s_snap.recent[0] = *s;
    s_snap.recent_count = n + 1;
    portEXIT_CRITICAL(&s_mux);
    recent_save();
    bump_meta();
}

static void load_hist_and_recent(void)
{
    FILE *fp = fopen(OM_HIST_FILE, "rb");
    if (fp) {
        char line[64];
        int n = 0;
        while (n < OM_HIST_MAX && fgets(line, sizeof(line), fp)) {
            char *e = line + strlen(line);
            while (e > line && (e[-1] == '\r' || e[-1] == '\n')) *--e = '\0';
            if (!line[0]) continue;
            utf8_trunc(s_snap.history[n], sizeof(s_snap.history[n]), line);
            n++;
        }
        fclose(fp);
        s_snap.history_count = n;
    }
    fp = fopen(OM_RECENT_FILE, "rb");
    if (fp) {
        char line[200];
        int n = 0;
        while (n < OM_RECENT_MAX && fgets(line, sizeof(line), fp)) {
            char *e = line + strlen(line);
            while (e > line && (e[-1] == '\r' || e[-1] == '\n')) *--e = '\0';
            char *f1 = strchr(line, '\t');
            if (!f1) continue;
            *f1++ = '\0';
            char *f2 = strchr(f1, '\t');
            if (!f2) continue;
            *f2++ = '\0';
            memset(&s_snap.recent[n], 0, sizeof(s_snap.recent[n]));
            snprintf(s_snap.recent[n].id, OM_ID_LEN, "%s", line);
            utf8_trunc(s_snap.recent[n].name, OM_TITLE_LEN, f1);
            utf8_trunc(s_snap.recent[n].artist, OM_ARTIST_LEN, f2);
            n++;
        }
        fclose(fp);
        s_snap.recent_count = n;
    }
}

/* ---------------- 本地缓存索引 ---------------- */

static int cache_load_entries(cache_entry_t *arr, int max_n)
{
    FILE *fp = fopen(OM_IDX_FILE, "rb");
    if (!fp) return 0;
    char line[320];
    int n = 0;
    while (n < max_n && fgets(line, sizeof(line), fp)) {
        char *p = line;
        char *end = p + strlen(p);
        while (end > p && (end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
        if (!p[0]) continue;
        /* 格式: id\tfile\tdur_ms\tartist\tname */
        char *fields[5] = {0};
        int fi = 0;
        char *save = NULL;
        for (char *t = strtok_r(p, "\t", &save); t && fi < 5; t = strtok_r(NULL, "\t", &save)) {
            fields[fi++] = t;
        }
        if (fi < 5) continue;
        char path[OM_PATH_LEN];
        snprintf(path, sizeof(path), OM_AUDIO_DIR "/%s", fields[1]);
        struct stat st;
        if (stat(path, &st) != 0 || st.st_size < 1024) continue;
        snprintf(arr[n].id, sizeof(arr[n].id), "%s", fields[0]);
        snprintf(arr[n].file, sizeof(arr[n].file), "%s", fields[1]);
        arr[n].dur_ms = atoi(fields[2]);
        snprintf(arr[n].artist, sizeof(arr[n].artist), "%s", fields[3]);
        snprintf(arr[n].name, sizeof(arr[n].name), "%s", fields[4]);
        n++;
    }
    fclose(fp);
    return n;
}

static bool cache_find_file(const char *id, char *out_path, size_t cap)
{
    /* 注意：cache_entry_t 约 216B，64 项就是 13.8KB，会压爆 12KB 的 om_work 栈；
     * 改用 PSRAM 暂存缓冲（工作线程单线程串行使用，无并发） */
    cache_entry_t *ents = s_w_cache;
    if (!ents) return false;
    int n = cache_load_entries(ents, OM_CACHE_MAX);
    for (int i = 0; i < n; i++) {
        if (strcmp(ents[i].id, id) == 0) {
            snprintf(out_path, cap, OM_AUDIO_DIR "/%s", ents[i].file);
            return true;
        }
    }
    return false;
}

static void cache_upsert(const om_song_t *s, const char *fname)
{
    ensure_online_dirs();
    cache_entry_t *ents = s_w_cache;
    if (!ents) return;
    int n = cache_load_entries(ents, OM_CACHE_MAX);
    bool found = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(ents[i].id, s->id) == 0) {
            snprintf(ents[i].name, sizeof(ents[i].name), "%s", s->name);
            snprintf(ents[i].artist, sizeof(ents[i].artist), "%s", s->artist);
            snprintf(ents[i].file, sizeof(ents[i].file), "%s", fname);
            ents[i].dur_ms = s->dur_ms;
            found = true;
            break;
        }
    }
    if (!found && n < OM_CACHE_MAX) {
        snprintf(ents[n].id, sizeof(ents[n].id), "%s", s->id);
        snprintf(ents[n].name, sizeof(ents[n].name), "%s", s->name);
        snprintf(ents[n].artist, sizeof(ents[n].artist), "%s", s->artist);
        snprintf(ents[n].file, sizeof(ents[n].file), "%s", fname);
        ents[n].dur_ms = s->dur_ms;
        n++;
    }
    char tmp_path[OM_PATH_LEN];
    snprintf(tmp_path, sizeof(tmp_path), OM_IDX_FILE ".tmp");
    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) return;
    for (int i = 0; i < n; i++) {
        fprintf(fp, "%s\t%s\t%d\t%s\t%s\n", ents[i].id, ents[i].file,
                ents[i].dur_ms, ents[i].artist, ents[i].name);
    }
    fclose(fp);
    unlink(OM_IDX_FILE);
    rename(tmp_path, OM_IDX_FILE);
}

/* ---------------- HTTP JSON 请求 ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    char set_ck[4096]; /* 拼接 Set-Cookie 响应头，用于扫码登录兜底提取 */
} http_sink_t;

/* HTTP 请求上下文（含 4KB Set-Cookie 拼接缓冲）放 PSRAM，不能压在 om_work 任务栈上 */
static http_sink_t *s_sink = NULL;

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    http_sink_t *s = (http_sink_t *)evt->user_data;
    if (!s) return ESP_OK;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data_len > 0 && s->buf) {
        if (s->len + (size_t)evt->data_len < s->cap) {
            memcpy(s->buf + s->len, evt->data, evt->data_len);
            s->len += evt->data_len;
            s->buf[s->len] = '\0';
        }
    } else if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "Set-Cookie") == 0) {
            size_t cur = strlen(s->set_ck);
            size_t rem = sizeof(s->set_ck) - cur - 1;
            if (rem > 2) {
                int w = snprintf(s->set_ck + cur, rem, "%s%s;", cur ? " " : "", evt->header_value);
                (void)w;
            }
        }
    }
    return ESP_OK;
}

/* 请求 API 路径（path 以 '/' 开头），返回堆上 JSON 字符串（调用方 free），status 返回 HTTP 状态码。
 * 日志只打 HTTP 状态码与耗时，绝不打印 token / cookie / 直链鉴权参数。 */
static bool s_api_quiet = false;
static void api_msg(const char *m)
{
    if (!s_api_quiet) set_msg(m);
}

/* W14 P1：API 长连接复用（HTTP keep-alive）
 * 复用同一个 esp_http_client + TLS 会话，省掉每次请求 350~700ms 的 TLS 握手（ca.pem 加载 + 握手）。
 * 连接被服务端/网络关闭（空闲超时、切网）时自动丢弃重连并重试一次；空闲超过 25s 主动关闭。 */
#define API_KEEP_IDLE_MS 25000
static esp_http_client_handle_t s_api_cli = NULL;
static char *s_api_ca = NULL;
static uint32_t s_api_last_ms = 0;

static void api_cli_drop(void)
{
    if (s_api_cli) {
        esp_http_client_close(s_api_cli);
        esp_http_client_cleanup(s_api_cli);
        s_api_cli = NULL;
    }
    if (s_api_ca) {
        free(s_api_ca);
        s_api_ca = NULL;
    }
}

static char *api_get(const char *path, int *status_out)
{
    if (status_out) *status_out = 0;
    char err[96] = {0};
    if (!net_require_online(err, sizeof(err))) {
        api_msg(err);
        return NULL;
    }
    if (!net_time_ready(3000, err, sizeof(err))) {
        api_msg(err);
        return NULL;
    }
    if (!s_base[0]) {
        api_msg("未配置 API 服务地址");
        return NULL;
    }

    if (xSemaphoreTake(s_api_mtx, pdMS_TO_TICKS(15000)) != pdTRUE) {
        api_msg("接口繁忙，请稍后再试");
        return NULL;
    }

    char url[1024];
    snprintf(url, sizeof(url), "%.180s%.800s", s_base, path);

    if (!s_sink) {
        xSemaphoreGive(s_api_mtx);
        api_msg("内存不足，无法请求接口");
        return NULL;
    }
    http_sink_t *sink = s_sink;
    int sc = 0;
    bool ok = false;
    uint32_t t0 = (uint32_t)xTaskGetTickCount();

    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        memset(sink, 0, sizeof(*sink));
        sink->cap = OM_JSON_CAP;
        sink->buf = (char *)heap_caps_calloc(1, sink->cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!sink->buf) { sink->cap = 32768; sink->buf = (char *)calloc(1, sink->cap); }
        if (!sink->buf) {
            api_msg("内存不足，无法请求接口");
            break;
        }

        uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        if (s_api_cli && (now_ms - s_api_last_ms) > API_KEEP_IDLE_MS) api_cli_drop();
        bool reused = (s_api_cli != NULL);
        if (!s_api_cli) {
            esp_http_client_config_t cfg = {
                .url = s_base,
                .method = HTTP_METHOD_GET,
                .timeout_ms = OM_HTTP_TIMEOUT,
                .event_handler = http_event_cb,
                .user_data = sink,
                .buffer_size = 4096,
                .buffer_size_tx = 4096,
                .disable_auto_redirect = false,
            };
            net_http_config_with_ca(&cfg, &s_api_ca);   /* 自建网关证书走 SD CA */
            s_api_cli = esp_http_client_init(&cfg);
            if (!s_api_cli) {
                if (s_api_ca) { free(s_api_ca); s_api_ca = NULL; }
                free(sink->buf); sink->buf = NULL;
                api_msg("HTTP 客户端初始化失败");
                break;
            }
        }
        esp_http_client_handle_t cli = s_api_cli;
        esp_http_client_set_url(cli, url);
        if (s_token[0]) {
            char bearer[160];
            snprintf(bearer, sizeof(bearer), "Bearer %.120s", s_token);
            esp_http_client_set_header(cli, "Authorization", bearer);
        }
        if (s_cookie[0]) esp_http_client_set_header(cli, "X-Netease-Cookie", s_cookie);
        esp_http_client_set_header(cli, "Connection", "keep-alive");

        esp_err_t er = esp_http_client_open(cli, 0);
        if (er == ESP_OK) {
            int64_t clen = esp_http_client_fetch_headers(cli);
            if (clen >= 0) {
                sc = esp_http_client_get_status_code(cli);
                while (sink->len < sink->cap - 1) {
                    int r = esp_http_client_read(cli, sink->buf + sink->len, (int)(sink->cap - 1 - sink->len));
                    if (r <= 0) break;
                    sink->len += (size_t)r;
                    sink->buf[sink->len] = '\0';
                }
                ok = esp_http_client_is_complete_data_received(cli) && sink->len > 0;
            }
        }
        if (ok) {
            s_api_last_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
            if (status_out) *status_out = sc;
            if (!s_api_quiet) {
                if (sc == 200) set_net_state(OM_NET_ONLINE, true, -1);
                else if (sc == 502 || sc == 504) set_net_state(OM_NET_NO_UPSTREAM, true, -1);
            }
            uint32_t ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
            printf("%s api %s -> http=%d bytes=%u %lums%s\r\n", OM_TAG, path, sc,
                   (unsigned)sink->len, (unsigned long)ms, reused ? " (reuse)" : "");
            break;
        }
        /* 失败：长连接可能已被服务端关闭 → 丢弃重连，自动重试一次 */
        api_cli_drop();
        free(sink->buf); sink->buf = NULL;
        if (attempt == 0) {
            printf("%s api %s conn lost (%s), reconnect retry\r\n", OM_TAG, path,
                   (er != ESP_OK) ? esp_err_to_name(er) : "incomplete");
            continue;
        }
        printf("%s api %s open failed: %s\r\n", OM_TAG, path,
               (er != ESP_OK) ? esp_err_to_name(er) : "incomplete");
        api_msg(er == ESP_ERR_HTTP_CONNECT ? "无法连接 API 服务器，请确认电脑端服务已启动" : "接口网络请求失败");
        if (!s_api_quiet) set_net_state(OM_NET_NO_GATEWAY, true, -1);
    }
    xSemaphoreGive(s_api_mtx);

    if (!ok) {
        if (sink->buf) { free(sink->buf); sink->buf = NULL; }
        return NULL;
    }
    return sink->buf; /* 注意：若 fallback 分配到 32KB 而超长会丢尾部，cap 均为 256KB 正常路径 */
}

static cJSON *get_json(const char *path, int *http_st)
{
    char *body = api_get(path, http_st);
    if (!body) return NULL;
    cJSON *root = cJSON_Parse(body);
    free(body);
    return root;
}

/* 提取歌曲对象（搜索 /cloudsearch 的 song 或歌单 /playlist/track/all 的 track 或缓存列表） */
static bool parse_song_obj(cJSON *obj, om_song_t *out)
{
    if (!cJSON_IsObject(obj)) return false;
    cJSON *id = cJSON_GetObjectItemCaseSensitive(obj, "id");
    cJSON *nm = cJSON_GetObjectItemCaseSensitive(obj, "name");
    if (!id || !nm) return false;
    memset(out, 0, sizeof(*out));
    if (cJSON_IsNumber(id)) snprintf(out->id, sizeof(out->id), "%lld", (long long)id->valuedouble);
    else if (cJSON_IsString(id) && id->valuestring) snprintf(out->id, sizeof(out->id), "%s", id->valuestring);
    else return false;

    char artist[OM_ARTIST_LEN] = "";
    cJSON *ar = cJSON_GetObjectItemCaseSensitive(obj, "ar");
    if (cJSON_IsArray(ar) && cJSON_GetArraySize(ar) > 0) {
        cJSON *a0 = cJSON_GetArrayItem(ar, 0);
        cJSON *an = a0 ? cJSON_GetObjectItemCaseSensitive(a0, "name") : NULL;
        if (cJSON_IsString(an) && an->valuestring) utf8_trunc(artist, sizeof(artist), an->valuestring);
    } else {
        cJSON *arts = cJSON_GetObjectItemCaseSensitive(obj, "artists");
        if (cJSON_IsArray(arts) && cJSON_GetArraySize(arts) > 0) {
            cJSON *a0 = cJSON_GetArrayItem(arts, 0);
            cJSON *an = a0 ? cJSON_GetObjectItemCaseSensitive(a0, "name") : NULL;
            if (cJSON_IsString(an) && an->valuestring) utf8_trunc(artist, sizeof(artist), an->valuestring);
        }
    }
    snprintf(out->artist, sizeof(out->artist), "%s", artist);
    utf8_trunc(out->name, sizeof(out->name), nm->valuestring ? nm->valuestring : "未知歌曲");
    cJSON *dt = cJSON_GetObjectItemCaseSensitive(obj, "dt");
    out->dur_ms = cJSON_IsNumber(dt) ? dt->valueint : 0;

    /* S1：专辑与封面（搜索 /cloudsearch、歌单 /playlist/track/all、/song/detail 结构一致） */
    cJSON *al = cJSON_GetObjectItemCaseSensitive(obj, "al");
    if (!cJSON_IsObject(al)) al = cJSON_GetObjectItemCaseSensitive(obj, "album");
    if (cJSON_IsObject(al)) {
        cJSON *an = cJSON_GetObjectItemCaseSensitive(al, "name");
        if (cJSON_IsString(an) && an->valuestring) utf8_trunc(out->album, sizeof(out->album), an->valuestring);
        cJSON *pic = cJSON_GetObjectItemCaseSensitive(al, "picUrl");
        if (!cJSON_IsString(pic)) pic = cJSON_GetObjectItemCaseSensitive(al, "picUrl");
        if (cJSON_IsString(pic) && pic->valuestring && pic->valuestring[0]) {
            const char *u = pic->valuestring;
            if (strncmp(u, "http://", 7) == 0) snprintf(out->cover, sizeof(out->cover), "https://%.*s", (int)sizeof(out->cover) - 9, u + 7);
            else utf8_trunc(out->cover, sizeof(out->cover), u);
        }
    }
    return out->id[0] != '\0';
}

/* 给歌曲数组打上「已缓存 / 已喜欢」标记（s_w_cache 需已分配） */
static void apply_song_flags(om_song_t *arr, int n)
{
    if (!arr || n <= 0) return;
    int nc = 0;
    if (s_w_cache) {
        nc = cache_load_entries(s_w_cache, OM_CACHE_MAX);
    }
    for (int i = 0; i < n; i++) {
        arr[i].liked = song_liked(arr[i].id) ? 1 : 0;
        arr[i].cached = 0;
        for (int j = 0; j < nc; j++) {
            if (strcmp(s_w_cache[j].id, arr[i].id) == 0) { arr[i].cached = 1; break; }
        }
    }
}

/* 把列表歌曲封面加入下载队列（最多 max_n 张，实际数量受队列长度限制） */
static void push_song_covers(const om_song_t *arr, int n, int max_n)
{
    if (!arr) return;
    char key[32];
    for (int i = 0; i < n && i < max_n; i++) {
        if (!arr[i].cover[0]) continue;
        snprintf(key, sizeof(key), "s%.16s", arr[i].id);
        cover_enqueue(key, arr[i].cover, false);
    }
}

/* ---------------- 业务动作 ---------------- */

static uint8_t lrc_memo_get(const char *id)
{
    for (int i = 0; i < s_lrc_memo_n; i++) {
        if (strcmp(s_lrc_memo[i].id, id) == 0) return s_lrc_memo[i].state;
    }
    return OM_LRC_NONE;
}

static void lrc_memo_put(const char *id, uint8_t st)
{
    for (int i = 0; i < s_lrc_memo_n; i++) {
        if (strcmp(s_lrc_memo[i].id, id) == 0) { s_lrc_memo[i].state = st; return; }
    }
    if (s_lrc_memo_n >= (int)(sizeof(s_lrc_memo) / sizeof(s_lrc_memo[0]))) {
        memmove(&s_lrc_memo[0], &s_lrc_memo[1], sizeof(s_lrc_memo[0]) * (s_lrc_memo_n - 1));
        s_lrc_memo_n--;
    }
    snprintf(s_lrc_memo[s_lrc_memo_n].id, OM_ID_LEN, "%s", id);
    s_lrc_memo[s_lrc_memo_n].state = st;
    s_lrc_memo_n++;
}

/* S1：拉取并缓存歌词 .lrc + 翻译 .tlrc；返回 om_lrc_state_t（OK/PURE/FAIL） */
static uint8_t fetch_and_store_lrc(const char *song_id)
{
    char path[128];
    snprintf(path, sizeof(path), "/lyric?id=%s", song_id);
    cJSON *root = get_json(path, NULL);
    if (!root) return OM_LRC_FAIL;

    bool pure = false;
    cJSON *nolyric = cJSON_GetObjectItemCaseSensitive(root, "nolyric");
    cJSON *uncol = cJSON_GetObjectItemCaseSensitive(root, "uncollected");
    if (cJSON_IsTrue(nolyric) || cJSON_IsTrue(uncol)) pure = true;

    cJSON *lrc = cJSON_GetObjectItemCaseSensitive(root, "lrc");
    cJSON *ly = lrc ? cJSON_GetObjectItemCaseSensitive(lrc, "lyric") : NULL;
    bool has_lrc = cJSON_IsString(ly) && ly->valuestring && ly->valuestring[0] &&
                   strchr(ly->valuestring, '[') != NULL;
    if (has_lrc) {
        char lpath[OM_PATH_LEN];
        snprintf(lpath, sizeof(lpath), OM_LRC_DIR "/%s.lrc", song_id);
        FILE *fp = fopen(lpath, "wb");
        if (fp) { fputs(ly->valuestring, fp); fclose(fp); }
        else has_lrc = false;
    }
    bool has_tr = false;
    cJSON *tly = cJSON_GetObjectItemCaseSensitive(root, "tlyric");
    cJSON *tly_l = tly ? cJSON_GetObjectItemCaseSensitive(tly, "lyric") : NULL;
    if (has_lrc && cJSON_IsString(tly_l) && tly_l->valuestring && tly_l->valuestring[0] &&
        strchr(tly_l->valuestring, '[') != NULL) {
        char tpath[OM_PATH_LEN];
        snprintf(tpath, sizeof(tpath), OM_LRC_DIR "/%s.tlrc", song_id);
        FILE *fp = fopen(tpath, "wb");
        if (fp) { fputs(tly_l->valuestring, fp); fclose(fp); has_tr = true; }
    }
    cJSON_Delete(root);
    uint8_t st = has_lrc ? OM_LRC_OK : (pure ? OM_LRC_PURE : OM_LRC_PURE);
    printf("%s lrc id=%s state=%d tr=%d\r\n", OM_TAG, song_id, (int)st, (int)has_tr);
    lrc_memo_put(song_id, st);
    return st;
}

static void load_likelist(void)
{
    char uid[24];
    portENTER_CRITICAL(&s_mux);
    snprintf(uid, sizeof(uid), "%s", s_snap.uid);
    portEXIT_CRITICAL(&s_mux);
    if (!uid[0]) return;
    char path[96];
    snprintf(path, sizeof(path), "/likelist?uid=%s", uid);
    cJSON *root = get_json(path, NULL);
    if (!root) return;
    cJSON *ids = cJSON_GetObjectItemCaseSensitive(root, "ids");
    s_liked_cnt = 0;
    if (cJSON_IsArray(ids)) {
        int sz = cJSON_GetArraySize(ids);
        for (int i = 0; i < sz && s_liked_cnt < OM_LIKED_MAX; i++) {
            cJSON *it = cJSON_GetArrayItem(ids, i);
            if (cJSON_IsNumber(it))
                snprintf(s_liked_ids[s_liked_cnt], OM_ID_LEN, "%lld", (long long)it->valuedouble);
            else if (cJSON_IsString(it) && it->valuestring)
                snprintf(s_liked_ids[s_liked_cnt], OM_ID_LEN, "%.*s", OM_ID_LEN - 1, it->valuestring);
            else continue;
            s_liked_cnt++;
        }
    }
    cJSON_Delete(root);
    portENTER_CRITICAL(&s_mux);
    s_snap.liked_count = s_liked_cnt;
    portEXIT_CRITICAL(&s_mux);
    printf("%s likelist loaded n=%d\r\n", OM_TAG, s_liked_cnt);
}

static int verify_account_cookie(void)
{
    int st = 0;
    cJSON *root = get_json("/user/account", &st);
    if (!root) return -1;
    cJSON *acc = cJSON_GetObjectItemCaseSensitive(root, "account");
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    bool ok = cJSON_IsObject(acc);
    if (ok) {
        cJSON *prof = cJSON_GetObjectItemCaseSensitive(root, "profile");
        cJSON *nn = prof ? cJSON_GetObjectItemCaseSensitive(prof, "nickname") : NULL;
        cJSON *uid = prof ? cJSON_GetObjectItemCaseSensitive(prof, "userId") : NULL;
        if (!uid && acc) uid = cJSON_GetObjectItemCaseSensitive(acc, "id");
        cJSON *ava = prof ? cJSON_GetObjectItemCaseSensitive(prof, "avatarUrl") : NULL;
        cJSON *vip = prof ? cJSON_GetObjectItemCaseSensitive(prof, "vipType") : NULL;
        cJSON *fol = prof ? cJSON_GetObjectItemCaseSensitive(prof, "follows") : NULL;
        cJSON *feds = prof ? cJSON_GetObjectItemCaseSensitive(prof, "followeds") : NULL;
        portENTER_CRITICAL(&s_mux);
        s_snap.logged_in = true;
        s_snap.has_cookie = true;
        if (cJSON_IsString(nn) && nn->valuestring) utf8_trunc(s_snap.nickname, sizeof(s_snap.nickname), nn->valuestring);
        else snprintf(s_snap.nickname, sizeof(s_snap.nickname), "已登录用户");
        if (uid) {
            if (cJSON_IsNumber(uid)) snprintf(s_snap.uid, sizeof(s_snap.uid), "%lld", (long long)uid->valuedouble);
            else if (cJSON_IsString(uid) && uid->valuestring) snprintf(s_snap.uid, sizeof(s_snap.uid), "%.*s", (int)sizeof(s_snap.uid) - 1, uid->valuestring);
        }
        if (cJSON_IsString(ava) && ava->valuestring && ava->valuestring[0]) {
            const char *u = ava->valuestring;
            if (strncmp(u, "http://", 7) == 0) snprintf(s_snap.avatar_url, sizeof(s_snap.avatar_url), "https://%.*s", (int)sizeof(s_snap.avatar_url) - 9, u + 7);
            else utf8_trunc(s_snap.avatar_url, sizeof(s_snap.avatar_url), u);
        }
        s_snap.vip_type = cJSON_IsNumber(vip) ? vip->valueint : 0;
        s_snap.follows = cJSON_IsNumber(fol) ? fol->valueint : 0;
        s_snap.followeds = cJSON_IsNumber(feds) ? feds->valueint : 0;
        portEXIT_CRITICAL(&s_mux);
        cJSON_Delete(root);
        load_likelist();
        {
            char key[32] = "";
            char url[OM_URL_LEN] = "";
            portENTER_CRITICAL(&s_mux);
            if (s_snap.uid[0]) snprintf(key, sizeof(key), "u%.16s", s_snap.uid);
            snprintf(url, sizeof(url), "%s", s_snap.avatar_url);
            portEXIT_CRITICAL(&s_mux);
            if (key[0] && url[0]) cover_enqueue(key, url, false);
        }
        bump_meta();
        return 1;
    }
    /* W14：登录态保护。只有网易云明确判定凭证无效（301=未登录 / -460=受限）才允许清登录态；
     * 网关自身错误(401)、上游错误(502)、代理错误(-1)等一律视为暂时不可用，保留本地登录状态。 */
    int code_v = cJSON_IsNumber(code) ? code->valueint : 0;
    cJSON_Delete(root);
    if (code_v == 301 || code_v == -460) return 0;   /* 凭证确实无效 */
    printf("%s acct check: transient resp (code=%d), keep login state\r\n", OM_TAG, code_v);
    return -2;
}

static void do_qr_start(void)
{
    set_busy(true);
    set_msg("正在获取登录二维码…");
    portENTER_CRITICAL(&s_mux);
    s_snap.qr_state = OM_QR_NONE;
    portEXIT_CRITICAL(&s_mux);

    char p[160];
    snprintf(p, sizeof(p), "/login/qr/key?timestamp=%llu", (unsigned long long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
    cJSON *k = get_json(p, NULL);
    cJSON *uni = k ? cJSON_GetObjectItemCaseSensitive(k, "data") : NULL;
    cJSON *key_obj = uni ? cJSON_GetObjectItemCaseSensitive(uni, "unikey") : NULL;
    if (!cJSON_IsString(key_obj) || !key_obj->valuestring) {
        if (k) cJSON_Delete(k);
        set_msg("获取二维码 key 失败，请检查网络与中间件");
        portENTER_CRITICAL(&s_mux);
        s_snap.qr_state = OM_QR_FAIL;
        portEXIT_CRITICAL(&s_mux);
        set_busy(false);
        return;
    }
    snprintf(s_qr_key, sizeof(s_qr_key), "%s", key_obj->valuestring);
    cJSON_Delete(k);

    snprintf(p, sizeof(p), "/login/qr/create?key=%s&timestamp=%llu", s_qr_key,
             (unsigned long long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
    cJSON *c = get_json(p, NULL);
    cJSON *cd = c ? cJSON_GetObjectItemCaseSensitive(c, "data") : NULL;
    cJSON *qrurl = cd ? cJSON_GetObjectItemCaseSensitive(cd, "qrurl") : NULL;
    if (cJSON_IsString(qrurl) && qrurl->valuestring) {
        snprintf(s_qr_url, sizeof(s_qr_url), "%s", qrurl->valuestring);
    } else {
        snprintf(s_qr_url, sizeof(s_qr_url), "https://music.163.com/login?codekey=%s", s_qr_key);
    }
    if (c) cJSON_Delete(c);

    s_qr_polls = 0;
    portENTER_CRITICAL(&s_mux);
    s_snap.qr_state = OM_QR_WAIT_SCAN;
    snprintf(s_snap.qr_status, sizeof(s_snap.qr_status), "请用网易云音乐 App 扫码");
    portEXIT_CRITICAL(&s_mux);
    set_msg("二维码已生成，等待扫码");
    set_busy(false);
}

static void do_qr_poll(void)
{
    char p[160];
    snprintf(p, sizeof(p), "/login/qr/check?key=%s&timestamp=%llu", s_qr_key,
             (unsigned long long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
    cJSON *root = get_json(p, NULL);
    if (!root) {
        /* 网络瞬断不立刻判失败，继续等下一次轮询 */
        return;
    }
    cJSON *code_j = cJSON_GetObjectItemCaseSensitive(root, "code");
    int code = cJSON_IsNumber(code_j) ? code_j->valueint : 0;
    cJSON *ck_j = cJSON_GetObjectItemCaseSensitive(root, "cookie");
    printf("%s qr check code=%d\r\n", OM_TAG, code);

    if (code == 800) {
        portENTER_CRITICAL(&s_mux);
        s_snap.qr_state = OM_QR_EXPIRED;
        snprintf(s_snap.qr_status, sizeof(s_snap.qr_status), "二维码已过期，请重新生成");
        portEXIT_CRITICAL(&s_mux);
        set_msg("二维码已过期，请点击重新扫码");
    } else if (code == 802) {
        portENTER_CRITICAL(&s_mux);
        s_snap.qr_state = OM_QR_SCANNED;
        snprintf(s_snap.qr_status, sizeof(s_snap.qr_status), "已扫码，请在手机上确认登录");
        portEXIT_CRITICAL(&s_mux);
        set_msg("已扫码，请在手机 App 上确认登录");
    } else if (code == 803) {
        char compact[1600] = {0};
        bool got = cJSON_IsString(ck_j) && compact_cookie(ck_j->valuestring, compact, sizeof(compact));
        if (got) {
            snprintf(s_cookie, sizeof(s_cookie), "%s", compact);
            save_cookie_nvs(s_cookie);
            int v = verify_account_cookie();
            portENTER_CRITICAL(&s_mux);
            s_snap.qr_state = OM_QR_SUCCESS;
            s_snap.has_cookie = true;
            snprintf(s_snap.qr_status, sizeof(s_snap.qr_status), "扫码登录成功（%s）", s_snap.nickname);
            portEXIT_CRITICAL(&s_mux);
            /* W14：扫码后校验若遇网关/上游暂不可用（-2/-1），同样不清凭证、留待网关恢复后自动补校验 */
            if (v == -2 || v == -1) s_acct_retry = true;
            set_msg(v == 0 ? "扫码成功，但凭证校验未通过" : "扫码登录成功，已保存凭证");
        } else {
            /* 803 但 body.cookie 为空：兜底再用空查询确认 cookie 或提示 */
            printf("%s qr 803 without cookie in body\r\n", OM_TAG);
            portENTER_CRITICAL(&s_mux);
            s_snap.qr_state = OM_QR_FAIL;
            portEXIT_CRITICAL(&s_mux);
            set_msg("登录返回未携带凭证，请重试扫码");
        }
    }
    cJSON_Delete(root);
}

static void do_search(const char *kw)
{
    if (!kw || !kw[0]) {
        set_msg("搜索词不能为空");
        return;
    }
    set_busy_kind(OM_TASK_SEARCH);
    set_msg("正在搜索…");
    char enc[192];
    url_encode(kw, enc, sizeof(enc));
    char path[256];
    snprintf(path, sizeof(path), "/cloudsearch?keywords=%s&type=1&limit=%d", enc, OM_PAGE_SIZE);
    cJSON *root = get_json(path, NULL);
    cJSON *res = root ? cJSON_GetObjectItemCaseSensitive(root, "result") : NULL;
    cJSON *songs = res ? cJSON_GetObjectItemCaseSensitive(res, "songs") : NULL;
    int code = 0;
    if (root) {
        cJSON *cj = cJSON_GetObjectItemCaseSensitive(root, "code");
        if (cJSON_IsNumber(cj)) code = cj->valueint;
    }
    om_song_t *tmp = s_w_songs;
    if (!tmp) { set_msg("内存不足"); set_busy(false); return; }
    int n = 0;
    if (cJSON_IsArray(songs)) {
        int sz = cJSON_GetArraySize(songs);
        for (int i = 0; i < sz && n < OM_PAGE_SIZE; i++) {
            if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[n])) n++;
        }
    }
    if (root) cJSON_Delete(root);
    if (code != 200 || (n == 0 && code != 200)) {
        char m[96];
        snprintf(m, sizeof(m), "搜索失败（接口返回 code=%d，检查网络/token）", code);
        set_msg(m);
        set_busy(false);
        return;
    }
    /* 若搜索结果有歌名完全匹配的优先排前（网易云首位有时非原唱）：原地稳定前移 */
    if (n > 1) {
        int insert_at = 0;
        for (int i = 0; i < n; i++) {
            if (strcasecmp(tmp[i].name, kw) == 0) {
                om_song_t hit = tmp[i];
                for (int j = i; j > insert_at; j--) tmp[j] = tmp[j - 1];
                tmp[insert_at] = hit;
                insert_at++;
            }
        }
    }
    apply_song_flags(tmp, n);
    portENTER_CRITICAL(&s_mux);
    memcpy(s_snap.songs, tmp, sizeof(s_snap.songs));
    s_snap.list_count = n;
    s_snap.list_kind = OM_LIST_SONGS;
    utf8_trunc(s_snap.list_title, sizeof(s_snap.list_title), "搜索：");
    strncat(s_snap.list_title, kw, sizeof(s_snap.list_title) - strlen(s_snap.list_title) - 1);
    s_snap.list_sub[0] = '\0';
    s_snap.list_cover[0] = '\0';
    s_snap.list_version++;
    portEXIT_CRITICAL(&s_mux);

    memcpy(s_list_songs, tmp, sizeof(s_list_songs));
    s_list_cnt = n;
    hist_add(kw);
    push_song_covers(tmp, n, n);

    char m[64];
    if (n == 0) snprintf(m, sizeof(m), "未找到「%.32s」相关歌曲", kw);
    else snprintf(m, sizeof(m), "找到 %d 首歌曲，点击即可播放", n);
    set_msg(m);
    set_busy(false);
}

static void do_playlists(bool force_hot)
{
    set_busy_kind(OM_TASK_PLAYLISTS);
    bool mine = false;
    char uid[24] = "";
    portENTER_CRITICAL(&s_mux);
    mine = !force_hot && s_snap.logged_in && s_snap.uid[0];
    if (mine) snprintf(uid, sizeof(uid), "%s", s_snap.uid);
    portEXIT_CRITICAL(&s_mux);
    set_msg(mine ? "正在获取我的歌单…" : "正在获取热门歌单…");
    char path[128];
    if (mine) snprintf(path, sizeof(path), "/user/playlist?uid=%s&limit=%d&offset=0", uid, OM_MAX_PLAYLISTS);
    else snprintf(path, sizeof(path), "/top/playlist?limit=%d&order=hot", OM_MAX_PLAYLISTS);
    cJSON *root = get_json(path, NULL);
    cJSON *arr = root ? (mine ? cJSON_GetObjectItemCaseSensitive(root, "playlist")
                              : cJSON_GetObjectItemCaseSensitive(root, "playlists")) : NULL;
    om_playlist_t *pls = s_w_pls;
    if (!pls) { if (root) cJSON_Delete(root); set_msg("内存不足"); set_busy(false); return; }
    int n = 0;
    if (cJSON_IsArray(arr)) {
        int sz = cJSON_GetArraySize(arr);
        for (int i = 0; i < sz && n < OM_MAX_PLAYLISTS; i++) {
            cJSON *it = cJSON_GetArrayItem(arr, i);
            cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(it, "name");
            cJSON *tc = cJSON_GetObjectItemCaseSensitive(it, "trackCount");
            cJSON *cv = cJSON_GetObjectItemCaseSensitive(it, "coverImgUrl");
            if (!cv) cv = cJSON_GetObjectItemCaseSensitive(it, "picUrl");
            if (id && nm) {
                memset(&pls[n], 0, sizeof(pls[n]));
                if (cJSON_IsNumber(id)) snprintf(pls[n].id, sizeof(pls[n].id), "%lld", (long long)id->valuedouble);
                else if (cJSON_IsString(id)) snprintf(pls[n].id, sizeof(pls[n].id), "%s", id->valuestring);
                utf8_trunc(pls[n].name, sizeof(pls[n].name), cJSON_IsString(nm) ? nm->valuestring : "歌单");
                pls[n].count = cJSON_IsNumber(tc) ? tc->valueint : 0;
                if (cJSON_IsString(cv) && cv->valuestring)
                    cover_url_norm(pls[n].cover, sizeof(pls[n].cover), cv->valuestring);
                n++;
            }
        }
    }
    if (root) cJSON_Delete(root);

    portENTER_CRITICAL(&s_mux);
    memcpy(s_snap.playlists, pls, sizeof(s_snap.playlists));
    s_snap.list_count = n;
    s_snap.list_kind = (n > 0) ? OM_LIST_PLAYLISTS : OM_LIST_EMPTY;
    snprintf(s_snap.list_title, sizeof(s_snap.list_title), "%s", mine ? "我的歌单" : "热门歌单");
    if (mine && n > 0) s_snap.user_pl_count = n;
    s_snap.list_cover[0] = '\0';
    s_snap.list_sub[0] = '\0';
    s_snap.list_version++;
    portEXIT_CRITICAL(&s_mux);

    for (int i = 0; i < n; i++) {
        if (!pls[i].cover[0]) continue;
        char key[32];
        snprintf(key, sizeof(key), "p%.16s", pls[i].id);
        cover_enqueue(key, pls[i].cover, false);
    }
    if (n > 0) set_msg("点击歌单查看曲目");
    else set_msg(mine ? "我的歌单为空或获取失败，可稍后重试" : "歌单获取失败（请检查接口或网络）");
    set_busy(false);
}

/* 把歌曲列表发布到快照 + 播放队列（供歌单/每日推荐/喜欢/历史/歌手等共用） */
static void publish_song_list(om_song_t *tmp, int n, const char *title, const char *sub, const char *cover,
                              int total, int has_more)
{
    s_page_kind = OM_PAGE_NONE;   /* 默认非分页列表，分页列表由调用方发布后再设置 */
    portENTER_CRITICAL(&s_mux);
    memcpy(s_snap.songs, tmp, (size_t)n * sizeof(om_song_t));
    s_snap.list_count = n;
    s_snap.list_total = total > n ? total : n;
    s_snap.list_has_more = (uint8_t)(has_more ? 1 : 0);
    s_snap.list_kind = (n > 0) ? OM_LIST_SONGS : OM_LIST_EMPTY;
    utf8_trunc(s_snap.list_title, sizeof(s_snap.list_title), title ? title : "");
    utf8_trunc(s_snap.list_sub, sizeof(s_snap.list_sub), sub ? sub : "");
    if (cover && cover[0]) utf8_trunc(s_snap.list_cover, sizeof(s_snap.list_cover), cover);
    else s_snap.list_cover[0] = '\0';
    s_snap.list_version++;
    portEXIT_CRITICAL(&s_mux);
    memcpy(s_list_songs, tmp, sizeof(s_list_songs));
    s_list_cnt = n;
    push_song_covers(tmp, n, n);
    bump_meta();
}

static void do_open_playlist(const char *pl_id, const char *title)
{
    set_busy_kind(OM_TASK_DETAIL);
    set_msg("正在加载歌单曲目…");
    s_page_kind = OM_PAGE_NONE;
    char path[160];
    snprintf(path, sizeof(path), "/playlist/track/all?id=%s&limit=%d&offset=0", pl_id, OM_PAGE_SIZE);
    cJSON *root = get_json(path, NULL);
    cJSON *songs = root ? cJSON_GetObjectItemCaseSensitive(root, "songs") : NULL;
    om_song_t *tmp = s_w_songs;
    if (!tmp) { if (root) cJSON_Delete(root); set_msg("内存不足"); set_busy(false); return; }
    int n = 0;
    if (cJSON_IsArray(songs)) {
        int sz = cJSON_GetArraySize(songs);
        for (int i = 0; i < sz && n < OM_PAGE_SIZE; i++) {
            if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[n])) n++;
        }
    }
    if (root) cJSON_Delete(root);
    if (n == 0) {
        set_msg("歌单为空或获取失败");
        set_busy(false);
        return;
    }
    apply_song_flags(tmp, n);

    /* S4：歌单详情（封面 / 创建者 / 播放量 / 总曲目数） */
    char cover[OM_URL_LEN] = "";
    char t2[48] = "";
    char sub[128] = "";
    int total_tracks = 0;
    utf8_trunc(t2, sizeof(t2), title && title[0] ? title : "歌单");
    snprintf(sub, sizeof(sub), "网易云音乐 · %d 首", n);
    snprintf(path, sizeof(path), "/playlist/detail?id=%s", pl_id);
    cJSON *d = get_json(path, NULL);
    if (d) {
        cJSON *pl = cJSON_GetObjectItemCaseSensitive(d, "playlist");
        if (cJSON_IsObject(pl)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(pl, "name");
            cJSON *cv = cJSON_GetObjectItemCaseSensitive(pl, "coverImgUrl");
            cJSON *pc = cJSON_GetObjectItemCaseSensitive(pl, "playCount");
            cJSON *tc = cJSON_GetObjectItemCaseSensitive(pl, "trackCount");
            cJSON *cr = cJSON_GetObjectItemCaseSensitive(pl, "creator");
            cJSON *cn = cr ? cJSON_GetObjectItemCaseSensitive(cr, "nickname") : NULL;
            if (cJSON_IsString(nm) && nm->valuestring && nm->valuestring[0]) utf8_trunc(t2, sizeof(t2), nm->valuestring);
            if (cJSON_IsString(cv) && cv->valuestring) cover_url_norm(cover, sizeof(cover), cv->valuestring);
            if (cJSON_IsNumber(tc)) total_tracks = tc->valueint;
            char cnb[32] = "";
            if (cJSON_IsString(cn) && cn->valuestring) utf8_trunc(cnb, sizeof(cnb), cn->valuestring);
            char pcb[28] = "";
            if (cJSON_IsNumber(pc)) {
                if (pc->valuedouble >= 10000.0) snprintf(pcb, sizeof(pcb), "%.1f万播放", pc->valuedouble / 10000.0);
                else snprintf(pcb, sizeof(pcb), "%d播放", (int)pc->valuedouble);
            }
            if (total_tracks < n) total_tracks = n;
            snprintf(sub, sizeof(sub), "%.18s%s%.20s · %d 首", cnb[0] ? cnb : "网易云音乐",
                     pcb[0] ? " · " : "", pcb[0] ? pcb : "", total_tracks);
        }
        cJSON_Delete(d);
    }
    if (total_tracks < n) total_tracks = n;
    if (cover[0]) {
        char key[32];
        snprintf(key, sizeof(key), "p%.16s", pl_id);
        cover_enqueue(key, cover, true);
    }
    int has_more = (n < total_tracks && n == OM_PAGE_SIZE) ? 1 : 0;
    publish_song_list(tmp, n, t2, sub, cover, total_tracks, has_more);
    if (has_more) {
        s_page_kind = OM_PAGE_PLAYLIST;
        snprintf(s_page_pl_id, sizeof(s_page_pl_id), "%.20s", pl_id ? pl_id : "");
    }
    set_msg("点击歌曲在线播放");
    set_busy(false);
}

static void do_cached_list(void)
{
    cache_entry_t *ents = s_w_cache;
    om_song_t *tmp = s_w_songs;
    if (!ents || !tmp) { set_msg("内存不足"); return; }
    int nc = cache_load_entries(ents, OM_PAGE_SIZE);
    for (int i = 0; i < nc; i++) {
        memset(&tmp[i], 0, sizeof(tmp[i]));
        snprintf(tmp[i].id, sizeof(tmp[i].id), "%.*s", (int)sizeof(tmp[i].id) - 1, ents[i].id);
        utf8_trunc(tmp[i].name, sizeof(tmp[i].name), ents[i].name);
        utf8_trunc(tmp[i].artist, sizeof(tmp[i].artist), ents[i].artist);
        tmp[i].dur_ms = ents[i].dur_ms;
        tmp[i].cached = 1;
        tmp[i].liked = song_liked(tmp[i].id) ? 1 : 0;
    }
    char sub[96];
    snprintf(sub, sizeof(sub), "共 %d 首 · 离线可播放", nc);
    publish_song_list(tmp, nc, "已缓存歌曲", sub, NULL, nc, 0);
    char m[64];
    snprintf(m, sizeof(m), nc > 0 ? "共 %d 首缓存歌曲，断网也可播放" : "暂无缓存歌曲，可在歌单页点「缓存全部」", nc);
    set_msg(m);
}

/* 获取直链（优先 MP3 编码，避免 m4a 无法流式解码） */
typedef struct {
    char url[640];   /* 网易云直链约 330 字节，不能用封面用的 OM_URL_LEN(160)，否则截断后 CDN 返回 403 */
    char ext[8];
    int  type_is_mp3;
    uint64_t size_bytes;
    int  time_ms;
} stream_info_t;

static bool fetch_stream_url(const om_song_t *s, stream_info_t *info)
{
    memset(info, 0, sizeof(*info));
    snprintf(info->ext, sizeof(info->ext), "mp3");

    char path[128];
    snprintf(path, sizeof(path), "/song/url/mp3?id=%s&br=128000", s->id);
    int st = 0;
    cJSON *root = get_json(path, &st);
    if (!root) return false;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *d0 = cJSON_IsArray(data) && cJSON_GetArraySize(data) > 0 ? cJSON_GetArrayItem(data, 0) : NULL;
    cJSON *url = d0 ? cJSON_GetObjectItemCaseSensitive(d0, "url") : NULL;
    if (cJSON_IsString(url) && url->valuestring && url->valuestring[0]) {
        utf8_trunc(info->url, sizeof(info->url), url->valuestring);
        cJSON *tp = cJSON_GetObjectItemCaseSensitive(d0, "type");
        cJSON *sz = cJSON_GetObjectItemCaseSensitive(d0, "size");
        cJSON *tm = cJSON_GetObjectItemCaseSensitive(d0, "time");
        const char *tps = cJSON_IsString(tp) && tp->valuestring ? tp->valuestring : "";
        if (strcasecmp(tps, "mp3") == 0) {
            info->type_is_mp3 = 1;
            snprintf(info->ext, sizeof(info->ext), "mp3");
        } else {
            info->type_is_mp3 = 0;
            snprintf(info->ext, sizeof(info->ext), "%s", tps[0] ? tps : "m4a");
        }
        if (cJSON_IsNumber(sz)) info->size_bytes = (uint64_t)sz->valuedouble;
        if (cJSON_IsNumber(tm)) info->time_ms = tm->valueint;
        cJSON_Delete(root);
        printf("%s url ok id=%s fmt=%s size=%llu\r\n", OM_TAG, s->id, info->ext,
               (unsigned long long)info->size_bytes);
        return true;
    }
    int code = 0;
    if (root) {
        cJSON *cj = cJSON_GetObjectItemCaseSensitive(root, "code");
        if (cJSON_IsNumber(cj)) code = cj->valueint;
    }
    cJSON_Delete(root);
    /* 兜底尝试 /song/url/v1?level=standard（部分歌曲旧接口有权限） */
    char p2[128];
    snprintf(p2, sizeof(p2), "/song/url/v1?id=%s&level=standard", s->id);
    root = get_json(p2, &st);
    if (root) {
        cJSON *d2 = cJSON_GetObjectItemCaseSensitive(root, "data");
        cJSON *e0 = cJSON_IsArray(d2) && cJSON_GetArraySize(d2) > 0 ? cJSON_GetArrayItem(d2, 0) : NULL;
        cJSON *u2 = e0 ? cJSON_GetObjectItemCaseSensitive(e0, "url") : NULL;
        if (cJSON_IsString(u2) && u2->valuestring && u2->valuestring[0]) {
            utf8_trunc(info->url, sizeof(info->url), u2->valuestring);
            cJSON *tp2 = cJSON_GetObjectItemCaseSensitive(e0, "type");
            const char *t2s = cJSON_IsString(tp2) && tp2->valuestring ? tp2->valuestring : "mp3";
            info->type_is_mp3 = (strcasecmp(t2s, "mp3") == 0);
            snprintf(info->ext, sizeof(info->ext), "%s", t2s);
            cJSON *sz2 = cJSON_GetObjectItemCaseSensitive(e0, "size");
            cJSON *tm2 = cJSON_GetObjectItemCaseSensitive(e0, "time");
            if (cJSON_IsNumber(sz2)) info->size_bytes = (uint64_t)sz2->valuedouble;
            if (cJSON_IsNumber(tm2)) info->time_ms = tm2->valueint;
            cJSON_Delete(root);
            printf("%s url ok (v1) id=%s fmt=%s size=%llu\r\n", OM_TAG, s->id, info->ext,
                   (unsigned long long)info->size_bytes);
            return true;
        }
        cJSON_Delete(root);
    }
    if (!s_cookie[0] && code == -460) {
        set_msg("获取直链被拒（未登录限制）：请先在页面上方扫码登录");
    } else {
        char m[96];
        snprintf(m, sizeof(m), "无法获取播放地址（歌曲可能无版权/VIP 或接口异常 code=%d）", code);
        set_msg(m);
    }
    return false;
}

/* 下载直链到在线缓存目录（用于非 MP3 或流式失败兜底 + 手动缓存按钮）
 * 支持从 existing_size 续传（Range），完成后原子 rename 并更新 cache.txt */
static bool download_to_cache(const om_song_t *song, const stream_info_t *sinfo, bool for_play)
{
    if (!sd_store_is_mounted()) {
        set_msg("未插 SD 卡，无法写入在线缓存");
        return false;
    }
    ensure_online_dirs();
    char fname[80], final_path[OM_PATH_LEN], part_path[OM_PATH_LEN];
    snprintf(fname, sizeof(fname), "%s.%s", song->id, sinfo->ext);
    snprintf(final_path, sizeof(final_path), OM_AUDIO_DIR "/%s", fname);
    snprintf(part_path, sizeof(part_path), OM_AUDIO_DIR "/%s.part", fname);

    /* 重复歌曲不重复下载：目标文件已存在且大小合理直接复用 */
    struct stat st;
    if (stat(final_path, &st) == 0 && st.st_size > 32768) {
        printf("%s cache hit id=%s (skip download)\r\n", OM_TAG, song->id);
        cache_upsert(song, fname);
        return true;
    }

    char err[64] = {0};
    if (!net_require_online(err, sizeof(err))) {
        set_msg("网络已断开，无法下载缓存");
        return false;
    }

    uint64_t resume = 0;
    if (stat(part_path, &st) == 0 && st.st_size > 0) resume = (uint64_t)st.st_size;

    char *ca = NULL;
    FILE *fp = NULL;
    uint64_t got = resume;
    uint64_t total = sinfo->size_bytes;
    int progress_last = -1;

    for (int attempt = 0; attempt < 2; attempt++) {
        if (got >= 32768 && total > 0 && got >= total) break;
        /* 已完整下载（可能 size 未知但服务端不支持 Range）：直接收尾 */
        esp_http_client_config_t cfg = {
            .url = sinfo->url,
            .timeout_ms = 12000,
            .buffer_size = 4096,
            .buffer_size_tx = 4096,
        };
        net_http_config_with_ca(&cfg, &ca);
        esp_http_client_handle_t cli = esp_http_client_init(&cfg);
        if (!cli) { free(ca); ca = NULL; break; }
        if (resume > 0) {
            char rh[48];
            snprintf(rh, sizeof(rh), "bytes=%llu-", (unsigned long long)resume);
            esp_http_client_set_header(cli, "Range", rh);
        }
        bool ok_open = (esp_http_client_open(cli, 0) == ESP_OK);
        int sc = ok_open ? esp_http_client_get_status_code(cli) : 0;
        if (ok_open) esp_http_client_fetch_headers(cli);
        int64_t clen = ok_open ? esp_http_client_get_content_length(cli) : -1;
        if (clen > 0 && (resume == 0 || sc == 206)) total = (uint64_t)clen + resume;

        if (!ok_open || (sc != 200 && sc != 206)) {
            printf("%s cache dl open fail sc=%d url=%s\r\n", OM_TAG, sc, sinfo->url[0] ? "(url)" : "");
            if (cli) { esp_http_client_close(cli); esp_http_client_cleanup(cli); }
            free(ca); ca = NULL;
            if (attempt == 0) { resume = 0; got = 0; continue; }
            set_msg("下载缓存失败：连接不上音源地址");
            return false;
        }
        if (resume > 0 && sc == 200) {
            /* 服务端忽略 Range，重新从头写 */
            got = 0; resume = 0;
        }
        fp = fopen(part_path, (got > 0) ? "ab" : "wb");
        if (!fp) {
            esp_http_client_close(cli); esp_http_client_cleanup(cli);
            free(ca); ca = NULL;
            set_msg("无法打开缓存临时文件（SD 卡写入失败）");
            return false;
        }
        uint8_t *buf = (uint8_t *)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) buf = (uint8_t *)malloc(8192);
        int stall_ms = 0;
        int last_r = 0;
        while (1) {
            int r = esp_http_client_read(cli, (char *)buf, 8192);
            last_r = r;
            if (r > 0) {
                if (fwrite(buf, 1, r, fp) != (size_t)r) { last_r = -99; break; }
                got += (uint64_t)r;
                stall_ms = 0;
                if (total > 0) {
                    int pct = (int)(got * 100 / total);
                    if (pct > 100) pct = 100;
                    if (pct != progress_last) {
                        progress_last = pct;
                        char stg[48];
                        snprintf(stg, sizeof(stg), "缓存下载中 %d%%", pct);
                        set_stage(stg);
                        set_progress(pct);
                        printf("%s cache dl %d%% (%llu/%llu)\r\n", OM_TAG, pct,
                               (unsigned long long)got, (unsigned long long)total);
                    }
                }
            } else if (r == 0) {
                break; /* EOF */
            } else {
                /* 读错误（断网/断流）：本次尝试结束，外层决定是否重试 */
                stall_ms += 1;
                break;
            }
        }
        free(buf);
        fclose(fp);
        fp = NULL;
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        free(ca);
        ca = NULL;

        if (last_r == -99) { set_msg("缓存文件写入失败（SD 空间或卡故障）"); return false; }
        /* 判断是否已下完 */
        if (total > 0 && got >= total - 1024) {
            break;
        }
        /* 若 total 未知（chunked）且正常 EOF 且 got > 32KB，视为完成 */
        if (total == 0 && got > 32768) {
            break;
        }
        resume = got;
        printf("%s cache dl incomplete got=%llu total=%llu -> retry\r\n", OM_TAG,
               (unsigned long long)got, (unsigned long long)total);
    }

    if (stat(part_path, &st) != 0 || st.st_size < 32768) {
        set_msg("下载缓存中断：文件不完整，未入库");
        return false;
    }
    unlink(final_path);
    if (rename(part_path, final_path) != 0) {
        set_msg("缓存入库改名失败");
        return false;
    }
    cache_upsert(song, fname);
    printf("%s cache saved id=%s file=%s size=%lld\r\n", OM_TAG, song->id, fname, (long long)st.st_size);
    set_stage("缓存完成");
    set_progress(-1);
    bump_meta();
    (void)for_play;
    return true;
}

/* 向 audio_task 投递一个已准备好的播放任务 */
static bool submit_play_job(int idx, const char *target, int start_pos_ms, uint32_t start_byte,
                            int dur_ms, bool is_cached)
{
    if (!s_job_cb) return false;
    memset(&s_pending_job, 0, sizeof(s_pending_job));
    s_pending_job.idx = idx;
    make_disp_name(s_list_songs[idx].name, s_list_songs[idx].artist,
                   s_pending_job.name, sizeof(s_pending_job.name));
    snprintf(s_pending_job.target, sizeof(s_pending_job.target), "%s", target);
    s_pending_job.dur_ms = dur_ms > 0 ? dur_ms : s_list_songs[idx].dur_ms;
    s_pending_job.start_pos_ms = start_pos_ms > 0 ? start_pos_ms : 0;
    s_pending_job.start_byte = start_byte;
    s_pending_job.total_bytes = (uint32_t)s_last_total_bytes;

    portENTER_CRITICAL(&s_mux);
    s_job_pending = true;
    s_play_idx = idx;
    s_session = true;
    s_cur_pos_ms = start_pos_ms > 0 ? start_pos_ms : 0;
    snprintf(s_snap.playing_id, sizeof(s_snap.playing_id), "%s", s_list_songs[idx].id);
    s_snap.playing_cached = is_cached;
    portEXIT_CRITICAL(&s_mux);

    s_job_cb(); /* 通知 audio_task 通过 online_music_take_play_job 拉取 */
    return true;
}

/* 当前曲目歌词：本地已有 → OK；可联网 → 拉取并缓存；离线且无 → FAIL */
static void lrc_begin_for(const om_song_t *song, bool can_fetch)
{
    char lp[OM_PATH_LEN];
    snprintf(lp, sizeof(lp), OM_LRC_DIR "/%s.lrc", song->id);
    struct stat st;
    if (stat(lp, &st) == 0 && st.st_size > 8) {
        set_lrc_state(OM_LRC_OK);
        lrc_memo_put(song->id, OM_LRC_OK);
        return;
    }
    if (!can_fetch) {
        uint8_t ms = lrc_memo_get(song->id);
        set_lrc_state(ms == OM_LRC_PURE ? OM_LRC_PURE : OM_LRC_FAIL);
        return;
    }
    set_lrc_state(OM_LRC_LOADING);
    set_lrc_state(fetch_and_store_lrc(song->id));
}

static void start_play_song(int idx, int resume_pos_ms, bool from_stream_fail)
{
    if (idx < 0 || idx >= s_list_cnt) return;
    om_song_t song = s_list_songs[idx];
    s_play_idx = idx;
    recent_add(&song);
    if (song.cover[0]) {
        char ck[32];
        snprintf(ck, sizeof(ck), "s%.16s", song.id);
        cover_enqueue(ck, song.cover, true);
    }
    s_stream_retries = 0;

    char cached_path[OM_PATH_LEN] = {0};
    if (!from_stream_fail && cache_find_file(song.id, cached_path, sizeof(cached_path))) {
        printf("%s PLAY from cache id=%s pos_ms=%d\r\n", OM_TAG, song.id, resume_pos_ms);
        submit_play_job(idx, cached_path, resume_pos_ms, 0, song.dur_ms, true);
        lrc_begin_for(&song, true);
        char m[96];
        snprintf(m, sizeof(m), "正在播放本地缓存：%.40s%s", song.name, resume_pos_ms > 0 ? "（续播）" : "");
        set_msg(m);
        return;
    }

    char err[96] = {0};
    if (!net_require_online(err, sizeof(err))) {
        set_msg("网络已断开，且该歌曲未缓存（请播放已缓存歌曲）");
        set_lrc_state(OM_LRC_FAIL);
        return;
    }

    stream_info_t sinfo;
    if (!fetch_stream_url(&song, &sinfo)) {
        if (cache_find_file(song.id, cached_path, sizeof(cached_path))) {
            printf("%s url fetch failed -> fallback to cached file\r\n", OM_TAG);
            submit_play_job(idx, cached_path, resume_pos_ms, 0, song.dur_ms, true);
            lrc_begin_for(&song, true);
            return;
        }
        set_lrc_state(OM_LRC_FAIL);
        return;
    }

    if (sinfo.type_is_mp3) {
        printf("%s PLAY stream id=%s resume_ms=%d bytes=%llu\r\n", OM_TAG, song.id, resume_pos_ms,
               (unsigned long long)sinfo.size_bytes);
        s_last_total_bytes = sinfo.size_bytes;
        submit_play_job(idx, sinfo.url, resume_pos_ms, 0, song.dur_ms > 0 ? song.dur_ms : sinfo.time_ms, false);
        lrc_begin_for(&song, true);   /* 起播后再拉歌词，不阻塞起播 */
        char m[96];
        snprintf(m, sizeof(m), "正在流式播放：%.44s", song.name);
        set_msg(m);
        return;
    }

    /* 非 MP3（如 m4a/flac）：下载缓存后按文件播放 */
    printf("%s non-MP3 (%s) -> download cache then play id=%s\r\n", OM_TAG, sinfo.ext, song.id);
    set_msg("该歌曲为非 MP3 格式，正在下载缓存后播放…");
    set_stage("缓存准备中");
    if (download_to_cache(&song, &sinfo, true)) {
        char path[OM_PATH_LEN];
        if (cache_find_file(song.id, path, sizeof(path))) {
            submit_play_job(idx, path, resume_pos_ms, 0, song.dur_ms, true);
            lrc_begin_for(&song, true);
            char m[96];
            snprintf(m, sizeof(m), "缓存完成，开始播放：%s", song.name);
            set_msg(m);
            return;
        }
    }
    set_lrc_state(OM_LRC_FAIL);
}

/* ---------------- S1：封面下载（经网关 /img 代理，写入 SD 缓存） ---------------- */

/* W14：封面下载复用独立长连接（keep-alive），避免每张封面都做一次 TLS 握手；
 * 握手是 0.3~0.6s 的 CPU 尖峰，之前正是它打断了音频输出（流式播放时已通过暖连接+限速规避）。 */
#define COV_KEEP_IDLE_MS 25000
static esp_http_client_handle_t s_cov_cli = NULL;
static char *s_cov_ca = NULL;
static uint32_t s_cov_last_ms = 0;

static void cov_cli_drop(void)
{
    if (s_cov_cli) {
        esp_http_client_close(s_cov_cli);
        esp_http_client_cleanup(s_cov_cli);
        s_cov_cli = NULL;
    }
    if (s_cov_ca) {
        free(s_cov_ca);
        s_cov_ca = NULL;
    }
}

/* 封面连接是否“暖”（已建立且未过期）：流式播放时只在暖连接下继续下载，避免新握手尖峰 */
static bool cov_cli_warm(void)
{
    if (!s_cov_cli) return false;
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    return (now - s_cov_last_ms) <= COV_KEEP_IDLE_MS;
}

static __attribute__((noinline)) bool cover_fetch_one(const char *key, const char *url)
{
    if (!key || !key[0] || !url || !url[0]) return false;
    char final[OM_PATH_LEN];
    char part[OM_PATH_LEN + 8];
    cover_path(key, final, sizeof(final));
    snprintf(part, sizeof(part), "%s.part", final);
    if (cover_file_exists(key)) return true;   /* 已是有效 JPEG（校验在 cover_file_exists 内） */
    char err[64] = {0};
    if (!net_require_online(err, sizeof(err))) return false;
    if (!net_time_ready(3000, err, sizeof(err))) return false;
    if (xSemaphoreTake(s_api_mtx, pdMS_TO_TICKS(8000)) != pdTRUE) return false;

    char enc[500];
    url_encode(url, enc, sizeof(enc));
    char path[560];
    snprintf(path, sizeof(path), "/img?u=%s&s=200", enc);
    char full[800];
    snprintf(full, sizeof(full), "%.180s%.600s", s_base, path);

    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        uint32_t now_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        if (s_cov_cli && (now_ms - s_cov_last_ms) > COV_KEEP_IDLE_MS) cov_cli_drop();
        if (!s_cov_cli) {
            esp_http_client_config_t cfg = {
                .url = s_base,
                .method = HTTP_METHOD_GET,
                .timeout_ms = 12000,
                .buffer_size = 2048,
                .buffer_size_tx = 2048,
            };
            net_http_config_with_ca(&cfg, &s_cov_ca);
            s_cov_cli = esp_http_client_init(&cfg);
            if (!s_cov_cli) {
                if (s_cov_ca) { free(s_cov_ca); s_cov_ca = NULL; }
                break;
            }
        }
        esp_http_client_handle_t cli = s_cov_cli;
        esp_http_client_set_url(cli, full);
        if (s_token[0]) {
            char bearer[160];
            snprintf(bearer, sizeof(bearer), "Bearer %.120s", s_token);
            esp_http_client_set_header(cli, "Authorization", bearer);
        }
        esp_http_client_set_header(cli, "Connection", "keep-alive");

        bool conn_dead = true;
        if (esp_http_client_open(cli, 0) == ESP_OK) {
            int64_t clen = esp_http_client_fetch_headers(cli);
            int sc = esp_http_client_get_status_code(cli);
            if (clen >= 0) {
                conn_dead = false;
                if (sc == 200) {
                    FILE *fp = fopen(part, "wb");
                    if (fp) {
                        char *buf = (char *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                        if (!buf) buf = (char *)malloc(4096);
                        int total = 0;
                        bool wfail = false;
                        while (buf && total < 400 * 1024) {
                            int r = esp_http_client_read(cli, buf, 4096);
                            if (r <= 0) break;
                            if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r) { wfail = true; break; }
                            total += r;
                        }
                        free(buf);
                        fclose(fp);
                        if (!esp_http_client_is_complete_data_received(cli)) {
                            conn_dead = true;   /* 响应没读完：连接已不可复用 */
                            unlink(part);
                        } else if (!wfail && total > 512 && total < 400 * 1024 && file_is_jpeg(part)) {
                            unlink(final);
                            if (rename(part, final) == 0) {
                                ok = true;
                                s_cov_last_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
                                cov_done_push(key);
                                printf("%s cover %s ok %d bytes\r\n", OM_TAG, key, total);
                            } else {
                                unlink(part);
                            }
                        } else {
                            unlink(part);
                            if (!wfail && total > 512)
                                printf("%s cover %s not jpeg, discarded\r\n", OM_TAG, key);
                        }
                    }
                } else {
                    printf("%s cover %s http=%d\r\n", OM_TAG, key, sc);
                    if (!esp_http_client_is_complete_data_received(cli)) conn_dead = true;
                }
            }
        }
        if (ok || !conn_dead) break;   /* 正常响应但内容无效不重试；连接失效则丢弃重连重试一次 */
        cov_cli_drop();
        if (attempt == 1) printf("%s cover %s failed after reconnect\r\n", OM_TAG, key);
    }
    xSemaphoreGive(s_api_mtx);
    return ok;
}

/* ---------------- P0：封面下载独立任务（低优先级，用户命令优先） ----------------
 * 与 om_work 解耦：搜索/切歌/起播不再被封面下载排队阻塞；
 * om_work 忙时（busy）主动让路，流式播放时限速 1.2s/张防 WiFi 争抢。 */
static void om_cov_task(void *arg)
{
    (void)arg;
    uint32_t last_ms = 0;
    for (;;) {
        portENTER_CRITICAL(&s_cov_mux);
        int cnt = s_cov_cnt;
        portEXIT_CRITICAL(&s_cov_mux);
        if (cnt <= 0) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
            continue;
        }
        bool busy;
        portENTER_CRITICAL(&s_mux);
        busy = s_snap.busy;
        portEXIT_CRITICAL(&s_mux);
        bool streaming = s_session && s_cur_playing_flag && !s_snap.playing_cached;
        /* W14：蓝牙输出时完全不下载封面——BT A2DP 与 WiFi 共享 2.4G 射频，
         * 实测封面/API 后台流量会挤占 BT ACL 链路（l2cab 拥塞刷屏 → OLC 监督超时掉线）。
         * 扬声器路由时维持原策略：流式中仅暖连接、700ms/张。 */
        /* 路由用轻量 getter 查询（audio_snapshot_t 约 10KB，绝不能放 6KB 栈的 om_cov 任务里） */
        bool bt_out = (s_session && gmf_backend_get_route() == GMF_OUT_BT);
        bool cov_pause = streaming && bt_out;
        uint32_t gap = (streaming && !bt_out) ? 700 : 150;
        uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        /* 流式播放中（扬声器）只要封面长连接已预热（复用同一 TLS 连接、无握手尖峰）就继续下载，
         * 节流到 700ms/张；连接冷（需要新握手）时等停播/暂停后再下，避免旧卡顿复现。 */
        if (cov_pause || (streaming && !bt_out && !cov_cli_warm())) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (busy || now - last_ms < gap) {
            vTaskDelay(pdMS_TO_TICKS(120));
            continue;
        }
        last_ms = now;
        om_cov_job_t job;
        portENTER_CRITICAL(&s_cov_mux);
        if (s_cov_cnt <= 0) { portEXIT_CRITICAL(&s_cov_mux); continue; }
        job = s_cov_q[0];
        memmove(&s_cov_q[0], &s_cov_q[1], sizeof(s_cov_q[0]) * (size_t)(s_cov_cnt - 1));
        s_cov_cnt--;
        portEXIT_CRITICAL(&s_cov_mux);
        if (cover_fetch_one(job.key, job.url)) bump_cover();
    }
}

/* ---------------- S3：网络健康探测（WiFi / 网关 / 上游） ---------------- */

static __attribute__((noinline)) void do_health(void)
{
    s_last_health_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    static wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    if (w.state != WIFI_MGR_STATE_CONNECTED || !w.on) {
        set_net_state(OM_NET_OFFLINE, false, -1);
        return;
    }
    s_api_quiet = true;
    int st = 0;
    cJSON *root = get_json("/__health", &st);
    s_api_quiet = false;
    if (!root) {
        set_net_state(OM_NET_NO_GATEWAY, true, -1);
        return;
    }
    cJSON *up = cJSON_GetObjectItemCaseSensitive(root, "upstream");
    cJSON *lat = cJSON_GetObjectItemCaseSensitive(root, "latency_ms");
    bool up_ok = cJSON_IsTrue(up);
    int lat_v = cJSON_IsNumber(lat) ? lat->valueint : -1;
    cJSON_Delete(root);
    set_net_state(up_ok ? OM_NET_ONLINE : OM_NET_NO_UPSTREAM, true, lat_v);
    /* W14：网关恢复在线且此前校验被网络问题打断 → 自动补一次账号校验（不清登录态的那条路径） */
    if (up_ok && s_acct_retry && s_cookie[0] && !s_snap.logged_in) {
        s_acct_retry = false;
        printf("%s gateway recovered, re-check account cookie\r\n", OM_TAG);
        om_post(OM_MSG_CHECK_ACCT, 0, NULL, NULL);
    }
}

/* ---------------- S4：推荐页数据（热搜 / 为你推荐 / 热门歌手） ---------------- */

static __attribute__((noinline)) void do_home(void)
{
    set_busy_kind(OM_TASK_PLAYLISTS);
    set_msg("正在加载推荐内容…");
    int nh = 0;
    cJSON *hot = get_json("/search/hot/detail", NULL);
    if (hot) {
        cJSON *data = cJSON_GetObjectItemCaseSensitive(hot, "data");
        if (cJSON_IsArray(data)) {
            int sz = cJSON_GetArraySize(data);
            for (int i = 0; i < sz && nh < OM_HOT_MAX; i++) {
                cJSON *it = cJSON_GetArrayItem(data, i);
                cJSON *w = cJSON_GetObjectItemCaseSensitive(it, "searchWord");
                cJSON *sc = cJSON_GetObjectItemCaseSensitive(it, "score");
                cJSON *ic = cJSON_GetObjectItemCaseSensitive(it, "iconType");
                if (!cJSON_IsString(w) || !w->valuestring || !w->valuestring[0]) continue;
                memset(&s_w_hot[nh], 0, sizeof(s_w_hot[nh]));
                utf8_trunc(s_w_hot[nh].name, sizeof(s_w_hot[nh].name), w->valuestring);
                s_w_hot[nh].score = cJSON_IsNumber(sc) ? sc->valueint : 0;
                int ict = cJSON_IsNumber(ic) ? ic->valueint : 0;
                s_w_hot[nh].tag = (ict == 4) ? 1 : ((ict == 1 || ict == 5) ? 2 : 0);
                nh++;
            }
        }
        cJSON_Delete(hot);
    }
    int nr = 0;
    cJSON *per = get_json("/personalized?limit=8", NULL);
    if (per) {
        cJSON *res = cJSON_GetObjectItemCaseSensitive(per, "result");
        if (cJSON_IsArray(res)) {
            int sz = cJSON_GetArraySize(res);
            for (int i = 0; i < sz && nr < OM_REC_PL_MAX; i++) {
                cJSON *it = cJSON_GetArrayItem(res, i);
                cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
                cJSON *nm = cJSON_GetObjectItemCaseSensitive(it, "name");
                cJSON *pic = cJSON_GetObjectItemCaseSensitive(it, "picUrl");
                cJSON *tc = cJSON_GetObjectItemCaseSensitive(it, "trackCount");
                if (!id || !nm) continue;
                memset(&s_w_rec[nr], 0, sizeof(s_w_rec[nr]));
                if (cJSON_IsNumber(id)) snprintf(s_w_rec[nr].id, sizeof(s_w_rec[nr].id), "%lld", (long long)id->valuedouble);
                utf8_trunc(s_w_rec[nr].name, sizeof(s_w_rec[nr].name), cJSON_IsString(nm) ? nm->valuestring : "歌单");
                s_w_rec[nr].count = cJSON_IsNumber(tc) ? tc->valueint : 0;
                if (cJSON_IsString(pic) && pic->valuestring)
                    cover_url_norm(s_w_rec[nr].cover, sizeof(s_w_rec[nr].cover), pic->valuestring);
                nr++;
            }
        }
        cJSON_Delete(per);
    }
    int na = 0;
    cJSON *ta = get_json("/top/artists?limit=4&offset=0", NULL);
    if (ta) {
        cJSON *arts = cJSON_GetObjectItemCaseSensitive(ta, "artists");
        if (cJSON_IsArray(arts)) {
            int sz = cJSON_GetArraySize(arts);
            for (int i = 0; i < sz && na < OM_ARTIST_MAX; i++) {
                cJSON *it = cJSON_GetArrayItem(arts, i);
                cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
                cJSON *nm = cJSON_GetObjectItemCaseSensitive(it, "name");
                cJSON *pic = cJSON_GetObjectItemCaseSensitive(it, "picUrl");
                cJSON *ms = cJSON_GetObjectItemCaseSensitive(it, "musicSize");
                if (!id || !nm) continue;
                memset(&s_w_artist[na], 0, sizeof(s_w_artist[na]));
                if (cJSON_IsNumber(id)) snprintf(s_w_artist[na].id, sizeof(s_w_artist[na].id), "%lld", (long long)id->valuedouble);
                utf8_trunc(s_w_artist[na].name, sizeof(s_w_artist[na].name), cJSON_IsString(nm) ? nm->valuestring : "歌手");
                if (cJSON_IsString(pic) && pic->valuestring)
                    cover_url_norm(s_w_artist[na].cover, sizeof(s_w_artist[na].cover), pic->valuestring);
                if (cJSON_IsNumber(ms)) snprintf(s_w_artist[na].sub, sizeof(s_w_artist[na].sub), "单曲 %d", ms->valueint);
                na++;
            }
        }
        cJSON_Delete(ta);
    }
    portENTER_CRITICAL(&s_mux);
    memcpy(s_snap.hot, s_w_hot, sizeof(s_snap.hot));
    s_snap.hot_count = nh;
    memcpy(s_snap.rec_playlists, s_w_rec, sizeof(s_snap.rec_playlists));
    s_snap.rec_pl_count = nr;
    memcpy(s_snap.hot_artists, s_w_artist, sizeof(s_snap.hot_artists));
    s_snap.hot_artist_count = na;
    portEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < nr; i++) {
        if (!s_w_rec[i].cover[0]) continue;
        char key[32];
        snprintf(key, sizeof(key), "p%.16s", s_w_rec[i].id);
        cover_enqueue(key, s_w_rec[i].cover, false);
    }
    for (int i = 0; i < na; i++) {
        if (!s_w_artist[i].cover[0]) continue;
        char key[32];
        snprintf(key, sizeof(key), "a%.16s", s_w_artist[i].id);
        cover_enqueue(key, s_w_artist[i].cover, false);
    }
    bump_meta();
    printf("%s home hot=%d rec=%d artists=%d\r\n", OM_TAG, nh, nr, na);
    set_busy(false);
}

/* ---------------- S4：每日推荐 / 我喜欢的音乐 / 最近播放 ---------------- */

static __attribute__((noinline)) void do_daily(void)
{
    bool logged = false;
    portENTER_CRITICAL(&s_mux);
    logged = s_snap.logged_in && s_snap.has_cookie;
    portEXIT_CRITICAL(&s_mux);
    if (!logged) {
        set_msg("登录后可查看每日推荐");
        return;
    }
    set_busy_kind(OM_TASK_DAILY);
    set_msg("正在加载每日推荐…");
    cJSON *root = get_json("/recommend/songs", NULL);
    cJSON *data = root ? cJSON_GetObjectItemCaseSensitive(root, "data") : NULL;
    cJSON *songs = data ? cJSON_GetObjectItemCaseSensitive(data, "dailySongs") : NULL;
    om_song_t *tmp = s_w_songs;
    if (!tmp) { if (root) cJSON_Delete(root); set_msg("内存不足"); set_busy(false); return; }
    int n = 0;
    if (cJSON_IsArray(songs)) {
        int sz = cJSON_GetArraySize(songs);
        for (int i = 0; i < sz && n < OM_PAGE_SIZE; i++) {
            if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[n])) n++;
        }
    }
    int code = 0;
    if (root) {
        cJSON *cj = cJSON_GetObjectItemCaseSensitive(root, "code");
        if (cJSON_IsNumber(cj)) code = cj->valueint;
        cJSON_Delete(root);
    }
    if (n > 0) {
        apply_song_flags(tmp, n);
        char sub[96];
        snprintf(sub, sizeof(sub), "根据你的音乐口味生成 · 共 %d 首", n);
        publish_song_list(tmp, n, "每日推荐", sub, "", n, 0);
        set_msg("每日推荐已加载");
    } else if (code == 301 || code == -460) {
        set_msg("登录凭证已失效，请重新扫码登录");
    } else {
        set_msg("每日推荐加载失败，请稍后重试");
    }
    set_busy(false);
}

static __attribute__((noinline)) void do_liked(void)
{
    char uid[24] = "";
    bool logged = false;
    portENTER_CRITICAL(&s_mux);
    logged = s_snap.logged_in && s_snap.uid[0];
    if (logged) snprintf(uid, sizeof(uid), "%s", s_snap.uid);
    portEXIT_CRITICAL(&s_mux);
    if (!logged) {
        set_msg("请先扫码登录后查看我喜欢的音乐");
        return;
    }
    set_busy_kind(OM_TASK_DETAIL);
    set_msg("正在加载我喜欢的音乐…");
    char path[96];
    snprintf(path, sizeof(path), "/likelist?uid=%s", uid);
    cJSON *root = get_json(path, NULL);
    cJSON *ids = root ? cJSON_GetObjectItemCaseSensitive(root, "ids") : NULL;
    char joined[400] = "";
    int cnt = 0;
    s_liked_cnt = 0;
    if (cJSON_IsArray(ids)) {
        int sz = cJSON_GetArraySize(ids);
        for (int i = 0; i < sz && s_liked_cnt < OM_LIKED_MAX; i++) {
            cJSON *it = cJSON_GetArrayItem(ids, i);
            char idb[24] = "";
            if (cJSON_IsNumber(it)) snprintf(idb, sizeof(idb), "%lld", (long long)it->valuedouble);
            else if (cJSON_IsString(it) && it->valuestring) snprintf(idb, sizeof(idb), "%.*s", 20, it->valuestring);
            else continue;
            snprintf(s_liked_ids[s_liked_cnt], OM_ID_LEN, "%s", idb);
            s_liked_cnt++;
            if (cnt < OM_PAGE_SIZE && strlen(joined) + strlen(idb) + 2 < sizeof(joined)) {
                if (joined[0]) strcat(joined, ",");
                strcat(joined, idb);
                cnt++;
            }
        }
    }
    if (root) cJSON_Delete(root);
    portENTER_CRITICAL(&s_mux);
    s_snap.liked_count = s_liked_cnt;
    portEXIT_CRITICAL(&s_mux);
    om_song_t *tmp = s_w_songs;
    int n = 0;
    if (joined[0] && tmp) {
        char p2[512];
        snprintf(p2, sizeof(p2), "/song/detail?ids=%s", joined);
        cJSON *d = get_json(p2, NULL);
        cJSON *songs = d ? cJSON_GetObjectItemCaseSensitive(d, "songs") : NULL;
        if (cJSON_IsArray(songs)) {
            int sz = cJSON_GetArraySize(songs);
            for (int i = 0; i < sz && n < OM_PAGE_SIZE; i++) {
                if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[n])) n++;
            }
        }
        if (d) cJSON_Delete(d);
    }
    if (n > 0) {
        apply_song_flags(tmp, n);
        for (int i = 0; i < n; i++) tmp[i].liked = 1;
        int total = s_liked_cnt;
        int has_more = (n < total && n == OM_PAGE_SIZE) ? 1 : 0;
        char sub[96];
        snprintf(sub, sizeof(sub), "共 %d 首 · 点击播放", total);
        publish_song_list(tmp, n, "我喜欢的音乐", sub, "", total, has_more);
        if (has_more) s_page_kind = OM_PAGE_LIKED;
        set_msg("我喜欢的音乐已加载");
    } else {
        set_msg(cnt > 0 ? "喜欢歌曲详情加载失败，请稍后重试" : "我喜欢的音乐列表为空");
    }
    set_busy(false);
}

/* W14 分页：为当前列表（喜欢 / 歌单）追加下一批 30 首。
 * 不递增 list_version（不重置滚动），仅更新 list_count 并 bump_meta()，UI 按 meta 变化增量重建并保持滚动位置。 */
static __attribute__((noinline)) void do_load_more(void)
{
    if (s_page_kind == OM_PAGE_NONE) return;
    int loaded = 0, total = 0;
    portENTER_CRITICAL(&s_mux);
    loaded = s_snap.list_count;
    total = s_snap.list_total;
    portEXIT_CRITICAL(&s_mux);
    if (loaded <= 0 || loaded >= total || loaded >= OM_MAX_SONGS) {
        portENTER_CRITICAL(&s_mux);
        s_snap.list_has_more = 0;
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    om_song_t *tmp = s_w_songs;
    if (!tmp) return;
    set_busy_kind(OM_TASK_DETAIL);
    int add = 0;
    bool req_fail = false;
    if (s_page_kind == OM_PAGE_PLAYLIST) {
        char path[160];
        snprintf(path, sizeof(path), "/playlist/track/all?id=%s&limit=%d&offset=%d",
                 s_page_pl_id, OM_PAGE_SIZE, loaded);
        cJSON *root = get_json(path, NULL);
        if (!root) req_fail = true;
        cJSON *songs = root ? cJSON_GetObjectItemCaseSensitive(root, "songs") : NULL;
        if (cJSON_IsArray(songs)) {
            int sz = cJSON_GetArraySize(songs);
            for (int i = 0; i < sz && add < OM_PAGE_SIZE && loaded + add < OM_MAX_SONGS; i++) {
                if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[add])) add++;
            }
        }
        if (root) cJSON_Delete(root);
    } else if (s_page_kind == OM_PAGE_LIKED) {
        char joined[400] = "";
        int want = 0;
        for (int i = loaded; i < s_liked_cnt && want < OM_PAGE_SIZE; i++) {
            if (strlen(joined) + OM_ID_LEN + 2 >= sizeof(joined)) break;
            if (joined[0]) strcat(joined, ",");
            strcat(joined, s_liked_ids[i]);
            want++;
        }
        if (joined[0]) {
            char p2[512];
            snprintf(p2, sizeof(p2), "/song/detail?ids=%s", joined);
            cJSON *d = get_json(p2, NULL);
            if (!d) req_fail = true;
            cJSON *songs = d ? cJSON_GetObjectItemCaseSensitive(d, "songs") : NULL;
            if (cJSON_IsArray(songs)) {
                int sz = cJSON_GetArraySize(songs);
                for (int i = 0; i < sz && add < OM_PAGE_SIZE && loaded + add < OM_MAX_SONGS; i++) {
                    if (parse_song_obj(cJSON_GetArrayItem(songs, i), &tmp[add])) add++;
                }
            }
            if (d) cJSON_Delete(d);
        }
    }
    if (add > 0) {
        apply_song_flags(tmp, add);
        if (s_page_kind == OM_PAGE_LIKED) {
            for (int i = 0; i < add; i++) tmp[i].liked = 1;
        }
        int now = loaded + add;
        int more = (now < total && now < OM_MAX_SONGS) ? 1 : 0;
        portENTER_CRITICAL(&s_mux);
        memcpy(&s_snap.songs[loaded], tmp, (size_t)add * sizeof(om_song_t));
        s_snap.list_count = now;
        s_snap.list_has_more = (uint8_t)more;
        portEXIT_CRITICAL(&s_mux);
        memcpy(&s_list_songs[loaded], tmp, (size_t)add * sizeof(om_song_t));
        s_list_cnt = now;
        push_song_covers(tmp, add, add);
        bump_meta();   /* 触发 UI 增量重建（保留滚动位置），封面另行排队下载 */
    } else if (req_fail) {
        /* 网络失败：保留 has_more，下次滑到底/点击可重试 */
        set_msg("加载更多失败，请稍后重试");
    } else {
        portENTER_CRITICAL(&s_mux);
        s_snap.list_has_more = 0;
        portEXIT_CRITICAL(&s_mux);
        printf("%s load_more: no more items (kind=%d loaded=%d total=%d)\r\n",
               OM_TAG, (int)s_page_kind, loaded, total);
    }
    set_busy(false);
}

static __attribute__((noinline)) void do_history(void)
{
    om_song_t *tmp = s_w_songs;
    if (!tmp) { set_msg("内存不足"); return; }
    int n = s_snap.recent_count;
    if (n > OM_PAGE_SIZE) n = OM_PAGE_SIZE;
    for (int i = 0; i < n; i++) tmp[i] = s_snap.recent[i];
    if (n > 0) apply_song_flags(tmp, n);
    char sub[64];
    snprintf(sub, sizeof(sub), "本地播放记录 · 共 %d 首", n);
    publish_song_list(tmp, n, "最近播放", sub, "", n, 0);
    set_msg(n > 0 ? "最近播放已加载" : "暂无播放记录");
}

/* ---------------- S4：歌手页（/artists + /artist/album + /simi/artist） ---------------- */

static __attribute__((noinline)) void do_artist(const char *name_in, const char *id_in)
{
    set_busy_kind(OM_TASK_ARTIST);
    set_msg("正在加载歌手…");
    char aid[24] = "";
    if (id_in && id_in[0]) snprintf(aid, sizeof(aid), "%.*s", (int)sizeof(aid) - 1, id_in);
    char aname[48] = "";
    utf8_trunc(aname, sizeof(aname), name_in && name_in[0] ? name_in : "歌手");
    char acover[OM_URL_LEN] = "";

    if (!aid[0] || !acover[0]) {
        /* 用歌手名补全 id / 头像（也覆盖仅有名字的入口） */
        char enc[160];
        url_encode(name_in ? name_in : aname, enc, sizeof(enc));
        char sp[256];
        snprintf(sp, sizeof(sp), "/cloudsearch?keywords=%s&type=100&limit=1", enc);
        cJSON *sr = get_json(sp, NULL);
        cJSON *res = sr ? cJSON_GetObjectItemCaseSensitive(sr, "result") : NULL;
        cJSON *arts = res ? cJSON_GetObjectItemCaseSensitive(res, "artists") : NULL;
        cJSON *a0 = cJSON_IsArray(arts) && cJSON_GetArraySize(arts) > 0 ? cJSON_GetArrayItem(arts, 0) : NULL;
        if (a0) {
            cJSON *ai = cJSON_GetObjectItemCaseSensitive(a0, "id");
            cJSON *an = cJSON_GetObjectItemCaseSensitive(a0, "name");
            cJSON *ap = cJSON_GetObjectItemCaseSensitive(a0, "picUrl");
            if (ai) {
                if (cJSON_IsNumber(ai)) snprintf(aid, sizeof(aid), "%lld", (long long)ai->valuedouble);
                else if (cJSON_IsString(ai) && ai->valuestring) snprintf(aid, sizeof(aid), "%.*s", (int)sizeof(aid) - 1, ai->valuestring);
            }
            if (cJSON_IsString(an) && an->valuestring && an->valuestring[0]) utf8_trunc(aname, sizeof(aname), an->valuestring);
            if (cJSON_IsString(ap) && ap->valuestring) cover_url_norm(acover, sizeof(acover), ap->valuestring);
        }
        if (sr) cJSON_Delete(sr);
    }
    if (!aid[0]) {
        set_msg("未找到该歌手");
        set_busy(false);
        return;
    }

    char path[160];
    snprintf(path, sizeof(path), "/artists?id=%s&limit=10", aid);
    cJSON *ar = get_json(path, NULL);
    cJSON *artist = ar ? cJSON_GetObjectItemCaseSensitive(ar, "artist") : NULL;
    cJSON *hot = ar ? cJSON_GetObjectItemCaseSensitive(ar, "hotSongs") : NULL;
    om_song_t *tmp = s_w_songs;
    int n = 0;
    if (tmp && cJSON_IsArray(hot)) {
        int sz = cJSON_GetArraySize(hot);
        for (int i = 0; i < sz && n < OM_PAGE_SIZE; i++) {
            if (parse_song_obj(cJSON_GetArrayItem(hot, i), &tmp[n])) n++;
        }
    }
    int music_size = 0, album_size = 0;
    if (cJSON_IsObject(artist)) {
        cJSON *an = cJSON_GetObjectItemCaseSensitive(artist, "name");
        cJSON *ap = cJSON_GetObjectItemCaseSensitive(artist, "picUrl");
        cJSON *ms = cJSON_GetObjectItemCaseSensitive(artist, "musicSize");
        cJSON *als = cJSON_GetObjectItemCaseSensitive(artist, "albumSize");
        if (cJSON_IsString(an) && an->valuestring && an->valuestring[0]) utf8_trunc(aname, sizeof(aname), an->valuestring);
        if (cJSON_IsString(ap) && ap->valuestring) cover_url_norm(acover, sizeof(acover), ap->valuestring);
        if (cJSON_IsNumber(ms)) music_size = ms->valueint;
        if (cJSON_IsNumber(als)) album_size = als->valueint;
    }
    if (ar) cJSON_Delete(ar);
    char meta[64];
    snprintf(meta, sizeof(meta), "单曲 %d · 专辑 %d", music_size, album_size);
    if (n > 0) {
        apply_song_flags(tmp, n);
        publish_song_list(tmp, n, aname, meta, "", n, 0);
    } else if (tmp) {
        apply_song_flags(tmp, 0);
    }

    /* 专辑 */
    om_album_t albums[OM_ALBUM_MAX];
    int na = 0;
    memset(albums, 0, sizeof(albums));
    snprintf(path, sizeof(path), "/artist/album?id=%s&limit=%d", aid, OM_ALBUM_MAX);
    cJSON *alr = get_json(path, NULL);
    cJSON *ha = alr ? cJSON_GetObjectItemCaseSensitive(alr, "hotAlbums") : NULL;
    if (cJSON_IsArray(ha)) {
        int sz = cJSON_GetArraySize(ha);
        for (int i = 0; i < sz && na < OM_ALBUM_MAX; i++) {
            cJSON *it = cJSON_GetArrayItem(ha, i);
            cJSON *an = cJSON_GetObjectItemCaseSensitive(it, "name");
            cJSON *ap = cJSON_GetObjectItemCaseSensitive(it, "picUrl");
            cJSON *pt = cJSON_GetObjectItemCaseSensitive(it, "publishTime");
            cJSON *szj = cJSON_GetObjectItemCaseSensitive(it, "size");
            if (!cJSON_IsString(an) || !an->valuestring) continue;
            utf8_trunc(albums[na].name, sizeof(albums[na].name), an->valuestring);
            if (cJSON_IsString(ap) && ap->valuestring) cover_url_norm(albums[na].cover, sizeof(albums[na].cover), ap->valuestring);
            int year = 0;
            if (cJSON_IsNumber(pt) && pt->valuedouble > 0) {
                time_t tt = (time_t)((long long)pt->valuedouble / 1000);
                struct tm *tmv = gmtime(&tt);
                if (tmv) year = tmv->tm_year + 1900;
            }
            int cnt = cJSON_IsNumber(szj) ? szj->valueint : 0;
            if (year > 0) snprintf(albums[na].sub, sizeof(albums[na].sub), "%d · %d 首", year, cnt);
            else snprintf(albums[na].sub, sizeof(albums[na].sub), "%d 首", cnt);
            na++;
        }
    }
    if (alr) cJSON_Delete(alr);

    /* 相似歌手 */
    om_artist_t simi[OM_ARTIST_MAX];
    int ns = 0;
    memset(simi, 0, sizeof(simi));
    snprintf(path, sizeof(path), "/simi/artist?id=%s", aid);
    cJSON *sir = get_json(path, NULL);
    cJSON *sa = sir ? cJSON_GetObjectItemCaseSensitive(sir, "artists") : NULL;
    if (cJSON_IsArray(sa)) {
        int sz = cJSON_GetArraySize(sa);
        for (int i = 0; i < sz && ns < OM_ARTIST_MAX; i++) {
            cJSON *it = cJSON_GetArrayItem(sa, i);
            cJSON *ai = cJSON_GetObjectItemCaseSensitive(it, "id");
            cJSON *an = cJSON_GetObjectItemCaseSensitive(it, "name");
            cJSON *ap = cJSON_GetObjectItemCaseSensitive(it, "picUrl");
            if (!ai || !an) continue;
            if (cJSON_IsNumber(ai)) snprintf(simi[ns].id, sizeof(simi[ns].id), "%lld", (long long)ai->valuedouble);
            utf8_trunc(simi[ns].name, sizeof(simi[ns].name), cJSON_IsString(an) && an->valuestring ? an->valuestring : "歌手");
            if (cJSON_IsString(ap) && ap->valuestring) cover_url_norm(simi[ns].cover, sizeof(simi[ns].cover), ap->valuestring);
            snprintf(simi[ns].sub, sizeof(simi[ns].sub), "相似歌手");
            ns++;
        }
    }
    if (sir) cJSON_Delete(sir);

    portENTER_CRITICAL(&s_mux);
    snprintf(s_snap.artist_id, sizeof(s_snap.artist_id), "%s", aid);
    utf8_trunc(s_snap.artist_name, sizeof(s_snap.artist_name), aname);
    snprintf(s_snap.artist_cover, sizeof(s_snap.artist_cover), "%.*s", (int)sizeof(s_snap.artist_cover) - 1, acover);
    utf8_trunc(s_snap.artist_meta, sizeof(s_snap.artist_meta), meta);
    memcpy(s_snap.albums, albums, sizeof(s_snap.albums));
    s_snap.album_count = na;
    memcpy(s_snap.simi, simi, sizeof(s_snap.simi));
    s_snap.simi_count = ns;
    s_snap.list_version++;
    portEXIT_CRITICAL(&s_mux);

    if (acover[0]) {
        char key[32];
        snprintf(key, sizeof(key), "a%.16s", aid);
        cover_enqueue(key, acover, true);
    }
    for (int i = 0; i < ns; i++) {
        if (!simi[i].cover[0]) continue;
        char key[32];
        snprintf(key, sizeof(key), "a%.16s", simi[i].id);
        cover_enqueue(key, simi[i].cover, false);
    }
    printf("%s artist %s id=%s songs=%d albums=%d simi=%d\r\n", OM_TAG, aname, aid, n, na, ns);
    bump_meta();
    set_msg(n > 0 ? "点击歌曲播放" : "未获取到该歌手的热门歌曲");
    set_busy(false);
}

/* ---------------- S4：喜欢 / 整单缓存 / 重试歌词 ---------------- */

static __attribute__((noinline)) void do_like_toggle(int idx)
{
    if (idx < 0) idx = s_play_idx;
    if (idx < 0 || idx >= s_list_cnt) {
        set_msg("当前没有可操作的歌曲");
        return;
    }
    if (!s_cookie[0]) {
        set_msg("请先扫码登录后再收藏喜欢");
        return;
    }
    om_song_t song = s_list_songs[idx];
    bool on = !song_liked(song.id);
    set_busy_kind(OM_TASK_LIKE);
    char path[160];
    snprintf(path, sizeof(path), "/like?id=%s&like=%s", song.id, on ? "true" : "false");
    cJSON *root = get_json(path, NULL);
    int code = 0;
    if (root) {
        cJSON *cj = cJSON_GetObjectItemCaseSensitive(root, "code");
        if (cJSON_IsNumber(cj)) code = cj->valueint;
        cJSON_Delete(root);
    }
    if (code == 200) {
        song_liked_set(song.id, on);
        s_list_songs[idx].liked = on ? 1 : 0;
        portENTER_CRITICAL(&s_mux);
        for (int i = 0; i < s_snap.list_count && i < OM_MAX_SONGS; i++) {
            if (strcmp(s_snap.songs[i].id, song.id) == 0) s_snap.songs[i].liked = on ? 1 : 0;
        }
        portEXIT_CRITICAL(&s_mux);
        bump_meta();
        set_msg(on ? "已添加到我喜欢的音乐" : "已取消喜欢");
    } else if (code == 301 || code == -460) {
        set_msg("登录凭证无效或操作受限，请重新扫码登录");
    } else {
        char m[64];
        snprintf(m, sizeof(m), "操作失败（code=%d），请稍后重试", code);
        set_msg(m);
    }
    set_busy(false);
}

static __attribute__((noinline)) void do_cache_all(void)
{
    if (s_list_cnt <= 0) {
        set_msg("当前没有可缓存的歌曲列表");
        return;
    }
    char err[64] = {0};
    if (!net_require_online(err, sizeof(err))) {
        set_msg("网络已断开，无法下载缓存");
        return;
    }
    set_busy_kind(OM_TASK_CACHE_ALL);
    int done = 0, skipped = 0, fail = 0;
    for (int i = 0; i < s_list_cnt; i++) {
        om_song_t song = s_list_songs[i];
        char cp[OM_PATH_LEN];
        if (cache_find_file(song.id, cp, sizeof(cp))) { skipped++; continue; }
        char m[96];
        snprintf(m, sizeof(m), "正在缓存 %d/%d：%.24s", i + 1, s_list_cnt, song.name);
        set_msg(m);
        stream_info_t si;
        if (!fetch_stream_url(&song, &si)) { fail++; continue; }
        if (download_to_cache(&song, &si, false)) {
            done++;
            portENTER_CRITICAL(&s_mux);
            for (int k = 0; k < s_snap.list_count && k < OM_MAX_SONGS; k++) {
                if (strcmp(s_snap.songs[k].id, song.id) == 0) s_snap.songs[k].cached = 1;
            }
            portEXIT_CRITICAL(&s_mux);
        } else {
            fail++;
        }
    }
    char m[96];
    snprintf(m, sizeof(m), "缓存完成：新增 %d 首，已存在 %d 首，失败 %d 首", done, skipped, fail);
    set_msg(m);
    bump_meta();
    set_busy(false);
}

static __attribute__((noinline)) void do_cache_one(int idx)
{
    if (idx < 0 || idx >= s_list_cnt) {
        set_msg("没有可缓存的歌曲");
        return;
    }
    char err[64] = {0};
    if (!net_require_online(err, sizeof(err))) {
        set_msg("网络已断开，无法下载缓存");
        return;
    }
    om_song_t song = s_list_songs[idx];
    char cp[OM_PATH_LEN];
    if (cache_find_file(song.id, cp, sizeof(cp))) {
        set_msg("该歌曲已缓存");
        return;
    }
    set_busy_kind(OM_TASK_DOWNLOAD);
    char m[96];
    snprintf(m, sizeof(m), "正在缓存：%.32s", song.name);
    set_msg(m);
    stream_info_t si;
    if (!fetch_stream_url(&song, &si) || !download_to_cache(&song, &si, false)) {
        set_msg("缓存失败，请稍后重试");
        set_busy(false);
        return;
    }
    s_list_songs[idx].cached = 1;
    portENTER_CRITICAL(&s_mux);
    for (int k = 0; k < s_snap.list_count && k < OM_MAX_SONGS; k++) {
        if (strcmp(s_snap.songs[k].id, song.id) == 0) s_snap.songs[k].cached = 1;
    }
    portEXIT_CRITICAL(&s_mux);
    set_msg("已缓存到本地，断网也可播放");
    bump_meta();
    set_busy(false);
}

static void do_retry_lrc(void)
{
    if (s_play_idx < 0 || s_play_idx >= s_list_cnt) return;
    om_song_t song = s_list_songs[s_play_idx];
    char err[64] = {0};
    if (!net_require_online(err, sizeof(err))) {
        set_msg("网络已断开，无法拉取歌词");
        return;
    }
    set_lrc_state(OM_LRC_LOADING);
    set_lrc_state(fetch_and_store_lrc(song.id));
}

/* ---------------- 工作线程 ---------------- */

static void om_work_task(void *arg)
{
    (void)arg;
    om_msg_t m;
    uint32_t last_qr_ms = 0;
    for (;;) {
        bool got = (xQueueReceive(s_q, &m, pdMS_TO_TICKS(200)) == pdTRUE);
        if (got) {
            switch (m.type) {
            case OM_MSG_QR_START:
                do_qr_start();
                break;
            case OM_MSG_QR_CANCEL:
                s_qr_key[0] = '\0';
                portENTER_CRITICAL(&s_mux);
                s_snap.qr_state = OM_QR_NONE;
                portEXIT_CRITICAL(&s_mux);
                break;
            case OM_MSG_LOGOUT: {
                nvs_handle_t h;
                if (nvs_open(OM_NVSD_CK_NS, NVS_READWRITE, &h) == ESP_OK) {
                    nvs_erase_key(h, "ck"); nvs_commit(h); nvs_close(h);
                }
                s_cookie[0] = '\0';
                s_liked_cnt = 0;
                portENTER_CRITICAL(&s_mux);
                s_snap.has_cookie = false;
                s_snap.logged_in = false;
                s_snap.nickname[0] = '\0';
                s_snap.uid[0] = '\0';
                s_snap.avatar_url[0] = '\0';
                s_snap.vip_type = 0;
                s_snap.follows = 0;
                s_snap.followeds = 0;
                s_snap.liked_count = 0;
                s_snap.user_pl_count = 0;
                s_snap.qr_state = OM_QR_NONE;
                portEXIT_CRITICAL(&s_mux);
                bump_meta();
                set_msg("已退出登录并清除本地凭证");
                break;
            }
            case OM_MSG_CHECK_ACCT: {
                set_busy_kind(OM_TASK_ACCOUNT);
                int v = verify_account_cookie();
                if (v == 1) {
                    char mm[64];
                    snprintf(mm, sizeof(mm), "已登录：%s", s_snap.nickname);
                    set_msg(mm);
                } else if (v == 0) {
                    s_acct_retry = false;
                    nvs_handle_t h;
                    if (nvs_open(OM_NVSD_CK_NS, NVS_READWRITE, &h) == ESP_OK) {
                        nvs_erase_key(h, "ck"); nvs_commit(h); nvs_close(h);
                    }
                    s_cookie[0] = '\0';
                    s_liked_cnt = 0;
                    portENTER_CRITICAL(&s_mux);
                    s_snap.has_cookie = false; s_snap.logged_in = false; s_snap.nickname[0] = '\0';
                    s_snap.uid[0] = '\0'; s_snap.avatar_url[0] = '\0';
                    s_snap.liked_count = 0;
                    portEXIT_CRITICAL(&s_mux);
                    bump_meta();
                    set_msg("登录凭证已失效，请重新扫码登录");
                } else {
                    /* W14：网关/上游暂不可达（-1=连不上网关，-2=网关或上游返回错误）：
                     * 不清登录态、不清 NVS cookie，等健康探测恢复后自动补一次校验。 */
                    s_acct_retry = true;
                    if (v == -2) set_msg("服务暂不可用，已保留登录状态");
                    else set_msg("账号校验请求失败（网络或接口不可达），登录状态已保留");
                }
                set_busy(false);
                break;
            }
            case OM_MSG_SEARCH:
                do_search(m.text);
                break;
            case OM_MSG_PLAYLISTS:
                do_playlists(false);
                break;
            case OM_MSG_LOAD_MORE:
                do_load_more();
                break;
            case OM_MSG_TOP_PLAYLISTS:
                do_playlists(true);
                break;
            case OM_MSG_OPEN_PL:
                do_open_playlist(m.text, m.text2);
                break;
            case OM_MSG_HOT:
                do_open_playlist("3778678", "云音乐飙升榜");
                break;
            case OM_MSG_CACHED:
                do_cached_list();
                break;
            case OM_MSG_PLAY_IDX:
                if (m.arg < 0 || m.arg >= s_list_cnt) break;
                start_play_song(m.arg, 0, false);
                break;
            case OM_MSG_STOP_SESSION:
                s_session = false;
                s_play_idx = -1;
                portENTER_CRITICAL(&s_mux);
                s_snap.playing_id[0] = '\0';
                portEXIT_CRITICAL(&s_mux);
                set_stage("");
                break;
            case OM_MSG_STREAM_FIN:
                if (s_session && s_list_cnt > 0) {
                    int next = (s_play_idx + 1) % s_list_cnt;
                    printf("%s AUTO NEXT online idx=%d -> %d\r\n", OM_TAG, s_play_idx, next);
                    s_stream_retries = 0;
                    start_play_song(next, 0, false);
                }
                break;
            case OM_MSG_RESUME:
                s_stream_retries = 0;   /* 主动续播：清掉重试计数，走与断流重试相同的“刷新直链+按进度续播”路径 */
                /* fallthrough */
            case OM_MSG_STREAM_ERR:
                if (s_session && s_play_idx >= 0 && s_play_idx < s_list_cnt) {
                    int cur_ms = s_cur_pos_ms;
                    int idx = s_play_idx;
                    om_song_t song = s_list_songs[idx];
                    printf("%s stream error -> refresh url retry=%d pos_ms=%d\r\n",
                           OM_TAG, s_stream_retries + 1, cur_ms);
                    if (s_stream_retries < 3) {
                        s_stream_retries++;
                        stream_info_t sinfo;
                        if (fetch_stream_url(&song, &sinfo)) {
                            if (sinfo.type_is_mp3) {
                                uint32_t start_byte = 0;
                                uint64_t b = sinfo.size_bytes ? sinfo.size_bytes : s_last_total_bytes;
                                int dms = song.dur_ms > 0 ? song.dur_ms : sinfo.time_ms;
                                if (b > 0 && dms > 0 && cur_ms > 0) {
                                    uint64_t off = b * (uint64_t)cur_ms / (uint64_t)dms;
                                    if (off > 417) off -= 417;
                                    start_byte = (uint32_t)off;
                                }
                                s_last_total_bytes = b;
                                submit_play_job(idx, sinfo.url, cur_ms, start_byte,
                                                song.dur_ms > 0 ? song.dur_ms : sinfo.time_ms, false);
                                set_msg("直链失效或网络波动，已刷新直链并续播");
                                set_stage("续播中");
                                break;
                            } else {
                                if (download_to_cache(&song, &sinfo, true)) {
                                    char path[OM_PATH_LEN];
                                    if (cache_find_file(song.id, path, sizeof(path))) {
                                        submit_play_job(idx, path, cur_ms, 0, song.dur_ms, true);
                                        break;
                                    }
                                }
                            }
                        }
                        set_msg("重取直链仍未成功，正在重试或转为下载缓存…");
                        vTaskDelay(pdMS_TO_TICKS(800));
                    } else {
                        s_stream_retries = 0;
                        stream_info_t sinfo;
                        if (net_require_online(NULL, 0) && fetch_stream_url(&song, &sinfo)) {
                            printf("%s stream fail after retries -> download cache fallback\r\n", OM_TAG);
                            set_msg("流式连接失败，正在下载缓存后播放…");
                            set_stage("转缓存下载");
                            if (download_to_cache(&song, &sinfo, true)) {
                                char path[OM_PATH_LEN];
                                if (cache_find_file(song.id, path, sizeof(path))) {
                                    submit_play_job(idx, path, 0, 0, song.dur_ms, true);
                                    set_msg("已转为缓存文件播放（下次离线可播）");
                                    break;
                                }
                            }
                        }
                        set_msg("在线播放失败：网络异常或接口/音源不可用（可播放已缓存歌曲）");
                        set_stage("");
                    }
                }
                break;
            case OM_MSG_DAILY:
                do_daily();
                break;
            case OM_MSG_LIKED:
                do_liked();
                break;
            case OM_MSG_HISTORY:
                do_history();
                break;
            case OM_MSG_HOME:
                do_home();
                break;
            case OM_MSG_ARTIST:
                do_artist(m.text, m.text2);
                break;
            case OM_MSG_LIKE_TOGGLE:
                do_like_toggle(m.arg);
                break;
            case OM_MSG_CACHE_ONE:
                do_cache_one(m.arg);
                break;
            case OM_MSG_CACHE_ALL:
                do_cache_all();
                break;
            case OM_MSG_RETRY_LRC:
                do_retry_lrc();
                break;
            case OM_MSG_PROBE_NET:
                s_last_health_ms = 0;
                do_health();
                break;
            case OM_MSG_HIST_ADD:
                hist_add(m.text);
                break;
            case OM_MSG_HIST_CLEAR:
                hist_clear();
                set_msg("已清除搜索历史");
                break;
            default:
                break;
            }
            s_snap_ver++;
            continue;
        }

        /* ---- 空闲周期任务：二维码轮询 / 健康探测 / 封面下载 ---- */
        uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
        if (s_qr_key[0] && (s_snap.qr_state == OM_QR_WAIT_SCAN || s_snap.qr_state == OM_QR_SCANNED) &&
            now - last_qr_ms >= 1500) {
            last_qr_ms = now;
            s_qr_polls++;
            do_qr_poll();
            s_snap_ver++;
            continue;
        }
        bool om_streaming = s_session && s_cur_playing_flag && !s_snap.playing_cached;
        uint32_t hiv = (s_snap.net_state == OM_NET_ONLINE || s_snap.net_state == OM_NET_NO_UPSTREAM)
                       ? OM_HEALTH_OK_MS : OM_HEALTH_ERR_MS;
        if (om_streaming) {
            /* W14 卡顿修复：流式播放期间不做任何 HTTPS 健康探测。
             * /__health 每次都要重新加载 ca.pem 并完整 TLS 握手，耗时 0.3~0.6s，
             * 实测正好在探测时刻（每 30s 一次）出现短暂卡顿。网络状态沿用上次结果，
             * 真断流由播放会话的重试/缓存回退逻辑兜底。
             * 顺延时间戳，避免停播后立刻补发一次探测。 */
            s_health_once = true;
            s_last_health_ms = now;
        } else if (!s_health_once || now - s_last_health_ms >= hiv) {
            s_health_once = true;
            do_health();
            continue;
        }
    }
}

/* ---------------- 对外接口 ---------------- */

void online_music_set_job_cb(void (*cb)(void)) { s_job_cb = cb; }

void online_music_init(void)
{
    memset(&s_snap, 0, sizeof(s_snap));
    /* 工作线程暂存缓冲放 PSRAM（小堆内部 RAM）：避免 12KB 任务栈在大数组/HTTP 请求下溢出 */
    s_w_songs = (om_song_t *)heap_caps_calloc(OM_MAX_SONGS, sizeof(om_song_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_w_songs) s_w_songs = (om_song_t *)calloc(OM_MAX_SONGS, sizeof(om_song_t));
    s_w_cache = (cache_entry_t *)heap_caps_calloc(OM_CACHE_MAX, sizeof(cache_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_w_cache) s_w_cache = (cache_entry_t *)calloc(OM_CACHE_MAX, sizeof(cache_entry_t));
    s_w_pls = (om_playlist_t *)heap_caps_calloc(OM_MAX_PLAYLISTS, sizeof(om_playlist_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_w_pls) s_w_pls = (om_playlist_t *)calloc(OM_MAX_PLAYLISTS, sizeof(om_playlist_t));
    s_sink = (http_sink_t *)heap_caps_calloc(1, sizeof(http_sink_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_sink) s_sink = (http_sink_t *)calloc(1, sizeof(http_sink_t));
    s_api_mtx = xSemaphoreCreateMutex();
    s_q = xQueueCreate(20, sizeof(om_msg_t));
    s_snap.progress_pct = -1;
    s_snap.net_state = OM_NET_UNKNOWN;
    load_hist_and_recent();
    nvs_load_cfg();
    ensure_online_dirs();
    printf("%s init base=%s has_cookie=%d hist=%d recent=%d\r\n", OM_TAG, s_base,
           (int)s_snap.has_cookie, s_snap.history_count, s_snap.recent_count);
    xTaskCreate(om_work_task, "om_work", OM_TASK_STACK, NULL, 5, &s_task_hdl);
    xTaskCreate(om_cov_task, "om_cov", 6144, NULL, 3, &s_cov_task_hdl);   /* P0：封面下载独立任务 */
    /* 启动时若有 cookie，后台校验一次是否仍有效 */
    if (s_cookie[0]) om_post(OM_MSG_CHECK_ACCT, 0, NULL, NULL);
}

uint32_t online_music_snapshot_version(void) { return s_snap_ver; }

void online_music_get_snapshot(om_snapshot_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_mux);
    memcpy(out, &s_snap, sizeof(*out));
    portEXIT_CRITICAL(&s_mux);
}

void online_music_get_qr_url(char *buf, size_t cap)
{
    if (!buf || !cap) return;
    snprintf(buf, cap, "%s", s_qr_url);
}

void online_music_get_base(char *buf, size_t cap)
{
    if (buf && cap) snprintf(buf, cap, "%s", s_base);
}

void online_music_set_base(const char *base)
{
    if (!base || !base[0]) return;
    snprintf(s_base, sizeof(s_base), "%s", base);
    nvs_handle_t h;
    if (nvs_open(OM_NVSD_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "base", s_base);
        nvs_commit(h);
        nvs_close(h);
    }
}

void online_music_qr_start(void)   { om_post(OM_MSG_QR_START, 0, NULL, NULL); }
void online_music_qr_cancel(void)  { om_post(OM_MSG_QR_CANCEL, 0, NULL, NULL); }
void online_music_logout(void)     { om_post(OM_MSG_LOGOUT, 0, NULL, NULL); }
void online_music_check_account(void) { om_post(OM_MSG_CHECK_ACCT, 0, NULL, NULL); }

void online_music_search(const char *keywords)
{
    if (!keywords || !keywords[0]) return;
    om_post(OM_MSG_SEARCH, 0, keywords, NULL);
}
void online_music_show_playlists(void) { om_post(OM_MSG_PLAYLISTS, 0, NULL, NULL); }
void online_music_show_top_playlists(void) { om_post(OM_MSG_TOP_PLAYLISTS, 0, NULL, NULL); }
void online_music_open_playlist(const char *pl_id, const char *title)
{
    om_post(OM_MSG_OPEN_PL, 0, pl_id, title);
}
void online_music_open_hot(void) { om_post(OM_MSG_HOT, 0, NULL, NULL); }
void online_music_show_cached(void) { om_post(OM_MSG_CACHED, 0, NULL, NULL); }
void online_music_play_index(int idx) { om_post(OM_MSG_PLAY_IDX, idx, NULL, NULL); }
void online_music_resume_stream(void) { om_post(OM_MSG_RESUME, 0, NULL, NULL); }

void online_music_cache_play_index(int idx) { online_music_play_index(idx); }

void online_music_stop_play_session(void)
{
    om_post(OM_MSG_STOP_SESSION, 0, NULL, NULL);
}

void online_music_notify_stream_finished(void) { om_post(OM_MSG_STREAM_FIN, 0, NULL, NULL); }
void online_music_notify_stream_error(void)    { om_post(OM_MSG_STREAM_ERR, 0, NULL, NULL); }

void online_music_set_cur_pos_ms(int pos_ms, bool is_playing)
{
    s_cur_pos_ms = pos_ms;
    s_cur_playing_flag = is_playing;
}

void online_music_notify_stream_pos_ms(int pos_ms)
{
    s_cur_pos_ms = pos_ms;
}

bool online_music_is_session_active(void) { return s_session; }
int  online_music_get_play_pos(void)      { return s_play_idx; }

int online_music_copy_play_list(char names[][64], int max_n)
{
    int n = s_list_cnt < max_n ? s_list_cnt : max_n;
    for (int i = 0; i < n; i++) {
        char t[64];
        utf8_trunc(t, sizeof(t), s_list_songs[i].name);
        snprintf(names[i], 64, "%s", t);
    }
    return s_list_cnt;
}

bool online_music_take_play_job(om_play_job_t *out)
{
    if (!s_job_pending || !out) return false;
    portENTER_CRITICAL(&s_mux);
    memcpy(out, &s_pending_job, sizeof(*out));
    s_job_pending = false;
    portEXIT_CRITICAL(&s_mux);
    return true;
}

int online_music_list_count_for_audio(void)
{
    return s_list_cnt;
}

/* 根据歌曲索引获取对应 .lrc 路径（歌词在播前已拉取，或点击后即时拉取） */
void online_music_get_lrc_hint(int song_idx, char *path_out, size_t cap)
{
    if (!path_out || !cap) return;
    if (song_idx >= 0 && song_idx < s_list_cnt) {
        snprintf(path_out, cap, OM_LRC_DIR "/%s.lrc", s_list_songs[song_idx].id);
    } else {
        path_out[0] = '\0';
    }
}

/* P0：按歌曲 id 取歌词路径——播放期间切换列表后下标含义会变，id 永远正确 */
void online_music_get_lrc_hint_by_id(const char *song_id, char *path_out, size_t cap)
{
    if (!path_out || !cap) return;
    if (song_id && song_id[0]) {
        snprintf(path_out, cap, OM_LRC_DIR "/%s.lrc", song_id);
    } else {
        path_out[0] = '\0';
    }
}

/* ---------------- S3/S4 对外接口 ---------------- */

void online_music_open_daily(void)         { om_post(OM_MSG_DAILY, 0, NULL, NULL); }
void online_music_open_liked(void)         { om_post(OM_MSG_LIKED, 0, NULL, NULL); }
void online_music_open_history(void)       { om_post(OM_MSG_HISTORY, 0, NULL, NULL); }
void online_music_load_home(void)          { om_post(OM_MSG_HOME, 0, NULL, NULL); }
void online_music_open_artist(const char *name, const char *id)
{
    om_post(OM_MSG_ARTIST, 0, name ? name : "", id ? id : "");
}
void online_music_load_more(void) { om_post(OM_MSG_LOAD_MORE, 0, NULL, NULL); }
void online_music_add_search_history(const char *kw)
{
    if (kw && kw[0]) om_post(OM_MSG_HIST_ADD, 0, kw, NULL);
}
void online_music_clear_search_history(void) { om_post(OM_MSG_HIST_CLEAR, 0, NULL, NULL); }
void online_music_toggle_like_cur(void)      { om_post(OM_MSG_LIKE_TOGGLE, -1, NULL, NULL); }
void online_music_toggle_like(int idx)       { om_post(OM_MSG_LIKE_TOGGLE, idx, NULL, NULL); }
void online_music_cache_index(int idx)       { om_post(OM_MSG_CACHE_ONE, idx, NULL, NULL); }
void online_music_cache_current_list(void)   { om_post(OM_MSG_CACHE_ALL, 0, NULL, NULL); }
void online_music_retry_lrc(void)            { om_post(OM_MSG_RETRY_LRC, 0, NULL, NULL); }
void online_music_probe_net(void)            { om_post(OM_MSG_PROBE_NET, 0, NULL, NULL); }

void online_music_cover_path(const char *key, char *out, size_t cap)
{
    if (out && cap) cover_path(key, out, cap);
}
