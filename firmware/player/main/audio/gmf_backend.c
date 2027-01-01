#include "gmf_backend.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_heap_caps.h"
#include "sdkconfig.h"

#include "bsp/esp32_s31_korvo.h"
#include "esp_gmf_element.h"
#include "esp_gmf_io.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_task.h"
#include "esp_gmf_audio_helper.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_audio_enc.h"
#include "esp_gmf_ch_cvt.h"
#include "esp_gmf_bit_cvt.h"
#include "esp_gmf_rate_cvt.h"
#include "esp_gmf_io_codec_dev.h"
#include "esp_gmf_io_bt.h"
#include "esp_gmf_io_http.h"
#include "esp_crt_bundle.h"
#include "esp_bt_audio_stream.h"
#include "bt_ctrl.h"
#include "gmf_loader_setup_defaults.h"

#define GMF_TASK_STACK  8192
/* 优先级必须高于 LVGL 刷新任务（6）：滑动画面时 LVGL 大范围重绘会抢占
   同核解码任务，导致 I2S 供数不及时、TX FIFO 欠载产生爆音/杂音。
   提到 8 后音频解码优先于 UI 刷新，同时仍低于 esp_timer/Wi-Fi 等系统任务。 */
#define GMF_TASK_PRIO   8
#define GMF_TASK_CORE   1   /* W14: 与 WiFi/BT/lwIP(core0) 分核，避免下载抢占导致爆音 */

/* 常驻 GMF 资源：pool / task / pipeline 只在 init 时创建一次，
   切歌通过 stop -> reset -> set_in_uri -> reconfig -> loading_jobs -> run 复用，
   避免反复创建销毁带来的堆碎片与旧歌残留。 */
static esp_codec_dev_handle_t   s_spk = NULL;
static gmf_event_cb_t           s_cb = NULL;
static void                    *s_cb_ctx = NULL;

static esp_gmf_pool_handle_t    s_pool = NULL;
static esp_gmf_task_handle_t    s_task = NULL;       /* 扬声器管线独立任务 */
static esp_gmf_task_handle_t    s_bt_task = NULL;    /* W07：蓝牙管线独立任务（避免共享 task 的 reset/job 互相干扰） */
static esp_gmf_task_handle_t    s_hspk_task = NULL;  /* W14：HTTP 流扬声器管线独立任务 */
static esp_gmf_task_handle_t    s_hbt_task = NULL;   /* W14：HTTP 流蓝牙管线独立任务 */
static esp_gmf_pipeline_handle_t s_spk_pipe = NULL;  /* 扬声器管线（io_file） */
static esp_gmf_pipeline_handle_t s_bt_pipe = NULL;   /* W07 蓝牙管线（io_file） */
static esp_gmf_pipeline_handle_t s_hspk_pipe = NULL; /* W14 HTTP 流扬声器管线（io_http） */
static esp_gmf_pipeline_handle_t s_hbt_pipe = NULL;  /* W14 HTTP 流蓝牙管线（io_http） */
static esp_gmf_pipeline_handle_t s_pipe = NULL;      /* 当前活动管线（指向上面四者之一） */
static bool                     s_active_is_http = false;
static volatile bool            s_bt_running = false; /* 蓝牙管线是否在运行 */
static volatile bool            s_bt_guard = false;   /* 蓝牙保护性停流：抑制其 STOPPED/FINISHED 事件上报 */
static esp_gmf_io_handle_t      s_bt_io = NULL;       /* 池中注册的 io_bt 原型（仅作工厂模板，管道实际用的是 dup 实例） */

/* W14 关键修正：esp_gmf_pool_new_io 会用 esp_gmf_obj_dupl 为每条管道复制一份新的 io_bt 实例，
 * 之前拿 s_bt_io（注册原型）做 set_discard/clear_stream 根本作用不到真正在跑的 io 上。
 * 必须从管道取 OUT 端的实际实例。 */
static esp_gmf_io_handle_t bt_out_io_of(esp_gmf_pipeline_handle_t pipe)
{
    return pipe ? ESP_GMF_PIPELINE_GET_OUT_INSTANCE(pipe) : NULL;
}
static esp_gmf_element_handle_t s_dec = NULL;        /* 当前活动管线的解码器 */
static gmf_out_t                s_route = GMF_OUT_SPEAKER;

static int      s_track_index = -1;   /* 当前播放曲目的列表下标，事件透传 */
static bool     s_active = false;     /* 管线是否处于 run/active 状态 */
static bool     s_user_stopping = false; /* 主动 stop，抑制由此产生的 STOPPED 事件 */
static uint32_t s_min_free_heap = UINT32_MAX;
static uint32_t s_error_count = 0;

/* W04 PA 电源门控：ES8389 PA 常开会放大空闲 I2S 总线模拟底噪，
   DAC mute / 音量 / pause 均压不住（只静音数字寄存器，PA 仍使能）。
   用 esp_codec_dev_open/close 控制 PA：仅管线 run 期间打开，
   停止/暂停/播完/出错时 close（disable_when_closed 默认 true →
   es8389_dac_enable(false) → es8389_pa_power(ES_PA_DISABLE)）。
   close 必须在 stop 之后、open 必须在 run 之前，故放在本模块统一管理。 */
static bool s_codec_opened = false;
static int  s_volume = 55;

static void codec_power(bool on)
{
    /* W07：走蓝牙耳机时不开板载 PA，避免扬声器与耳机同时出声；
       关 PA 无条件执行，保证切到 BT 路由时扬声器可靠静音。 */
    if (!s_spk) {
        return;
    }
    if (on && s_route != GMF_OUT_SPEAKER) {
        return;
    }
    if (on) {
        if (!s_codec_opened) {
            esp_codec_dev_sample_info_t fs = {
                .sample_rate     = CONFIG_GMF_AUDIO_EFFECT_RATE_CVT_DEST_RATE,
                .bits_per_sample = CONFIG_GMF_AUDIO_EFFECT_BIT_CVT_DEST_BITS,
                .channel         = CONFIG_GMF_AUDIO_EFFECT_CH_CVT_DEST_CH,
                .channel_mask    = 0,
            };
            if (esp_codec_dev_open(s_spk, &fs) == ESP_CODEC_DEV_OK) {
                s_codec_opened = true;
                esp_codec_dev_set_out_vol(s_spk, s_volume);
                printf("[AUDIO] codec open: PA on vol=%d\r\n", s_volume);
            } else {
                printf("[AUDIO] codec open failed\r\n");
            }
        }
    } else {
        if (s_codec_opened) {
            esp_codec_dev_close(s_spk);
            s_codec_opened = false;
            printf("[AUDIO] codec close: PA off\r\n");
        }
    }
}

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
    sample_heap();
    if (event->type != ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        return ESP_GMF_ERR_OK;
    }

    int sub = event->sub;
    bool is_http = (ctx != NULL); /* HTTP 流扬声器管线传非空标记 */
    if (sub == ESP_GMF_EVENT_STATE_FINISHED) {
        s_active = false;
        codec_power(false);
        if (s_cb) {
            s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_ERROR) {
        s_active = false;
        s_error_count++;
        codec_power(false);
        printf("[AUDIO] GMF%s pipeline ERROR (err_cnt=%lu)\r\n",
               is_http ? "(http)" : "", (unsigned long)s_error_count);
        if (s_cb) {
            s_cb(GMF_EVT_ERROR, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_STOPPED && !s_user_stopping) {
        s_active = false;
        codec_power(false);
        if (s_cb) {
            s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
        }
    }
    return ESP_GMF_ERR_OK;
}

/* W07：蓝牙管线专用事件回调（与扬声器管线解耦；保护性停流不上报给 UI 状态机）
 * 注意：http 蓝牙管线也复用本回调，但仅当其就是当前 s_pipe 时才向外发事件，
 * 防止非当前管线的停止事件误伤正在播放的管线。 */
static esp_gmf_err_t bt_event_handler(esp_gmf_event_pkt_t *event, void *ctx)
{
    (void)ctx;
    sample_heap();
    if (event->type != ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        return ESP_GMF_ERR_OK;
    }
    int sub = event->sub;
    bool is_http = (ctx != NULL); /* init 时蓝牙管线传非空标记 */
    if (sub == ESP_GMF_EVENT_STATE_FINISHED) {
        s_bt_running = false;
        s_active = false;
        if (!s_bt_guard && s_route == GMF_OUT_BT && s_cb) {
            s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_ERROR) {
        s_bt_running = false;
        s_active = false;
        s_error_count++;
        printf("[AUDIO] BT%s pipeline ERROR (err_cnt=%lu)\r\n",
               is_http ? "(http)" : "", (unsigned long)s_error_count);
        if (!s_bt_guard && s_route == GMF_OUT_BT && s_cb) {
            s_cb(GMF_EVT_ERROR, s_track_index, s_cb_ctx);
        }
    } else if (sub == ESP_GMF_EVENT_STATE_STOPPED) {
        s_bt_running = false;
        if (!s_bt_guard && !s_user_stopping && s_route == GMF_OUT_BT) {
            s_active = false;
            if (s_cb) {
                s_cb(GMF_EVT_FINISHED, s_track_index, s_cb_ctx);
            }
        }
    }
    return ESP_GMF_ERR_OK;
}

/* W07：蓝牙断开保护——无条件同步停止并复位蓝牙管线（可在 BT 事件上下文调用） */
void gmf_backend_stop_bt_sync(void)
{
    if (!s_bt_pipe && !s_hbt_pipe) {
        return;
    }
    s_bt_guard = true;
    {
        /* W14 修复：停蓝牙管线前先让两个蓝牙管道的 io_bt 进入“按帧节奏丢弃”并解绑 stream：
         * ①不再把 AAC 帧往已死的 A2DP data_q 塞（队列满时 release_write 会阻塞）；
         * ②不再访问 esp_bt_audio 即将销毁的 stream 对象（防 UAF）。 */
        esp_gmf_io_handle_t ios[2] = { bt_out_io_of(s_bt_pipe), bt_out_io_of(s_hbt_pipe) };
        for (int i = 0; i < 2; i++) {
            if (!ios[i]) continue;
            esp_gmf_io_bt_set_discard(ios[i], true);
            esp_gmf_io_bt_set_discard_pace(ios[i], 22000);
            esp_gmf_io_bt_clear_stream(ios[i]);
        }
    }
    /* W14 修复：旧代码无论哪个蓝牙管道在跑都只 stop s_bt_pipe（本地文件管道）。
     * 在线流式走的是 s_hbt_pipe（io_om_bt），断链时根本没被停掉 → 它的 GMF 任务一直阻塞在
     * release_write，音频任务又卡在 stop 调度里，导致之后所有歌都点不动。
     * 现在明确停“当前激活的那个蓝牙管道”，另一个同步 reset。 */
    if (s_pipe == s_bt_pipe || s_pipe == s_hbt_pipe) {
        if (s_active) {
            s_user_stopping = true;
            esp_gmf_pipeline_stop(s_pipe);
            s_user_stopping = false;
            s_active = false;
        }
        esp_gmf_pipeline_reset(s_pipe);
    }
    /* 非当前管道若曾运行过（异常残留）也尝试停+复位 */
    esp_gmf_pipeline_handle_t idle_bt = (s_pipe == s_bt_pipe) ? s_hbt_pipe
                                       : (s_pipe == s_hbt_pipe) ? s_bt_pipe : NULL;
    if (idle_bt) {
        if (s_bt_running && idle_bt != s_pipe) {
            esp_gmf_pipeline_stop(idle_bt);
        }
        esp_gmf_pipeline_reset(idle_bt);
    }
    s_bt_running = false;
    s_bt_guard = false;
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

    /* W07：注册蓝牙输出 IO（io_bt writer），供蓝牙管线末端绑定 A2DP stream */
    bt_io_cfg_t bt_tx_cfg = ESP_GMF_BT_IO_CFG_DEFAULT();
    bt_tx_cfg.dir = ESP_GMF_IO_DIR_WRITER;
    bt_tx_cfg.stream = NULL;
    esp_gmf_io_handle_t bt_io = NULL;
    s_bt_io = NULL;   /* W14：保存句柄，供断链时切换丢弃模式 */
    ret = esp_gmf_io_bt_init(&bt_tx_cfg, &bt_io);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf io_bt init failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    ret = esp_gmf_pool_register_io(s_pool, bt_io, NULL);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf register io_bt failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    s_bt_io = bt_io;

    const char *name[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt"};
    ret = esp_gmf_pool_new_pipeline(s_pool, "io_file", name,
                                    sizeof(name) / sizeof(char *), "io_codec_dev", &s_spk_pipe);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf new speaker pipeline failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(s_spk_pipe), s_spk);

    /* W07：蓝牙管线 io_file -> aud_dec -> aud_ch_cvt/aud_bit_cvt/aud_rate_cvt -> aud_enc -> io_bt
       aud_enc 复用 pool 中默认 AAC 编码器（CONFIG_GMF_AUDIO_CODEC_ENCODER_TYPE_AAC=y），
       播放前按耳机协商的 codec_info 重配。 */
    const char *bt_name[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt", "aud_enc"};
    ret = esp_gmf_pool_new_pipeline(s_pool, "io_file", bt_name,
                                    sizeof(bt_name) / sizeof(char *), "io_bt", &s_bt_pipe);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf new bt pipeline failed: %d\r\n", ret);
        return ESP_FAIL;
    }

    esp_gmf_task_cfg_t cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    cfg.thread.stack = GMF_TASK_STACK;
    cfg.thread.prio = GMF_TASK_PRIO;
    cfg.thread.core = GMF_TASK_CORE;
    ret = esp_gmf_task_init(&cfg, &s_task);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf task init failed: %d\r\n", ret);
        return ESP_FAIL;
    }
    esp_gmf_task_cfg_t bt_cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    bt_cfg.thread.stack = GMF_TASK_STACK;
    bt_cfg.thread.prio = GMF_TASK_PRIO;
    bt_cfg.thread.core = GMF_TASK_CORE;
    ret = esp_gmf_task_init(&bt_cfg, &s_bt_task);
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf bt task init failed: %d\r\n", ret);
        return ESP_FAIL;
    }

    esp_gmf_pipeline_bind_task(s_spk_pipe, s_task);
    esp_gmf_pipeline_set_event(s_spk_pipe, gmf_event_handler, NULL);
    esp_gmf_pipeline_bind_task(s_bt_pipe, s_bt_task);
    esp_gmf_pipeline_set_event(s_bt_pipe, bt_event_handler, NULL);

    /* W14：HTTP 流式管线（扬声器 io_http + 蓝牙 io_http，各自独立 task）。
     * 缓冲 128KB（约 8s@128kbps）放 PSRAM：WiFi 瞬断/其他请求抢占时不易欠载；
     * GMF 缓冲经 esp_gmf_oal_calloc 分配到 PSRAM。 */
    {
        /* 注册两个独立标签的 io_http reader，避免与默认 io_http 以及彼此复用同一 client 状态 */
        for (int k = 0; k < 2; k++) {
            http_io_cfg_t hcfg = HTTP_STREAM_CFG_DEFAULT();
            hcfg.dir = ESP_GMF_IO_DIR_READER;
            hcfg.crt_bundle_attach = esp_crt_bundle_attach;
            hcfg.io_cfg.buffer_cfg.buffer_size = 128 * 1024;
            hcfg.io_cfg.buffer_cfg.io_size = 8192;
            hcfg.io_cfg.thread.stack = 4096;
            hcfg.io_cfg.thread.stack_in_ext = true;
            hcfg.io_cfg.thread.core = 1;   /* 与 WiFi 分核 */
            hcfg.io_cfg.thread.prio = 9;   /* 高于 GMF(8)/LVGL(6)，及时喂满环形缓冲 */
            esp_gmf_io_handle_t hio = NULL;
            if (esp_gmf_io_http_init(&hcfg, &hio) == ESP_GMF_ERR_OK) {
                esp_gmf_obj_set_tag(hio, k == 0 ? "io_om_spk" : "io_om_bt");
                esp_gmf_pool_register_io(s_pool, hio, NULL);
            }
        }

        esp_gmf_task_cfg_t hcfg_spk = DEFAULT_ESP_GMF_TASK_CONFIG();
        hcfg_spk.thread.stack = GMF_TASK_STACK;
        hcfg_spk.thread.prio = GMF_TASK_PRIO;
        hcfg_spk.thread.core = GMF_TASK_CORE;
        hcfg_spk.thread.stack_in_ext = true;
        esp_gmf_task_init(&hcfg_spk, &s_hspk_task);

        const char *h_name[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt"};
        esp_gmf_pool_new_pipeline(s_pool, "io_om_spk", h_name,
                                  sizeof(h_name) / sizeof(char *), "io_codec_dev", &s_hspk_pipe);
        esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(s_hspk_pipe), s_spk);
        esp_gmf_pipeline_bind_task(s_hspk_pipe, s_hspk_task);
        esp_gmf_pipeline_set_event(s_hspk_pipe, gmf_event_handler, (void *)1);

        const char *bh_name[] = {"aud_dec", "aud_ch_cvt", "aud_bit_cvt", "aud_rate_cvt", "aud_enc"};
        esp_gmf_task_cfg_t hcfg_bt = DEFAULT_ESP_GMF_TASK_CONFIG();
        hcfg_bt.thread.stack = GMF_TASK_STACK;
        hcfg_bt.thread.prio = GMF_TASK_PRIO;
        hcfg_bt.thread.core = GMF_TASK_CORE;
        hcfg_bt.thread.stack_in_ext = true;
        esp_gmf_task_init(&hcfg_bt, &s_hbt_task);
        esp_gmf_pool_new_pipeline(s_pool, "io_om_bt", bh_name,
                                  sizeof(bh_name) / sizeof(char *), "io_bt", &s_hbt_pipe);
        esp_gmf_pipeline_bind_task(s_hbt_pipe, s_hbt_task);
        esp_gmf_pipeline_set_event(s_hbt_pipe, bt_event_handler, (void *)1);
        printf("[AUDIO] HTTP stream pipelines ready (spk=%p bt=%p)\r\n", (void *)s_hspk_pipe, (void *)s_hbt_pipe);
    }

    s_route = GMF_OUT_SPEAKER;
    s_pipe = s_spk_pipe;
    esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);
    bt_ctrl_set_stream_guard_cb(gmf_backend_stop_bt_sync);
    sample_heap();
    printf("[AUDIO] GMF backend ready: spk(io_codec_dev) + bt(io_bt, own task) pipelines\r\n");
    return ESP_OK;
}

void gmf_backend_stop_all_pipes(void);

esp_err_t gmf_backend_play(const char *path, int track_index)
{
    return gmf_backend_play_from(path, track_index, 0);
}

esp_err_t gmf_backend_play_from(const char *path, int track_index, uint32_t start_byte)
{
    if (!s_pipe || !path) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 切歌前先停掉旧流（仅 active 时），随后无条件复位管线。
       自然播完 FINISHED 后 s_active 已置 false，但各 element 仍停在 FINISHED 状态；
       若不 reset，loading_jobs 会因子元素非 INITIALIZED 返回 NOT_READY 而不注册 job，
       随后 pipeline_run 无 job 可跑直至 Run timeout（-3）。
       reset 会把 task/in/out 与所有 element 状态复位到 INITIALIZED 并清 job_mask，
       故每首开播前都必须执行，而不只在 s_active 时（W04 T2 连续播放）。 */
    /* W07：先停掉全部可能正在运行的管线（本地/HTTP、扬声器/蓝牙），再对目标管线做 stop/reset */
    gmf_backend_stop_all_pipes();
    s_pipe = (s_route == GMF_OUT_BT) ? s_bt_pipe : s_spk_pipe;
    s_active_is_http = false;
    if (s_active || (s_route == GMF_OUT_BT && s_bt_running)) {
        s_user_stopping = true;
        if (s_route == GMF_OUT_BT) {
            s_bt_guard = true;
        }
        esp_gmf_pipeline_stop(s_pipe);
        s_bt_guard = false;
        s_user_stopping = false;
        s_active = false;
        s_bt_running = false;
    }
    esp_gmf_pipeline_reset(s_pipe);
    codec_power(false);   /* 停流后关 PA，等新流就绪再打开 */

    /* W07：按当前输出路由选择管线；蓝牙路径需绑定 A2DP stream 与重配编码器 */
    if (s_route == GMF_OUT_BT) {
        esp_bt_audio_stream_codec_info_t ci = {0};
        esp_bt_audio_stream_handle_t stream = bt_ctrl_get_a2dp_stream(&ci);
        if (!stream) {
            printf("[AUDIO] BT route selected but no A2DP stream\r\n");
            return ESP_FAIL;
        }
        s_pipe = s_bt_pipe;
        esp_gmf_io_bt_set_stream(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(s_pipe), stream);
        esp_gmf_element_handle_t enc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_enc", &enc) == ESP_GMF_ERR_OK && enc) {
            esp_audio_enc_config_t enc_cfg = {
                .type   = (esp_audio_type_t)ci.codec_type,
                .cfg    = ci.codec_cfg,
                .cfg_sz = ci.cfg_size,
            };
            esp_gmf_err_t er = esp_gmf_audio_enc_reconfig(enc, &enc_cfg);
            printf("[AUDIO] BT enc reconfig type=%d sr=%lu ch=0x%lx bits=%lu ret=%d\r\n",
                   (int)ci.codec_type, (unsigned long)ci.sample_rate,
                   (unsigned long)ci.channels, (unsigned long)ci.bits, (int)er);
        }
        /* ASRC 目标以耳机协商采样率/声道为准；复用 3x cvt 时用 rate_cvt 设目标采样率 */
        esp_gmf_element_handle_t rc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_rate_cvt", &rc) == ESP_GMF_ERR_OK && rc) {
            if (ci.sample_rate > 0) {
                esp_gmf_rate_cvt_set_dest_rate(rc, ci.sample_rate);
            }
        }
        esp_gmf_element_handle_t cc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_ch_cvt", &cc) == ESP_GMF_ERR_OK && cc) {
            uint8_t dest_ch = (uint8_t)__builtin_popcount(ci.channels);
            if (dest_ch > 0) {
                esp_gmf_ch_cvt_set_dest_channel(cc, dest_ch);
            }
        }
        esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);
    } else {
        s_pipe = s_spk_pipe;
        esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);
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

    esp_gmf_err_t uret = esp_gmf_pipeline_set_in_uri(s_pipe, path);
    {
        esp_gmf_io_handle_t dbg_in = NULL;
        esp_gmf_pipeline_get_in(s_pipe, &dbg_in);
        char *dbg_uri = NULL;
        if (dbg_in) {
            esp_gmf_io_get_uri(dbg_in, &dbg_uri);
        }
        printf("[AUDIO] uri dbg pipe=%p in=%p set_ret=%d uri=%s path=%p\r\n",
               (void *)s_pipe, (void *)dbg_in, (int)uret, dbg_uri ? dbg_uri : "(null)", (void *)path);
    }
    /* W05/W06：起始字节偏移必须在 reset（清零 pos）之后、run（触发 _file_open）之前设置。
       _file_open 会读取 info.pos 并在 >0 时 fseek 到该位置，实现帧对齐的定位/续播。 */
    if (start_byte > 0) {
        esp_gmf_io_handle_t in_io = NULL;
        if (esp_gmf_pipeline_get_in(s_pipe, &in_io) == ESP_GMF_ERR_OK && in_io) {
            esp_gmf_err_t perr = esp_gmf_io_set_pos(in_io, start_byte);
            printf("[AUDIO] seek start_byte=%lu set_pos=%d\r\n",
                   (unsigned long)start_byte, (int)perr);
        }
    }
    esp_gmf_pipeline_loading_jobs(s_pipe);
    codec_power(true);   /* run 前开 PA，保证第一帧 PCM 到来时 codec 已就绪 */
    s_active = true;
    if (s_route == GMF_OUT_BT) {
        s_bt_running = true;
        /* W14：对当前蓝牙管道的实际 io 关闭丢弃模式（stream 刚在上方绑定好） */
        esp_gmf_io_bt_set_discard(bt_out_io_of(s_pipe), false);
    }
    ret = esp_gmf_pipeline_run(s_pipe);
    sample_heap();
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] gmf pipeline run failed: %d\r\n", ret);
        s_active = false;
        s_bt_running = false;
        codec_power(false);
        return ESP_FAIL;
    }
    return ESP_OK;
}


/* W14：停止全部本地/HTTP 管线并复位（幂等，切换来源或清理残留状态用） */
void gmf_backend_stop_all_pipes(void)
{
    s_user_stopping = true;
    s_bt_guard = true;
    if (s_pipe && (s_active || s_bt_running)) {
        esp_gmf_pipeline_stop(s_pipe);
    }
    esp_gmf_pipeline_handle_t allp[4] = {s_spk_pipe, s_bt_pipe, s_hspk_pipe, s_hbt_pipe};
    for (int i = 0; i < 4; i++) {
        if (allp[i]) esp_gmf_pipeline_reset(allp[i]);
    }
    s_user_stopping = false;
    s_bt_guard = false;
    s_active = false;
    s_bt_running = false;
    s_active_is_http = false;
    codec_power(false);
}

/* W14：以指定 URI 配置管线（本地文件直接传给 helper；HTTP 直链无 .mp3 后缀时按 MP3 解码） */
static esp_err_t run_pipeline_with_uri(const char *path, int track_index, uint32_t start_byte, bool force_mp3)
{
    /* 选择目标输入 IO 标签：http/https -> io_http，其余 -> io_file */
    bool is_url = (strncasecmp(path, "http://", 7) == 0 || strncasecmp(path, "https://", 8) == 0);
    gmf_backend_stop_all_pipes();

    s_pipe = (s_route == GMF_OUT_BT)
             ? (is_url ? s_hbt_pipe : s_bt_pipe)
             : (is_url ? s_hspk_pipe : s_spk_pipe);
    if (!s_pipe) {
        printf("[AUDIO] pipeline missing for url=%d bt=%d\r\n", is_url, s_route == GMF_OUT_BT);
        return ESP_ERR_INVALID_STATE;
    }
    s_active_is_http = is_url;
    s_track_index = track_index;

    if (s_route == GMF_OUT_BT) {
        esp_bt_audio_stream_codec_info_t ci = {0};
        esp_bt_audio_stream_handle_t stream = bt_ctrl_get_a2dp_stream(&ci);
        if (!stream) {
            printf("[AUDIO] BT route selected but no A2DP stream\r\n");
            return ESP_FAIL;
        }
        esp_gmf_io_bt_set_stream(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(s_pipe), stream);
        esp_gmf_element_handle_t enc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_enc", &enc) == ESP_GMF_ERR_OK && enc) {
            esp_audio_enc_config_t enc_cfg = {
                .type = (esp_audio_type_t)ci.codec_type, .cfg = ci.codec_cfg, .cfg_sz = ci.cfg_size,
            };
            esp_gmf_audio_enc_reconfig(enc, &enc_cfg);
        }
        esp_gmf_element_handle_t rc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_rate_cvt", &rc) == ESP_GMF_ERR_OK && rc && ci.sample_rate > 0) {
            esp_gmf_rate_cvt_set_dest_rate(rc, ci.sample_rate);
        }
        esp_gmf_element_handle_t cc = NULL;
        if (esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_ch_cvt", &cc) == ESP_GMF_ERR_OK && cc) {
            uint8_t dest_ch = (uint8_t)__builtin_popcount(ci.channels);
            if (dest_ch > 0) esp_gmf_ch_cvt_set_dest_channel(cc, dest_ch);
        }
    }

    esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);
    esp_gmf_info_sound_t info = {0};
    esp_gmf_err_t ret;
    if (force_mp3) {
        info.format_id = ESP_FOURCC_MP3;
        ret = ESP_GMF_ERR_OK;
    } else {
        ret = esp_gmf_audio_helper_get_audio_type_by_uri(path, &info.format_id);
        /* 直链可能形如 https://.../cloudmusic?token=... 或末尾为数字 id：剥掉 query 再解析后缀 */
        if (ret != ESP_GMF_ERR_OK) {
            char clean[512];
            snprintf(clean, sizeof(clean), "%s", path);
            char *q = strchr(clean, '?');
            if (q) *q = '\0';
            ret = esp_gmf_audio_helper_get_audio_type_by_uri(clean, &info.format_id);
            if (ret != ESP_GMF_ERR_OK) {
                info.format_id = ESP_FOURCC_MP3; /* 网易云未标后缀的 MP3 兜底 */
                ret = ESP_GMF_ERR_OK;
            }
        }
    }
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] unsupported uri format\r\n");
        return ESP_FAIL;
    }
    if (esp_gmf_audio_dec_reconfig_by_sound_info(s_dec, &info) != ESP_GMF_ERR_OK) {
        return ESP_FAIL;
    }
    if (esp_gmf_pipeline_set_in_uri(s_pipe, path) != ESP_GMF_ERR_OK) {
        return ESP_FAIL;
    }
    if (start_byte > 0) {
        esp_gmf_io_handle_t in_io = NULL;
        if (esp_gmf_pipeline_get_in(s_pipe, &in_io) == ESP_GMF_ERR_OK && in_io) {
            esp_gmf_io_set_pos(in_io, start_byte);
        }
    }
    esp_gmf_pipeline_loading_jobs(s_pipe);
    codec_power(true);
    s_active = true;
    if (s_route == GMF_OUT_BT) {
        s_bt_running = true;
        /* W14：对当前蓝牙管道的实际 io 关闭丢弃模式（stream 刚在上方绑定好） */
        esp_gmf_io_bt_set_discard(bt_out_io_of(s_pipe), false);
    }
    ret = esp_gmf_pipeline_run(s_pipe);
    sample_heap();
    if (ret != ESP_GMF_ERR_OK) {
        printf("[AUDIO] pipeline run failed: %d\r\n", ret);
        s_active = false;
        s_bt_running = false;
        codec_power(false);
        return ESP_FAIL;
    }
    printf("[AUDIO] play started is_http=%d pos_byte=%lu\r\n", is_url, (unsigned long)start_byte);
    return ESP_OK;
}

esp_err_t gmf_backend_play_stream(const char *url, int track_index, uint32_t start_byte)
{
    if (!url) return ESP_ERR_INVALID_ARG;
    return run_pipeline_with_uri(url, track_index, start_byte, true);
}

esp_err_t gmf_backend_play_local_file(const char *path, int track_index, uint32_t start_byte)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    return run_pipeline_with_uri(path, track_index, start_byte, false);
}

esp_err_t gmf_backend_pause(void)
{
    if (s_pipe && s_active) {
        esp_gmf_err_t ret = esp_gmf_pipeline_pause(s_pipe);
        codec_power(false);   /* 暂停时关 PA，消除空闲底噪 */
        return ret;
    }
    return ESP_OK;
}

esp_err_t gmf_backend_resume(void)
{
    if (s_pipe && s_active) {
        codec_power(true);    /* 恢复前开 PA */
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
        codec_power(false);
        return ret;
    }
    codec_power(false);
    return ESP_OK;
}

void gmf_backend_set_route(gmf_out_t out)
{
    if (out == s_route) {
        return;
    }
    if (out == GMF_OUT_SPEAKER) {
        /* 切回扬声器：先确保蓝牙管线完全停止，防止后台继续访问蓝牙 stream */
        gmf_backend_stop_bt_sync();
    }
    if (s_active && s_pipe) {
        s_user_stopping = true;
        esp_gmf_pipeline_stop(s_pipe);
        s_user_stopping = false;
        esp_gmf_pipeline_reset(s_pipe);
        s_active = false;
    }
    codec_power(false);
    s_route = out;
    s_pipe = (out == GMF_OUT_BT) ? s_bt_pipe : s_spk_pipe;
    esp_gmf_pipeline_get_el_by_name(s_pipe, "aud_dec", &s_dec);
    printf("[AUDIO] route -> %s\r\n", out == GMF_OUT_BT ? "BT" : "SPEAKER");
}

gmf_out_t gmf_backend_get_route(void)
{
    return s_route;
}

void gmf_backend_set_volume(int vol)
{
    s_volume = vol;
    if (s_route == GMF_OUT_BT) {
        /* 蓝牙耳机音量：走 AVRCP 绝对音量下发给耳机（0~100） */
        esp_err_t r = bt_ctrl_set_volume(vol);
        printf("[AUDIO] set BT vol=%d ret=%s\r\n", vol, esp_err_to_name(r));
    } else if (s_spk && s_codec_opened) {
        esp_codec_dev_set_out_vol(s_spk, vol);
    }
}

bool gmf_backend_is_running(void)
{
    return s_active;
}

uint64_t gmf_backend_get_in_pos_bytes(void)
{
    if (s_active && s_pipe) {
        esp_gmf_io_handle_t in = ESP_GMF_PIPELINE_GET_IN_INSTANCE(s_pipe);
        if (in) {
            esp_gmf_info_file_t info = {0};
            if (esp_gmf_io_get_info(in, &info) == ESP_GMF_ERR_OK) {
                return info.pos;
            }
        }
    }
    return 0;
}

uint64_t gmf_backend_get_in_total_bytes(void)
{
    if (s_active && s_pipe) {
        esp_gmf_io_handle_t in = ESP_GMF_PIPELINE_GET_IN_INSTANCE(s_pipe);
        if (in) {
            esp_gmf_info_file_t info = {0};
            if (esp_gmf_io_get_info(in, &info) == ESP_GMF_ERR_OK) {
                return info.size;
            }
        }
    }
    return 0;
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
