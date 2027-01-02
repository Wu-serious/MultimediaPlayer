#include "bsp/esp32_s31_korvo.h"
#include "ui.h"
#include "audio.h"
#include "bt_ctrl.h"
#include "wifi_mgr.h"
#include "resource_manifest.h"
#include "ota_update.h"
#include "download_mgr.h"
#include "online_music.h"
#include "voice_probe.h"
#include "voice.h"
#include "nvs_flash.h"

void app_main(void)
{
    /* NVS 最先初始化：蓝牙 PHY 校准、WiFi、播放进度书签都依赖它 */
    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    /* 显示配置对齐参考项目：单帧缓冲（无撕裂同步）+ 全高 PSRAM 绘制缓冲 + PPA 加速，
     * 避免 TRIPLE_PARTIAL 分段刷新长期占用 PSRAM/CPU 拖慢后台 JPEG 软件解码 */
    bsp_display_config_t disp_cfg = BSP_DISPLAY_DEFAULT_CONFIG();
    disp_cfg.tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE;
    disp_cfg.buffer_height = 480;
    disp_cfg.enable_ppa_accel = true;
    bsp_display_start_with_config(&disp_cfg);   /* LCD + LVGL + 触摸 */
    ui_init();             /* 先建好界面，避免被高优先级音频任务抢占 */
    audio_init();          /* 音频任务 + 命令队列 */
    bt_ctrl_init();        /* W07/设置页：蓝牙栈（A2DP Source），读 NVS 开关/已配对并自动回连 */
    wifi_mgr_init();       /* 设置页/W11：Wi-Fi 管理器（开关持久化/自动连接/扫描/SNTP） */
    resource_manifest_init(); /* W11：HTTPS 资源清单缓存 */
    ota_update_init();        /* W11：最小 HTTPS OTA */
    download_mgr_init();      /* W12：资源下载与离线入库 */
    online_music_init();      /* W14：网易云在线音源服务 */
    voice_init();             /* W15：麦克风采集/录音任务（方案 A：16kHz） */
    voice_probe_init();       /* W15 第1步：模型分区/AFE 自检（完成后立即释放，不影响播放） */
}
