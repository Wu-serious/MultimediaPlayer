#include "photo_cache.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_jpeg_dec.h"
#include "driver/jpeg_decode.h"

#define TAG "photo_cache"

/* 单张 JPEG 源文件读取上限（整份压缩数据需先读入 PSRAM 再解码） */
#define PHOTO_SRC_MAX_BYTES (8u * 1024u * 1024u)
/* 超过 1/8 极限缩放时中间画面缓冲上限（再大对 800×480 屏无意义） */
#define PHOTO_TMP_MAX_BYTES (6u * 1024u * 1024u)
/* S31 硬件 JPEG 整张解码输出上限（≈2.4MP，覆盖 1080p/1600×1200/竖屏 1080×1920 等）；
 * 超过则回落软件缩放路径（12MP/24MP 手机原图） */
#define HW_JPEG_MAX_OUT (5u * 1024u * 1024u)
/* RGB565 元素顺序：参考项目在 S31 上用 BGR；若真机红蓝互换改成 RGB */
#define HW_JPEG_RGB_ORDER JPEG_DEC_RGB_ELEMENT_ORDER_BGR
/* 硬件解码引擎句柄：懒创建并复用，只在解码工作线程访问，无需加锁 */
static jpeg_decoder_handle_t s_hw_jpeg = NULL;

static photo_slot_t s_slots[PHOTO_SLOTS];
static uint32_t     s_stamp = 0;
static bool         s_ready = false;

static void slots_reset(void)
{
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        s_slots[i].photo = -1;
        s_slots[i].path[0] = '\0';
        s_slots[i].w = 0;
        s_slots[i].h = 0;
        s_slots[i].src_w = 0;
        s_slots[i].src_h = 0;
        s_slots[i].stamp = 0;
    }
}

bool photo_cache_init(void)
{
    if (s_ready) return true;
    slots_reset();
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        s_slots[i].buf = heap_caps_aligned_alloc(64, PHOTO_SLOT_BYTES,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_slots[i].buf) {
            ESP_LOGW(TAG, "psram alloc failed (%lu B per slot)",
                     (unsigned long)PHOTO_SLOT_BYTES);
            for (int k = 0; k < PHOTO_SLOTS; k++) {
                if (s_slots[k].buf) {
                    heap_caps_free(s_slots[k].buf);
                    s_slots[k].buf = NULL;
                }
            }
            return false;
        }
    }
    s_ready = true;
    ESP_LOGI(TAG, "slots ready: %d x %lu B psram",
             PHOTO_SLOTS, (unsigned long)PHOTO_SLOT_BYTES);
    return true;
}

photo_slot_t *photo_cache_get(int i)
{
    if (i < 0 || i >= PHOTO_SLOTS) return NULL;
    return &s_slots[i];
}

bool photo_cache_file_exists(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

void photo_cache_forget(int photo)
{
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        if (s_slots[i].photo == photo) {
            s_slots[i].photo = -1;
            s_slots[i].path[0] = '\0';
        }
    }
}

/* ---------- 解码 / 缩放辅助 ---------- */

static uint32_t mul8_floor(uint32_t v)
{
    v &= ~7u;
    return v < 8u ? 8u : v;
}

static uint32_t mul8_ceil(uint32_t v)
{
    uint32_t r = (v + 7u) & ~7u;
    return r < 8u ? 8u : r;
}

/* 等比缩到不超过 800×480（只缩不放），结果向下取 8 的倍数（esp_new_jpeg 缩放输出要求） */
static void fit_dims(uint32_t sw, uint32_t sh, uint32_t *ow, uint32_t *oh)
{
    uint32_t w = sw, h = sh;
    if ((uint64_t)w * PHOTO_MAX_H > (uint64_t)h * PHOTO_MAX_W) {
        h = (uint32_t)(((uint64_t)h * PHOTO_MAX_W) / w);
        w = PHOTO_MAX_W;
    } else {
        w = (uint32_t)(((uint64_t)w * PHOTO_MAX_H) / h);
        h = PHOTO_MAX_H;
    }
    *ow = mul8_floor(w);
    *oh = mul8_floor(h);
    if (*ow > PHOTO_MAX_W) *ow = PHOTO_MAX_W;
    if (*oh > PHOTO_MAX_H) *oh = PHOTO_MAX_H;
}

/* 最近邻缩放（RGB565，仅用于超过硬件 1/8 缩放极限的手机大图兜底） */
static void scale_nn(const uint16_t *src, uint32_t src_stride, uint32_t sw, uint32_t sh,
                     uint16_t *dst, uint32_t dw, uint32_t dh)
{
    /* 16.16 定点步进代替逐像素 64 位除法（RISC-V 软除很慢） */
    const uint32_t xstep = (uint32_t)(((uint64_t)sw << 16) / dw);
    const uint32_t ystep = (uint32_t)(((uint64_t)sh << 16) / dh);
    uint32_t yacc = ystep / 2u;
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t sy = yacc >> 16;
        if (sy >= sh) sy = sh - 1u;
        const uint16_t *srow = src + (size_t)sy * src_stride;
        uint16_t *drow = dst + (size_t)y * dw;
        uint32_t xacc = xstep / 2u;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t sx = xacc >> 16;
            if (sx >= sw) sx = sw - 1u;
            drow[x] = srow[sx];
            xacc += xstep;
        }
        yacc += ystep;
    }
}

/* 渐进式 JPEG（SOF2/SOF6/SOF10/SOF14）软件解码路径在缩略图缩放下极慢/卡死，直接判为不支持 */
static bool jpeg_is_progressive(const uint8_t *src, int len)
{
    if (!src || len < 4 || src[0] != 0xFF || src[1] != 0xD8) return false;
    int i = 2;
    while (i + 3 < len) {
        if (src[i] != 0xFF) {
            i++;
            continue;
        }
        while (i + 1 < len && src[i + 1] == 0xFF) i++;
        if (i + 1 >= len) break;
        uint8_t m = src[i + 1];
        if (m == 0xD8 || m == 0xD9 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        if (m == 0xDA) break;
        if (i + 3 >= len) break;
        int ln = ((int)src[i + 2] << 8) | (int)src[i + 3];
        if (ln < 2) break;
        if (m == 0xC2 || m == 0xC6 || m == 0xCA || m == 0xCE) return true;
        i += 2 + ln;
    }
    return false;
}

/* 只解析 JPEG 头拿原图宽高 */
static bool jpeg_parse_wh(const uint8_t *src, int len, uint32_t *w, uint32_t *h)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t jd = NULL;
    if (jpeg_dec_open(&cfg, &jd) != JPEG_ERR_OK || !jd) return false;

    jpeg_dec_io_t io;
    jpeg_dec_header_info_t info;
    memset(&io, 0, sizeof(io));
    memset(&info, 0, sizeof(info));
    io.inbuf = (uint8_t *)src;
    io.inbuf_len = len;
    io.inbuf_remain = len;
    jpeg_error_t er = jpeg_dec_parse_header(jd, &io, &info);
    jpeg_dec_close(jd);
    if (er != JPEG_ERR_OK || info.width == 0 || info.height == 0) return false;
    *w = info.width;
    *h = info.height;
    return true;
}

/* 用 esp_new_jpeg 解码一次：scaled=false 输出原尺寸；scaled=true 请求 scale_w×scale_h */
static photo_status_t jpeg_decode_once(const uint8_t *src, int src_len,
                                       bool scaled, uint32_t scale_w, uint32_t scale_h,
                                       uint8_t *out, size_t out_cap,
                                       uint32_t *out_len_p, uint32_t *w_p, uint32_t *h_p)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    if (scaled) {
        cfg.scale.width = (uint16_t)scale_w;
        cfg.scale.height = (uint16_t)scale_h;
    }
    jpeg_dec_handle_t jd = NULL;
    if (jpeg_dec_open(&cfg, &jd) != JPEG_ERR_OK || !jd) return PHOTO_ERR_CORRUPT;

    jpeg_dec_io_t io;
    jpeg_dec_header_info_t info;
    memset(&io, 0, sizeof(io));
    memset(&info, 0, sizeof(info));
    io.inbuf = (uint8_t *)src;
    io.inbuf_len = src_len;
    io.inbuf_remain = src_len;
    if (jpeg_dec_parse_header(jd, &io, &info) != JPEG_ERR_OK) {
        jpeg_dec_close(jd);
        return PHOTO_ERR_CORRUPT;
    }
    /* parse_header 返回的是输出（缩放后）宽高，还是原图宽高，随库实现而定；
     * 调用方只信任 out_len 与 w×h×2 的一致性校验 */
    if (w_p) *w_p = info.width;
    if (h_p) *h_p = info.height;

    int out_len = 0;
    if (jpeg_dec_get_outbuf_len(jd, &out_len) != JPEG_ERR_OK || out_len <= 0) {
        jpeg_dec_close(jd);
        return PHOTO_ERR_CORRUPT;
    }
    if ((size_t)out_len > out_cap) {
        jpeg_dec_close(jd);
        return PHOTO_ERR_TOO_LARGE;
    }

    /* process 前按示例重置输入游标 */
    io.inbuf = (uint8_t *)src;
    io.inbuf_len = src_len;
    io.inbuf_remain = src_len;
    io.outbuf = out;
    io.out_size = out_len;
    jpeg_error_t er = jpeg_dec_process(jd, &io);
    jpeg_dec_close(jd);
    if (er != JPEG_ERR_OK) return PHOTO_ERR_CORRUPT;
    if (out_len_p) *out_len_p = (uint32_t)out_len;
    return PHOTO_OK;
}

/* 解码 path 到 dst（输出 ≤800×480），写回输出尺寸与原图尺寸 */
static photo_status_t decode_path_to_buf(const char *path, uint8_t *dst,
                                         uint32_t *out_w, uint32_t *out_h,
                                         uint32_t *orig_w, uint32_t *orig_h)
{
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return PHOTO_ERR_MISSING;
    }
    if (st.st_size <= 0) return PHOTO_ERR_CORRUPT;
    if ((uint64_t)st.st_size > PHOTO_SRC_MAX_BYTES) return PHOTO_ERR_TOO_LARGE;
    size_t fsz = (size_t)st.st_size;

    uint8_t *src = heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!src) return PHOTO_ERR_NOMEM;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        heap_caps_free(src);
        return PHOTO_ERR_MISSING;
    }
    size_t rd = fread(src, 1, fsz, fp);
    fclose(fp);
    if (rd != fsz) {
        heap_caps_free(src);
        return PHOTO_ERR_CORRUPT;
    }

    uint32_t sw = 0, sh = 0;
    if (!jpeg_parse_wh(src, (int)fsz, &sw, &sh) || jpeg_is_progressive(src, (int)fsz)) {
        heap_caps_free(src);
        return PHOTO_ERR_CORRUPT;
    }
    if (orig_w) *orig_w = sw;
    if (orig_h) *orig_h = sh;

    bool need_scale = (sw > PHOTO_MAX_W) || (sh > PHOTO_MAX_H);
    uint32_t ow = sw, oh = sh;
    if (need_scale) {
        fit_dims(sw, sh, &ow, &oh);
    }

    /* 硬件 JPEG 解码优先（参考 media_meta/mm_image.cc）：输出 ≤5MB 时整张硬解。
     * 硬解失败/不支持/临时缓冲不足则继续走下面的软件路径。 */
    uint32_t hw_pw = (sw + 15u) & ~15u;
    uint32_t hw_ph = (sh + 15u) & ~15u;
    uint64_t hw_need = (uint64_t)hw_pw * hw_ph * 2u;
    if (hw_need > 0 && hw_need <= HW_JPEG_MAX_OUT) {
        if (!s_hw_jpeg) {
            jpeg_decode_engine_cfg_t ecfg = {0};
            ecfg.intr_priority = 0;
            ecfg.timeout_ms = 3000;
            if (jpeg_new_decoder_engine(&ecfg, &s_hw_jpeg) != ESP_OK) {
                s_hw_jpeg = NULL;
            }
        }
        if (s_hw_jpeg) {
            jpeg_decode_cfg_t dcfg = {0};
            dcfg.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
            dcfg.rgb_order = HW_JPEG_RGB_ORDER;
            dcfg.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
            uint32_t out_size = 0;

            if (!need_scale && hw_need <= PHOTO_SLOT_BYTES) {
                /* 能直接放进槽：解到槽里，再把 16 对齐产生的行跨距压紧 */
                esp_err_t err = jpeg_decoder_process(s_hw_jpeg, &dcfg, src, (uint32_t)fsz,
                                                     dst, PHOTO_SLOT_BYTES, &out_size);
                if (err == ESP_OK) {
                    if (hw_pw != sw) {
                        const size_t row = (size_t)sw * 2u;
                        for (uint32_t y = 0; y < sh; y++) {
                            uint8_t *srow = dst + (size_t)y * hw_pw * 2u;
                            uint8_t *drow = dst + (size_t)y * row;
                            if (srow != drow) memmove(drow, srow, row);
                        }
                    }
                    heap_caps_free(src);
                    *out_w = sw;
                    *out_h = sh;
                    return PHOTO_OK;
                }
            } else if (need_scale) {
                size_t hw_alloc = (size_t)hw_need;  /* 16 对齐像素 → 字节数天然为 512 的倍数 */
                uint8_t *hwbuf = (uint8_t *)heap_caps_aligned_alloc(64, hw_alloc,
                                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (hwbuf) {
                    esp_err_t err = jpeg_decoder_process(s_hw_jpeg, &dcfg, src, (uint32_t)fsz,
                                                         hwbuf, (uint32_t)hw_alloc, &out_size);
                    if (err == ESP_OK) {
                        scale_nn((const uint16_t *)hwbuf, hw_pw, sw, sh,
                                 (uint16_t *)dst, ow, oh);
                        heap_caps_free(hwbuf);
                        heap_caps_free(src);
                        *out_w = ow;
                        *out_h = oh;
                        return PHOTO_OK;
                    }
                    heap_caps_free(hwbuf);
                }
            }
        }
    }

    if (!need_scale) {
        /* 原图本来就不大于 800×480：原样解码进槽 */
        uint32_t olen = 0;
        uint32_t w2 = 0, h2 = 0;
        photo_status_t res = jpeg_decode_once(src, (int)fsz, false, 0, 0,
                                              dst, PHOTO_SLOT_BYTES, &olen, &w2, &h2);
        heap_caps_free(src);
        if (res != PHOTO_OK) return res;
        /* 宽高必须与实际输出字节数吻合（有些 JPEG 实际尺寸可能与头不一致） */
        if (w2 == 0 || h2 == 0 || (uint64_t)w2 * h2 * 2u != olen) return PHOTO_ERR_CORRUPT;
        if (w2 > PHOTO_MAX_W || h2 > PHOTO_MAX_H) return PHOTO_ERR_TOO_LARGE;
        *out_w = w2;
        *out_h = h2;
        return PHOTO_OK;
    }

    /* 需要缩小：只用 2 的幂次硬件缩放（1/2、1/4、1/8）或原尺寸解码到中间缓冲，
     * 再用最近邻软件缩到目标尺寸。实测 esp_new_jpeg 的“任意比例缩放”在部分
     * 分辨率下会走极慢的软件重采样路径（单张 6~7 秒并触发看门狗），而 2 的幂次
     * 缩放 / 原尺寸解码只要几十毫秒，故统一避开任意比例缩放。 */
    uint32_t cand_w = 0, cand_h = 0;
    int divisor = 0;                 /* 1=原尺寸解码，2/4/8=硬件 1/2、1/4、1/8 缩放 */
    /* W12: 1/8 软件缩放在本板 CPU0/WiFi 场景下异常慢，统一限制最深 1/4 */
    for (int f = 4; f >= 1; f >>= 1) {
        uint32_t cw, ch;
        if (f == 1) {
            cw = sw; ch = sh;        /* 原尺寸：按真实宽高分配，避免 mul8_floor 截断溢出 */
        } else {
            /* 硬件缩放输出须为 8 的倍数且不小于 source/8，向上取整避免低于 1/8 下限 */
            cw = mul8_ceil(sw / (uint32_t)f);
            ch = mul8_ceil(sh / (uint32_t)f);
            if (cw > sw) cw = sw;
            if (ch > sh) ch = sh;
        }
        /* 选“尽可能小但仍不小于目标”的中间尺寸，软件只做缩小不做放大，画质最好 */
        if (cw >= ow && ch >= oh &&
            (uint64_t)cw * ch * 2u <= PHOTO_TMP_MAX_BYTES) {
            cand_w = cw; cand_h = ch; divisor = f;
            break;
        }
    }
    if (divisor == 0) {
        /* 兜底：1/8 极限缩放（中间尺寸可能小于目标，软件放大，仅极端大图触发） */
        cand_w = mul8_ceil(sw / 8u); if (cand_w > sw) cand_w = sw;
        cand_h = mul8_ceil(sh / 8u); if (cand_h > sh) cand_h = sh;
        if ((uint64_t)cand_w * cand_h * 2u > PHOTO_TMP_MAX_BYTES) {
            heap_caps_free(src);
            return PHOTO_ERR_TOO_LARGE;
        }
        divisor = 8;
    }

    size_t tmp_len = (size_t)cand_w * cand_h * 2u;
    uint8_t *tmp = heap_caps_aligned_alloc(16, tmp_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) {
        heap_caps_free(src);
        return PHOTO_ERR_NOMEM;
    }
    uint32_t olen = 0;
    photo_status_t res;
    if (divisor == 1) {
        uint32_t w2 = 0, h2 = 0;
        res = jpeg_decode_once(src, (int)fsz, false, 0, 0,
                               tmp, tmp_len, &olen, &w2, &h2);
        if (res == PHOTO_OK) { cand_w = w2; cand_h = h2; }
    } else {
        res = jpeg_decode_once(src, (int)fsz, true, cand_w, cand_h,
                               tmp, tmp_len, &olen, NULL, NULL);
    }
    heap_caps_free(src);
    if (res != PHOTO_OK) {
        heap_caps_free(tmp);
        return res;
    }
    if (olen != (uint32_t)cand_w * cand_h * 2u) {
        ESP_LOGW(TAG, "decode/%d %lux%lu got %lu B (expect %lu)",
                 divisor, (unsigned long)cand_w, (unsigned long)cand_h,
                 (unsigned long)olen, (unsigned long)(cand_w * cand_h * 2u));
        heap_caps_free(tmp);
        return PHOTO_ERR_CORRUPT;
    }
    if (cand_w == ow && cand_h == oh) {
        memcpy(dst, tmp, tmp_len);   /* 尺寸正好，直接拷贝 */
    } else {
        scale_nn((const uint16_t *)tmp, cand_w, cand_w, cand_h, (uint16_t *)dst, ow, oh);
    }
    heap_caps_free(tmp);
    *out_w = ow;
    *out_h = oh;
    return PHOTO_OK;
}

/* 相册目录缩略图：硬解/软解整张后最近邻缩到 tw×th */
photo_status_t photo_cache_make_thumb(const char *path, uint16_t *dst,
                                      uint32_t tw, uint32_t th)
{
    struct stat st;
    if (!dst || !path || tw == 0 || th == 0) return PHOTO_ERR_NOMEM;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return PHOTO_ERR_MISSING;
    if (st.st_size <= 0) return PHOTO_ERR_CORRUPT;
    if ((uint64_t)st.st_size > PHOTO_SRC_MAX_BYTES) return PHOTO_ERR_TOO_LARGE;
    size_t fsz = (size_t)st.st_size;

    uint8_t *src = heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!src) return PHOTO_ERR_NOMEM;
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        heap_caps_free(src);
        return PHOTO_ERR_MISSING;
    }
    size_t rd = fread(src, 1, fsz, fp);
    fclose(fp);
    if (rd != fsz) {
        heap_caps_free(src);
        return PHOTO_ERR_CORRUPT;
    }

    uint32_t sw = 0, sh = 0;
    if (!jpeg_parse_wh(src, (int)fsz, &sw, &sh) || jpeg_is_progressive(src, (int)fsz)) {
        heap_caps_free(src);
        return PHOTO_ERR_CORRUPT;
    }

    /* 硬件优先 */
    uint32_t hw_pw = (sw + 15u) & ~15u;
    uint32_t hw_ph = (sh + 15u) & ~15u;
    uint64_t hw_need = (uint64_t)hw_pw * hw_ph * 2u;
    if (hw_need > 0 && hw_need <= HW_JPEG_MAX_OUT) {
        if (!s_hw_jpeg) {
            jpeg_decode_engine_cfg_t ecfg = {0};
            ecfg.intr_priority = 0;
            ecfg.timeout_ms = 3000;
            if (jpeg_new_decoder_engine(&ecfg, &s_hw_jpeg) != ESP_OK) s_hw_jpeg = NULL;
        }
        if (s_hw_jpeg) {
            uint8_t *hwbuf = (uint8_t *)heap_caps_aligned_alloc(64, (size_t)hw_need,
                                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (hwbuf) {
                jpeg_decode_cfg_t dcfg = {0};
                dcfg.output_format = JPEG_DECODE_OUT_FORMAT_RGB565;
                dcfg.rgb_order = HW_JPEG_RGB_ORDER;
                dcfg.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
                uint32_t out_size = 0;
                esp_err_t err = jpeg_decoder_process(s_hw_jpeg, &dcfg, src, (uint32_t)fsz,
                                                     hwbuf, (uint32_t)hw_need, &out_size);
                if (err == ESP_OK) {
                    scale_nn((const uint16_t *)hwbuf, hw_pw, sw, sh, dst, tw, th);
                    heap_caps_free(hwbuf);
                    heap_caps_free(src);
                    return PHOTO_OK;
                }
                heap_caps_free(hwbuf);
            }
        }
    }

    /* 软件兜底：取最大 2 的幂次缩放（中间尺寸仍 ≥ 缩略图且 ≤ 上限） */
    uint32_t cand_w = 0, cand_h = 0;
    int divisor = 0;
    /* W12: 1/8 软件缩放在本板 CPU0/WiFi 场景下异常慢，统一限制最深 1/4 */
    for (int f = 4; f >= 1; f >>= 1) {
        uint32_t cw, ch;
        if (f == 1) {
            cw = sw; ch = sh;
        } else {
            cw = mul8_ceil(sw / (uint32_t)f);
            ch = mul8_ceil(sh / (uint32_t)f);
            if (cw > sw) cw = sw;
            if (ch > sh) ch = sh;
        }
        if (cw >= tw && ch >= th &&
            (uint64_t)cw * ch * 2u <= PHOTO_TMP_MAX_BYTES) {
            cand_w = cw; cand_h = ch; divisor = f;
            break;
        }
    }
    if (divisor == 0) {
        heap_caps_free(src);
        return PHOTO_ERR_TOO_LARGE;
    }
    size_t tmp_len = (size_t)cand_w * cand_h * 2u;
    uint8_t *tmp = heap_caps_aligned_alloc(16, tmp_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) {
        heap_caps_free(src);
        return PHOTO_ERR_NOMEM;
    }
    uint32_t olen = 0;
    photo_status_t res;
    if (divisor == 1) {
        uint32_t w2 = 0, h2 = 0;
        res = jpeg_decode_once(src, (int)fsz, false, 0, 0, tmp, tmp_len, &olen, &w2, &h2);
        if (res == PHOTO_OK) { cand_w = w2; cand_h = h2; }
    } else {
        res = jpeg_decode_once(src, (int)fsz, true, cand_w, cand_h, tmp, tmp_len, &olen, NULL, NULL);
    }
    heap_caps_free(src);
    if (res != PHOTO_OK) {
        heap_caps_free(tmp);
        return res;
    }
    if (olen != (uint32_t)cand_w * cand_h * 2u) {
        heap_caps_free(tmp);
        return PHOTO_ERR_CORRUPT;
    }
    scale_nn((const uint16_t *)tmp, cand_w, cand_w, cand_h, dst, tw, th);
    heap_caps_free(tmp);
    return PHOTO_OK;
}

photo_status_t photo_cache_load(int photo, const char *path,
                                const int *protect, int nprotect,
                                photo_slot_t **out_slot, int *evicted_photo)
{
    if (out_slot) *out_slot = NULL;
    if (evicted_photo) *evicted_photo = -1;
    if (!s_ready || !path || photo < 0) return PHOTO_ERR_NOMEM;

    /* 命中已有槽（同一张照片、同一路径） */
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        photo_slot_t *sl = &s_slots[i];
        if (sl->photo == photo && strcmp(sl->path, path) == 0) {
            sl->stamp = ++s_stamp;
            if (out_slot) *out_slot = sl;
            return PHOTO_OK;
        }
    }

    /* 选受害者：优先空槽；否则最久未用且不在保护名单的槽；都在保护名单则退让取最旧 */
    photo_slot_t *victim = NULL;
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        if (s_slots[i].photo < 0) {
            victim = &s_slots[i];
            break;
        }
    }
    for (int pass = 0; pass < 2 && !victim; pass++) {
        for (int i = 0; i < PHOTO_SLOTS; i++) {
            photo_slot_t *sl = &s_slots[i];
            int p = sl->photo;
            bool prot = false;
            if (pass == 0 && protect) {
                for (int k = 0; k < nprotect; k++) {
                    if (p == protect[k]) { prot = true; break; }
                }
            }
            if (prot) continue;
            if (!victim || sl->stamp < victim->stamp) victim = sl;
        }
    }
    if (!victim) return PHOTO_ERR_NOMEM;

    /* 旧内容作废，通知调用方解除对应页面引用 */
    int old = victim->photo;
    if (evicted_photo) *evicted_photo = old;
    victim->photo = -1;
    victim->path[0] = '\0';

    uint32_t w = 0, h = 0, sw = 0, sh = 0;
    photo_status_t st = decode_path_to_buf(path, victim->buf, &w, &h, &sw, &sh);
    if (st != PHOTO_OK) return st;

    victim->w = w;
    victim->h = h;
    victim->src_w = sw;
    victim->src_h = sh;
    victim->photo = photo;
    snprintf(victim->path, sizeof(victim->path), "%s", path);
    victim->stamp = ++s_stamp;

    lv_image_dsc_t *d = &victim->dsc;
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.flags = 0;
    d->header.w = w;
    d->header.h = h;
    d->header.stride = w * 2u;
    d->data_size = w * h * 2u;
    d->data = victim->buf;

    if (out_slot) *out_slot = victim;
    return PHOTO_OK;
}
