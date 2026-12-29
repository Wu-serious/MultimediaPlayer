/*
 * W07：蓝牙耳机输出整合 —— 蓝牙栈封装（扫描 / 连接 / 状态快照）
 *
 * 基于 esp_bt_audio 1.2.0（本地组件 common_components/esp_bt_audio），
 * 角色为 Classic A2DP Source，与 W02 T3 已验证的 bt_audio 独立例程一致。
 * 本文件只负责蓝牙栈与设备发现/连接，不碰 LVGL；UI 通过快照轮询读取状态。
 */
#ifndef BT_CTRL_H
#define BT_CTRL_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_bt_audio_stream.h"

#define BT_MAX_DEVICES    16
#define BT_DEV_NAME_LEN   32
#define BT_SAVED_MAX      4

/* W07 输出路由事件：交给 audio 层处理扬声器/耳机二选一与断连暂停。
   回调在 BT 事件任务上下文运行，实现方应只投递队列/置标志，不直接操作 GMF。 */
typedef enum {
    BT_ROUTE_CONNECTED = 0,   /* A2DP SOURCE/MEDIA stream 已就绪，可推流 */
    BT_ROUTE_DISCONNECTED,    /* 耳机断开，应暂停并切回扬声器 */
    BT_ROUTE_STREAM_STOPPED,  /* A2DP 媒体流被对端停止（如耳机触控暂停/入盒先发 suspend），ACL 尚未断开 */
} bt_route_evt_t;

typedef void (*bt_route_cb_t)(bt_route_evt_t evt, void *ctx);

typedef struct {
    char     name[BT_DEV_NAME_LEN];
    uint8_t  addr[6];
    int32_t  rssi;
} bt_device_t;

typedef struct {
    bool         power_on;          /* 设置页蓝牙开关状态（NVS 持久化） */
    bool         discovering;       /* 正在扫描 */
    bool         connected;         /* 已连接耳机 */
    uint8_t      conn_bda[6];       /* 已连接设备原始 MAC */
    char         conn_addr[18];     /* "xx:xx:xx:xx:xx:xx" */
    char         conn_name[BT_DEV_NAME_LEN];
    int          dev_count;         /* 已发现设备数 */
    bt_device_t  devs[BT_MAX_DEVICES];
    int          saved_count;       /* 已配对/保存设备数（最近连接的在前） */
    bt_device_t  saved[BT_SAVED_MAX];
    uint32_t     generation;        /* 列表/状态变化计数，供 UI 判断是否需要重绘 */
} bt_snapshot_t;

/* 初始化 BT controller + Bluedroid host + esp_bt_audio（A2DP Source），应在 app_main 调用一次；
   读取 NVS 保存的开关状态与已配对设备，开关为开时自动回连上次设备 */
esp_err_t bt_ctrl_init(void);

/* 设置页蓝牙开关：持久化到 NVS；关闭时停止扫描、断开连接，打开时自动回连上次设备 */
esp_err_t bt_ctrl_set_power(bool on);
bool bt_ctrl_is_on(void);

/* 启动/停止经典蓝牙设备发现（仅在蓝牙开关打开时有效） */
esp_err_t bt_ctrl_scan_start(void);
esp_err_t bt_ctrl_scan_stop(void);

/* 按发现列表下标连接 / 断开当前连接 */
esp_err_t bt_ctrl_connect(int idx);
esp_err_t bt_ctrl_disconnect(void);

/* 点击已配对设备：已连接则断开，否则连接该设备 */
esp_err_t bt_ctrl_connect_saved(int idx);

/* 线程安全地读取状态快照（事件回调在 BT 任务上下文运行） */
void bt_ctrl_get_snapshot(bt_snapshot_t *out);

/* W07：注册输出路由回调；A2DP SOURCE/MEDIA stream 就绪或断开时触发 */
void bt_ctrl_set_route_cb(bt_route_cb_t cb, void *ctx);

/* W07：获取当前 A2DP Source 媒体流句柄与编解码参数；未就绪返回 NULL。
   供 gmf_backend 绑定 io_bt 与重配 aud_enc / cvt。
   codec_info 可为 NULL（仅需句柄时）。 */
esp_bt_audio_stream_handle_t bt_ctrl_get_a2dp_stream(esp_bt_audio_stream_codec_info_t *codec_info);

/* W07：启动/停止本地音频向蓝牙耳机推流（连接成功后调用 start） */
esp_err_t bt_ctrl_media_start(void);
esp_err_t bt_ctrl_media_stop(void);

/* W07：蓝牙绝对音量控制（0~100，内部经 AVRCP 转换为 0~127 下发耳机） */
esp_err_t bt_ctrl_set_volume(int vol);

/* W07：读取并清除耳机端上报的音量变化（0~100）；无新上报返回 -1。供 audio_task 周期轮询同步 UI */
int bt_ctrl_take_vol_notify(void);

/* W07：注册“立即同步停止蓝牙 GMF 管线”的保护回调。
   在主动断开之前、以及 STREAM STOPPED/RELEASED（早于底层释放 stream）时同步执行，
   防止 GMF io_bt 在 stream 释放后继续写自旋锁导致中断看门狗重启。 */
void bt_ctrl_set_stream_guard_cb(void (*cb)(void));

#endif /* BT_CTRL_H */
