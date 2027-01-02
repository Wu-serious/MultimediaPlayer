/* W15 第2步：麦克风采集 + 60 秒 WAV 录音（T1 验证）
 * 方案 A：I2S 播放/采集统一 16kHz，BSP + GMF 输出均设为 16000。
 * 录音写入 /sdcard/music/w15_rec.wav（PCM16 双声道 16kHz），完成后触发本地歌曲重扫。
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "bsp/esp32_s31_korvo.h"
#include "esp_codec_dev.h"
#include "sd_store.h"
#include "audio.h"
#include "voice.h"
#include "esp_heap_caps.h"
#include "model_path.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_models.h"
#include "esp_afe_sr_iface.h"
#include "esp_wn_iface.h"

#define V_SR            16000
#define V_CH            2
#define V_BITS          16
#define V_FRAMES_READ   512
#define V_READ_BYTES    (V_FRAMES_READ * V_CH * (V_BITS / 8))
#define V_REC_PATH      "/sdcard/music/w15_rec.wav"
#define V_MIC_GAIN_DB   27.5f
#define V_MON_GAIN_DB   33.5f
#define V_WAKE_COOLDOWN_MS 1500
#define V_FEED_BATCH    4   /* 一次读 4 帧批量喂入，减少 AFE 内部空环告警 */

typedef enum { V_CMD_START = 1, V_CMD_STOP, V_CMD_MON_START, V_CMD_MON_STOP } v_cmd_t;

static QueueHandle_t s_q;
static TaskHandle_t  s_task;
static esp_codec_dev_handle_t s_mic;
static voice_snapshot_t s_snap;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_stop_req;
static volatile int  s_target_sec = 60;
static volatile int  s_wake_count = 0;
static int16_t s_buf[V_FRAMES_READ * V_CH];
/* audio_snapshot_t 内含 names[200][...] 约 8KB，不能放任务栈（voice_task 栈仅 8KB） */
static audio_snapshot_t s_aud_snap;

static void snap_set(voice_state_t st, const char *msg)
{
    taskENTER_CRITICAL(&s_mux);
    s_snap.state = st;
    if (msg) {
        snprintf(s_snap.msg, sizeof(s_snap.msg), "%s", msg);
    }
    taskEXIT_CRITICAL(&s_mux);
}

static void snap_update(int elapsed_ms, int rms0, int rms1, int pk0, int pk1, uint32_t frames)
{
    taskENTER_CRITICAL(&s_mux);
    s_snap.elapsed_ms = elapsed_ms;
    s_snap.ch0_rms = rms0;
    s_snap.ch1_rms = rms1;
    s_snap.peak0 = pk0;
    s_snap.peak1 = pk1;
    s_snap.frames = frames;
    taskEXIT_CRITICAL(&s_mux);
}

bool voice_get_snapshot(voice_snapshot_t *out)
{
    if (!out) return false;
    taskENTER_CRITICAL(&s_mux);
    *out = s_snap;
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

const char *voice_rec_path(void) { return V_REC_PATH; }

static void wav_header_write(FILE *f, uint32_t data_bytes)
{
    uint8_t h[44] = {0};
    uint32_t riff = 36 + data_bytes;
    uint32_t sr = V_SR;
    uint32_t br = V_SR * V_CH * (V_BITS / 8);
    uint16_t fmt = 1, ch = V_CH, align = V_CH * (V_BITS / 8), bits = V_BITS;
    uint32_t sub = 16;
    memcpy(h + 0, "RIFF", 4);
    memcpy(h + 4, &riff, 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    memcpy(h + 16, &sub, 4);
    memcpy(h + 20, &fmt, 2);
    memcpy(h + 22, &ch, 2);
    memcpy(h + 24, &sr, 4);
    memcpy(h + 28, &br, 4);
    memcpy(h + 32, &align, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &data_bytes, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), f);
}

static void do_record(void)
{
    int target = s_target_sec > 0 ? s_target_sec : 60;
    s_stop_req = false;

    taskENTER_CRITICAL(&s_mux);
    s_snap.duration_ms = target * 1000;
    s_snap.elapsed_ms = 0;
    s_snap.ch0_rms = s_snap.ch1_rms = 0;
    s_snap.peak0 = s_snap.peak1 = 0;
    s_snap.frames = 0;
    taskEXIT_CRITICAL(&s_mux);

    /* 录制前暂停音乐，避免外放被麦收录及 PA 干扰 */
    if (audio_get_snapshot(&s_aud_snap) && s_aud_snap.state == AUDIO_STATE_PLAYING) {
        audio_send_cmd(AUDIO_CMD_PAUSE);
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    if (!s_mic) {
        s_mic = bsp_audio_codec_microphone_init();
    }
    if (!s_mic) {
        printf("[VOICE] mic init failed\r\n");
        snap_set(VOICE_STATE_ERROR, "麦克风初始化失败");
        return;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = V_SR,
        .bits_per_sample = V_BITS,
        .channel = V_CH,
        .channel_mask = 0,
        .mclk_multiple = 0,
    };
    int ret = esp_codec_dev_open(s_mic, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        printf("[VOICE] mic open failed: %d\r\n", ret);
        snap_set(VOICE_STATE_ERROR, "麦克风打开失败");
        return;
    }
    esp_codec_dev_set_in_gain(s_mic, V_MIC_GAIN_DB);

    FILE *f = fopen(V_REC_PATH, "wb");
    if (!f) {
        printf("[VOICE] open file failed: %s\r\n", V_REC_PATH);
        esp_codec_dev_close(s_mic);
        snap_set(VOICE_STATE_ERROR, "录音文件创建失败");
        return;
    }
    wav_header_write(f, 0);
    printf("[VOICE] rec start: %s sr=%d ch=%d bits=%d gain=%.1fdB target=%ds\r\n",
           V_REC_PATH, V_SR, V_CH, V_BITS, (double)V_MIC_GAIN_DB, target);
    snap_set(VOICE_STATE_RECORDING, "录制中...");

    uint32_t frames = 0;
    uint32_t win_frames = 0;
    uint64_t win_sq0 = 0, win_sq1 = 0;
    uint64_t tot_sq0 = 0, tot_sq1 = 0;
    int win_pk0 = 0, win_pk1 = 0;
    int tot_pk0 = 0, tot_pk1 = 0;
    int err_cnt = 0;
    TickType_t t_start = xTaskGetTickCount();

    while (!s_stop_req) {
        ret = esp_codec_dev_read(s_mic, s_buf, V_READ_BYTES);
        if (ret != ESP_CODEC_DEV_OK) {
            if (++err_cnt >= 10) {
                printf("[VOICE] mic read failed %d times (ret=%d)\r\n", err_cnt, ret);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        err_cnt = 0;
        fwrite(s_buf, 1, V_READ_BYTES, f);
        frames += V_FRAMES_READ;
        win_frames += V_FRAMES_READ;
        for (int i = 0; i < V_FRAMES_READ; i++) {
            int l = s_buf[i * 2];
            int r = s_buf[i * 2 + 1];
            win_sq0 += (uint64_t)((int64_t)l * l);
            win_sq1 += (uint64_t)((int64_t)r * r);
            int al = l < 0 ? -l : l;
            int ar = r < 0 ? -r : r;
            if (al > win_pk0) win_pk0 = al;
            if (ar > win_pk1) win_pk1 = ar;
            if (al > tot_pk0) tot_pk0 = al;
            if (ar > tot_pk1) tot_pk1 = ar;
        }
        if (win_frames >= V_SR) {
            int rms0 = (int)(sqrtf((float)win_sq0 / (float)win_frames) + 0.5f);
            int rms1 = (int)(sqrtf((float)win_sq1 / (float)win_frames) + 0.5f);
            tot_sq0 += win_sq0;
            tot_sq1 += win_sq1;
            uint32_t ms = (uint32_t)((uint64_t)frames * 1000u / V_SR);
            printf("[VOICE] rec t=%u.%us ch0_rms=%d ch1_rms=%d pk0=%d pk1=%d\r\n",
                   (unsigned)(ms / 1000), (unsigned)((ms % 1000) / 100), rms0, rms1, win_pk0, win_pk1);
            snap_update((int)ms, rms0, rms1, win_pk0, win_pk1, frames);
            win_frames = 0;
            win_sq0 = win_sq1 = 0;
            win_pk0 = win_pk1 = 0;
        }
        if (frames >= (uint32_t)target * V_SR) {
            break;
        }
    }

    uint32_t data_bytes = frames * V_CH * (V_BITS / 8);
    wav_header_write(f, data_bytes);
    fflush(f);
    fclose(f);
    esp_codec_dev_close(s_mic);

    uint32_t dur_ms = (uint32_t)((uint64_t)frames * 1000u / V_SR);
    int rms0 = frames ? (int)(sqrtf((float)tot_sq0 / (float)frames) + 0.5f) : 0;
    int rms1 = frames ? (int)(sqrtf((float)tot_sq1 / (float)frames) + 0.5f) : 0;
    (void)t_start;
    printf("[VOICE] rec done: frames=%u dur_ms=%u bytes=%u ch0_rms=%d ch1_rms=%d pk0=%d pk1=%d\r\n",
           (unsigned)frames, (unsigned)dur_ms, (unsigned)data_bytes, rms0, rms1, tot_pk0, tot_pk1);
    snap_update((int)dur_ms, rms0, rms1, tot_pk0, tot_pk1, frames);
    snap_set(VOICE_STATE_DONE, "录音完成，可在音乐列表播放 w15_rec.wav");
    audio_send_cmd(AUDIO_CMD_RESCAN);
}

static void do_monitor(void);

static void voice_task(void *arg)
{
    (void)arg;
    for (;;) {
        int cmd = 0;
        if (xQueueReceive(s_q, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (cmd == V_CMD_START) {
            do_record();
        } else if (cmd == V_CMD_MON_START) {
            do_monitor();
        }
    }
}

/* ---- W15 第3步：AFE + WakeNet（你好小智）连续监听 ---- */

static void snap_mon_update(int elapsed_ms, int wake_count)
{
    taskENTER_CRITICAL(&s_mux);
    s_snap.elapsed_ms = elapsed_ms;
    if (wake_count >= 0) {
        s_snap.wake_count = wake_count;
    }
    taskEXIT_CRITICAL(&s_mux);
}

static void do_monitor(void)
{
    s_stop_req = false;
    s_wake_count = 0;
    taskENTER_CRITICAL(&s_mux);
    s_snap.wake_count = 0;
    s_snap.elapsed_ms = 0;
    s_snap.duration_ms = 0;
    s_snap.ch0_rms = s_snap.ch1_rms = 0;
    s_snap.peak0 = s_snap.peak1 = 0;
    taskEXIT_CRITICAL(&s_mux);
    snap_set(VOICE_STATE_MONITORING, "监听中：请说「你好小智」");

    int16_t *feed_buf = NULL;
    srmodel_list_t *models = NULL;
    afe_config_t *cfg = NULL;
    const esp_afe_sr_iface_t *afe_if = NULL;
    esp_afe_sr_data_t *afe = NULL;
    bool mic_open = false;
    int err = 0;

    if (!s_mic) {
        s_mic = bsp_audio_codec_microphone_init();
    }
    if (!s_mic) {
        printf("[VOICE] mon mic init failed\r\n");
        snap_set(VOICE_STATE_ERROR, "麦克风初始化失败");
        return;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = V_SR,
        .bits_per_sample = V_BITS,
        .channel = V_CH,
        .channel_mask = 0,
        .mclk_multiple = 0,
    };
    if (esp_codec_dev_open(s_mic, &fs) != ESP_CODEC_DEV_OK) {
        printf("[VOICE] mon mic open failed\r\n");
        snap_set(VOICE_STATE_ERROR, "麦克风打开失败");
        return;
    }
    mic_open = true;
    /* 监听用更高增益（1m 语音实测仅 -50~-60dBFS，WakeNet 偏低）；录音保持 27.5dB 防近讲削顶 */
    esp_codec_dev_set_in_gain(s_mic, V_MON_GAIN_DB);

    models = esp_srmodel_init("model");
    if (!models) {
        printf("[VOICE] mon: srmodel load failed\r\n");
        err = 1;
        goto cleanup;
    }
    /* 双麦通道（FL/FR 对应 ch0/ch1），quiet 场景不需要参考通道 */
    cfg = afe_config_init("MM", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!cfg) {
        printf("[VOICE] mon: afe_config_init failed\r\n");
        err = 1;
        goto cleanup;
    }
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg->afe_perferred_core = 0;
    /* 双麦 SE(波束/BSS) 处理耗时超过 64ms/帧会导致 AFE feed 环形缓冲持续溢出（实测）；
       T2/T3 为安静 1m 唤醒与误唤醒统计，单通道 WakeNet 足够，关闭 SE 保证实时处理。 */
    cfg->se_init = false;
    /* 1m 正常音量语音电平偏低（-50~-60dBFS），开 AGC 按 WakeNet 模式自动增益 */
    cfg->agc_init = true;
    cfg->agc_mode = AFE_AGC_MODE_WAKENET;
    printf("[VOICE] mon cfg: aec=%d se=%d ns=%d vad=%d wn=%d agc=%d mode=%d model=%s\r\n",
           (int)cfg->aec_init, (int)cfg->se_init, (int)cfg->ns_init, (int)cfg->vad_init,
           (int)cfg->wakenet_init, (int)cfg->agc_init, (int)cfg->agc_mode,
           cfg->wakenet_model_name ? cfg->wakenet_model_name : "-");

    afe_if = esp_afe_handle_from_config(cfg);
    if (afe_if && afe_if->create_from_config) {
        afe = afe_if->create_from_config(cfg);
    }
    if (!afe) {
        printf("[VOICE] mon: AFE create failed\r\n");
        err = 1;
        goto cleanup;
    }
    /* 阈值 0.50 时放歌外放误唤醒过多（15min 9 次，vol -40~-48dBFS 音乐声直接进麦）；
       回调到 0.60（模型默认 0.596）平衡 T2 召回与 T3 误唤醒 */
    if (afe_if->set_wakenet_threshold) {
        afe_if->set_wakenet_threshold(afe, 1, 0.60f);
        printf("[VOICE] wakenet threshold -> 0.60\r\n");
    }
    int feed_chunk = afe_if->get_feed_chunksize(afe);
    int feed_ch = afe_if->get_feed_channel_num(afe);
    int feed_bytes = feed_chunk * feed_ch * (int)sizeof(int16_t);
    int read_bytes = feed_bytes * V_FEED_BATCH;
    feed_buf = (int16_t *)heap_caps_malloc(read_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!feed_buf) {
        feed_buf = (int16_t *)heap_caps_malloc(read_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (!feed_buf) {
        printf("[VOICE] mon: feed buf alloc failed (%d B)\r\n", read_bytes);
        err = 1;
        goto cleanup;
    }
    printf("[VOICE] mon start: feed_chunk=%d feed_ch=%d bytes=%d batch=%d\r\n",
           feed_chunk, feed_ch, feed_bytes, V_FEED_BATCH);

    TickType_t t0 = xTaskGetTickCount();
    TickType_t last_wake = 0;
    bool have_wake = false;
    int last_heart = -1;
    int err_cnt = 0;
    int iter = 0;
    while (!s_stop_req) {
        int ret = esp_codec_dev_read(s_mic, feed_buf, read_bytes);
        if (iter < 3) {
            printf("[VOICE] dbg iter=%d read ret=%d\r\n", iter, ret);
        }
        if (ret != ESP_CODEC_DEV_OK) {
            if (++err_cnt >= 10) {
                printf("[VOICE] mon read failed %d times (ret=%d)\r\n", err_cnt, ret);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        err_cnt = 0;
        for (int k = 0; k < V_FEED_BATCH && !s_stop_req; k++) {
            afe_if->feed(afe, feed_buf + k * feed_chunk * feed_ch);
        }
        if (iter < 3) {
            printf("[VOICE] dbg iter=%d fed %d bytes\r\n", iter, read_bytes);
        }
        /* 立即排空 AFE 输出队列，避免内部环形缓冲积压溢出（一次喂一帧、能取多少取多少）。
           注意：fetch_with_delay 超时不能传 0（esp-sr 内部视为永久等待，会饿死 feed），
           必须用有限的小超时；同时限制单次排空帧数，异常时保证 feed 不被饿死。 */
        int got = 0;
        for (;;) {
            afe_fetch_result_t *res = afe_if->fetch_with_delay(afe, pdMS_TO_TICKS(2));
            if (!res) {
                break;
            }
            got++;
            if (iter < 3 || got > 60) {
                printf("[VOICE] dbg fetch got=%d ret_value=%d state=%d\r\n",
                       got, res->ret_value, (int)res->wakeup_state);
            }
            /* 实测：fetch_with_delay 超时不是返回 NULL，而是返回 ret_value=-1 的结果对象，
               必须据此跳出，否则排空循环会空转、饿死 feed（Ringbuffer empty） */
            if (res->ret_value != 0) {
                break;
            }
            if (got >= V_FEED_BATCH + 16) {
                if (iter < 3) {
                    printf("[VOICE] dbg drain capped at %d\r\n", got);
                }
                break;
            }
            TickType_t now = xTaskGetTickCount();
            if (res->wakeup_state == WAKENET_DETECTED) {
                bool ok = true;
                if (have_wake) {
                    int gap = (int)((now - last_wake) * portTICK_PERIOD_MS);
                    if (gap < V_WAKE_COOLDOWN_MS) {
                        ok = false;
                    }
                }
                if (ok) {
                    have_wake = true;
                    last_wake = now;
                    s_wake_count++;
                    int elapsed = (int)((now - t0) * portTICK_PERIOD_MS);
                    printf("[W15][WAKE] count=%d t=%d.%03ds vol=%.1f word_idx=%d model_idx=%d\r\n",
                           s_wake_count, elapsed / 1000, elapsed % 1000,
                           (double)res->data_volume, res->wake_word_index, res->wakenet_model_index);
                    snap_mon_update(elapsed, s_wake_count);
                }
            }
        }
        if (iter < 3) {
            printf("[VOICE] dbg iter=%d drained got=%d\r\n", iter, got);
        }
        iter++;
        TickType_t now2 = xTaskGetTickCount();
        int elapsed = (int)((now2 - t0) * portTICK_PERIOD_MS);
        int sec = elapsed / 1000;
        if (sec != last_heart) {
            last_heart = sec;
            snap_mon_update(elapsed, -1);
            if (sec % 10 == 0) {
                printf("[W15][WAKE] heartbeat t=%ds wakes=%d\r\n", sec, s_wake_count);
            }
        }
    }

cleanup:
    if (feed_buf) {
        heap_caps_free(feed_buf);
    }
    if (afe && afe_if && afe_if->destroy) {
        afe_if->destroy(afe);
    }
    if (cfg) {
        afe_config_free(cfg);
    }
    if (models) {
        esp_srmodel_deinit(models);
    }
    if (mic_open) {
        esp_codec_dev_close(s_mic);
    }

    if (err) {
        snap_set(VOICE_STATE_ERROR, "唤醒监听初始化失败");
        return;
    }
    int dur_ms = (int)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
    printf("[W15][WAKE] monitor done: dur_ms=%d wake_count=%d\r\n", dur_ms, s_wake_count);
    snap_mon_update(dur_ms, s_wake_count);
    {
        char msg[64];
        snprintf(msg, sizeof(msg), "监听结束：%.1f 秒，唤醒 %d 次", dur_ms / 1000.0f, s_wake_count);
        snap_set(VOICE_STATE_IDLE, msg);
    }
}

void voice_init(void)
{
    memset(&s_snap, 0, sizeof(s_snap));
    s_snap.state = VOICE_STATE_IDLE;
    s_snap.duration_ms = 60000;
    snprintf(s_snap.msg, sizeof(s_snap.msg), "空闲");
    s_q = xQueueCreate(4, sizeof(int));
    if (!s_q) {
        printf("[VOICE] queue create failed\r\n");
        return;
    }
    BaseType_t ok = xTaskCreate(voice_task, "voice_task", 12288, NULL, 6, &s_task);
    if (ok != pdPASS) {
        printf("[VOICE] task create failed\r\n");
        return;
    }
    printf("[VOICE] init OK (mic rec 16kHz stereo, out=%s)\r\n", V_REC_PATH);
}

void voice_rec_start(int seconds)
{
    if (!s_q) return;
    s_target_sec = seconds > 0 ? seconds : 60;
    int cmd = V_CMD_START;
    xQueueSend(s_q, &cmd, 0);
}

void voice_rec_stop(void)
{
    s_stop_req = true;
}

void voice_monitor_start(void)
{
    if (!s_q) return;
    int cmd = V_CMD_MON_START;
    xQueueSend(s_q, &cmd, 0);
}

void voice_monitor_stop(void)
{
    s_stop_req = true;
}
