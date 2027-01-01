#ifndef __GMF_BACKEND_H__
#define __GMF_BACKEND_H__

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_codec_dev.h"

/* W04 GMF 播放后端：封装 GMF 管线（io_file -> aud_dec -> ... -> io_codec_dev），
   复用 BSP 提供的 esp_codec_dev_handle_t 与 sd_store 挂载的 /sdcard。
   UI/命令队列/状态机/快照仍在 audio.c（audio_engine），本模块只负责音频管线。 */

typedef enum {
    GMF_EVT_FINISHED = 0,   /* 当前曲目自然播完 */
    GMF_EVT_ERROR,          /* 管线报错（坏文件/解码失败等） */
} gmf_evt_t;

typedef void (*gmf_event_cb_t)(gmf_evt_t evt, int track_index, void *ctx);

/* W07：音频输出路由（扬声器 / 蓝牙耳机二选一） */
typedef enum {
    GMF_OUT_SPEAKER = 0,   /* 板载 ES8389 扬声器 */
    GMF_OUT_BT,            /* 蓝牙耳机 A2DP Source */
} gmf_out_t;

/* 初始化 GMF 元素池与常驻任务；需在 SD 卡挂载、codec handle 就绪后调用。
   cb 在 GMF 任务上下文触发，实现方应只做 QueueSend 之类轻量操作。 */
esp_err_t gmf_backend_init(esp_codec_dev_handle_t spk, gmf_event_cb_t cb, void *ctx);

/* 播放指定完整路径（如 /sdcard/01_C4_262Hz.wav 或 /sdcard/foo.mp3），从文件开头。
   若已有管线在跑，先 stop + reset 再按 URI 重配解码器、重新装载 job、run。
   track_index 仅用于事件回调透传。 */
esp_err_t gmf_backend_play(const char *path, int track_index);

/* W05/W06：从指定字节偏移起播（用于 MP3 章内定位 / 断点续播）。
   start_byte 须对齐到 MPEG 帧头；内部在 reset 之后、run 之前设置 in_io 的 pos，
   由 _file_open 自动 fseek 到该位置。0 表示从头播放。 */
esp_err_t gmf_backend_play_from(const char *path, int track_index, uint32_t start_byte);

/* 暂停 / 恢复（作用于常驻 GMF 任务） */
esp_err_t gmf_backend_pause(void);
esp_err_t gmf_backend_resume(void);

/* 停止当前管线（不销毁常驻池/任务），供 RESCAN / 切歌前调用 */
esp_err_t gmf_backend_stop(void);

/* W07：设置输出路由。播放中会先停当前管线，下一次 play 生效。
   扬声器路径开关板载 PA；蓝牙路径关闭板载 PA，由 A2DP 推流到耳机。 */
void gmf_backend_set_route(gmf_out_t out);
gmf_out_t gmf_backend_get_route(void);

/* W07：蓝牙断开保护——无条件同步停止并复位蓝牙管线（可在 BT 事件回调上下文调用），
   防止 GMF 继续向已释放的 A2DP stream 写入导致自旋锁看门狗重启。 */
void gmf_backend_stop_bt_sync(void);

/* 设置输出音量（0~100） */
void gmf_backend_set_volume(int vol);

/* 当前活动管线是否处于 run/active（stop 后为 false，供恢复播放判断 resume 还是重新起播） */
bool gmf_backend_is_running(void);
/* W14：流式播放位置（IN IO 实际已消费字节 / 总字节）——网络瞬断时字节不增长，
 * 位置随之停住，避免墙上时钟累计导致歌词与歌声错位 */
uint64_t gmf_backend_get_in_pos_bytes(void);
uint64_t gmf_backend_get_in_total_bytes(void);

/* 返回运行期间采样到的最小空闲堆（字节） */
uint32_t gmf_backend_min_free_heap(void);

/* 返回累计 GMF 错误/欠载事件次数 */
uint32_t gmf_backend_error_count(void);

/* W14：停止全部本地/HTTP 管线并复位（幂等） */
void gmf_backend_stop_all_pipes(void);
/* W14：流式播放 HTTP/HTTPS 音频直链（按 MP3 解码；start_byte 用于过期重取后字节续播，0=从头） */
esp_err_t gmf_backend_play_stream(const char *url, int track_index, uint32_t start_byte);
/* W14：按本地文件扩展名播放本地音频（支持播放在线缓存 mp3） */
esp_err_t gmf_backend_play_local_file(const char *path, int track_index, uint32_t start_byte);

#endif
