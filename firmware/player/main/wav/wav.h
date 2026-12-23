#ifndef __WAV_H__
#define __WAV_H__

#include <stdint.h>
#include <stdio.h>

/* W03：WAV（RIFF/WAVE）头解析与合法性校验，只支持 PCM 16bit 1/2 声道 */
typedef struct {
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits;
    uint32_t data_offset;   /* data 块负载起点（字节偏移） */
    uint32_t data_size;     /* data 块声明长度（字节） */
    uint32_t file_size;     /* 文件实际长度（字节） */
} wav_info_t;

/* 解析并校验 WAV 头：
   成功返回 0；失败返回 -1，err 写入原因（如 "truncated data"、"not RIFF/WAVE"）。
   校验点：RIFF/WAVE 标识、fmt 块、PCM(1)、16bit、1/2 声道、8k~48kHz、
           data 块存在且非空、data 不越过文件实际末尾（截断检测）。 */
int wav_parse(FILE *fp, wav_info_t *info, char *err, int err_len);

#endif
