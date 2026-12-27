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

    bsp_display_start();   /* LCD + LVGL + 触摸 */
    ui_init();             /* 先建好界面，避免被高优先级音频任务抢占 */
    audio_init();          /* 音频任务 + 命令队列 */
    bt_ctrl_init();        /* W07：蓝牙栈（A2DP Source），扫描/连接由 UI 触发 */
    time_sync_start();     /* W08：后台 WiFi+SNTP 对时，成功后关闭 WiFi；失败时钟显示 --:-- */
}
