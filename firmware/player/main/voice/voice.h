/* W15：麦克风采集、60s WAV 录音（T1）与 AFE+WakeNet 连续唤醒测试（T2） */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    VOICE_STATE_IDLE = 0,
    VOICE_STATE_RECORDING,
    VOICE_STATE_DONE,
    VOICE_STATE_ERROR,
    VOICE_STATE_MONITORING, /* 正在监听唤醒词（「你好小智」） */
} voice_state_t;

typedef struct {
    voice_state_t state;
    int elapsed_ms;     /* 已录制时长 */
    int duration_ms;    /* 目标时长 */
    int ch0_rms;        /* 最近 1s 窗口通道 0 RMS (int16) */
    int ch1_rms;        /* 最近 1s 窗口通道 1 RMS (int16) */
    int peak0;
    int peak1;
    uint32_t frames;    /* 已录帧数（每帧 2ch） */
    int wake_count;     /* 唤醒次数（每次开始监听清零） */
    char msg[64];
} voice_snapshot_t;

/* 初始化语音任务（在 audio_init 之后调用） */
void voice_init(void);

/* 开始录音（默认 60s，自动停止并保存 /sdcard/music/w15_rec.wav，随后触发本地音乐重扫） */
void voice_rec_start(int seconds);

/* 提前停止录音 */
void voice_rec_stop(void);

/* 开始/停止唤醒监听测试（AFE + WakeNet，「你好小智」；停止时打印汇总） */
void voice_monitor_start(void);
void voice_monitor_stop(void);

/* 读取状态快照（线程安全） */
bool voice_get_snapshot(voice_snapshot_t *out);

/* 录音文件路径 */
const char *voice_rec_path(void);
