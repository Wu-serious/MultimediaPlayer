#include "audio.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "bsp/esp32_s31_korvo.h"   /* 已包含 bsp/audio.h / bsp/sdcard.h */
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "sd_store.h"
#include "wav.h"
#include "gmf_backend.h"
#include "bt_ctrl.h"
#include "online_music.h"

/* =========================================================================
   W05/W06 内联模块：MP3 帧索引 + NVS 进度存储
   （并入 audio.c 以避免改动 CMakeLists.txt 触发组件管理器联网重配置）
   ========================================================================= */

#define MP3_INDEX_MAX_FRAMES 60000   /* 约 26 分钟 128kbps，内存 ~240 KB（PSRAM） */
#define PROGRESS_SETTINGS_VER 1
#define NVS_NAMESPACE "player"

typedef struct {
    uint32_t *offs;
    int       count;
    float     frame_dur;
    uint32_t  file_size;
    int       sample_rate;
    int       bitrate_kbps;
} mp3_index_t;

static const int s_br_v1l3[16] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
};
static const int s_br_v2l3[16] = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
};
static const int s_sr_v1[4] = {44100, 48000, 32000, 0};
static const int s_sr_v2[4] = {22050, 24000, 16000, 0};
static const int s_sr_v25[4] = {11025, 12000, 8000, 0};

static bool mp3_parse_frame(const uint8_t h[4], int *frame_len, float *frame_dur,
                            int *sample_rate, int *bitrate_kbps)
{
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) {
        return false;
    }
    int ver = (h[1] >> 3) & 0x03;
    int layer = (h[1] >> 1) & 0x03;
    int bri = (h[2] >> 4) & 0x0F;
    int sri = (h[2] >> 2) & 0x03;
    int pad = (h[2] >> 1) & 0x01;
    if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) {
        return false;
    }
    int sr = (ver == 3) ? s_sr_v1[sri] : (ver == 2 ? s_sr_v2[sri] : s_sr_v25[sri]);
    int br = (ver == 3) ? s_br_v1l3[bri] : s_br_v2l3[bri];
    if (sr == 0 || br == 0) {
        return false;
    }
    int spf = (ver == 3) ? 1152 : 576;
    int len = ((ver == 3 ? 144 : 72) * br * 1000) / sr + pad;
    if (len < 4) {
        return false;
    }
    *frame_len = len;
    *frame_dur = (float)spf / (float)sr;
    *sample_rate = sr;
    *bitrate_kbps = br;
    return true;
}

#define MP3_SCAN_BUF 32768  /* 32KB 顺序块扫描：替代逐帧 fseek+fread(4) */

static bool mp3_index_grow(uint32_t **offs, int *cap, int need)
{
    if (need <= *cap) {
        return true;
    }
    int ncap = *cap ? (*cap * 2) : 1024;
    while (ncap < need) {
        ncap *= 2;
    }
    if (ncap > MP3_INDEX_MAX_FRAMES) {
        ncap = MP3_INDEX_MAX_FRAMES;
    }
    if (need > ncap) {
        return false;
    }
    uint32_t *no = (uint32_t *)heap_caps_realloc(*offs, (size_t)ncap * sizeof(uint32_t),
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!no) {
        return false;
    }
    *offs = no;
    *cap = ncap;
    return true;
}

static bool mp3_index_build(const char *path, mp3_index_t *idx)
{
    if (!path || !idx) {
        return false;
    }
    memset(idx, 0, sizeof(*idx));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    long fsize = 0;
    if (fseek(fp, 0, SEEK_END) != 0 || (fsize = ftell(fp)) <= 0) {
        fclose(fp);
        return false;
    }
    idx->file_size = (uint32_t)fsize;

    uint8_t id3[10] = {0};
    if (fseek(fp, 0, SEEK_SET) != 0 || fread(id3, 1, sizeof(id3), fp) != sizeof(id3)) {
        fclose(fp);
        return false;
    }
    long start = 0;
    if (id3[0] == 'I' && id3[1] == 'D' && id3[2] == '3') {
        start = 10 + ((id3[6] & 0x7F) << 21) + ((id3[7] & 0x7F) << 14)
                  + ((id3[8] & 0x7F) << 7) + (id3[9] & 0x7F);
        if (start >= fsize) {
            fclose(fp);
            return false;
        }
    }

    uint8_t *buf = (uint8_t *)heap_caps_malloc(MP3_SCAN_BUF,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = (uint8_t *)malloc(MP3_SCAN_BUF);
    }
    if (!buf) {
        fclose(fp);
        return false;
    }

    uint32_t *offs = NULL;
    int cap = 0, count = 0;
    float dur = 0.0f;
    int sr = 0, br = 0;
    long pos = start;
    long buf_off = start;
    int buf_len = 0;
    bool eof = false;

    if (fseek(fp, start, SEEK_SET) != 0) {
        free(buf);
        fclose(fp);
        return false;
    }
    buf_len = (int)fread(buf, 1, MP3_SCAN_BUF, fp);
    if (buf_len < 4) {
        free(buf);
        fclose(fp);
        return false;
    }
    if (buf_len < MP3_SCAN_BUF) {
        eof = true;
    }

    while (pos + 4 <= fsize && count < MP3_INDEX_MAX_FRAMES) {
        /* 保持至少 2KB 前瞻（大于单帧最大长度 ~1441B），帧跨块边界时无需回退 fseek */
        if (!eof && (buf_off + buf_len - pos) < 2048) {
            long consumed = pos - buf_off;
            if (consumed > 0) {
                if (consumed < buf_len) {
                    memmove(buf, buf + consumed, (size_t)(buf_len - consumed));
                    buf_off = pos;
                    buf_len -= (int)consumed;
                } else {
                    buf_off = pos;
                    buf_len = 0;
                }
            }
            int n = (int)fread(buf + buf_len, 1, (size_t)(MP3_SCAN_BUF - buf_len), fp);
            buf_len += n;
            if (n <= 0) {
                eof = true;
            }
        }
        if (pos < buf_off || pos + 4 > buf_off + buf_len) {
            if (pos > buf_off + buf_len && !eof) {
                /* 理论不走到；防御：跳转后重填 */
                if (fseek(fp, pos, SEEK_SET) != 0) {
                    break;
                }
                buf_off = pos;
                buf_len = (int)fread(buf, 1, MP3_SCAN_BUF, fp);
                if (buf_len < 4) {
                    break;
                }
                if (buf_len < MP3_SCAN_BUF) {
                    eof = true;
                }
                continue;
            }
            break;
        }
        const uint8_t *h = buf + (pos - buf_off);
        int flen = 0;
        float fdur = 0.0f;
        int fsr = 0, fbr = 0;
        if (!mp3_parse_frame(h, &flen, &fdur, &fsr, &fbr)) {
            pos++;
            continue;
        }
        if (count == 0) {
            sr = fsr;
            br = fbr;
            dur = fdur;
        }
        if (!mp3_index_grow(&offs, &cap, count + 1)) {
            break;
        }
        offs[count++] = (uint32_t)pos;
        pos += flen;
        /* W07：按需建索引时定期让出 CPU/SD 总线，避免饿死蓝牙供流任务 */
        if ((count & 0xFF) == 0) {
            vTaskDelay(1);
        }
    }
    free(buf);
    fclose(fp);
    if (count == 0) {
        free(offs);
        return false;
    }
    idx->offs = offs;
    idx->count = count;
    idx->frame_dur = dur;
    idx->sample_rate = sr;
    idx->bitrate_kbps = br;
    return true;
}

static void mp3_index_free(mp3_index_t *idx)
{
    if (!idx) return;
    free(idx->offs);
    memset(idx, 0, sizeof(*idx));
}

static uint32_t mp3_index_time_to_byte(const mp3_index_t *idx, int sec)
{
    if (!idx || !idx->offs || idx->count <= 0 || sec <= 0) {
        return 0;
    }
    int frame = (int)((float)sec / idx->frame_dur);
    if (frame >= idx->count) {
        return idx->offs[idx->count - 1];
    }
    return idx->offs[frame];
}

static int mp3_index_duration_sec(const mp3_index_t *idx)
{
    if (!idx || idx->count <= 0) {
        return 0;
    }
    return (int)((float)idx->count * idx->frame_dur);
}

/* W07：轻量时长估算（毫秒级，仅读文件头 64KB），避免首播同步全文件建索引造成数秒卡顿。
   优先读首帧内 Xing/Info 头的精确帧数；无 VBR 头时按首帧码率 CBR 估算。 */
static int mp3_fast_duration_sec(const char *path)
{
    if (!path) {
        return 0;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return 0;
    }
    long fsize = 0;
    if (fseek(fp, 0, SEEK_END) != 0 || (fsize = ftell(fp)) <= 0) {
        fclose(fp);
        return 0;
    }
    uint8_t id3[10] = {0};
    long start = 0;
    if (fseek(fp, 0, SEEK_SET) == 0 && fread(id3, 1, sizeof(id3), fp) == sizeof(id3)) {
        if (id3[0] == 'I' && id3[1] == 'D' && id3[2] == '3') {
            start = 10 + ((id3[6] & 0x7F) << 21) + ((id3[7] & 0x7F) << 14)
                      + ((id3[8] & 0x7F) << 7) + (id3[9] & 0x7F);
        }
    }
    const size_t BUF_SZ = 65536;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(BUF_SZ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        buf = (uint8_t *)malloc(BUF_SZ);
    }
    if (!buf) {
        fclose(fp);
        return 0;
    }
    long avail = fsize - start;
    if (avail <= 4) {
        free(buf);
        fclose(fp);
        return 0;
    }
    size_t rd_sz = (avail < (long)BUF_SZ) ? (size_t)avail : BUF_SZ;
    if (fseek(fp, start, SEEK_SET) != 0) {
        free(buf);
        fclose(fp);
        return 0;
    }
    rd_sz = fread(buf, 1, rd_sz, fp);
    fclose(fp);

    int dur = 0;
    for (size_t i = 0; i + 4 < rd_sz; i++) {
        int flen = 0, sr = 0, br = 0;
        float fdur = 0.0f;
        if (!mp3_parse_frame(buf + i, &flen, &fdur, &sr, &br)) {
            continue;
        }
        /* 在帧头后 64 字节内查找 Xing/Info 标签 */
        size_t lim = (i + 64 < rd_sz) ? i + 64 : rd_sz - 4;
        bool found_vbr = false;
        for (size_t j = i + 4; j < lim; j++) {
            if (memcmp(buf + j, "Xing", 4) == 0 || memcmp(buf + j, "Info", 4) == 0) {
                if (j + 12 <= rd_sz) {
                    uint32_t flags = ((uint32_t)buf[j + 4] << 24) | ((uint32_t)buf[j + 5] << 16)
                                   | ((uint32_t)buf[j + 6] << 8) | (uint32_t)buf[j + 7];
                    if (flags & 0x01) {
                        uint32_t frames = ((uint32_t)buf[j + 8] << 24) | ((uint32_t)buf[j + 9] << 16)
                                        | ((uint32_t)buf[j + 10] << 8) | (uint32_t)buf[j + 11];
                        if (frames > 0) {
                            dur = (int)((float)frames * fdur);
                            found_vbr = true;
                        }
                    }
                }
                break;
            }
        }
        if (!found_vbr && br > 0) {
            long audio_bytes = fsize - (start + (long)i);
            dur = (int)((double)audio_bytes * 8.0 / ((double)br * 1000.0));
        }
        break;
    }
    free(buf);
    return dur;
}

/* ---- NVS 进度存储 ---- */
static bool s_nvs_ready = false;

static esp_err_t progress_store_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        printf("[NVS] erase & reinit\r\n");
        ret = nvs_flash_erase();
        if (ret == ESP_OK) {
            ret = nvs_flash_init();
        }
    }
    if (ret != ESP_OK) {
        printf("[NVS] init failed: %s\r\n", esp_err_to_name(ret));
        return ret;
    }
    s_nvs_ready = true;
    return ESP_OK;
}

static esp_err_t progress_save(const char *name, int pos_sec, int volume)
{
    if (!s_nvs_ready || !name) {
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t h = 0;
    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h);
    if (ret != ESP_OK) {
        return ret;
    }
    do {
        ret = nvs_set_u32(h, "ver", PROGRESS_SETTINGS_VER);
        if (ret != ESP_OK) break;
        ret = nvs_set_str(h, "name", name);
        if (ret != ESP_OK) break;
        ret = nvs_set_u32(h, "pos", (uint32_t)(pos_sec > 0 ? pos_sec : 0));
        if (ret != ESP_OK) break;
        ret = nvs_set_i32(h, "vol", volume);
        if (ret != ESP_OK) break;
        ret = nvs_commit(h);
    } while (0);
    nvs_close(h);
    return ret;
}

static bool progress_load(char *out_name, int out_name_sz, int *out_pos_sec, int *out_volume)
{
    if (!s_nvs_ready || !out_name || out_name_sz <= 0) {
        return false;
    }
    nvs_handle_t h = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint32_t ver = 0;
    bool ok = false;
    if (nvs_get_u32(h, "ver", &ver) == ESP_OK && ver == PROGRESS_SETTINGS_VER) {
        size_t len = (size_t)out_name_sz;
        uint32_t pos = 0;
        int32_t vol = 55;
        if (nvs_get_str(h, "name", out_name, &len) == ESP_OK
            && nvs_get_u32(h, "pos", &pos) == ESP_OK) {
            if (nvs_get_i32(h, "vol", &vol) != ESP_OK) {
                vol = 55;
            }
            if (out_pos_sec) *out_pos_sec = (int)pos;
            if (out_volume) *out_volume = (int)vol;
            ok = true;
        }
    } else {
        printf("[NVS] version mismatch (ver=%lu, expect=%d), ignore old settings\r\n",
               (unsigned long)ver, PROGRESS_SETTINGS_VER);
    }
    nvs_close(h);
    return ok;
}

static void progress_clear(void)
{
    if (!s_nvs_ready) {
        return;
    }
    nvs_handle_t h = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_erase_key(h, "name");
    nvs_erase_key(h, "pos");
    nvs_commit(h);
    nvs_close(h);
}

/* ========================================================================= */

/* W04：audio_engine —— 保留 W03 的命令队列/状态机/快照/UI 接口，
   底层播放交给 gmf_backend（GMF 管线统一解码 MP3/WAV -> ES8389）。
   W05：章节模型 + MP3 帧索引定位 + 首尾/末章边界。
   W06：NVS 进度保存/续播 + 睡眠定时。 */

/* W07：AUDIO_PRIV_BT_* 已定义于 audio.h 的 audio_cmd_t */

#define VOL_DEFAULT      55        /* 0~100，与出厂示例一致 */
#define VOL_STEP         10
#define QUEUE_LEN        16
#define EVT_QUEUE_LEN    8
#define AUDIO_TASK_STACK 6144
#define STAT_INTERVAL_MS 5000      /* 每 5 秒打印一次 STAT（含最小空闲堆） */
#define POLL_TICK_MS     50        /* 主循环轮询间隔，兼顾命令响应与堆采样 */
#define SAVE_INTERVAL_MS 5000      /* W06：进度保存周期（异常断电丢失 ≤ 此值） */
#define SEEK_DEFAULT_SEC 10        /* 快进/快退默认步长 */
#define SLEEP_DEFAULT_MIN 2        /* 睡眠定时默认分钟 */

typedef struct {
    uint8_t cmd;
    int16_t arg;
} audio_msg_t;

typedef struct {
    gmf_evt_t evt;
    int       track;
} audio_evt_msg_t;

/* 共享状态：音频任务写、UI 读，用临界区保护 */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static audio_snapshot_t s_snap = {
    .scanning    = true,
    .mount_ok    = false,
    .generation  = 0,
    .track_count = 0,
    .current     = -1,
    .state       = AUDIO_STATE_STOPPED,
    .volume      = VOL_DEFAULT,
    .message     = "booting",
};

/* 大快照临时缓冲（10KB 级）：放 PSRAM，避免在 6KB audio_task 栈上开 audio_snapshot_t 局部变量 */
static EXT_RAM_BSS_ATTR audio_snapshot_t s_tmp_snap;
static QueueHandle_t s_cmd_q = NULL;
static QueueHandle_t s_evt_q = NULL;
static esp_codec_dev_handle_t s_spk = NULL;

/* 扫描结果暂存（仅音频任务访问） */
static sd_file_t s_files[SD_STORE_MAX_FILES];
static int       s_track = -1;     /* 当前曲目下标 */
static bool      s_online_mode = false;   /* W14：当前列表/播放是否处于在线会话 */
static int       s_local_count_cache = 0; /* 本地 s_files 有效数量（供退出在线恢复快照） */
static char      s_om_cur_id[20] = "";
static bool      s_om_cur_cached = false;
static bool      s_om_is_http = false;    /* 当前在线曲目是否走 HTTP 流（区别于本地缓存） */

/* W05：章节归属表（下标对应 s_files[]） */
static char s_book[AUDIO_MAX_TRACKS][AUDIO_BOOK_NAME_MAX];
static int  s_ch_no[AUDIO_MAX_TRACKS];     /* 书内章序（1 起） */
static int  s_ch_cnt[AUDIO_MAX_TRACKS];    /* 所在书章节总数 */

/* W05/W06：每首 MP3 的帧索引缓存（切歌/定位复用，避免每次点击重建）。
   按需分配，只存实际帧数（扩容倍增），典型 4 分钟歌曲约 30KB PSRAM。 */
static mp3_index_t s_idx_cache[AUDIO_MAX_TRACKS];
static bool        s_idx_ready[AUDIO_MAX_TRACKS];

/* 释放全部缓存（仅音频任务调用；扫描/重扫前执行） */
static void idx_cache_clear(void)
{
    for (int i = 0; i < AUDIO_MAX_TRACKS; i++) {
        if (s_idx_ready[i]) {
            mp3_index_free(&s_idx_cache[i]);
            s_idx_ready[i] = false;
        }
    }
}

/* W05/W06：播放位置软件计时（GMF 运行时不更新 io->attr.pos） */
static int            s_pos_base_ms = 0;    /* 起播/恢复/冻结时的起点毫秒 */
static TickType_t     s_pos_anchor_tick = 0;/* 起点时刻 */
static TickType_t     s_last_save_tick = 0; /* 上次进度保存时刻 */

/* W06：睡眠定时截止 tick（0=未设） */
static TickType_t     s_sleep_deadline = 0;
static int            s_repeat_mode = 0;     /* 0=连续播放(列表循环)，1=单曲循环 */

/* W06：开机恢复书签（rescan 后从 NVS 读取） */
static int            s_resume_idx = -1;
static int            s_resume_pos = 0;

/* ---------------------------------------------------------------- 快照工具 */

bool audio_wifi_stream_active(void)
{
    bool online, playing;
    portENTER_CRITICAL(&s_lock);
    online = s_online_mode;
    playing = (s_snap.state == AUDIO_STATE_PLAYING);
    portEXIT_CRITICAL(&s_lock);
    return online && playing && gmf_backend_is_running() &&
           gmf_backend_get_route() == GMF_OUT_SPEAKER;
}

bool audio_get_snapshot(audio_snapshot_t *out)
{
    if (!out) {
        return false;
    }
    portENTER_CRITICAL(&s_lock);
    memcpy(out, &s_snap, sizeof(*out));
    portEXIT_CRITICAL(&s_lock);
    return true;
}

static void snap_set_state(audio_state_t st, int current, const char *msg)
{
    portENTER_CRITICAL(&s_lock);
    s_snap.state = st;
    s_snap.current = current;
    if (msg) {
        snprintf(s_snap.message, sizeof(s_snap.message), "%s", msg);
    } else {
        s_snap.message[0] = '\0';
    }
    portEXIT_CRITICAL(&s_lock);
}

static int snap_adjust_volume(int delta)
{
    portENTER_CRITICAL(&s_lock);
    int v = s_snap.volume + delta;
    if (v < 0)   v = 0;
    if (v > 100) v = 100;
    s_snap.volume = v;
    portEXIT_CRITICAL(&s_lock);
    return v;
}

static int snap_get_volume(void)
{
    portENTER_CRITICAL(&s_lock);
    int v = s_snap.volume;
    portEXIT_CRITICAL(&s_lock);
    return v;
}

static void snap_set_runtime(int pos_ms, int dur_sec, int chapter, int ch_cnt,
                             const char *book, int sleep_left)
{
    portENTER_CRITICAL(&s_lock);
    s_snap.pos_ms = pos_ms;
    s_snap.pos_sec = pos_ms / 1000;
    s_snap.dur_sec = dur_sec;
    s_snap.chapter = chapter;
    s_snap.chapter_count = ch_cnt;
    snprintf(s_snap.book, sizeof(s_snap.book), "%s", book ? book : "SINGLE");
    s_snap.sleep_left_sec = sleep_left;
    portEXIT_CRITICAL(&s_lock);
}

/* ------------------------------------------------------------ 章节模型 */

/* 大小写不敏感子串查找（newlib 无 strcasestr） */
static const char *find_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, n) == 0) {
            return p;
        }
    }
    return NULL;
}

/* 解析 <book>_ch<NN>.<ext> → book 名与章序；不符合格式的单曲归为 "SINGLE" */
static void parse_book_chapter(const char *name, char *book, int book_sz, int *chapter)
{
    const char *p = find_ci(name, "_ch");
    if (!p) {
        snprintf(book, book_sz, "SINGLE");
        *chapter = 1;
        return;
    }
    size_t blen = (size_t)(p - name);
    if (blen == 0 || blen >= (size_t)book_sz) {
        snprintf(book, book_sz, "SINGLE");
        *chapter = 1;
        return;
    }
    memcpy(book, name, blen);
    book[blen] = '\0';
    const char *num = p + 3;
    int ch = 0;
    while (*num >= '0' && *num <= '9') {
        ch = ch * 10 + (*num - '0');
        num++;
    }
    *chapter = (ch > 0) ? ch : 1;
}

/* 扫描后建立每首曲目的书籍/章节归属（按文件名排序，同书天然聚在一起） */
static void build_chapter_map(int count)
{
    for (int i = 0; i < count; i++) {
        int ch = 1;
        parse_book_chapter(s_files[i].name, s_book[i], sizeof(s_book[i]), &ch);
        s_ch_no[i] = ch;
        s_ch_cnt[i] = 1;
    }
    /* 同书范围内统计章节总数与章序的连续编号 */
    for (int i = 0; i < count; ) {
        int j = i + 1;
        while (j < count && strcmp(s_book[j], s_book[i]) == 0) {
            j++;
        }
        int n = j - i;
        for (int k = i; k < j; k++) {
            s_ch_cnt[k] = n;
        }
        /* 单曲书统一显示为 SINGLE、章 1/1 */
        if (strcmp(s_book[i], "SINGLE") == 0) {
            for (int k = i; k < j; k++) {
                s_ch_no[k] = 1;
                s_ch_cnt[k] = 1;
            }
        }
        i = j;
    }
}

/* ------------------------------------------------------------ SD 挂载与扫描 */

static void rescan_storage(void)
{
    portENTER_CRITICAL(&s_lock);
    s_snap.scanning = true;
    portEXIT_CRITICAL(&s_lock);

    printf("[SD] rescan start\r\n");
    gmf_backend_stop();
    idx_cache_clear();
    sd_store_unmount();
    esp_err_t ret = sd_store_mount();

    int count = 0;
    if (ret == ESP_OK) {
        count = sd_store_scan_music(s_files, SD_STORE_MAX_FILES);
    }

    int kept = 0;
    if (ret == ESP_OK && count > 0) {
        kept = count > AUDIO_MAX_TRACKS ? AUDIO_MAX_TRACKS : count;
    }
    build_chapter_map(kept);

    portENTER_CRITICAL(&s_lock);
    s_snap.mount_ok = (ret == ESP_OK);
    s_snap.track_count = kept;
    s_snap.current = -1;
    s_snap.state = AUDIO_STATE_STOPPED;
    if (ret != ESP_OK) {
        snprintf(s_snap.message, sizeof(s_snap.message), "no sd card");
    } else if (kept == 0) {
        snprintf(s_snap.message, sizeof(s_snap.message), "no audio files");
    } else {
        s_snap.message[0] = '\0';
        for (int i = 0; i < kept; i++) {
            _Static_assert(SD_STORE_NAME_LEN == AUDIO_TRACK_NAME_MAX, "name length mismatch");
            memcpy(s_snap.names[i], s_files[i].name, sizeof(s_snap.names[i]));
            s_snap.names[i][AUDIO_TRACK_NAME_MAX - 1] = '\0';
        }
    }
    s_snap.scanning = false;
    s_snap.generation++;
    portEXIT_CRITICAL(&s_lock);

    s_track = -1;
    s_local_count_cache = kept;
    s_online_mode = false;
    s_om_cur_id[0] = '\0';
    s_resume_idx = -1;
    s_resume_pos = 0;
    printf("[SD] rescan done: mount_ok=%d tracks=%d message=%s\r\n",
           ret == ESP_OK ? 1 : 0, kept,
           ret != ESP_OK ? "no sd card" : (kept == 0 ? "no audio files" : "ok"));

    /* W06：开机恢复书签（不自动播放，等用户按 PLAY 从书签续播） */
    if (kept > 0) {
        char bname[SD_STORE_NAME_LEN];
        int bpos = 0, bvol = 55;
        if (progress_load(bname, sizeof(bname), &bpos, &bvol)) {
            for (int i = 0; i < kept; i++) {
                if (strcasecmp(s_files[i].name, bname) == 0) {
                    s_resume_idx = i;
                    s_resume_pos = bpos;
                    /* 恢复音量（低于 10 视为无效静音值，恢复为默认音量，避免存了 0 后开机一直 0%） */
                    portENTER_CRITICAL(&s_lock);
                    s_snap.volume = (bvol >= 10 && bvol <= 100) ? bvol : VOL_DEFAULT;
                    portEXIT_CRITICAL(&s_lock);
                    gmf_backend_set_volume(snap_get_volume());
                    printf("[AUDIO] RESUME bookmark: id=%d file=%s pos=%ds vol=%d\r\n",
                           i + 1, bname, bpos, snap_get_volume());
                    break;
                }
            }
            if (s_resume_idx < 0) {
                printf("[AUDIO] stale bookmark cleared: file=%s\r\n", bname);
                progress_clear();
            }
        }
    }
}

/* ------------------------------------------------------------------ 播放 */

static bool has_ext(const char *name, const char *ext)
{
    size_t len = strlen(name);
    size_t elen = strlen(ext);
    return len >= elen && strcasecmp(name + len - elen, ext) == 0;
}

/* 播放前快速预检：WAV 复用 W03 的 wav_parse（截断/坏头定位精确），
   MP3 检查 ID3 或 MPEG 帧同步，避免坏文件把 GMF 管线拖入不可预期状态。 */
static bool precheck_file(const char *path, const char *name, char *err, size_t err_sz)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(err, err_sz, "open failed");
        return false;
    }

    if (has_ext(name, ".wav")) {
        wav_info_t info;
        if (wav_parse(fp, &info, err, 32) != 0) {
            fclose(fp);
            return false;
        }
        fclose(fp);
        return true;
    }

    /* MP3：ID3 标签或 MPEG 音频帧同步（11 位全 1） */
    uint8_t hdr[3] = {0};
    size_t n = fread(hdr, 1, sizeof(hdr), fp);
    fclose(fp);
    if (n >= 3 && ((hdr[0] == 'I' && hdr[1] == 'D' && hdr[2] == '3')
                   || (hdr[0] == 0xFF && (hdr[1] & 0xE0) == 0xE0))) {
        return true;
    }
    snprintf(err, err_sz, "not mp3 frame");
    return false;
}

/* GMF 事件回调（GMF 任务上下文）：仅把事件投递到 audio_task 的队列 */
static void on_gmf_event(gmf_evt_t evt, int track_index, void *ctx)
{
    (void)ctx;
    if (!s_evt_q) {
        return;
    }
    audio_evt_msg_t m = {.evt = evt, .track = track_index};
    (void)xQueueSend(s_evt_q, &m, 0);
}

/* W07：蓝牙输出路由回调（BT 任务上下文）：仅向 audio_task 投递内部命令 */
static void on_bt_route(bt_route_evt_t evt, void *ctx)
{
    (void)ctx;
    if (!s_cmd_q) {
        return;
    }
    audio_cmd_t cmd;
    switch (evt) {
    case BT_ROUTE_CONNECTED:       cmd = AUDIO_PRIV_BT_CONNECTED; break;
    case BT_ROUTE_DISCONNECTED:    cmd = AUDIO_PRIV_BT_DISCONNECTED; break;
    case BT_ROUTE_STREAM_STOPPED:  cmd = AUDIO_PRIV_BT_STREAM_STOPPED; break;
    default:                       return;
    }
    audio_msg_t m = {
        .cmd = (uint8_t)cmd,
        .arg = 0,
    };
    (void)xQueueSend(s_cmd_q, &m, 0);
}

/* W14：om_work_task 就绪播放参数后通知 audio_task（工作线程上下文，仅投命令队列） */
static void on_om_job_ready(void)
{
    if (!s_cmd_q) return;
    audio_msg_t m = {.cmd = (uint8_t)AUDIO_PRIV_OM_PLAY, .arg = 0};
    (void)xQueueSend(s_cmd_q, &m, 0);
}

/* 当前播放位置（毫秒）：软件计时，暂停时冻结在起点（W08：供歌词同步用毫秒精度） */
static uint32_t s_om_total_bytes = 0;   /* W14：当前在线曲目总字节数（206 续播时用于进度折算） */

static int current_pos_ms(void)
{
    if (s_snap.state != AUDIO_STATE_PLAYING) {
        return s_pos_base_ms;
    }
    /* W14：HTTP 流式按 IN IO 实际消费字节折算位置——网络瞬断/欠载时字节不增长，
     * 位置随之停住，避免墙上时钟累计导致歌声停下而进度/歌词照走（错位）。
     * 双读一致才采信（attr.pos 由 GMF 任务并发更新，uint64 读取需防撕裂）。 */
    if (s_online_mode && s_om_is_http) {
        static int s_om_bytes_pos_ms = -1;
        uint64_t b1 = gmf_backend_get_in_pos_bytes();
        uint64_t b2 = gmf_backend_get_in_pos_bytes();
        uint64_t tot = gmf_backend_get_in_total_bytes();
        /* W14：蓝牙续播走 Range 请求，206 响应不含 Content-Length → GMF 报 total=0，
         * 之前导致位置折算失效、进度条和歌词冻结在续播点。用起播任务里带的总字节数兜底。 */
        if (tot == 0 && s_om_total_bytes > 0) tot = s_om_total_bytes;
        int dur_ms = s_snap.dur_sec * 1000;
        if (b1 > 0 && b1 == b2 && tot > 0 && dur_ms > 0) {
            int ms = (int)((b1 * (uint64_t)dur_ms) / tot);
            if (ms > dur_ms) ms = dur_ms;
            s_om_bytes_pos_ms = ms;
            return ms;
        }
        if (s_om_bytes_pos_ms >= 0) return s_om_bytes_pos_ms;
    }
    uint32_t elapsed_ms = (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - s_pos_anchor_tick);
    int ms = s_pos_base_ms + (int)elapsed_ms;
    if (s_snap.dur_sec > 0 && ms > s_snap.dur_sec * 1000) {
        ms = s_snap.dur_sec * 1000;
    }
    return ms;
}

/* 当前播放位置（秒，用于显示/书签/定位） */
static int current_pos_sec(void)
{
    return current_pos_ms() / 1000;
}

/* 冻结当前位置：暂停/停止前把软件计时基准落到 s_pos_base_ms，
   否则 state 离开 PLAYING 后 current_pos_ms() 会回退到起播时的基准值（UI 显示 pos=0） */
static void freeze_position(void)
{
    s_pos_base_ms = current_pos_ms();
    s_pos_anchor_tick = xTaskGetTickCount();
}

/* W06：立即保存当前进度 */
static void save_progress_now(void)
{
    if (s_online_mode) return; /* W14：在线歌曲不写本地 SD 断点书签，避免串扰本地进度 */
    if (s_track < 0 || s_track >= s_snap.track_count) {
        return;
    }
    int pos = (current_pos_ms() + 500) / 1000;
    esp_err_t ret = progress_save(s_files[s_track].name, pos, snap_get_volume());
    s_last_save_tick = xTaskGetTickCount();
    if (ret != ESP_OK) {
        printf("[AUDIO] progress save failed: %s\r\n", esp_err_to_name(ret));
    }
}

static inline uint32_t perf_ms(void)
{
    return (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount());
}

/* W14：把本地 s_files 的名字/章节表恢复到快照（退出在线会话时调用，不重挂载 SD） */
static void apply_local_names_to_snap(void)
{
    int kept = s_local_count_cache;
    if (kept <= 0) {
        kept = s_snap.track_count;
        if (kept > 0 && s_snap.is_online) kept = 0;
    }
    build_chapter_map(kept);
    portENTER_CRITICAL(&s_lock);
    s_snap.track_count = kept;
    s_snap.is_online = false;
    s_snap.online_id[0] = '\0';
    s_snap.online_cached = false;
    s_snap.current = -1;
    for (int i = 0; i < kept; i++) {
        memcpy(s_snap.names[i], s_files[i].name, sizeof(s_snap.names[i]));
        s_snap.names[i][AUDIO_TRACK_NAME_MAX - 1] = '\0';
    }
    s_snap.generation++;
    portEXIT_CRITICAL(&s_lock);
    s_online_mode = false;
    s_track = -1;
}

/* 在线歌单快照名：UTF-8 安全截断到 47 字节 */
static void make_om_track_name(const char *name, const char *artist, char *out, size_t cap)
{
    char tmp[160];
    if (artist && artist[0]) snprintf(tmp, sizeof(tmp), "%s - %s", artist, name);
    else snprintf(tmp, sizeof(tmp), "%s", name);
    size_t lim = strlen(tmp);
    if (lim >= cap) {
        lim = cap - 1;
        while (lim > 0 && ((unsigned char)tmp[lim] & 0xC0) == 0x80) lim--;
    }
    memcpy(out, tmp, lim);
    out[lim] = '\0';
}

/* audio_task 收到 AUDIO_PRIV_OM_PLAY 时：拉取 om 模块准备好的目标地址并起播 */
static void start_om_play_job(void)
{
    om_play_job_t job;
    while (online_music_take_play_job(&job)) {
        static EXT_RAM_BSS_ATTR om_snapshot_t os;   /* 结构约 6.6KB，放 PSRAM（不占 audio_task 栈） */
        online_music_get_snapshot(&os);
        int cnt = os.list_count;
        if (cnt > AUDIO_MAX_TRACKS) cnt = AUDIO_MAX_TRACKS;
        if (job.idx < 0 || job.idx >= cnt) {
            printf("[AUDIO] OM play job idx=%d out of range cnt=%d\r\n", job.idx, cnt);
            continue;
        }

        /* 首次进入在线模式或歌单变化时刷新快照 names */
        portENTER_CRITICAL(&s_lock);
        if (!s_online_mode || s_snap.track_count != cnt) {
            for (int i = 0; i < cnt; i++) {
                make_om_track_name(os.songs[i].name, os.songs[i].artist,
                                   s_snap.names[i], sizeof(s_snap.names[i]));
                s_ch_no[i] = 1;
                s_ch_cnt[i] = 1;
                snprintf(s_book[i], sizeof(s_book[i]), "ONLINE");
            }
            s_snap.track_count = cnt;
            s_snap.is_online = true;
            s_snap.mount_ok = true;
            s_snap.generation++;
        }
        snprintf(s_snap.online_id, sizeof(s_snap.online_id), "%s", os.playing_id);
        s_snap.online_cached = os.playing_cached;
        portEXIT_CRITICAL(&s_lock);
        s_online_mode = true;
        s_resume_idx = -1; /* 清掉本地断点书签，避免影响在线曲目 */

        /* 停止本地或其他在跑的管线 */
        gmf_backend_stop_all_pipes();

        esp_err_t perr;
        if (job.target[0] == '/') {
            /* 本地缓存文件：按文件路径播放（支持字节偏移） */
            s_om_is_http = false;
            perr = gmf_backend_play_local_file(job.target, job.idx, job.start_byte);
        } else {
            /* HTTP 直链：流式播放 */
            s_om_is_http = true;
            perr = gmf_backend_play_stream(job.target, job.idx, job.start_byte);
        }
        s_om_cur_id[0] = '\0';
        strncpy(s_om_cur_id, os.playing_id, sizeof(s_om_cur_id) - 1);
        s_om_cur_cached = os.playing_cached;

        if (perr != ESP_OK) {
            printf("[AUDIO] OM start failed target=%s -> notify om to retry/fallback\r\n",
                   job.target[0] == '/' ? "cache_file" : "http_url");
            snap_set_state(AUDIO_STATE_ERROR, job.idx, "stream connect fail");
            online_music_notify_stream_error();
            continue;
        }

        gmf_backend_set_volume(snap_get_volume());
        s_track = job.idx;
        s_om_total_bytes = job.total_bytes;
        s_pos_base_ms = job.start_pos_ms > 0 ? job.start_pos_ms : 0;
        s_pos_anchor_tick = xTaskGetTickCount();
        s_last_save_tick = s_pos_anchor_tick;
        online_music_set_cur_pos_ms(s_pos_base_ms, true);
        snap_set_state(AUDIO_STATE_PLAYING, job.idx, "");
        snap_set_runtime(s_pos_base_ms, job.dur_ms / 1000, 1, 1, "ONLINE",
                         s_sleep_deadline ? (int)(pdTICKS_TO_MS(s_sleep_deadline - xTaskGetTickCount()) / 1000) : 0);
        printf("[AUDIO] OM PLAY idx=%d name=%s mode=%s pos_ms=%d dur_ms=%d\r\n",
               job.idx, s_snap.names[job.idx],
               (job.target[0] == '/') ? "CACHE" : "STREAM", s_pos_base_ms, job.dur_ms);
    }
}

/* 起播指定曲目（可选从 start_sec 定位，仅 MP3 支持精确定位） */
static void start_track(int index, int start_sec)
{
    uint32_t t_entry = perf_ms();
    audio_get_snapshot(&s_tmp_snap);

    if (s_online_mode) {
        /* 本地 start_track 只允许在本地列表上执行 */
        s_online_mode = false;
    }
    if (index < 0 || index >= s_local_count_cache) {
        printf("[AUDIO] invalid index=%d count=%d\r\n", index, s_local_count_cache);
        snap_set_state(AUDIO_STATE_ERROR, -1, "invalid id");
        return;
    }

    char path[SD_STORE_PATH_LEN];
    sd_store_music_path(s_tmp_snap.names[index], path, sizeof(path));

    uint32_t t_pre0 = perf_ms();
    char err[32] = {0};
    if (!precheck_file(path, s_tmp_snap.names[index], err, sizeof(err))) {
        printf("[AUDIO] wav error: id=%d file=%s reason=%s\r\n", index + 1, s_tmp_snap.names[index], err);
        snap_set_state(AUDIO_STATE_ERROR, index, err);
        return;
    }
    uint32_t pre_ms = perf_ms() - t_pre0;

    bool is_mp3 = has_ext(s_tmp_snap.names[index], ".mp3");
    int dur = 0;
    uint32_t start_byte = 0;
    mp3_index_t *idx = NULL;
    uint32_t idx_ms = 0;

    if (is_mp3 && s_idx_ready[index]) {
        idx = &s_idx_cache[index];          /* 缓存命中：O(1)，不读卡 */
        dur = mp3_index_duration_sec(idx);
        if (start_sec > 0) {
            start_byte = mp3_index_time_to_byte(idx, start_sec);
        }
    } else if (is_mp3 && start_sec > 0) {
        /* 需要非 0 定位起播：必须先有帧索引（仅首次会走到） */
        uint32_t t0 = perf_ms();
        if (mp3_index_build(path, &s_idx_cache[index])) {
            s_idx_ready[index] = true;
            idx = &s_idx_cache[index];
            dur = mp3_index_duration_sec(idx);
            start_byte = mp3_index_time_to_byte(idx, start_sec);
        }
        idx_ms = perf_ms() - t0;
    } else if (is_mp3) {
        /* W07：首播/未建索引时不做全文件扫描（14MB 实测耗时 4.9s 会导致切歌无声延时、进度跳到 05~06s），
           改为毫秒级首帧估算时长；帧索引留待用户首次 seek 或断点定位时按需建立。 */
        dur = mp3_fast_duration_sec(path);
    } else if (!is_mp3) {
        /* WAV：从头信息估算时长（WAV 不支持 GMF 精确 seek） */
        FILE *fp = fopen(path, "rb");
        if (fp) {
            wav_info_t wi;
            if (wav_parse(fp, &wi, err, sizeof(err)) == 0 && wi.sample_rate > 0) {
                dur = (int)(wi.data_size / (wi.sample_rate * wi.channels * (wi.bits / 8)));
            }
            fclose(fp);
        }
    }

    if (start_byte > 0) {
        printf("[AUDIO] SEEK id=%d target=%ds byte=%lu dur=%ds\r\n",
               index + 1, start_sec, (unsigned long)start_byte, dur);
    }

    /* 先启动 GMF 管线让声音尽快出来；首次从 0 秒播放不依赖索引 */
    uint32_t t_gmf0 = perf_ms();
    esp_err_t perr;
    if (start_byte > 0) {
        perr = gmf_backend_play_from(path, index, start_byte);
    } else {
        perr = gmf_backend_play(path, index);
    }
    uint32_t gmf_ms = perf_ms() - t_gmf0;
    if (perr != ESP_OK) {
        snap_set_state(AUDIO_STATE_ERROR, index, "gmf play failed");
        return;
    }

    gmf_backend_set_volume(snap_get_volume());
    s_track = index;
    s_pos_base_ms = start_sec * 1000;
    s_pos_anchor_tick = xTaskGetTickCount();
    s_last_save_tick = s_pos_anchor_tick;
    /* 书签消费一次后清除，避免下次误续播 */
    if (s_resume_idx == index) {
        s_resume_idx = -1;
        progress_clear();
    }
    snap_set_state(AUDIO_STATE_PLAYING, index, "");
    snap_set_runtime(start_sec * 1000, dur, s_ch_no[index], s_ch_cnt[index], s_book[index],
                     s_sleep_deadline ? (int)(pdTICKS_TO_MS(s_sleep_deadline - xTaskGetTickCount()) / 1000) : 0);
    printf("[AUDIO] PLAY id=%d file=%s sec=%d/%d ch=%d/%d book=%s\r\n",
           index + 1, s_tmp_snap.names[index], start_sec, dur,
           s_ch_no[index], s_ch_cnt[index], s_book[index]);

    printf("[AUDIO] PERF play id=%d total=%lums pre=%lums idx=%lums gmf=%lums\r\n",
           index + 1,
           (unsigned long)(perf_ms() - t_entry),
           (unsigned long)pre_ms,
           (unsigned long)idx_ms,
           (unsigned long)gmf_ms);
}

/* 章内定位（快进/快退 delta_sec 秒） */
static void seek_by(int delta_sec)
{
    if (s_track < 0 || s_snap.state == AUDIO_STATE_ERROR) {
        printf("[AUDIO] seek ignored: no active track\r\n");
        return;
    }
    if (s_track >= s_snap.track_count || !has_ext(s_files[s_track].name, ".mp3")) {
        printf("[AUDIO] seek ignored: WAV or no index (MP3 only)\r\n");
        return;
    }
    mp3_index_t *idx = NULL;
    if (s_idx_ready[s_track]) {
        idx = &s_idx_cache[s_track];        /* 缓存命中，不读卡 */
    } else {
        /* 首次定位但还没建好索引：补建一次（之后 start_track 直接复用） */
        char path[SD_STORE_PATH_LEN];
        sd_store_music_path(s_files[s_track].name, path, sizeof(path));
        uint32_t t0 = perf_ms();
        if (mp3_index_build(path, &s_idx_cache[s_track])) {
            s_idx_ready[s_track] = true;
            idx = &s_idx_cache[s_track];
        }
        printf("[AUDIO] PERF index_build(on_seek)=%lums\r\n",
               (unsigned long)(perf_ms() - t0));
    }
    if (!idx) {
        printf("[AUDIO] seek ignored: index build failed\r\n");
        return;
    }
    int dur = mp3_index_duration_sec(idx);
    int cur = current_pos_sec();
    int target = cur + delta_sec;
    if (target < 0)   target = 0;
    if (dur > 0 && target >= dur) {
        target = dur - 1;   /* 定位到末尾前 1 秒，避免立即 EOF */
    }
    printf("[AUDIO] SEEK_CMD from=%ds delta=%ds target=%ds\r\n", cur, delta_sec, target);
    start_track(s_track, target);
}

/* 章节切换：书内 prev/next，首尾钳制不越界 */
static void chapter_step(int dir)
{
    if (s_track < 0 || s_track >= s_snap.track_count) {
        printf("[AUDIO] chapter step ignored: no active track\r\n");
        return;
    }
    const char *book = s_book[s_track];
    /* 找到当前书的下标范围 */
    int lo = s_track, hi = s_track;
    while (lo > 0 && strcmp(s_book[lo - 1], book) == 0) lo--;
    while (hi + 1 < s_snap.track_count && strcmp(s_book[hi + 1], book) == 0) hi++;

    int next = s_track + dir;
    if (next < lo || next > hi) {
        printf("[AUDIO] chapter boundary: book=%s ch=%d/%d dir=%d (no jump)\r\n",
               book, s_ch_no[s_track], s_ch_cnt[s_track], dir);
        return;
    }
    printf("[AUDIO] CHAPTER step dir=%d id=%d -> id=%d\r\n", dir, s_track + 1, next + 1);
    start_track(next, 0);
}

/* ---------------------------------------------------------------- 主任务 */

static void audio_task(void *arg)
{
    (void)arg;

    s_spk = bsp_audio_codec_speaker_init();
    if (!s_spk) {
        printf("[AUDIO] speaker init failed\r\n");
        snap_set_state(AUDIO_STATE_ERROR, -1, "codec init failed");
        vTaskDelete(NULL);
        return;
    }

    /* W04：codec/PA 电源由 gmf_backend 随管线 run/stop 精确开关（关 PA 消除空闲底噪），
       此处不 open，上电 PA 保持关闭。 */

    /* W06：初始化 NVS（开机恢复书签依赖） */
    progress_store_init();

    /* 初次挂载 SD 卡、扫描并过滤 WAV/MP3、建立 ID */
    rescan_storage();

    if (gmf_backend_init(s_spk, on_gmf_event, NULL) != ESP_OK) {
        snap_set_state(AUDIO_STATE_ERROR, -1, "gmf init failed");
        vTaskDelete(NULL);
        return;
    }
    s_local_count_cache = s_snap.track_count;
    online_music_set_job_cb(on_om_job_ready);

    uint32_t cmd_count = 0;
    uint32_t tick_ms = 0;
    audio_msg_t msg;
    audio_evt_msg_t evt;

    for (;;) {
        /* 1. 排空 GMF 事件（自然播完 / 解码错误） */
        while (xQueueReceive(s_evt_q, &evt, 0) == pdTRUE) {
            if (s_online_mode) {
                /* W14：在线会话事件路由给 om 模块；提前 EOF（距标称时长还有 5s 以上）视为断流而非播完 */
                int pos_s = current_pos_sec();
                bool early_eof = s_om_is_http && s_snap.dur_sec > 15 && pos_s < s_snap.dur_sec - 5;
                printf("[AUDIO] OM GMF evt=%d pos=%ds dur=%ds early_eof=%d\r\n",
                       (int)evt.evt, pos_s, s_snap.dur_sec, (int)early_eof);
                if (evt.evt == GMF_EVT_FINISHED && !early_eof) {
                    online_music_notify_stream_finished();
                } else {
                    online_music_notify_stream_error();
                }
                continue;
            }
            if (evt.evt == GMF_EVT_FINISHED) {
                printf("[AUDIO] EOF id=%d\r\n", evt.track + 1);
                /* 末位置保存（保存周期之外也保证退出/播完进度准确） */
                int cur = s_track;
                if (cur >= 0 && cur < AUDIO_MAX_TRACKS && s_idx_ready[cur]) {
                    s_pos_base_ms = mp3_index_duration_sec(&s_idx_cache[cur]) * 1000;
                }
                save_progress_now();
                /* 连播策略（受循环模式控制）：
                 * - 单曲循环 repeat_mode==1：当前曲目/章节播完重播自身；
                 * - 连续播放 repeat_mode==0：听书非末章连下一章、末章 BOOK END 停；普通音乐跳书内章节自动下一首并循环。 */
                if (s_repeat_mode == 1 && evt.track >= 0 && evt.track < s_snap.track_count) {
                    printf("[AUDIO] REPEAT ONE id=%d\r\n", evt.track + 1);
                    start_track(evt.track, 0);
                } else if (evt.track >= 0 && evt.track < s_snap.track_count
                    && s_ch_cnt[evt.track] > 1) {
                    if (s_ch_no[evt.track] < s_ch_cnt[evt.track]) {
                        printf("[AUDIO] AUTO NEXT CHAPTER (book=%s ch=%d/%d)\r\n",
                               s_book[evt.track], s_ch_no[evt.track], s_ch_cnt[evt.track]);
                        start_track(evt.track + 1, 0);
                    } else {
                        printf("[AUDIO] BOOK END: last chapter id=%d, no invalid access\r\n",
                               evt.track + 1);
                        snap_set_state(AUDIO_STATE_STOPPED, evt.track, "");
                    }
                } else {
                    int next_music = -1;
                    for (int step = 1; step <= s_snap.track_count; step++) {
                        int cand = (evt.track + step) % s_snap.track_count;
                        if (s_ch_cnt[cand] <= 1) {
                            next_music = cand;
                            break;
                        }
                    }
                    if (next_music >= 0) {
                        printf("[AUDIO] AUTO NEXT MUSIC id=%d -> id=%d (music loop)\r\n",
                               evt.track + 1, next_music + 1);
                        start_track(next_music, 0);
                    } else {
                        snap_set_state(AUDIO_STATE_STOPPED, evt.track, "");
                    }
                }
            } else if (evt.evt == GMF_EVT_ERROR) {
                printf("[AUDIO] wav error: id=%d reason=gmf decode error\r\n", evt.track + 1);
                snap_set_state(AUDIO_STATE_ERROR, evt.track, "gmf decode error");
            }
        }

        /* 2. 周期任务：位置刷新、进度保存、睡眠定时、耳机音量同步 */
        int hvol = bt_ctrl_take_vol_notify();
        if (hvol >= 0) {
            portENTER_CRITICAL(&s_lock);
            s_snap.volume = hvol;
            portEXIT_CRITICAL(&s_lock);
        }
        {
            bool is_bt = (gmf_backend_get_route() == GMF_OUT_BT);
            portENTER_CRITICAL(&s_lock);
            s_snap.bt_out = is_bt;
            portEXIT_CRITICAL(&s_lock);
        }
        uint32_t now_ms = (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount());
        int sleep_left = 0;
        if (s_sleep_deadline > 0) {
            int32_t left_ms = (int32_t)pdTICKS_TO_MS(s_sleep_deadline - xTaskGetTickCount());
            if (left_ms <= 0) {
                s_sleep_deadline = 0;
                save_progress_now();
                freeze_position();
                gmf_backend_stop();
                snap_set_state(AUDIO_STATE_STOPPED, s_track, "");
                printf("[AUDIO] SLEEP TIMER fired, stop playback at pos=%ds\r\n", s_pos_base_ms / 1000);
                sleep_left = 0;
            } else {
                sleep_left = (left_ms + 999) / 1000;
            }
        }
        if (s_snap.state == AUDIO_STATE_PLAYING) {
            if (now_ms - (uint32_t)pdTICKS_TO_MS(s_last_save_tick) >= SAVE_INTERVAL_MS) {
                save_progress_now();
            }
        }
        if (s_online_mode) {
            online_music_set_cur_pos_ms(current_pos_ms(), s_snap.state == AUDIO_STATE_PLAYING);
        }
        /* W14：流式供流监视——300ms 粒度查瞬时断供，1s 粒度查慢速供给 */
        if (s_online_mode && s_om_is_http && s_snap.state == AUDIO_STATE_PLAYING) {
            static uint64_t s_fl_bytes = 0;      /* 300ms 窗口基准 */
            static uint32_t s_fl_ms = 0;
            static uint32_t s_fl_zero = 0;       /* 连续零增长累计 */
            static uint64_t s_sl_bytes = 0;      /* 1s 慢速窗口累计 */
            static uint32_t s_sl_ms = 0;
            uint64_t b = gmf_backend_get_in_pos_bytes();
            if (b + 4096 < s_fl_bytes || s_fl_ms == 0) {   /* 切歌/续播：重新起算 */
                s_fl_bytes = b; s_fl_ms = now_ms; s_fl_zero = 0;
                s_sl_bytes = 0; s_sl_ms = now_ms;
            }
            /* 1s 慢速统计 */
            if (s_sl_ms && now_ms - s_sl_ms >= 1000) {
                uint32_t sdt = now_ms - s_sl_ms;
                uint64_t sd = (b > s_sl_bytes) ? (b - s_sl_bytes) : 0;
                if (sd * 1000u / (uint64_t)sdt < 8000)
                    printf("[AUDIO] FLOW slow %lluB/s\r\n",
                           (unsigned long long)(sd * 1000u / (uint64_t)sdt));
                s_sl_bytes = b; s_sl_ms = now_ms;
            }
            /* 300ms 断供检测 */
            if (s_fl_ms && now_ms - s_fl_ms >= 300) {
                uint32_t dt = now_ms - s_fl_ms;
                uint64_t d = (b > s_fl_bytes) ? (b - s_fl_bytes) : 0;
                if (d == 0) {
                    s_fl_zero += dt;
                    if (s_fl_zero == dt || s_fl_zero >= 600)
                        printf("[AUDIO] FLOW stall zero=%lums int=%lu\r\n",
                               (unsigned long)s_fl_zero,
                               (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
                } else {
                    if (s_fl_zero > 0)
                        printf("[AUDIO] FLOW stall end %lums, resumed +%lluB/%lums\r\n",
                               (unsigned long)s_fl_zero, (unsigned long long)d, (unsigned long)dt);
                    s_fl_zero = 0;
                }
                s_fl_bytes = b; s_fl_ms = now_ms;
            }
        }
        if (s_track >= 0 && s_track < s_snap.track_count) {
            snap_set_runtime(current_pos_ms(), s_snap.dur_sec,
                             s_ch_no[s_track], s_ch_cnt[s_track], s_book[s_track], sleep_left);
        } else if (s_sleep_deadline > 0 || sleep_left != s_snap.sleep_left_sec) {
            portENTER_CRITICAL(&s_lock);
            s_snap.sleep_left_sec = sleep_left;
            portEXIT_CRITICAL(&s_lock);
        }

        /* 3. 处理 UI 命令（带超时，便于周期采样最小空闲堆） */
        if (xQueueReceive(s_cmd_q, &msg, pdMS_TO_TICKS(POLL_TICK_MS)) != pdTRUE) {
            tick_ms += POLL_TICK_MS;
            (void)gmf_backend_min_free_heap();  /* 周期内采样最小堆 */
            if (tick_ms >= STAT_INTERVAL_MS) {
                tick_ms = 0;
                audio_get_snapshot(&s_tmp_snap);
                printf("[AUDIO] STAT state=%d track=%d vol=%d min_heap=%lu err_cnt=%lu"
                       " pos=%ds dur=%ds ch=%d/%d sleep=%ds int=%u li=%u dma=%u\r\n",
                       (int)s_tmp_snap.state, s_track + 1, s_tmp_snap.volume,
                       (unsigned long)gmf_backend_min_free_heap(),
                       (unsigned long)gmf_backend_error_count(),
                       s_tmp_snap.pos_sec, s_tmp_snap.dur_sec, s_tmp_snap.chapter, s_tmp_snap.chapter_count,
                       s_tmp_snap.sleep_left_sec,
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                       (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
            }
            continue;
        }

        cmd_count++;
        printf("[AUDIO] cmd=%d arg=%d total=%lu\r\n",
               (int)msg.cmd, (int)msg.arg, (unsigned long)cmd_count);
        audio_state_t st;
        portENTER_CRITICAL(&s_lock);
        st = s_snap.state;
        portEXIT_CRITICAL(&s_lock);

        switch ((audio_cmd_t)msg.cmd) {
        case AUDIO_PRIV_OM_PLAY:
            start_om_play_job();
            break;
        case AUDIO_CMD_PLAY_LOCAL:
            online_music_stop_play_session();
            apply_local_names_to_snap();
            if ((int)msg.arg >= 0 && (int)msg.arg < s_local_count_cache) {
                start_track((int)msg.arg, 0);
            } else {
                snap_set_state(AUDIO_STATE_STOPPED, -1, "");
            }
            break;
        case AUDIO_CMD_TOGGLE:
            if (st == AUDIO_STATE_PLAYING) {
                save_progress_now();
                freeze_position();
                gmf_backend_pause();
                online_music_set_cur_pos_ms(current_pos_ms(), false);
                snap_set_state(AUDIO_STATE_PAUSED, s_track, "");
                printf("[AUDIO] pause id=%d pos=%ds\r\n", s_track + 1, s_pos_base_ms / 1000);
            } else if (st == AUDIO_STATE_PAUSED) {
                if (!gmf_backend_is_running()) {
                    /* 断连保护等已 stop+reset 管线，resume 无效，需从冻结位置重新起播 */
                    if (s_online_mode) {
                        /* W14：从冻结位置刷新直链续播（原来 play_index 会从头开始丢进度） */
                        printf("[AUDIO] OM resume from frozen pos idx=%d pos=%dms\r\n",
                               s_track + 1, s_pos_base_ms);
                        online_music_set_cur_pos_ms(s_pos_base_ms, false);
                        online_music_resume_stream();
                    } else {
                        printf("[AUDIO] restart after stop id=%d pos=%ds\r\n", s_track + 1, s_pos_base_ms / 1000);
                        start_track(s_track >= 0 ? s_track : 0, (s_pos_base_ms + 500) / 1000);
                    }
                } else {
                    gmf_backend_resume();
                    s_pos_anchor_tick = xTaskGetTickCount();
                    snap_set_state(AUDIO_STATE_PLAYING, s_track, "");
                    online_music_set_cur_pos_ms(current_pos_ms(), true);
                    printf("[AUDIO] resume id=%d\r\n", s_track + 1);
                }
            } else {
                start_track(s_track >= 0 ? s_track : (s_resume_idx >= 0 ? s_resume_idx : 0),
                            s_resume_idx >= 0 ? s_resume_pos : 0);
            }
            break;
        case AUDIO_CMD_PLAY:
            if (st == AUDIO_STATE_PAUSED) {
                if (!gmf_backend_is_running()) {
                    if (s_online_mode) {
                        printf("[AUDIO] OM restart from online_music_play_index idx=%d\r\n", s_track);
                        online_music_play_index(s_track >= 0 ? s_track : 0);
                    } else {
                        printf("[AUDIO] restart after stop id=%d pos=%ds\r\n", s_track + 1, s_pos_base_ms / 1000);
                        start_track(s_track >= 0 ? s_track : 0, (s_pos_base_ms + 500) / 1000);
                    }
                } else {
                    gmf_backend_resume();
                    s_pos_anchor_tick = xTaskGetTickCount();
                    snap_set_state(AUDIO_STATE_PLAYING, s_track, "");
                    online_music_set_cur_pos_ms(current_pos_ms(), true);
                    printf("[AUDIO] resume id=%d\r\n", s_track + 1);
                }
            } else if (st == AUDIO_STATE_PLAYING) {
                /* 已在播放，忽略 */
            } else {
                start_track(s_track >= 0 ? s_track : (s_resume_idx >= 0 ? s_resume_idx : 0),
                            s_resume_idx >= 0 ? s_resume_pos : 0);
            }
            break;
        case AUDIO_CMD_PAUSE:
            if (st == AUDIO_STATE_PLAYING) {
                save_progress_now();
                freeze_position();
                gmf_backend_pause();
                snap_set_state(AUDIO_STATE_PAUSED, s_track, "");
                printf("[AUDIO] pause id=%d pos=%ds\r\n", s_track + 1, s_pos_base_ms / 1000);
            }
            break;
        case AUDIO_CMD_VOL_SET: {
            /* W08：音量条拖动直接设定 0~100（gmf_backend_set_volume 内部按路由处理扬声器/耳机） */
            int v = (int)msg.arg;
            if (v < 0)   v = 0;
            if (v > 100) v = 100;
            portENTER_CRITICAL(&s_lock);
            s_snap.volume = v;
            portEXIT_CRITICAL(&s_lock);
            gmf_backend_set_volume(v);
            printf("[AUDIO] vol_set=%d\r\n", v);
            break;
        }
        case AUDIO_CMD_VOL_UP: {
            int v = snap_adjust_volume(VOL_STEP);
            gmf_backend_set_volume(v);
            printf("[AUDIO] vol=%d\r\n", v);
            break;
        }
        case AUDIO_CMD_VOL_DOWN: {
            int v = snap_adjust_volume(-VOL_STEP);
            gmf_backend_set_volume(v);
            printf("[AUDIO] vol=%d\r\n", v);
            break;
        }
        case AUDIO_CMD_PLAY_INDEX:
            if (s_online_mode) {
                online_music_play_index((int)msg.arg);
            } else {
                start_track((int)msg.arg, 0);
            }
            break;
        case AUDIO_CMD_RESCAN:
            printf("[AUDIO] rescan requested\r\n");
            rescan_storage();
            break;
        case AUDIO_CMD_CH_NEXT:
            chapter_step(+1);
            break;
        case AUDIO_CMD_CH_PREV:
            chapter_step(-1);
            break;
        case AUDIO_CMD_SEEK_FWD:
            if (!s_online_mode) seek_by(msg.arg > 0 ? (int)msg.arg : SEEK_DEFAULT_SEC);
            break;
        case AUDIO_CMD_SEEK_BACK:
            if (!s_online_mode) seek_by(-(msg.arg > 0 ? (int)msg.arg : SEEK_DEFAULT_SEC));
            break;
        case AUDIO_CMD_SLEEP_SET: {
            int mins = msg.arg > 0 ? (int)msg.arg : SLEEP_DEFAULT_MIN;
            s_sleep_deadline = xTaskGetTickCount() + pdMS_TO_TICKS((TickType_t)mins * 60000);
            portENTER_CRITICAL(&s_lock);
            s_snap.sleep_left_sec = mins * 60;
            portEXIT_CRITICAL(&s_lock);
            printf("[AUDIO] SLEEP SET %d min (%ds)\r\n", mins, mins * 60);
            break;
        }
        case AUDIO_CMD_SLEEP_CANCEL:
            s_sleep_deadline = 0;
            portENTER_CRITICAL(&s_lock);
            s_snap.sleep_left_sec = 0;
            portEXIT_CRITICAL(&s_lock);
            printf("[AUDIO] SLEEP CANCEL\r\n");
            break;
        case AUDIO_CMD_CYCLE_MODE:
            s_repeat_mode = (s_repeat_mode == 0) ? 1 : 0;
            portENTER_CRITICAL(&s_lock);
            s_snap.repeat_mode = s_repeat_mode;
            portEXIT_CRITICAL(&s_lock);
            printf("[AUDIO] CYCLE MODE -> %s\r\n",
                   s_repeat_mode == 1 ? "SINGLE (repeat one)" : "ALL (continuous list loop)");
            break;
        /* W07：耳机连接 -> 切蓝牙输出；若正在播放则从当前位置无缝切到蓝牙管线 */
        case AUDIO_PRIV_BT_CONNECTED: {
            printf("[AUDIO] BT connected -> switch to headset\r\n");
            int pos = (current_pos_ms() + 500) / 1000;
            gmf_backend_set_route(GMF_OUT_BT);
            portENTER_CRITICAL(&s_lock);
            s_snap.bt_out = true;
            portEXIT_CRITICAL(&s_lock);
            /* 把当前音量同步下发给耳机（AVRCP），保证 UI 显示与耳机实际音量一致 */
            bt_ctrl_set_volume(snap_get_volume());
            if (st == AUDIO_STATE_PLAYING && s_track >= 0) {
                /* 用当前位置起播蓝牙管线（扬声器管线已被 set_route 停掉） */
                if (s_online_mode) {
                    /* W14 修复：在线流式曲目绝不能走本地文件 start_track（wav open failed -> state=ERROR，
                     * 点播放键也无法恢复，必须重点歌曲）。改为刷新直链、从当前毫秒进度无缝续播。 */
                    int ms = current_pos_ms();
                    online_music_set_cur_pos_ms(ms, false);
                    printf("[AUDIO] OM resume on BT route idx=%d pos=%dms\r\n", s_track + 1, ms);
                    online_music_resume_stream();
                } else {
                    start_track(s_track, pos);
                }
            }
            break;
        }
        /* W07：耳机断连或对端停流释放 A2DP stream（ACL 未断） -> 停蓝牙管线，冻结保存进度置暂停，
           并切回扬声器路由但不自动外放（T3）。流释放后必须离开 BT 路由，否则重连前用户切歌/播放
           会因 no A2DP stream 报 gmf play failed。幂等：重复消息因 st 已为 PAUSED 且路由已是 SPEAKER 无副作用。 */
        case AUDIO_PRIV_BT_STREAM_STOPPED:
        case AUDIO_PRIV_BT_DISCONNECTED: {
            bool was_bt_route = (gmf_backend_get_route() == GMF_OUT_BT);
            gmf_backend_stop_bt_sync();
            if (!was_bt_route) {
                /* W14 修复：当前并未走蓝牙输出（如蓝牙自动连接失败/未连上就收到断开事件，
                 * 声音实际走在扬声器管线）。此时不能冻结进度或置暂停，否则界面暂停、
                 * 歌词停住而扬声器仍在播放；保持原播放状态即可。 */
                portENTER_CRITICAL(&s_lock);
                s_snap.bt_out = false;
                portEXIT_CRITICAL(&s_lock);
                printf("[AUDIO] BT disconnected ignored (route=speaker, state=%d)\r\n", (int)st);
                break;
            }
            if (st == AUDIO_STATE_PLAYING) {
                save_progress_now();
                freeze_position();
                online_music_set_cur_pos_ms(current_pos_ms(), false);
                snap_set_state(AUDIO_STATE_PAUSED, s_track, "");
                printf("[AUDIO] BT disconnect pause id=%d pos=%ds\r\n",
                       s_track + 1, s_pos_base_ms / 1000);
            }
            gmf_backend_set_route(GMF_OUT_SPEAKER);
            portENTER_CRITICAL(&s_lock);
            s_snap.bt_out = false;
            portEXIT_CRITICAL(&s_lock);
            printf("[AUDIO] BT disconnected handled, route=speaker\r\n");
            break;
        }
        default:
            break;
        }
    }
}

/* ---------------------------------------------------------------- 对外 API */

void audio_send_cmd(audio_cmd_t cmd)
{
    if (!s_cmd_q) {
        return;
    }
    audio_msg_t m = {.cmd = (uint8_t)cmd, .arg = 0};
    (void)xQueueSend(s_cmd_q, &m, 0);
}

void audio_send_cmd_arg(audio_cmd_t cmd, int arg)
{
    if (!s_cmd_q) {
        return;
    }
    audio_msg_t m = {.cmd = (uint8_t)cmd, .arg = (int16_t)arg};
    (void)xQueueSend(s_cmd_q, &m, 0);
}

void audio_play_index(int index)
{
    if (!s_cmd_q) {
        return;
    }
    audio_msg_t m = {.cmd = (uint8_t)AUDIO_CMD_PLAY_INDEX, .arg = (int16_t)index};
    (void)xQueueSend(s_cmd_q, &m, 0);
}

void audio_play_local_index(int index)
{
    if (!s_cmd_q) return;
    audio_msg_t m = {.cmd = (uint8_t)AUDIO_CMD_PLAY_LOCAL, .arg = (int16_t)index};
    (void)xQueueSend(s_cmd_q, &m, 0);
}

void audio_init(void)
{
    s_cmd_q = xQueueCreate(QUEUE_LEN, sizeof(audio_msg_t));
    s_evt_q = xQueueCreate(EVT_QUEUE_LEN, sizeof(audio_evt_msg_t));
    if (!s_cmd_q || !s_evt_q) {
        printf("[AUDIO] create queue failed\r\n");
        return;
    }
    /* W07：注册蓝牙路由回调（仅写函数指针，不依赖 bt_ctrl_init 已完成） */
    bt_ctrl_set_route_cb(on_bt_route, NULL);
    /* 优先级 7：高于 LVGL 刷新任务（6）、低于 GMF 解码（8）。
       原优先级 3 时点击命令/章节切换会被界面渲染抢占，体感延迟明显；
       提到 7 后命令先被处理，音频解码仍由 8 优先保障供数。 */
    BaseType_t ok = xTaskCreate(audio_task, "audio_task", AUDIO_TASK_STACK, NULL, 7, NULL);
    if (ok != pdPASS) {
        printf("[AUDIO] create task failed\r\n");
    }
}
