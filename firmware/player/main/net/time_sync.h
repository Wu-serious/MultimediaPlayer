#ifndef __TIME_SYNC_H__
#define __TIME_SYNC_H__

#include <stdbool.h>
#include <stddef.h>

/* 联网对时与时钟文本（WiFi/SNTP 由 wifi_mgr 管理）
   - wifi_mgr 获取 IP 后调用 time_sync_sntp_start() 启动 SNTP
   - 板子没有带电池的 RTC，断电重启后若未联网对时成功，时间显示为 "--:--" */

/* 启动 SNTP（可重复调用，只启动一次）；同步成功后回调里置已同步并打印日志 */
void time_sync_sntp_start(void);

/* 是否已成功同步过网络时间 */
bool time_sync_synced(void);

/* 取当前本地时间（UTC+8）"HH:MM"；未同步时返回 "--:--" */
void time_sync_get_clock(char *buf, size_t buf_sz);

/* W09：取当前本地时间（UTC+8）"HH:MM:SS"；未同步时返回 "--:--:--"（桌面大时钟） */
void time_sync_get_clock_ss(char *buf, size_t buf_sz);

#endif
