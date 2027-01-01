#ifndef __AUDIO_H__
#define __AUDIO_H__

#include <stdbool.h>
#include <stdint.h>

/* W04/W05/W06：SD 卡 WAV/MP3 播放器（audio_engine）
   - 扫描 /sdcard 根目录 .wav 与 .mp3，按文件名排序，ID = 下标 + 1
   - 底层经 gmf_backend（GMF 管线）统一解码 MP3/WAV 送 ES8389
   - W05：书籍/章节模型、章内定位（MP3 帧索引）、跨章切换、首尾与末章边界
   - W06：NVS 进度保存/续播、睡眠定时
   - 统一状态：STOPPED / PLAYING / PAUSED / ERROR，UI 通过命令队列控制 */
#define AUDIO_MAX_TRACKS     200     /* W04 本地 32 → W14 分页在线列表最多 200 首（索引与 om 列表一致） */
#define AUDIO_TRACK_NAME_MAX 48
#define AUDIO_BOOK_NAME_MAX  24

/* UI 发给音频任务的命令（0~6 与 W04 保持一致，便于日志/测试对照） */
typedef enum {
    AUDIO_CMD_TOGGLE = 0,   /* 播放/暂停切换 */
    AUDIO_CMD_PLAY,         /* 播放（继续/重播当前曲目；有书签则续播） */
    AUDIO_CMD_PAUSE,        /* 暂停 */
    AUDIO_CMD_VOL_UP,       /* 音量 +10 */
    AUDIO_CMD_VOL_DOWN,     /* 音量 -10 */
    AUDIO_CMD_PLAY_INDEX,   /* 按列表下标播放指定曲目（arg = 下标） */
    AUDIO_CMD_RESCAN,       /* 重新挂载 SD 卡并扫描 */
    /* W05：章节与定位 */
    AUDIO_CMD_CH_NEXT = 7,  /* 下一章（书内，末章不越界） */
    AUDIO_CMD_CH_PREV,      /* 上一章（书内，首章不越界） */
    AUDIO_CMD_SEEK_FWD,     /* 快进（arg = 秒，默认 10） */
    AUDIO_CMD_SEEK_BACK,    /* 快退（arg = 秒，默认 10） */
    /* W06：睡眠定时 */
    AUDIO_CMD_SLEEP_SET,    /* 设置睡眠定时（arg = 分钟，默认 2） */
    AUDIO_CMD_SLEEP_CANCEL, /* 取消睡眠定时 */
    AUDIO_CMD_CYCLE_MODE,   /* 循环模式切换：连续播放(列表循环) <-> 单曲循环 */
    AUDIO_CMD_VOL_SET = 14, /* W08：直接设置音量（arg = 0~100，供音量条拖动） */
    AUDIO_CMD_PLAY_LOCAL = 15, /* W14：明确播放本地曲目（arg = 本地列表下标，自动退出在线会话） */
    AUDIO_PRIV_OM_PLAY = 103,  /* W14：内部命令，om_work_task 已备好播放参数，通知 audio_task 拉取起播 */
    /* W07：蓝牙路由内部命令（仅 bt_ctrl 回调投递，不对外由 UI 发送） */
    AUDIO_PRIV_BT_CONNECTED = 100,
    AUDIO_PRIV_BT_DISCONNECTED,
    AUDIO_PRIV_BT_STREAM_STOPPED,  /* BT 媒体流被对端停止/释放（ACL 未断）：冻结进度置暂停并切回扬声器（不外放） */
} audio_cmd_t;

typedef enum {
    AUDIO_STATE_STOPPED = 0,
    AUDIO_STATE_PLAYING,
    AUDIO_STATE_PAUSED,
    AUDIO_STATE_ERROR,
} audio_state_t;

/* 状态快照（供 UI 定时读取；由音频任务写、临界区保护） */
typedef struct {
    bool          scanning;     /* 正在挂载/扫描 */
    bool          mount_ok;     /* SD 卡挂载成功 */
    uint32_t      generation;   /* 每次扫描完成 +1，UI 据此重建列表 */
    int           track_count;  /* 有效音频数量 */
    char          names[AUDIO_MAX_TRACKS][AUDIO_TRACK_NAME_MAX];
    int           current;      /* 当前曲目下标（0 起），-1 表示无 */
    audio_state_t state;
    int           volume;       /* 0~100 */
    char          message[48];  /* 错误/状态说明（ASCII，供 UI 显示） */
    /* W05/W06 扩展 */
    int           pos_ms;       /* W08：当前播放位置（毫秒，软件计时，供歌词同步） */
    int           pos_sec;      /* 当前播放位置（秒，软件计时） */
    int           dur_sec;      /* 当前曲目总时长（秒，0=未知） */
    int           chapter;      /* 当前章序（1 起，单曲为 1） */
    int           chapter_count;/* 当前书章节总数（单曲为 1） */
    char          book[AUDIO_BOOK_NAME_MAX]; /* 当前书名（单曲为 "SINGLE"） */
    int           sleep_left_sec; /* 睡眠定时剩余秒，0=未设 */
    bool          bt_out;         /* W07：当前音频输出路由在蓝牙耳机（true）还是扬声器（false） */
    int           repeat_mode;    /* 循环模式：0=连续播放(音乐列表循环/书内连播)，1=单曲循环 */
    /* W14：在线播放会话标志；true 时 names/track_count/current 指向在线歌单而非 SD 本地目录 */
    bool          is_online;
    char          online_id[20];
    bool          online_cached;  /* 当前在线播放目标是否为已下载缓存文件 */
} audio_snapshot_t;

/* 初始化音频任务与命令队列（在 app_main 中调用一次，需在 ui_init 之后） */
void audio_init(void);

/* 发送命令（供 UI 回调调用，线程安全、非阻塞） */
void audio_send_cmd(audio_cmd_t cmd);

/* 发送带参数的命令（定位秒数 / 定时分钟数 / 列表下标） */
void audio_send_cmd_arg(audio_cmd_t cmd, int arg);

/* 按列表下标播放指定曲目（0 起；线程安全、非阻塞）。当前处于在线歌单时切在线歌单内曲目 */
void audio_play_index(int index);
/* W14：明确播放 SD 本地音乐列表第 idx 首（自动退出在线播放会话并恢复本地列表快照） */
void audio_play_local_index(int index);

/* 读取状态快照（线程安全） */
bool audio_get_snapshot(audio_snapshot_t *out);

/* W14：当前是否正通过 WiFi 在线流式播放（播放中且扬声器输出）。
 * 蓝牙自动重连任务用它避让：主动寻呼/SDP 抢 2.4G 射频，会让 HTTP 音频断供 0.3~1.8s。 */
bool audio_wifi_stream_active(void);

#endif
