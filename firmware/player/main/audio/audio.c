#include "audio.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "bsp/esp32_s31_korvo.h"   /* 已包含 bsp/audio.h / bsp/sdcard.h */
#include "sd_store.h"
#include "wav.h"
#include "gmf_backend.h"

/* W04：audio_engine —— 保留 W03 的命令队列/状态机/快照/UI 接口，
   底层播放交给 gmf_backend（GMF 管线统一解码 MP3/WAV -> ES8389）。 */

#define VOL_DEFAULT      55        /* 0~100，与出厂示例一致 */
#define VOL_STEP         10
#define QUEUE_LEN        16
#define EVT_QUEUE_LEN    8
#define AUDIO_TASK_STACK 6144
#define STAT_INTERVAL_MS 5000      /* 每 5 秒打印一次 STAT（含最小空闲堆） */
#define POLL_TICK_MS     50        /* 主循环轮询间隔，兼顾命令响应与堆采样 */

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

static QueueHandle_t s_cmd_q = NULL;
static QueueHandle_t s_evt_q = NULL;
static esp_codec_dev_handle_t s_spk = NULL;

/* 扫描结果暂存（仅音频任务访问） */
static sd_file_t s_files[SD_STORE_MAX_FILES];
static int       s_track = -1;     /* 当前曲目下标 */

/* ---------------------------------------------------------------- 快照工具 */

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

/* ------------------------------------------------------------ SD 挂载与扫描 */

static void rescan_storage(void)
{
    portENTER_CRITICAL(&s_lock);
    s_snap.scanning = true;
    portEXIT_CRITICAL(&s_lock);

    printf("[SD] rescan start\r\n");
    gmf_backend_stop();
    sd_store_unmount();
    esp_err_t ret = sd_store_mount();

    int count = 0;
    if (ret == ESP_OK) {
        count = sd_store_scan_media(s_files, SD_STORE_MAX_FILES);
    }

    int kept = 0;
    if (ret == ESP_OK && count > 0) {
        kept = count > AUDIO_MAX_TRACKS ? AUDIO_MAX_TRACKS : count;
    }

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
    printf("[SD] rescan done: mount_ok=%d tracks=%d message=%s\r\n",
           ret == ESP_OK ? 1 : 0, kept,
           ret != ESP_OK ? "no sd card" : (kept == 0 ? "no audio files" : "ok"));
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

static void start_track(int index)
{
    audio_snapshot_t snap;
    audio_get_snapshot(&snap);

    if (index < 0 || index >= snap.track_count) {
        printf("[AUDIO] invalid index=%d count=%d\r\n", index, snap.track_count);
        snap_set_state(AUDIO_STATE_ERROR, -1, "invalid id");
        return;
    }

    char path[SD_STORE_NAME_LEN + 16];
    snprintf(path, sizeof(path), SD_STORE_MOUNT_POINT "/%s", snap.names[index]);

    char err[32] = {0};
    if (!precheck_file(path, snap.names[index], err, sizeof(err))) {
        printf("[AUDIO] wav error: id=%d file=%s reason=%s\r\n", index + 1, snap.names[index], err);
        snap_set_state(AUDIO_STATE_ERROR, index, err);
        return;
    }

    if (gmf_backend_play(path, index) != ESP_OK) {
        snap_set_state(AUDIO_STATE_ERROR, index, "gmf play failed");
        return;
    }

    gmf_backend_set_volume(snap_get_volume());
    s_track = index;
    snap_set_state(AUDIO_STATE_PLAYING, index, "");
    printf("[AUDIO] PLAY id=%d file=%s\r\n", index + 1, snap.names[index]);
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

    /* GMF io_codec_dev 只写 PCM，不负责 open codec：此处按 GMF 输出格式打开一次 */
    esp_codec_dev_sample_info_t fs = {
        .sample_rate     = CONFIG_GMF_AUDIO_EFFECT_RATE_CVT_DEST_RATE,
        .bits_per_sample = CONFIG_GMF_AUDIO_EFFECT_BIT_CVT_DEST_BITS,
        .channel         = CONFIG_GMF_AUDIO_EFFECT_CH_CVT_DEST_CH,
        .channel_mask    = 0,
    };
    if (esp_codec_dev_open(s_spk, &fs) != ESP_CODEC_DEV_OK) {
        printf("[AUDIO] codec open failed\r\n");
        snap_set_state(AUDIO_STATE_ERROR, -1, "codec open failed");
        vTaskDelete(NULL);
        return;
    }
    esp_codec_dev_set_out_vol(s_spk, snap_get_volume());
    printf("[AUDIO] codec opened: rate=%d bits=%d out_ch=%d vol=%d\r\n",
           (int)fs.sample_rate, (int)fs.bits_per_sample, (int)fs.channel, snap_get_volume());

    /* 初次挂载 SD 卡、扫描并过滤 WAV/MP3、建立 ID */
    rescan_storage();

    if (gmf_backend_init(s_spk, on_gmf_event, NULL) != ESP_OK) {
        snap_set_state(AUDIO_STATE_ERROR, -1, "gmf init failed");
        vTaskDelete(NULL);
        return;
    }

    uint32_t cmd_count = 0;
    uint32_t tick_ms = 0;
    audio_msg_t msg;
    audio_evt_msg_t evt;

    for (;;) {
        /* 1. 排空 GMF 事件（自然播完 / 解码错误） */
        while (xQueueReceive(s_evt_q, &evt, 0) == pdTRUE) {
            if (evt.evt == GMF_EVT_FINISHED) {
                printf("[AUDIO] EOF id=%d\r\n", evt.track + 1);
                snap_set_state(AUDIO_STATE_STOPPED, evt.track, "");
            } else if (evt.evt == GMF_EVT_ERROR) {
                printf("[AUDIO] wav error: id=%d reason=gmf decode error\r\n", evt.track + 1);
                snap_set_state(AUDIO_STATE_ERROR, evt.track, "gmf decode error");
            }
        }

        /* 2. 处理 UI 命令（带超时，便于周期采样最小空闲堆） */
        if (xQueueReceive(s_cmd_q, &msg, pdMS_TO_TICKS(POLL_TICK_MS)) != pdTRUE) {
            tick_ms += POLL_TICK_MS;
            (void)gmf_backend_min_free_heap();  /* 周期内采样最小堆 */
            if (tick_ms >= STAT_INTERVAL_MS) {
                tick_ms = 0;
                audio_snapshot_t snap;
                audio_get_snapshot(&snap);
                printf("[AUDIO] STAT state=%d track=%d vol=%d min_heap=%lu err_cnt=%lu\r\n",
                       (int)snap.state, s_track + 1, snap.volume,
                       (unsigned long)gmf_backend_min_free_heap(),
                       (unsigned long)gmf_backend_error_count());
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
        case AUDIO_CMD_TOGGLE:
            if (st == AUDIO_STATE_PLAYING) {
                gmf_backend_pause();
                snap_set_state(AUDIO_STATE_PAUSED, s_track, "");
                printf("[AUDIO] pause id=%d\r\n", s_track + 1);
            } else if (st == AUDIO_STATE_PAUSED) {
                gmf_backend_resume();
                snap_set_state(AUDIO_STATE_PLAYING, s_track, "");
                printf("[AUDIO] resume id=%d\r\n", s_track + 1);
            } else {
                start_track(s_track >= 0 ? s_track : 0);
            }
            break;
        case AUDIO_CMD_PLAY:
            if (st == AUDIO_STATE_PAUSED) {
                gmf_backend_resume();
                snap_set_state(AUDIO_STATE_PLAYING, s_track, "");
                printf("[AUDIO] resume id=%d\r\n", s_track + 1);
            } else if (st == AUDIO_STATE_PLAYING) {
                /* 已在播放，忽略 */
            } else {
                start_track(s_track >= 0 ? s_track : 0);
            }
            break;
        case AUDIO_CMD_PAUSE:
            if (st == AUDIO_STATE_PLAYING) {
                gmf_backend_pause();
                snap_set_state(AUDIO_STATE_PAUSED, s_track, "");
                printf("[AUDIO] pause id=%d\r\n", s_track + 1);
            }
            break;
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
            start_track((int)msg.arg);
            break;
        case AUDIO_CMD_RESCAN:
            printf("[AUDIO] rescan requested\r\n");
            rescan_storage();
            break;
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

void audio_play_index(int index)
{
    if (!s_cmd_q) {
        return;
    }
    audio_msg_t m = {.cmd = (uint8_t)AUDIO_CMD_PLAY_INDEX, .arg = (int16_t)index};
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
    /* 优先级 3 < LVGL 任务 6，避免抢占 UI 刷新 */
    BaseType_t ok = xTaskCreate(audio_task, "audio_task", AUDIO_TASK_STACK, NULL, 3, NULL);
    if (ok != pdPASS) {
        printf("[AUDIO] create task failed\r\n");
    }
}
