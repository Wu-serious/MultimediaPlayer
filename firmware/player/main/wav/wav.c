#include "wav.h"

#include <stdbool.h>
#include <string.h>

#define WAV_MAX_CHUNKS 24

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int wav_fail(char *err, int err_len, const char *msg)
{
    if (err && err_len > 0) {
        snprintf(err, (size_t)err_len, "%s", msg);
    }
    return -1;
}

int wav_parse(FILE *fp, wav_info_t *info, char *err, int err_len)
{
    if (!fp || !info) {
        return wav_fail(err, err_len, "invalid arg");
    }
    memset(info, 0, sizeof(*info));
    if (err && err_len > 0) {
        err[0] = '\0';
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        return wav_fail(err, err_len, "seek failed");
    }
    long fsz = ftell(fp);
    if (fsz < 0) {
        return wav_fail(err, err_len, "size failed");
    }
    info->file_size = (uint32_t)fsz;
    if (info->file_size < 44) {
        return wav_fail(err, err_len, "file too small");
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        return wav_fail(err, err_len, "seek failed");
    }

    uint8_t riff[12];
    if (fread(riff, 1, sizeof(riff), fp) != sizeof(riff)) {
        return wav_fail(err, err_len, "read header failed");
    }
    if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        return wav_fail(err, err_len, "not RIFF/WAVE");
    }

    bool have_fmt = false;
    bool have_data = false;
    uint16_t fmt_tag = 0;
    uint16_t channels = 0;
    uint16_t bits = 0;
    uint32_t rate = 0;
    uint32_t data_offset = 0;
    uint32_t data_size = 0;

    for (int i = 0; i < WAV_MAX_CHUNKS && !(have_fmt && have_data); i++) {
        uint8_t chdr[8];
        if (fread(chdr, 1, sizeof(chdr), fp) != sizeof(chdr)) {
            break;   /* 到文件尾，按"缺块"处理 */
        }
        uint32_t csz = rd_u32(chdr + 4);
        long payload = ftell(fp);
        if (payload < 0) {
            return wav_fail(err, err_len, "tell failed");
        }
        long next = payload + (long)csz + (long)(csz & 1u);

        if (memcmp(chdr, "fmt ", 4) == 0) {
            if (csz < 16 || csz > 64) {
                return wav_fail(err, err_len, "bad fmt size");
            }
            uint8_t fmt[16];
            if (fread(fmt, 1, sizeof(fmt), fp) != sizeof(fmt)) {
                return wav_fail(err, err_len, "truncated fmt");
            }
            fmt_tag = rd_u16(fmt + 0);
            channels = rd_u16(fmt + 2);
            rate = rd_u32(fmt + 4);
            bits = rd_u16(fmt + 14);
            have_fmt = true;
            if (fseek(fp, next, SEEK_SET) != 0) {
                break;
            }
        } else if (memcmp(chdr, "data", 4) == 0) {
            data_offset = (uint32_t)payload;
            data_size = csz;
            have_data = true;
            if (fseek(fp, next, SEEK_SET) != 0) {
                break;   /* data 声明越界，下面统一按截断处理 */
            }
        } else {
            if (fseek(fp, next, SEEK_SET) != 0) {
                break;
            }
        }
    }

    if (!have_fmt) {
        return wav_fail(err, err_len, "no fmt chunk");
    }
    if (!have_data) {
        return wav_fail(err, err_len, "no data chunk");
    }
    if (fmt_tag != 1) {
        return wav_fail(err, err_len, "not PCM");
    }
    if (bits != 16) {
        return wav_fail(err, err_len, "not 16-bit");
    }
    if (channels != 1 && channels != 2) {
        return wav_fail(err, err_len, "channels not 1/2");
    }
    if (rate < 8000 || rate > 48000) {
        return wav_fail(err, err_len, "rate unsupported");
    }
    if (data_size == 0) {
        return wav_fail(err, err_len, "empty data");
    }

    uint64_t end = (uint64_t)data_offset + (uint64_t)data_size;
    if (end > (uint64_t)info->file_size) {
        return wav_fail(err, err_len, "truncated data");
    }

    uint32_t align = (uint32_t)channels * 2u;
    if (data_size < align) {
        return wav_fail(err, err_len, "truncated data");
    }

    info->channels = channels;
    info->sample_rate = rate;
    info->bits = bits;
    info->data_offset = data_offset;
    info->data_size = data_size - (data_size % align);   /* 忽略不足一帧的尾部 */
    if (info->data_size == 0) {
        return wav_fail(err, err_len, "truncated data");
    }
    return 0;
}
