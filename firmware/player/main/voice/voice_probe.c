/* W15 第1步：语音模型分区与 esp-sr 链接最小自检（暂不采集、不启用常驻 AFE 任务） */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "model_path.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_models.h"
#include "esp_afe_sr_iface.h"
#include "esp_wn_models.h"
#include "voice_probe.h"

static const char *TAG = "VOICE_PROBE";

void voice_probe_init(void)
{
    srmodel_list_t *models = esp_srmodel_init("model");
    if (!models) {
        ESP_LOGE(TAG, "MODEL_PROBE FAIL: cannot load 'model' partition");
        return;
    }

    printf("[VOICE] model partition loaded: num=%d\r\n", models->num);
    for (int i = 0; i < models->num; i++) {
        printf("[VOICE]   model[%d]=%s info=%s\r\n", i,
               models->model_name[i], models->model_info ? models->model_info[i] : "-");
    }

    char *wn_name = esp_srmodel_filter(models, "wn", NULL);
    int pass = (models->num > 0 && wn_name != NULL);
    if (wn_name) {
        const esp_wn_iface_t *wn = esp_wn_handle_from_name(wn_name);
        char *word = esp_wn_wakeword_from_name(wn_name);
        printf("[VOICE] wakenet=%s word=%s iface=%p\r\n", wn_name, word ? word : "?", (void *)wn);
        if (!wn) pass = 0;
    } else {
        printf("[VOICE] wakenet filter returned NULL\r\n");
    }

    /* 临时创建一次 AFE 实例（MR 输入格式仅为探测接口与内存占用，第2步再定实际通道格式） */
    if (pass) {
        afe_config_t *cfg = afe_config_init("MR", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
        if (cfg) {
            cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
            cfg->afe_perferred_core = 0;
            const esp_afe_sr_iface_t *afe_h = esp_afe_handle_from_config(cfg);
            if (afe_h && afe_h->create_from_config) {
                esp_afe_sr_data_t *afe = afe_h->create_from_config(cfg);
                if (afe) {
                    int feed = afe_h->get_feed_chunksize(afe);
                    int fetch = afe_h->get_fetch_chunksize(afe);
                    printf("[VOICE] AFE create OK: feed_chunk=%d samples(%.1fms) fetch_chunk=%d\r\n",
                           feed, feed * 1000.0f / 16000.0f, fetch);
                    printf("[VOICE] heap after AFE create: int_free=%u int_largest=%u psram_free=%u\r\n",
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
                    afe_h->destroy(afe);
                    printf("[VOICE] AFE destroy OK\r\n");
                } else {
                    printf("[VOICE] AFE create returned NULL\r\n");
                    pass = 0;
                }
            } else {
                printf("[VOICE] AFE handle/interface invalid\r\n");
                pass = 0;
            }
            afe_config_free(cfg);
        } else {
            printf("[VOICE] afe_config_init returned NULL\r\n");
            pass = 0;
        }
        printf("[VOICE] heap after AFE destroy: int_free=%u int_largest=%u psram_free=%u\r\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }

    esp_srmodel_deinit(models);
    printf("[VOICE] MODEL_PROBE %s\r\n", pass ? "PASS" : "FAIL");
}
