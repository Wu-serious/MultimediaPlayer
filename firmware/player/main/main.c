#include "bsp/esp32_s31_korvo.h"
#include "ui.h"
#include "audio.h"

void app_main(void)
{
    bsp_display_start();   /* LCD + LVGL + 触摸 */
    ui_init();             /* 先建好界面，避免被高优先级音频任务抢占 */
    audio_init();          /* 音频任务 + 命令队列 */
}
