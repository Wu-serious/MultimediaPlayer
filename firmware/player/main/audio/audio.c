#include "audio.h"

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "bsp/esp32_s31_korvo.h"   /* 已包含 bsp/audio.h / bsp/sdcard.h */
#include "sd_store.h"
#include "wav.h"

#define VOL_DEFAULT      55        /* 0~100，与出厂示例一致 */
#define VOL_STEP         10
#define OUT_FRAMES       512       /* 每块 512 帧 @44.1k ≈ 11.6ms */
#define QUEUE_LEN        16
#define AUDIO_TASK_STACK 6144
#define STAT_INTERVAL_S  5         /* 每 5 秒打印一次 STAT */

typedef struct {
    uint8_t cmd;
    int16_t arg;
} audio_msg_t;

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
static esp_codec_dev_handle_t s_spk = NULL;
static bool s_codec_open = false;
static int  s_codec_rate = 0;

/* 扫描结果暂存（仅音频任务访问） */
static sd_file_t s_files[SD_STORE_MAX_FILES];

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
    sd_store_unmount();
    esp_err_t ret = sd_store_mount();

    int count = 0;
    if (ret == ESP_OK) {
        count = sd_store_scan_wav(s_files, SD_STORE_MAX_FILES);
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
        snprintf(s_snap.message, sizeof(s_snap.message), "no wav files");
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

    printf("[SD] rescan done: mount_ok=%d tracks=%d message=%s\r\n",
           ret == ESP_OK ? 1 : 0, kept,
           ret != ESP_OK ? "no sd card" : (kept == 0 ? "no wav files" : "ok"));
}

/* ------------------------------------------------------------------ codec */

static int codec_ensure_open(uint32_t rate)
{
    if (s_codec_open && s_codec_rate == (int)rate) {
        return 0;
    }
    if (s_codec_open) {
        esp_codec_dev_close(s_spk);
        s_codec_open = false;
    }

    esp_codec_dev_sample_info_t fs = {
        .sample_rate     = rate,
        .bits_per_sample = 16,
        .channel         = 2,
        .channel_mask    = 0,
    };
    int ret = esp_codec_dev_open(s_spk, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        printf("[AUDIO] codec open failed rate=%lu ret=%d\r\n", (unsigned long)rate, ret);
        return -1;
    }
    s_codec_rate = (int)rate;
    s_codec_open = true;
    int vol = snap_get_volume();
    esp_codec_dev_set_out_vol(s_spk, vol);
    printf("[AUDIO] codec opened: rate=%lu bits=16 out_ch=2 vol=%d\r\n",
           (unsigned long)rate, vol);
    return 0;
}

static void apply_volume(int vol)
{
    if (s_codec_open && s_spk) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
}

/* ------------------------------------------------------------------ 播放 */

static bool start_track(int index, FILE **out_fp, wav_info_t *out_info,
                        uint32_t *out_played, uint32_t *out_next_stat)
{
    audio_snapshot_t snap;
    audio_get_snapshot(&snap);

    if (index < 0 || index >= snap.track_count) {
        printf("[AUDIO] invalid index=%d count=%d\r\n", index, snap.track_count);
        snap_set_state(AUDIO_STATE_ERROR, -1, "invalid id");
        return false;
    }

    char path[SD_STORE_NAME_LEN + 16];
    snprintf(path, sizeof(path), SD_STORE_MOUNT_POINT "/%s", snap.names[index]);

    /* 4. 处理文件打开失败：报 ERROR，不崩溃 */
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        printf("[AUDIO] open failed: %s\r\n", path);
        snap_set_state(AUDIO_STATE_ERROR, index, "open failed");
        return false;
    }

    wav_info_t info;
    char err[32] = {0};
    if (wav_parse(fp, &info, err, sizeof(err)) != 0) {
        printf("[AUDIO] wav error: id=%d file=%s reason=%s\r\n", index + 1, snap.names[index], err);
        fclose(fp);
        snap_set_state(AUDIO_STATE_ERROR, index, err);
        return false;
    }

    if (codec_ensure_open(info.sample_rate) != 0) {
        fclose(fp);
        snap_set_state(AUDIO_STATE_ERROR, index, "codec open failed");
        return false;
    }
    apply_volume(snap_get_volume());

    if (fseek(fp, (long)info.data_offset, SEEK_SET) != 0) {
        printf("[AUDIO] seek failed: %s\r\n", path);
        fclose(fp);
        snap_set_state(AUDIO_STATE_ERROR, index, "seek failed");
        return false;
    }

    *out_fp = fp;
    *out_info = info;
    *out_played = 0;
    *out_next_stat = (uint32_t)info.sample_rate * STAT_INTERVAL_S * (uint32_t)info.channels * 2u;

    snap_set_state(AUDIO_STATE_PLAYING, index, "");
    printf("[AUDIO] PLAY id=%d file=%s rate=%lu ch=%u bits=%u data=%lu\r\n",
           index + 1, snap.names[index],
           (unsigned long)info.sample_rate, (unsigned)info.channels,
           (unsigned)info.bits, (unsigned long)info.data_size);
    return true;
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

    /* 1~2. 初次挂载 SD 卡、扫描并过滤 WAV、建立 ID */
    rescan_storage();

    FILE *fp = NULL;
    wav_info_t info;
    int track = -1;
    uint32_t played = 0;
    uint32_t next_stat = 0;
    uint32_t cmd_count = 0;
    audio_msg_t msg;

    static int16_t inbuf[OUT_FRAMES * 2];    /* 输入最多 2ch × 512 帧 */
    static int16_t outbuf[OUT_FRAMES * 2];   /* 输出固定 2ch × 512 帧 */
    static int16_t zeros[OUT_FRAMES * 2];    /* 暂停时输出静音，保持 I2S 流 */

    for (;;) {
        audio_state_t st;
        portENTER_CRITICAL(&s_lock);
        st = s_snap.state;
        portEXIT_CRITICAL(&s_lock);

        /* ---------- 空闲 / 停止 / 错误：阻塞等命令 ---------- */
        if (st != AUDIO_STATE_PLAYING && st != AUDIO_STATE_PAUSED) {
            if (xQueueReceive(s_cmd_q, &msg, portMAX_DELAY) != pdTRUE) {
                continue;
            }
            cmd_count++;
            printf("[AUDIO] cmd=%d arg=%d total=%lu\r\n",
                   (int)msg.cmd, (int)msg.arg, (unsigned long)cmd_count);

            switch ((audio_cmd_t)msg.cmd) {
            case AUDIO_CMD_TOGGLE:
            case AUDIO_CMD_PLAY:
            case AUDIO_CMD_PLAY_INDEX: {
                int idx;
                if (msg.cmd == AUDIO_CMD_PLAY_INDEX) {
                    idx = (int)msg.arg;
                } else {
                    audio_snapshot_t snap;
                    audio_get_snapshot(&snap);
                    idx = (track >= 0) ? track : (snap.track_count > 0 ? 0 : -1);
                }
                if (idx >= 0) {
                    if (start_track(idx, &fp, &info, &played, &next_stat)) {
                        track = idx;
                    }
                } else {
                    printf("[AUDIO] no track to play\r\n");
                }
                break;
            }
            case AUDIO_CMD_PAUSE:
                break;   /* 已停止，无需处理 */
            case AUDIO_CMD_VOL_UP: {
                int v = snap_adjust_volume(VOL_STEP);
                apply_volume(v);
                printf("[AUDIO] vol=%d\r\n", v);
                break;
            }
            case AUDIO_CMD_VOL_DOWN: {
                int v = snap_adjust_volume(-VOL_STEP);
                apply_volume(v);
                printf("[AUDIO] vol=%d\r\n", v);
                break;
            }
            case AUDIO_CMD_RESCAN:
                printf("[AUDIO] rescan requested\r\n");
                rescan_storage();
                track = -1;
                break;
            default:
                break;
            }
            continue;
        }

        /* ---------- 播放 / 暂停：先排空命令队列 ---------- */
        bool restart = false;
        int  restart_idx = -1;
        bool do_rescan = false;
        while (xQueueReceive(s_cmd_q, &msg, 0) == pdTRUE) {
            cmd_count++;
            printf("[AUDIO] cmd=%d arg=%d total=%lu\r\n",
                   (int)msg.cmd, (int)msg.arg, (unsigned long)cmd_count);
            switch ((audio_cmd_t)msg.cmd) {
            case AUDIO_CMD_TOGGLE:
                if (st == AUDIO_STATE_PLAYING) {
                    snap_set_state(AUDIO_STATE_PAUSED, track, "");
                    st = AUDIO_STATE_PAUSED;
                    printf("[AUDIO] pause id=%d\r\n", track + 1);
                } else {
                    snap_set_state(AUDIO_STATE_PLAYING, track, "");
                    st = AUDIO_STATE_PLAYING;
                    printf("[AUDIO] resume id=%d\r\n", track + 1);
                }
                break;
            case AUDIO_CMD_PLAY:
                if (st != AUDIO_STATE_PLAYING) {
                    snap_set_state(AUDIO_STATE_PLAYING, track, "");
                    st = AUDIO_STATE_PLAYING;
                }
                break;
            case AUDIO_CMD_PAUSE:
                if (st != AUDIO_STATE_PAUSED) {
                    snap_set_state(AUDIO_STATE_PAUSED, track, "");
                    st = AUDIO_STATE_PAUSED;
                }
                break;
            case AUDIO_CMD_VOL_UP: {
                int v = snap_adjust_volume(VOL_STEP);
                apply_volume(v);
                printf("[AUDIO] vol=%d\r\n", v);
                break;
            }
            case AUDIO_CMD_VOL_DOWN: {
                int v = snap_adjust_volume(-VOL_STEP);
                apply_volume(v);
                printf("[AUDIO] vol=%d\r\n", v);
                break;
            }
            case AUDIO_CMD_PLAY_INDEX:
                restart = true;
                restart_idx = (int)msg.arg;
                break;
            case AUDIO_CMD_RESCAN:
                do_rescan = true;
                break;
            default:
                break;
            }
        }

        if (do_rescan) {
            if (fp) {
                fclose(fp);
                fp = NULL;
            }
            track = -1;
            rescan_storage();
            continue;
        }
        if (restart) {
            if (fp) {
                fclose(fp);
                fp = NULL;
            }
            if (start_track(restart_idx, &fp, &info, &played, &next_stat)) {
                track = restart_idx;
            } else {
                track = -1;
            }
            continue;
        }

        /* 暂停：持续写静音帧，保持 I2S 流不断；不消耗文件数据 */
        if (st == AUDIO_STATE_PAUSED) {
            int ret = esp_codec_dev_write(s_spk, zeros, sizeof(zeros));
            if (ret != ESP_CODEC_DEV_OK) {
                printf("[AUDIO] write failed (paused): %d\r\n", ret);
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            continue;
        }

        if (!fp) {
            snap_set_state(AUDIO_STATE_STOPPED, track, "");
            continue;
        }

        /* 3. 分块读取 WAV PCM：每次 512 帧，mono 复制到 L/R，stereo 直通 */
        uint32_t frame_bytes = (uint32_t)info.channels * 2u;
        uint32_t remaining = info.data_size - played;
        uint32_t avail_frames = remaining / frame_bytes;
        if (avail_frames == 0) {
            printf("[AUDIO] EOF id=%d played=%lu/%lu\r\n",
                   track + 1, (unsigned long)played, (unsigned long)info.data_size);
            fclose(fp);
            fp = NULL;
            snap_set_state(AUDIO_STATE_STOPPED, track, "");
            continue;
        }
        if (avail_frames > OUT_FRAMES) {
            avail_frames = OUT_FRAMES;
        }

        size_t got = fread(inbuf, frame_bytes, avail_frames, fp);
        if (got == 0) {
            if (ferror(fp)) {
                printf("[AUDIO] read error id=%d\r\n", track + 1);
                fclose(fp);
                fp = NULL;
                snap_set_state(AUDIO_STATE_ERROR, track, "read error");
            } else {
                printf("[AUDIO] EOF id=%d played=%lu/%lu\r\n",
                       track + 1, (unsigned long)played, (unsigned long)info.data_size);
                fclose(fp);
                fp = NULL;
                snap_set_state(AUDIO_STATE_STOPPED, track, "");
            }
            continue;
        }

        if (info.channels == 1) {
            for (size_t i = 0; i < got; i++) {
                int16_t s = inbuf[i];
                outbuf[i * 2] = s;
                outbuf[i * 2 + 1] = s;
            }
        } else {
            memcpy(outbuf, inbuf, got * frame_bytes);
        }

        int ret = esp_codec_dev_write(s_spk, outbuf, (int)(got * 4u));
        if (ret != ESP_CODEC_DEV_OK) {
            printf("[AUDIO] write failed: %d (id=%d)\r\n", ret, track + 1);
            fclose(fp);
            fp = NULL;
            snap_set_state(AUDIO_STATE_ERROR, track, "write failed");
            continue;
        }
        played += (uint32_t)(got * frame_bytes);

        if (played >= next_stat) {
            next_stat += (uint32_t)info.sample_rate * STAT_INTERVAL_S * frame_bytes;
            audio_snapshot_t snap;
            audio_get_snapshot(&snap);
            printf("[AUDIO] STAT state=%d track=%d vol=%d played=%lu/%lu\r\n",
                   (int)snap.state, track + 1, snap.volume,
                   (unsigned long)played, (unsigned long)info.data_size);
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
    if (!s_cmd_q) {
        printf("[AUDIO] create queue failed\r\n");
        return;
    }
    /* 优先级 3 < LVGL 任务 6，避免抢占 UI 刷新 */
    BaseType_t ok = xTaskCreate(audio_task, "audio_task", AUDIO_TASK_STACK, NULL, 3, NULL);
    if (ok != pdPASS) {
        printf("[AUDIO] create task failed\r\n");
    }
}
