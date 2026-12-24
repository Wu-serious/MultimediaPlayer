#ifndef __AUDIO_H__
#define __AUDIO_H__

#include <stdbool.h>
#include <stdint.h>

/* W04：SD 卡 WAV/MP3 播放器（audio_engine）
   - 扫描 /sdcard 根目录 .wav 与 .mp3，按文件名排序，ID = 下标 + 1
   - 底层经 gmf_backend（GMF 管线）统一解码 MP3/WAV 送 ES8389
   - 统一状态：STOPPED / PLAYING / PAUSED / ERROR，UI 通过命令队列控制
   - 对外 API 与 W03 保持一致，UI 无需改动 */
#define AUDIO_MAX_TRACKS     32      /* W04：支持 20+ 个有效文件 */
#define AUDIO_TRACK_NAME_MAX 48

/* UI 发给音频任务的命令 */
typedef enum {
    AUDIO_CMD_TOGGLE = 0,   /* 播放/暂停切换 */
    AUDIO_CMD_PLAY,         /* 播放（继续/重播当前曲目） */
    AUDIO_CMD_PAUSE,        /* 暂停 */
    AUDIO_CMD_VOL_UP,       /* 音量 +10 */
    AUDIO_CMD_VOL_DOWN,     /* 音量 -10 */
    AUDIO_CMD_PLAY_INDEX,   /* 按列表下标播放指定曲目（arg = 下标） */
    AUDIO_CMD_RESCAN,       /* 重新挂载 SD 卡并扫描 WAV */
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
    int           track_count;  /* 有效 WAV 数量 */
    char          names[AUDIO_MAX_TRACKS][AUDIO_TRACK_NAME_MAX];
    int           current;      /* 当前曲目下标（0 起），-1 表示无 */
    audio_state_t state;
    int           volume;       /* 0~100 */
    char          message[48];  /* 错误/状态说明（ASCII，供 UI 显示） */
} audio_snapshot_t;

/* 初始化音频任务与命令队列（在 app_main 中调用一次，需在 ui_init 之后） */
void audio_init(void);

/* 发送命令（供 UI 回调调用，线程安全、非阻塞） */
void audio_send_cmd(audio_cmd_t cmd);

/* 按列表下标播放指定曲目（0 起；线程安全、非阻塞） */
void audio_play_index(int index);

/* 读取状态快照（线程安全） */
bool audio_get_snapshot(audio_snapshot_t *out);

#endif
