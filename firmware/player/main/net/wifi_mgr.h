/* W10 后续/W11 前置：Wi-Fi 管理器（STA 开关、持久化状态、自动连接、扫描、SNTP 触发）
 *
 * - 开关状态/上次成功连接的 SSID+密码保存在 NVS（namespace "settings"）
 * - 首次启动无 NVS 记录时默认开启，凭证优先读取 SD 卡 /config/wifi.txt（兼容根目录）
 * - 获取 IP 后触发 time_sync_sntp_start() 完成 SNTP 对时，并保持连接（不再对时后关闭）
 * - 所有耗时操作在后台任务执行；LVGL 通过 wifi_mgr_get_snapshot() 轮询 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_MGR_MAX_AP 12
#define WIFI_MGR_SSID_LEN 33

typedef enum {
    WIFI_MGR_STATE_OFF = 0,
    WIFI_MGR_STATE_NO_CFG,       /* 开启但未配置任何网络 */
    WIFI_MGR_STATE_CONNECTING,
    WIFI_MGR_STATE_CONNECTED,
    WIFI_MGR_STATE_FAILED,       /* 连接失败，稍后自动重试 */
} wifi_mgr_state_t;

typedef struct {
    char ssid[WIFI_MGR_SSID_LEN];
    int  rssi;
    bool secure;
    bool saved;
} wifi_mgr_ap_t;

typedef struct {
    bool     on;
    wifi_mgr_state_t state;
    char     ssid[WIFI_MGR_SSID_LEN];  /* 当前/已保存网络 SSID */
    char     ip[16];
    int      rssi;
    char     last_error[64];
    bool     scanning;
    int      ap_count;
    wifi_mgr_ap_t aps[WIFI_MGR_MAX_AP];
} wifi_mgr_snapshot_t;

/* app_main 调用一次：读取 NVS 状态/凭证并启动后台管理任务 */
void wifi_mgr_init(void);

bool wifi_mgr_is_on(void);
void wifi_mgr_set_on(bool on);

/* 扫描附近网络（结果通过快照获取，异步完成） */
void wifi_mgr_scan_start(void);
void wifi_mgr_scan_stop(void);

/* 点击已保存网络：连接 / 断开 */
void wifi_mgr_connect_saved(void);
void wifi_mgr_disconnect(void);      /* 用户主动断开（本开关打开期间不自动重连，直到再次连接） */
void wifi_mgr_force_reconnect(void);

void wifi_mgr_get_snapshot(wifi_mgr_snapshot_t *out);

/* W12：相册等离线重负载场景临时暂停/恢复 WiFi（不改变用户开关状态/NVS） */
void wifi_mgr_suspend(void);
void wifi_mgr_resume(void);

#ifdef __cplusplus
}
#endif
