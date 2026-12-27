#ifndef __TIME_SYNC_H__
#define __TIME_SYNC_H__

#include <stdbool.h>
#include <stddef.h>

/* W08：开机联网对时（WiFi STA + SNTP），供左上角显示现实时间
   - 配置来自 SD 卡根目录 wifi.txt：第一行 WiFi 名称，第二行密码（UTF-8，可带 BOM）
   - 后台任务运行，不阻塞界面/音频启动；对时成功后关闭 WiFi，避免与蓝牙 A2DP 共存干扰
   - 板子没有带电池的 RTC，断电重启后若未联网对时成功，时间显示为 "--:--" */

/* 启动后台对时任务（app_main 中调用一次；SD 未挂载/无 wifi.txt 时安静退出） */
void time_sync_start(void);

/* 是否已成功同步过网络时间 */
bool time_sync_synced(void);

/* 取当前本地时间（UTC+8）"HH:MM"；未同步时返回 "--:--" */
void time_sync_get_clock(char *buf, size_t buf_sz);

/* W09：取当前本地时间（UTC+8）"HH:MM:SS"；未同步时返回 "--:--:--"（桌面大时钟） */
void time_sync_get_clock_ss(char *buf, size_t buf_sz);

#endif
