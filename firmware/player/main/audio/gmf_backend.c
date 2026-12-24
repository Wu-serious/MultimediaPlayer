#include "gmf_backend.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_heap_caps.h"

#include "bsp/esp32_s31_korvo.h"
#include "esp_gmf_element.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_task.h"
#include "esp_gmf_audio_helper.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_io_codec_dev.h"
#include "gmf_loader_setup_defaults.h"

#define GMF_TASK_STACK  8192
#define GMF_TASK_PRIO   5
#define GMF_TASK_CORE   0

/* 常驻 GMF 资源：pool / task / pipeline 只在 init 时创建一次，
   切歌通过 stop -> reset -> set_in_uri -> reconfig -> loading_jobs -> run 复用，
   避免反复创建销毁带来的堆碎片与旧歌残留。 */
static esp_codec_dev_handle_t   s_spk = NULL;
static gmf_event_cb_t           s_cb = NULL;
static void                    *s_cb_ctx = NULL;

static esp_gmf_pool_handle_t    s_pool = NULL;
static esp_gmf_task_handle_t    s_task = NULL;
static esp_gmf_pipeline_handle_t s_pipe = NULL;
static esp_gmf_element_handle_t s_dec = NULL;

static int      s_track_index = -1;   /* 当前播放曲目的列表下标，事件透传 */
static bool     s_active = false;     /* 管线是否处于 run/active 状态 */
static bool     s_user_stopping = false; /* 主动 stop，抑制由此产生的 STOPPED 事件 */
static uint32_t s_min_free_heap = UINT32_MAX;
static uint32_t s_error_count = 0;

static void sample_heap(void)
{
    uint32_t h = (uint32_t)esp_get_minimum_free_heap_size();
    if (h < s_min_free_heap) {
        s_min_free_heap = h;
    }
}

/* GMF 事件回调运行在 GMF 任务上下文：只做轻量操作（采样堆 + 透传事件）。 */
static esp_gmf_err_t gmf_event_handler(esp_gmf_event_pkt_t *event, void *ctx)
{
    (void)ctx;
    sample_heap();
    if (event->type != ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        return ESP_GMF_ERR_OK;
    }

    int sub = event->sub;
    if (sub == ESP_GMF_EVENT_STATE_FINISHED) {
        s_active = false;
        if (s_cb) {
            s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_ERROR) {
        s_active = false;
        s_error_count++;
        printf("[AUDIO] GMF pipeline ERROR (err_cnt=%lu)\r\n", (unsigned long)s_error_count);
        if (s_cb) {
            s_cb(GMF_EVT_ERROR, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_STOPPED && !s_user_stopping) {
        s_active = false;
        if (s_cb) {
            s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
        }
    }
    return ESP_GMF_ERR_OK;
}

esp_err_t gmf_backend_init(esp_codec_dev_handle_t spk, gmf_event_cb_t cb, void *ctx)
{
    s_spk = spk;
    s_cb = cb;
    s_cb_ctx = ctx;
    s_min_free_heap = UINT32_MAX;
    s_error_count = 0;

    esp_gmf_err_t ret = esp_gmf_pool_init(&s_pool);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf pool init failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    gmf_loader_setup_io_default(s_pool);
    gmf_loader_setup_audio_codec_default(s_pool);
    gmf_loader_setup_audio_effects_default(s_pool);

    const char *name[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt"};
    ret = esp_gmf_pool_new_pipeline(s_pool, "io_file", name,
                                    sizeof(name) / sizeof(char *), "io_codec_dev", &s_pipe);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf new pipeline failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(s_pipe), s_spk);
    esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);

    esp_gmf_task_cfg_t cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    cfg.thread.stack = GMF_TASK_STACK;
    cfg.thread.prio = GMF_TASK_PRIO;
    cfg.thread.core = GMF_TASK_CORE;
    ret = esp_gmf_task_init(&cfg, &s_task);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf task init failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    esp_gmf_pipeline_bind_task(s_pipe, s_task);
    esp_gmf_pipeline_set_event(s_pipe, gmf_event_handler, NULL);
    sample_heap();
    printf("[AUDIO] GMF backend ready: io_file -> aud_dec -> 3x cvt -> io_codec_dev\r\n");
    return ESP_OK;
}

esp_err_t gmf_backend_play(const char *path, int track_index)
{
    if (!s_pipe || !path) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 切歌前先停掉旧流并复位，确保不残留上一首的缓冲/解码状态（W04 T2） */
    if (s_active) {
        s_user_stopping = true;
        esp_gmf_pipeline_stop(s_pipe);
        s_user_stopping = false;
        esp_gmf_pipeline_reset(s_pipe);
        s_active = false;
    }

    s_track_index = track_index;

    /* 按 URI 扩展名重配解码器（MP3 / WAV 统一入口） */
    esp_gmf_info_sound_t info = {0};
    esp_gmf_err_t ret = esp_gmf_audio_helper_get_audio_type_by_uri(path, &info.format_id);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf unsupported uri: %s\r\n", path);
        s_error_count++;
        return ESP_FAIL;
    }
    ret = esp_gmf_audio_dec_reconfig_by_sound_info(s_dec, &info);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf dec reconfig failed: %d\r\n", ret);
        s_error_count++;
        return ESP_FAIL;
    }

    esp_gmf_pipeline_set_in_uri(s_pipe, path);
    esp_gmf_pipeline_loading_jobs(s_pipe);
    s_active = true;
    ret = esp_gmf_pipeline_run(s_pipe);
    sample_heap();
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf pipeline run failed: %d\r\n", ret);
        s_active = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t gmf_backend_pause(void)
{
    if (s_pipe && s_active) {
        return esp_gmf_pipeline_pause(s_pipe);
    }
    return ESP_OK;
}

esp_err_t gmf_backend_resume(void)
{
    if (s_pipe && s_active) {
        return esp_gmf_pipeline_resume(s_pipe);
    }
    return ESP_OK;
}

esp_err_t gmf_backend_stop(void)
{
    if (s_pipe && s_active) {
        s_user_stopping = true;
        esp_gmf_err_t ret = esp_gmf_pipeline_stop(s_pipe);
        s_user_stopping = false;
        esp_gmf_pipeline_reset(s_pipe);
        s_active = false;
        return ret;
    }
    return ESP_OK;
}

void gmf_backend_set_volume(int vol)
{
    if (s_spk) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
}

uint32_t gmf_backend_min_free_heap(void)
{
    sample_heap();
    return s_min_free_heap;
}

uint32_t gmf_backend_error_count(void)
{
    return s_error_count;
}
