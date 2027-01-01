#include "download_mgr.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_vfs_fat.h"
#include "psa/crypto.h"

#include "esp_attr.h"
#include "audio.h"
#include "net_common.h"
#include "sd_store.h"
#include "time_sync.h"
#include "wifi_mgr.h"

#define TAG "[DL]"
#define DL_TASK_STACK 10240
#define DL_INDEX_MAX 64
#define DL_TMP_NAME "download.tmp"
#define DL_INDEX_NAME "downloads.txt"
#define DL_INDEX_TMP "downloads.tmp"
#define DL_CHUNK 4096
#define DL_FREE_MARGIN (64u * 1024u)
/* W13：读超时分级——单次读最多等 3s；无数据累计 45s 判超时；连接失败重试 2 次 */
#define DL_READ_TIMEOUT_MS 3000
#define DL_IDLE_TIMEOUT_MS 45000
#define DL_CONNECT_RETRY 2
/* W13：测试用剩余空间上限文件（单位 KB，仅测试模拟空间不足） */
#define DL_TEST_LIMIT_FILE "dl_test_limit.txt"

typedef struct {
    char       id[24];
    uint8_t    type;
    char       filename[SD_STORE_NAME_LEN];
    uint32_t   size;
    char       sha256[65];
    char       version[24];
} dl_entry_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static download_snapshot_t s_ss;
static volatile bool s_busy = false;
static volatile bool s_cancel = false;
static bool s_cleanup_done = false;   /* W13：残留清理只做一次 */

static dl_entry_t *s_idx = NULL;
static int         s_idx_count = 0;
static bool        s_idx_loaded = false;

static void dl_set_state(dl_state_t st, int progress, const char *msg)
{
    taskENTER_CRITICAL(&s_mux);
    s_ss.state = st;
    s_ss.progress = progress;
    if (msg) snprintf(s_ss.message, sizeof(s_ss.message), "%s", msg);
    taskEXIT_CRITICAL(&s_mux);
}

static void dl_update_progress(uint64_t received, uint64_t total, int pct)
{
    taskENTER_CRITICAL(&s_mux);
    s_ss.received = received;
    s_ss.total = total;
    s_ss.progress = pct;
    taskEXIT_CRITICAL(&s_mux);
}

void download_mgr_init(void)
{
    psa_crypto_init();
    memset(&s_ss, 0, sizeof(s_ss));
    s_ss.state = DL_STATE_IDLE;
    s_ss.progress = 0;
    s_busy = false;
    s_cancel = false;
    s_cleanup_done = false;
    s_idx_count = 0;
    s_idx_loaded = false;
    if (!s_idx) {
        s_idx = (dl_entry_t *)heap_caps_calloc(DL_INDEX_MAX, sizeof(dl_entry_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_idx) s_idx = (dl_entry_t *)calloc(DL_INDEX_MAX, sizeof(dl_entry_t));
    }
}

bool download_mgr_is_busy(void)
{
    return s_busy;
}

void download_mgr_cancel(void)
{
    if (s_busy) s_cancel = true;
}

void download_mgr_get_snapshot(download_snapshot_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL(&s_mux);
    memcpy(out, &s_ss, sizeof(*out));
    taskEXIT_CRITICAL(&s_mux);
}

/* ---------------- 资源索引 ---------------- */

static bool idx_ensure_loaded(void)
{
    if (s_idx_loaded) return true;
    if (!s_idx) download_mgr_init();
    if (!s_idx || !sd_store_is_mounted()) return false;
    char path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, DL_INDEX_NAME, path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (fp) {
        char line[256];
        while (s_idx_count < DL_INDEX_MAX && fgets(line, sizeof(line), fp)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
            if (n == 0) continue;
            char *f[6];
            int k = 0;
            char *save = NULL;
            for (char *t = strtok_r(line, "\t", &save); t && k < 6; t = strtok_r(NULL, "\t", &save)) {
                f[k++] = t;
            }
            if (k < 6) continue;
            dl_entry_t *e = &s_idx[s_idx_count];
            memset(e, 0, sizeof(*e));
            snprintf(e->id, sizeof(e->id), "%.23s", f[0]);
            e->type = (uint8_t)atoi(f[1]);
            snprintf(e->filename, sizeof(e->filename), "%.47s", f[2]);
            e->size = (uint32_t)strtoul(f[3], NULL, 10);
            snprintf(e->sha256, sizeof(e->sha256), "%.64s", f[4]);
            snprintf(e->version, sizeof(e->version), "%.23s", f[5]);
            if (e->id[0] && e->filename[0] && e->type >= RES_TYPE_MUSIC && e->type <= RES_TYPE_PHOTO) {
                s_idx_count++;
            }
        }
        fclose(fp);
        printf("%s index loaded entries=%d\r\n", TAG, s_idx_count);
    }
    s_idx_loaded = true;
    return true;
}

static bool idx_find_locked(const char *id, int *pos)
{
    for (int i = 0; i < s_idx_count; i++) {
        if (strcmp(s_idx[i].id, id) == 0) {
            if (pos) *pos = i;
            return true;
        }
    }
    if (pos) *pos = -1;
    return false;
}

static bool idx_get(const char *id, dl_entry_t *out)
{
    if (!id || !out) return false;
    if (!idx_ensure_loaded()) return false;
    bool ok = false;
    taskENTER_CRITICAL(&s_mux);
    int pos = -1;
    if (idx_find_locked(id, &pos)) {
        *out = s_idx[pos];
        ok = true;
    }
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

static bool idx_filename_used(const char *fname, const char *except_id)
{
    bool used = false;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_idx_count; i++) {
        if (strcmp(s_idx[i].filename, fname) == 0 &&
            (!except_id || strcmp(s_idx[i].id, except_id) != 0)) {
            used = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return used;
}

static int idx_save(void)
{
    if (!sd_store_is_mounted() || !s_idx) return -1;
    sd_store_ensure_dir(SD_STORE_DIR_CONFIG);
    char path[SD_STORE_PATH_LEN], tmp[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, DL_INDEX_NAME, path, sizeof(path));
    sd_store_path(SD_STORE_DIR_CONFIG, DL_INDEX_TMP, tmp, sizeof(tmp));
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        printf("%s index save open failed\r\n", TAG);
        return -1;
    }
    int count = 0;
    taskENTER_CRITICAL(&s_mux);
    count = s_idx_count;
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < count; i++) {
        dl_entry_t e;
        taskENTER_CRITICAL(&s_mux);
        e = s_idx[i];
        taskEXIT_CRITICAL(&s_mux);
        fprintf(fp, "%s\t%u\t%s\t%lu\t%s\t%s\n", e.id, (unsigned)e.type,
                e.filename, (unsigned long)e.size, e.sha256, e.version);
    }
    fflush(fp);
    fclose(fp);
    remove(path);
    if (rename(tmp, path) != 0) {
        remove(tmp);
        printf("%s index save rename failed\r\n", TAG);
        return -1;
    }
    return 0;
}

static int idx_upsert(const dl_entry_t *e)
{
    if (!idx_ensure_loaded()) return -1;
    taskENTER_CRITICAL(&s_mux);
    int pos = -1;
    if (idx_find_locked(e->id, &pos)) {
        s_idx[pos] = *e;
    } else if (s_idx_count < DL_INDEX_MAX) {
        s_idx[s_idx_count++] = *e;
    } else {
        pos = -2;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (pos == -2) {
        printf("%s index full (%d)\r\n", TAG, DL_INDEX_MAX);
        return -1;
    }
    return idx_save();
}

bool download_mgr_is_downloaded(const char *id)
{
    if (!id || !id[0]) return false;
    dl_entry_t tmp;
    return idx_get(id, &tmp);
}

/* ---------------- 文件名与目录 ---------------- */

static const char *type_dir(res_type_t t)
{
    switch (t) {
        case RES_TYPE_MUSIC: return SD_STORE_DIR_MUSIC;
        case RES_TYPE_BOOK:  return SD_STORE_DIR_BOOKS;
        case RES_TYPE_PHOTO: return SD_STORE_DIR_PHOTOS;
        default: return NULL;
    }
}

static const char *type_default_ext(res_type_t t)
{
    switch (t) {
        case RES_TYPE_MUSIC: return ".mp3";
        case RES_TYPE_BOOK:  return ".txt";
        case RES_TYPE_PHOTO: return ".jpg";
        default: return "";
    }
}

static bool ext_allowed(res_type_t t, const char *ext)
{
    if (t == RES_TYPE_MUSIC) return strcasecmp(ext, ".mp3") == 0;
    if (t == RES_TYPE_BOOK) return strcasecmp(ext, ".txt") == 0;
    if (t == RES_TYPE_PHOTO) return strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0;
    return false;
}

/* 从 URL 路径末尾取扩展名（如 /media/a.mp3?x=1 → ".mp3"）；只接受本类型支持的扩展 */
static void url_ext(const char *url, res_type_t t, char *out, size_t cap)
{
    const char *p = strrchr(url, '/');
    p = p ? p + 1 : url;
    const char *q = strchr(p, '?');
    size_t len = q ? (size_t)(q - p) : strlen(p);
    const char *dot = NULL;
    for (size_t i = 0; i < len; i++) {
        if (p[i] == '.') dot = p + i;
    }
    if (dot) {
        size_t el = len - (size_t)(dot - p);
        if (el > 1 && el < cap) {
            char ext[8];
            snprintf(ext, sizeof(ext), "%.*s", (int)el, dot);
            if (ext_allowed(t, ext)) {
                snprintf(out, cap, "%s", ext);
                return;
            }
        }
    }
    snprintf(out, cap, "%s", type_default_ext(t));
}

static void sanitize_name(const char *name, char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)(name ? name : "");
    size_t o = 0;
    while (*p && o + 1 < cap) {
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7F) {
            p++;
            continue;
        }
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            if (o > 0 && out[o - 1] != '_') out[o++] = '_';
            p++;
            continue;
        }
        if (c >= 0x80) {
            int clen = 1;
            if ((c & 0xE0) == 0xC0) clen = 2;
            else if ((c & 0xF0) == 0xE0) clen = 3;
            else if ((c & 0xF8) == 0xF0) clen = 4;
            if (clen == 1 || o + (size_t)clen >= cap) break;
            memcpy(out + o, p, (size_t)clen);
            o += (size_t)clen;
            p += clen;
            continue;
        }
        out[o++] = (char)c;
        p++;
    }
    while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '.' || out[o - 1] == '_')) o--;
    out[o] = '\0';
    if (o == 0) snprintf(out, cap, "resource");
}

static void build_filename(const res_item_t *it, char *out, size_t cap)
{
    char ext[8];
    url_ext(it->url, it->type, ext, sizeof(ext));
    size_t el = strlen(ext);
    size_t base_cap = (cap > el + 1) ? (cap - el) : 1;
    if (base_cap > 40) base_cap = 40;
    char base[SD_STORE_NAME_LEN];
    sanitize_name(it->name, base, base_cap);
    /* 名字已带同扩展名则不重复追加 */
    size_t tl = strlen(base);
    if (tl > el && strcasecmp(base + tl - el, ext) == 0) {
        base[tl - el] = '\0';
        while (tl - el > 0 && (base[tl - el - 1] == ' ' || base[tl - el - 1] == '.' ||
                               base[tl - el - 1] == '_')) {
            base[tl - el - 1] = '\0';
            tl--;
        }
    }
    if (base[0] == '\0') snprintf(base, sizeof(base), "resource");
    int n = snprintf(out, cap, "%s%s", base, ext);
    if (n <= 0 || (size_t)n >= cap) {
        snprintf(out, cap, "%.20s%s", it->id, ext);
    }
}

static bool path_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* ---------------- SHA-256 ---------------- */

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

/* ---------------- W13：容量检查 ---------------- */

/* 读取测试用剩余空间上限（/config/dl_test_limit.txt，单位 KB，仅测试用） */
static bool dl_test_limit(uint32_t *kb_out)
{
    if (!kb_out || !sd_store_is_mounted()) return false;
    char path[SD_STORE_PATH_LEN];
    sd_store_path(SD_STORE_DIR_CONFIG, DL_TEST_LIMIT_FILE, path, sizeof(path));
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    char buf[32];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    if (n == 0) return false;
    long kb = strtol(buf, NULL, 10);
    if (kb <= 0) return false;
    *kb_out = (uint32_t)kb;
    return true;
}

/* W13：容量预检。同 ID 覆盖时旧文件空间可复用（avail = limit + 旧文件大小）。
 * 返回 false 时 out 为中文提示（含所需/可用）。 */
static bool dl_space_check(const res_item_t *item, const dl_entry_t *old,
                           char *out, size_t out_sz)
{
    uint64_t need = (uint64_t)item->size + DL_FREE_MARGIN;
    uint64_t total_b = 0, free_b = 0;
    if (esp_vfs_fat_info(SD_STORE_MOUNT_POINT, &total_b, &free_b) != ESP_OK) {
        snprintf(out, out_sz, "无法获取 SD 卡剩余空间");
        return false;
    }
    uint64_t limit_b = free_b;
    uint32_t test_kb = 0;
    if (dl_test_limit(&test_kb)) {
        /* 测试模拟：剩余空间上限压到 test_kb KB */
        uint64_t lim = (uint64_t)test_kb * 1024u;
        if (lim < limit_b) limit_b = lim;
    }
    uint64_t avail = limit_b;
    if (old && old->filename[0]) {
        char old_path[SD_STORE_PATH_LEN];
        const char *dir = type_dir((res_type_t)old->type);
        if (dir) {
            sd_store_path(dir, old->filename, old_path, sizeof(old_path));
            struct stat st;
            if (stat(old_path, &st) == 0) {
                avail += (uint64_t)st.st_size;   /* 覆盖同 ID：旧文件空间可复用 */
            }
        }
    }
    if (avail < need) {
        snprintf(out, out_sz,
                 "SD 卡剩余空间不足（需 %llu KB，剩余 %llu KB）",
                 (unsigned long long)(need / 1024u),
                 (unsigned long long)(avail / 1024u));
        printf("%s space check fail: need=%llu avail=%llu (free=%llu%s)\r\n", TAG,
               (unsigned long long)(need / 1024u),
               (unsigned long long)(avail / 1024u),
               (unsigned long long)(free_b / 1024u),
               test_kb ? ", test limit" : "");
        return false;
    }
    return true;
}

/* W13：剩余空间不足原因（供 UI 预检提示；空间足够返回 false） */
bool download_mgr_space_hint(const res_item_t *item, char *out, size_t cap)
{
    if (!item || !out || cap == 0) return false;
    dl_entry_t old;
    bool has_old = idx_get(item->id, &old);
    return dl_space_check(item, has_old ? &old : NULL, out, cap);
}

/* ---------------- W13：启动清理残留临时文件 ---------------- */

static void dl_cleanup_stale(void)
{
    if (s_cleanup_done) return;
    s_cleanup_done = true;
    if (!sd_store_is_mounted()) return;
    const char *tmp_names[] = { DL_TMP_NAME, DL_INDEX_TMP };
    for (int i = 0; i < 2; i++) {
        char path[SD_STORE_PATH_LEN];
        sd_store_path(SD_STORE_DIR_CONFIG, tmp_names[i], path, sizeof(path));
        struct stat st;
        if (stat(path, &st) == 0) {
            remove(path);
            printf("%s cleanup stale %s (%lld bytes)\r\n", TAG, tmp_names[i],
                   (long long)st.st_size);
        }
    }
}

/* ---------------- 下载任务 ---------------- */

static void dl_task(void *arg)
{
    res_item_t item = *(res_item_t *)arg;
    free(arg);
    char err[128] = "";
    char fname[SD_STORE_NAME_LEN] = "";
    char tmp_path[SD_STORE_PATH_LEN] = "";
    char final_path[SD_STORE_PATH_LEN] = "";
    char bak_path[SD_STORE_PATH_LEN] = "";
    const char *dir = type_dir(item.type);
    bool fp_open = false;
    bool tmp_created = false;
    bool bak_created = false;
    FILE *fp = NULL;
    esp_http_client_handle_t cli = NULL;
    char *ca = NULL;
    uint8_t *buf = NULL;
    bool sha_active = false;
    psa_hash_operation_t sha_op = psa_hash_operation_init();
    bool want_sha = (strlen(item.sha256) == 64);
    bool skipped = false;

    printf("%s start id=%s type=%s name=%s size=%lu\r\n", TAG, item.id,
           item.type_name, item.name, (unsigned long)item.size);
    snprintf(s_ss.active_id, sizeof(s_ss.active_id), "%s", item.id);
    snprintf(s_ss.active_name, sizeof(s_ss.active_name), "%s", item.name);
    s_ss.received = 0;
    s_ss.total = item.size;
    snprintf(s_ss.active_path, sizeof(s_ss.active_path), "%s", "");
    dl_set_state(DL_STATE_RUNNING, 0, "准备下载…");
    printf("%s state -> RUNNING id=%s\r\n", TAG, item.id);

    if (!dir || item.type == RES_TYPE_FIRMWARE || item.type == RES_TYPE_UNKNOWN) {
        snprintf(err, sizeof(err), "不支持下载该类型资源");
        goto fail;
    }
    if (strncmp(item.url, "https://", 8) != 0) {
        snprintf(err, sizeof(err), "资源地址必须为 https");
        goto fail;
    }
    if (!net_require_online(err, sizeof(err))) {
        goto fail;
    }
    if (!sd_store_is_mounted()) {
        snprintf(err, sizeof(err), "SD 卡未挂载，无法下载");
        goto fail;
    }
    if (!net_time_ready(5000, err, sizeof(err))) {
        goto fail;
    }
    dl_cleanup_stale();

    /* 先暂停播放再下载 */
    static EXT_RAM_BSS_ATTR audio_snapshot_t s_dl_snap;   /* 放 PSRAM，避免局部 10KB 压栈 */
    audio_get_snapshot(&s_dl_snap);
    if (s_dl_snap.state == AUDIO_STATE_PLAYING) {
        audio_send_cmd(AUDIO_CMD_PAUSE);
        printf("%s pause audio\r\n", TAG);
        for (int i = 0; i < 10; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            audio_get_snapshot(&s_dl_snap);
            if (s_dl_snap.state != AUDIO_STATE_PLAYING) break;
        }
    }

    if (sd_store_ensure_dir(dir) != ESP_OK) {
        snprintf(err, sizeof(err), "无法创建资源目录");
        goto fail;
    }
    sd_store_path(SD_STORE_DIR_CONFIG, DL_TMP_NAME, tmp_path, sizeof(tmp_path));
    sd_store_ensure_dir(SD_STORE_DIR_CONFIG);

    dl_entry_t old;
    bool has_old = idx_get(item.id, &old);
    if (has_old && old.filename[0]) {
        snprintf(fname, sizeof(fname), "%s", old.filename);
    } else {
        build_filename(&item, fname, sizeof(fname));
        char candidate[SD_STORE_NAME_LEN];
        snprintf(candidate, sizeof(candidate), "%s", fname);
        char p[SD_STORE_PATH_LEN];
        sd_store_path(dir, candidate, p, sizeof(p));
        int suffix = 0;
        while (idx_filename_used(candidate, item.id) || path_exists(p)) {
            suffix++;
            if (suffix == 1) {
                snprintf(candidate, sizeof(candidate), "%.32s_%.10s%s", fname, item.id,
                         strrchr(fname, '.') ? strrchr(fname, '.') : "");
            } else {
                snprintf(candidate, sizeof(candidate), "%.30s_%.8s%d%s", fname, item.id, suffix,
                         strrchr(fname, '.') ? strrchr(fname, '.') : "");
            }
            sd_store_path(dir, candidate, p, sizeof(p));
            if (suffix > 20) {
                snprintf(err, sizeof(err), "无法生成可用文件名");
                goto fail;
            }
        }
        snprintf(fname, sizeof(fname), "%s", candidate);
    }
    sd_store_path(dir, fname, final_path, sizeof(final_path));

    /* 重复资源：同 ID 已有记录且文件大小/哈希一致则跳过下载 */
    if (has_old) {
        struct stat st;
        bool file_ok = (stat(final_path, &st) == 0) && (uint64_t)st.st_size == (uint64_t)item.size;
        bool meta_ok = (old.size == item.size) &&
                       (item.sha256[0] == '\0' || strcasecmp(old.sha256, item.sha256) == 0);
        if (file_ok && meta_ok) {
            printf("%s skip duplicate id=%s path=%s\r\n", TAG, item.id, final_path);
            skipped = true;
            snprintf(s_ss.active_path, sizeof(s_ss.active_path), "%s", final_path);
            dl_set_state(DL_STATE_DONE, 100, "已下载（跳过重复下载）");
            s_ss.received = item.size;
            s_ss.total = item.size;
            s_ss.serial++;
            s_busy = false;
            vTaskDelete(NULL);
            return;
        }
    }

    /* W13：容量检查（覆盖同 ID 时旧文件空间可复用；含测试限制文件） */
    if (!dl_space_check(&item, has_old ? &old : NULL, err, sizeof(err))) {
        goto fail;
    }

    esp_http_client_config_t cfg = {0};
    cfg.url = item.url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = DL_READ_TIMEOUT_MS;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 1024;
    net_http_config_with_ca(&cfg, &ca);
    cli = esp_http_client_init(&cfg);
    if (!cli) {
        snprintf(err, sizeof(err), "HTTP 客户端创建失败");
        goto fail;
    }
    esp_err_t er = esp_http_client_open(cli, 0);
    int connect_attempts = 1;
    while (er != ESP_OK && connect_attempts <= DL_CONNECT_RETRY && !s_cancel) {
        printf("%s connect retry %d/%d: %s\r\n", TAG, connect_attempts,
               DL_CONNECT_RETRY, esp_err_to_name(er));
        vTaskDelay(pdMS_TO_TICKS(1000));
        er = esp_http_client_open(cli, 0);
        connect_attempts++;
    }
    if (er != ESP_OK) {
        snprintf(err, sizeof(err), "下载连接失败：%s", esp_err_to_name(er));
        goto fail;
    }
    int64_t clen = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        snprintf(err, sizeof(err), "资源服务器返回 HTTP %d", status);
        goto fail;
    }
    if (clen > 0 && item.size > 0 && (uint64_t)clen != (uint64_t)item.size) {
        snprintf(err, sizeof(err), "资源大小不符（服务器 %lld / 清单 %lu）",
                 (long long)clen, (unsigned long)item.size);
        goto fail;
    }

    fp = fopen(tmp_path, "wb");
    if (!fp) {
        snprintf(err, sizeof(err), "无法创建临时文件");
        goto fail;
    }
    fp_open = true;
    tmp_created = true;

    buf = (uint8_t *)heap_caps_malloc(DL_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)malloc(DL_CHUNK);
    if (!buf) {
        snprintf(err, sizeof(err), "内存不足");
        goto fail;
    }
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
    int last_log_pct = -1;
    uint32_t idle_ms = 0;            /* W13：无数据累计时长（取消快速生效） */
    uint64_t last_space_check = 0;   /* W13：每 1MB 复查一次剩余空间 */
    for (;;) {
        if (s_cancel) {
            snprintf(err, sizeof(err), "已取消下载");
            goto fail;
        }
        int r = esp_http_client_read(cli, (char *)buf, DL_CHUNK);
        if (r == -ESP_ERR_HTTP_EAGAIN) {
            /* 单次读超时：取消优先；无数据累计超 DL_IDLE_TIMEOUT_MS 才判超时 */
            if (s_cancel) {
                snprintf(err, sizeof(err), "已取消下载");
                goto fail;
            }
            idle_ms += DL_READ_TIMEOUT_MS;
            if (idle_ms >= DL_IDLE_TIMEOUT_MS) {
                snprintf(err, sizeof(err), "下载超时（%d 秒无数据）", DL_IDLE_TIMEOUT_MS / 1000);
                goto fail;
            }
            printf("%s read timeout, idle %lu ms\r\n", TAG, (unsigned long)idle_ms);
            continue;
        }
        if (r < 0) {
            if (r == -ESP_ERR_TIMEOUT && esp_http_client_is_complete_data_received(cli)) {
                break;   /* 数据已收完，仅超时收尾 */
            }
            snprintf(err, sizeof(err), "下载中断：%s", esp_err_to_name((esp_err_t)r));
            goto fail;
        }
        idle_ms = 0;
        if (r == 0) {
            /* 读不到更多数据：区分正常结束与中途截断 */
            if (esp_http_client_is_complete_data_received(cli)) break;
            snprintf(err, sizeof(err), "下载中断：连接提前关闭");
            goto fail;
        }
        if (fwrite(buf, 1, (size_t)r, fp) != (size_t)r) {
            snprintf(err, sizeof(err), "写入 SD 卡失败（空间不足或介质错误）");
            goto fail;
        }
        if (want_sha && psa_hash_update(&sha_op, buf, (size_t)r) != PSA_SUCCESS) {
            snprintf(err, sizeof(err), "SHA-256 计算失败");
            goto fail;
        }
        total += (uint64_t)r;
        /* W13：循环复查剩余空间（每 1MB），防止实际长度大于清单导致写爆 */
        if (item.size > 0 && total - last_space_check >= 1024u * 1024u) {
            last_space_check = total;
            uint64_t tb = 0, fb = 0;
            if (esp_vfs_fat_info(SD_STORE_MOUNT_POINT, &tb, &fb) == ESP_OK) {
                uint64_t limit = fb;
                uint32_t test_kb = 0;
                if (dl_test_limit(&test_kb) && (uint64_t)test_kb * 1024u < limit) {
                    limit = (uint64_t)test_kb * 1024u;
                }
                uint64_t remain = (uint64_t)item.size - total;
                if (limit < remain + DL_FREE_MARGIN) {
                    snprintf(err, sizeof(err),
                             "SD 卡剩余空间不足（已下载 %llu KB，剩余 %llu KB）",
                             (unsigned long long)(total / 1024u),
                             (unsigned long long)(limit / 1024u));
                    goto fail;
                }
            }
        }
        int pct = -1;
        if (item.size > 0) pct = (int)(total * 100ULL / (uint64_t)item.size);
        else if (clen > 0) pct = (int)(total * 100ULL / (uint64_t)clen);
        if (pct > 100) pct = 100;
        if (pct != last_pct) {
            last_pct = pct;
            dl_update_progress(total, item.size ? item.size : (uint64_t)(clen > 0 ? clen : 0),
                               pct < 0 ? -1 : pct);
        }
        if (pct >= 0 && pct / 10 != last_log_pct) {
            last_log_pct = pct / 10;
            printf("%s progress id=%s %d%% (%llu/%lu)\r\n", TAG, item.id, pct,
                   (unsigned long long)total, (unsigned long)item.size);
        }
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    cli = NULL;
    if (fflush(fp) != 0) {
        snprintf(err, sizeof(err), "刷新文件失败");
        goto fail;
    }
    fclose(fp);
    fp = NULL;
    fp_open = false;

    dl_set_state(DL_STATE_VERIFY, 95, "校验文件…");
    printf("%s state -> VERIFY id=%s total=%llu\r\n", TAG, item.id,
           (unsigned long long)total);
    if (item.size > 0 && total != (uint64_t)item.size) {
        snprintf(err, sizeof(err), "文件大小不符（下载 %llu / 清单 %lu）",
                 (unsigned long long)total, (unsigned long)item.size);
        goto fail;
    }
    if (want_sha) {
        uint8_t digest[32];
        char hex[65];
        size_t dlen = 0;
        psa_status_t ps = psa_hash_finish(&sha_op, digest, sizeof(digest), &dlen);
        sha_active = false;
        if (ps != PSA_SUCCESS || dlen != 32) {
            snprintf(err, sizeof(err), "SHA-256 计算失败");
            goto fail;
        }
        bytes_to_hex(digest, 32, hex, sizeof(hex));
        if (strcasecmp(hex, item.sha256) != 0) {
            snprintf(err, sizeof(err), "SHA-256 校验失败");
            goto fail;
        }
        printf("%s sha256 ok id=%s\r\n", TAG, item.id);
    }
    /* W13：旧文件先改名 .bak 保护，rename 成功后再删除；失败回滚 */
    if (path_exists(final_path)) {
        snprintf(bak_path, sizeof(bak_path), "%s.bak", final_path);
        if (rename(final_path, bak_path) == 0) {
            bak_created = true;
        } else {
            remove(final_path);
        }
    }
    if (rename(tmp_path, final_path) != 0) {
        snprintf(err, sizeof(err), "保存文件失败");
        if (bak_created) {
            remove(final_path);
            rename(bak_path, final_path);
            bak_created = false;
        }
        goto fail;
    }
    tmp_created = false;
    if (bak_created) {
        remove(bak_path);
        bak_created = false;
        printf("%s old file backup removed id=%s\r\n", TAG, item.id);
    }

    dl_entry_t ne;
    memset(&ne, 0, sizeof(ne));
    snprintf(ne.id, sizeof(ne.id), "%s", item.id);
    ne.type = (uint8_t)item.type;
    snprintf(ne.filename, sizeof(ne.filename), "%s", fname);
    ne.size = item.size;
    snprintf(ne.sha256, sizeof(ne.sha256), "%s", item.sha256);
    snprintf(ne.version, sizeof(ne.version), "%s", item.version);
    if (idx_upsert(&ne) != 0) {
        printf("%s warn: index update failed id=%s\r\n", TAG, item.id);
    }
    taskENTER_CRITICAL(&s_mux);
    snprintf(s_ss.active_path, sizeof(s_ss.active_path), "%s", final_path);
    s_ss.received = total;
    s_ss.total = total;
    s_ss.state = DL_STATE_DONE;
    s_ss.progress = 100;
    snprintf(s_ss.message, sizeof(s_ss.message), "下载完成");
    s_ss.serial++;
    taskEXIT_CRITICAL(&s_mux);
    printf("%s state -> DONE id=%s\r\n", TAG, item.id);
    printf("%s done id=%s type=%s path=%s size=%llu sha256=%s\r\n", TAG, item.id,
           item.type_name, final_path, (unsigned long long)total,
           want_sha ? "ok" : "skipped");
    if (item.type == RES_TYPE_MUSIC) {
        audio_send_cmd(AUDIO_CMD_RESCAN);
        printf("%s audio rescan requested\r\n", TAG);
        /* 等音频任务完成 SD 重挂/重扫再释放 busy，避免下一次点击与卸载重挂并发 */
        vTaskDelay(pdMS_TO_TICKS(600));
    }
    s_busy = false;
    vTaskDelete(NULL);
    return;

fail:
    if (sha_active) psa_hash_abort(&sha_op);
    if (cli) {
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
    }
    if (fp_open && fp) fclose(fp);
    /* W13：失败/取消一律清理临时文件；.bak 回滚保护旧文件 */
    if (tmp_created) remove(tmp_path);
    if (bak_created) {
        remove(final_path);
        rename(bak_path, final_path);
        printf("%s rollback old file id=%s\r\n", TAG, item.id);
    }
    if (buf) free(buf);
    if (ca) free(ca);
    if (s_cancel) {
        dl_set_state(DL_STATE_CANCELLED, -1, "已取消下载");
        printf("%s state -> CANCELLED id=%s\r\n", TAG, item.id);
    } else {
        dl_set_state(DL_STATE_FAILED, -1, err);
        printf("%s state -> FAILED id=%s\r\n", TAG, item.id);
    }
    printf("%s FAIL id=%s: %s\r\n", TAG, item.id, err);
    s_ss.serial++;
    s_busy = false;
    vTaskDelete(NULL);
    (void)skipped;
}

bool download_mgr_start(const res_item_t *item)
{
    if (!item || s_busy || !item->id[0]) return false;
    if (item->type == RES_TYPE_FIRMWARE || item->type == RES_TYPE_UNKNOWN) return false;
    dl_cleanup_stale();   /* W13：首次下载前清理残留临时文件 */
    res_item_t *arg = (res_item_t *)malloc(sizeof(res_item_t));
    if (!arg) return false;
    *arg = *item;
    s_busy = true;
    s_cancel = false;
    snprintf(s_ss.active_id, sizeof(s_ss.active_id), "%s", item->id);
    snprintf(s_ss.active_name, sizeof(s_ss.active_name), "%s", item->name);
    s_ss.received = 0;
    s_ss.total = item->size;
    s_ss.progress = 0;
    snprintf(s_ss.active_path, sizeof(s_ss.active_path), "%s", "");
    s_ss.state = DL_STATE_RUNNING;
    snprintf(s_ss.message, sizeof(s_ss.message), "准备下载…");
    s_ss.serial++;
    if (xTaskCreate(dl_task, "dl_task", DL_TASK_STACK, arg, 4, NULL) != pdPASS) {
        free(arg);
        s_busy = false;
        s_ss.state = DL_STATE_FAILED;
        s_ss.progress = -1;
        snprintf(s_ss.message, sizeof(s_ss.message), "下载任务创建失败");
        s_ss.serial++;
        return false;
    }
    return true;
}