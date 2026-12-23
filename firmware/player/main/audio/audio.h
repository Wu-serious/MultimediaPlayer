#ifndef __AUDIO_H__
#define __AUDIO_H__

#include <stdbool.h>

/* UI 发给音频任务的命令 */
typedef enum {
    AUDIO_CMD_TOGGLE = 0,   /* 播放/暂停切换 */
    AUDIO_CMD_PLAY,         /* 播放 */
    AUDIO_CMD_PAUSE,        /* 暂停 */
    AUDIO_CMD_VOL_UP,       /* 音量 +10 */
    AUDIO_CMD_VOL_DOWN,     /* 音量 -10 */
} audio_cmd_t;

/* 初始化音频任务与命令队列（在 app_main 中调用一次） */
void audio_init(void);

/* 发送命令（供 UI 回调调用，线程安全） */
void audio_send_cmd(audio_cmd_t cmd);

/* 读取当前播放状态（供 UI 定时刷新，线程安全） */
void audio_get_status(bool *playing, int *volume);

#endif
