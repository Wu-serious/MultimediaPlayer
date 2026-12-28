#include "bsp/esp32_s31_korvo.h"
#include "ui.h"
#include "audio.h"
#include "bt_ctrl.h"
#include "time_sync.h"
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
    bt_ctrl_init();        /* W07：蓝牙栈（A2DP Source），扫描/连接由 UI 触发 */
    time_sync_start();     /* W08：后台 WiFi+SNTP 对时，成功后关闭 WiFi；失败时钟显示 --:-- */
}
