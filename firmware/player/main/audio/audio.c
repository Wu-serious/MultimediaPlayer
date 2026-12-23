#include "audio.h"

#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "bsp/esp32_s31_korvo.h"   /* 已包含 bsp/audio.h */

#define SAMPLE_RATE   BSP_AUDIO_DEFAULT_SAMPLE_RATE      /* 48000 */
#define BITS          BSP_AUDIO_DEFAULT_BITS_PER_SAMPLE  /* 16 */
#define CHANNELS      BSP_AUDIO_DEFAULT_CHANNELS         /* 2 */
#define TONE_HZ       440.0f        /* A4 标准音 */
#define AMPLITUDE_MAX 8000          /* 满音量峰值 <32767，防破音 */
#define VOL_DEFAULT   55            /* 0~100，与出厂示例一致 */
#define VOL_STEP      10
#define FRAMES        2400          /* 每次写 2400 帧 = 50ms */
#define QUEUE_LEN     16
#define REPORT_BLOCKS 200           /* 200 * 50ms = 10s 打印一次状态 */

/* 共享状态：由音频任务写、UI 读，用临界区保护 */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool         s_playing = false;   /* 默认暂停，上电不发声 */
static int          s_volume = VOL_DEFAULT;

static QueueHandle_t s_cmd_q = NULL;

static void set_volume(int vol)
{
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    portENTER_CRITICAL(&s_lock);
    s_volume = vol;
    portEXIT_CRITICAL(&s_lock);
}

void audio_get_status(bool *playing, int *volume)
{
    portENTER_CRITICAL(&s_lock);
    if (playing) *playing = s_playing;
    if (volume)  *volume  = s_volume;
    portEXIT_CRITICAL(&s_lock);
}

void audio_send_cmd(audio_cmd_t cmd)
{
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &cmd, 0);   /* 非阻塞，UI 回调不等待 */
    }
}

static void audio_task(void *arg)
{
    (void)arg;

    /* 1. 初始化扬声器 codec（内部自动完成 I2C + I2S + PA 功放 GPIO7） */
    esp_codec_dev_handle_t spk = bsp_audio_codec_speaker_init();
    if (!spk) {
        printf("[AUDIO] speaker init failed\r\n");
        vTaskDelete(NULL);
        return;
    }

    /* 2. 打开输出：48kHz / 16bit / 立体声 */
    esp_codec_dev_sample_info_t fs = {
        .sample_rate     = SAMPLE_RATE,
        .bits_per_sample = BITS,
        .channel         = CHANNELS,
        .channel_mask    = 0,
    };
    int ret = esp_codec_dev_open(spk, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        printf("[AUDIO] open speaker failed: %d\r\n", ret);
        vTaskDelete(NULL);
        return;
    }
    esp_codec_dev_set_out_vol(spk, VOL_DEFAULT);

    static int16_t buf[FRAMES * CHANNELS];
    float phase = 0.0f;
    const float step = 2.0f * 3.1415926f * TONE_HZ / SAMPLE_RATE;
    uint32_t blocks = 0;
    uint32_t cmd_count = 0;

    printf("[AUDIO] ready: 440Hz tone, vol=%d, paused\r\n", VOL_DEFAULT);

    while (1) {
        /* 先排空队列里的所有命令 */
        audio_cmd_t cmd;
        while (xQueueReceive(s_cmd_q, &cmd, 0) == pdTRUE) {
            cmd_count++;
            portENTER_CRITICAL(&s_lock);
            switch (cmd) {
            case AUDIO_CMD_TOGGLE:
                s_playing = !s_playing;
                break;
            case AUDIO_CMD_PLAY:
                s_playing = true;
                break;
            case AUDIO_CMD_PAUSE:
                s_playing = false;
                break;
            case AUDIO_CMD_VOL_UP:
                s_volume += VOL_STEP;
                break;
            case AUDIO_CMD_VOL_DOWN:
                s_volume -= VOL_STEP;
                break;
            }
            if (s_volume < 0)  s_volume = 0;
            if (s_volume > 100) s_volume = 100;
            bool playing = s_playing;
            int  vol = s_volume;
            portEXIT_CRITICAL(&s_lock);

            esp_codec_dev_set_out_vol(spk, vol);
            printf("[AUDIO] cmd=%d playing=%d vol=%d (total_cmds=%lu)\r\n",
                   (int)cmd, playing, vol, (unsigned long)cmd_count);
        }

        bool playing;
        int vol;
        audio_get_status(&playing, &vol);

        if (playing) {
            int16_t amp = (int16_t)(AMPLITUDE_MAX * vol / 100);
            for (int i = 0; i < FRAMES; i++) {
                int16_t v = (int16_t)(amp * sinf(phase));
                buf[i * 2 + 0] = v;   /* 左声道 */
                buf[i * 2 + 1] = v;   /* 右声道 */
                phase += step;
                if (phase >= 2.0f * 3.1415926f) phase -= 2.0f * 3.1415926f;
            }
        } else {
            /* 暂停时写静音帧，保持 I2S 流不断、无 underrun 杂音 */
            memset(buf, 0, sizeof(buf));
        }

        /* 返回错误码：ESP_CODEC_DEV_OK(0) 为成功，write 自带按 I2S 速率的节流 */
        int n = esp_codec_dev_write(spk, buf, sizeof(buf));
        if (n != ESP_CODEC_DEV_OK) {
            printf("[AUDIO] write failed: %d\r\n", n);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* 每 10 秒打印一次状态，供 10 分钟无复位取证 */
        if (++blocks >= REPORT_BLOCKS) {
            blocks = 0;
            printf("[AUDIO] STAT playing=%d vol=%d cmds=%lu\r\n",
                   playing, vol, (unsigned long)cmd_count);
        }
    }

    esp_codec_dev_close(spk);
}

void audio_init(void)
{
    s_cmd_q = xQueueCreate(QUEUE_LEN, sizeof(audio_cmd_t));
    if (!s_cmd_q) {
        printf("[AUDIO] create queue failed\r\n");
        return;
    }
    /* 优先级 3 < LVGL 任务 6，避免抢占 UI 刷新 */
    BaseType_t ok = xTaskCreate(audio_task, "audio_task", 4096, NULL, 3, NULL);
    if (ok != pdPASS) {
        printf("[AUDIO] create task failed\r\n");
    }
}
