#include "ui_fonts.h"

#include <string.h>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mmap_assets.h"
#include "esp_jpeg_dec.h"
#include "mmap_generate_assets.h"

#define VINYL_W 210
#define VINYL_H 210
#define ICON_W  84
#define ICON_H  84
#define BG_W    800
#define BG_H    480

static const char *TAG = "ui_fonts";

/* LVGL 默认字体对象（LV_FONT_DEFAULT 通过 ui_font_default.h 指向它） */
lv_font_t g_ui_font_default;

static mmap_assets_handle_t s_assets = NULL;
static lv_font_t *s_font_en16 = NULL;
static lv_font_t *s_font_en20 = NULL;
static lv_font_t *s_font_en40 = NULL;
static lv_font_t *s_font_cn16 = NULL;
static lv_font_t *s_font_cn22 = NULL;
static lv_font_t *s_font_icon20 = NULL;

static lv_image_dsc_t s_vinyl_dsc;
static bool s_vinyl_ok = false;

static lv_image_dsc_t s_icon_music_dsc;
static lv_image_dsc_t s_icon_ebook_dsc;
static lv_image_dsc_t s_icon_album_dsc;
static lv_image_dsc_t s_icon_settings_dsc;
static bool s_icon_music_ok = false;
static bool s_icon_ebook_ok = false;
static bool s_icon_album_ok = false;
static bool s_icon_settings_ok = false;

static lv_image_dsc_t s_gif_cat_dsc;
static bool s_gif_cat_ok = false;

static lv_image_dsc_t s_bg_loading_dsc;
static lv_image_dsc_t s_bg_desktop_dsc;
static bool s_bg_loading_ok = false;
static bool s_bg_desktop_ok = false;

/* 从 assets 分区加载一个 LVGL 二进制字体。
 * dynamic_glyph_load=true：只把字形描述符读进 RAM，位图仍留在 assets 分区（mmap），
 * 渲染缺字时按需读取，避免把 450KB/810KB 位图整份复制到堆。 */
static lv_font_t *load_font_from_assets(int index, const char *name)
{
    const uint8_t *mem = mmap_assets_get_mem(s_assets, index);
    const int size = mmap_assets_get_size(s_assets, index);
    if (!mem || size <= 0) {
        ESP_LOGE(TAG, "asset %s missing (mem=%p size=%d)", name, (const void *)mem, size);
        return NULL;
    }

    lv_binfont_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    dsc.path = NULL;
    dsc.buffer = mem;
    dsc.buffer_size = (uint32_t)size;
    dsc.dynamic_glyph_load = true;

    lv_font_t *font = lv_binfont_create_ex(&dsc);
    if (!font) {
        ESP_LOGE(TAG, "load font %s failed (size=%d)", name, size);
        return NULL;
    }
    ESP_LOGI(TAG, "loaded font %s: %d bytes, line_height=%d", name, size, font->line_height);
    return font;
}

/* 把 assets 里 w*h RGB565A8 裸像素（颜色表 w*h*2 + Alpha w*h）包装成 LVGL 图像描述符 */
static bool bind_rgb565a8(int index, const char *name, int w, int h,
                          lv_image_dsc_t *out)
{
    const uint8_t *mem = mmap_assets_get_mem(s_assets, index);
    const int size = mmap_assets_get_size(s_assets, index);
    const uint32_t need = (uint32_t)w * (uint32_t)h * 3u;
    if (!mem || size < (int)need) {
        ESP_LOGW(TAG, "%s missing or too small (size=%d need=%u)", name, size, (unsigned)need);
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->header.magic = LV_IMAGE_HEADER_MAGIC;
    out->header.cf = LV_COLOR_FORMAT_RGB565A8;
    out->header.flags = 0;
    out->header.w = (uint32_t)w;
    out->header.h = (uint32_t)h;
    out->header.stride = (uint32_t)w * 2u;
    out->data_size = need;
    out->data = mem;
    return true;
}

/* 把 assets 里的 JPEG 整图解码成 RGB565（PSRAM 常驻），供 lv_image 直接使用 */
static bool decode_jpeg_asset(int index, const char *name, int exp_w, int exp_h,
                              lv_image_dsc_t *out)
{
    const uint8_t *mem = mmap_assets_get_mem(s_assets, index);
    const int size = mmap_assets_get_size(s_assets, index);
    if (!mem || size <= 0) {
        ESP_LOGW(TAG, "%s missing (size=%d)", name, size);
        return false;
    }

    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t jd = NULL;
    if (jpeg_dec_open(&cfg, &jd) != JPEG_ERR_OK || !jd) {
        ESP_LOGW(TAG, "%s: jpeg_dec_open failed", name);
        return false;
    }

    jpeg_dec_io_t io;
    memset(&io, 0, sizeof(io));
    jpeg_dec_header_info_t info;
    memset(&info, 0, sizeof(info));
    io.inbuf = (uint8_t *)mem;
    io.inbuf_len = size;
    io.inbuf_remain = size;
    if (jpeg_dec_parse_header(jd, &io, &info) != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "%s: parse_header failed", name);
        jpeg_dec_close(jd);
        return false;
    }
    if ((int)info.width != exp_w || (int)info.height != exp_h) {
        ESP_LOGW(TAG, "%s: unexpected size %ux%u (want %dx%d)", name,
                 (unsigned)info.width, (unsigned)info.height, exp_w, exp_h);
        jpeg_dec_close(jd);
        return false;
    }

    int out_len = 0;
    if (jpeg_dec_get_outbuf_len(jd, &out_len) != JPEG_ERR_OK || out_len <= 0) {
        ESP_LOGW(TAG, "%s: get_outbuf_len failed", name);
        jpeg_dec_close(jd);
        return false;
    }
    uint8_t *buf = heap_caps_aligned_alloc(16, (size_t)out_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        ESP_LOGW(TAG, "%s: no psram for %d bytes", name, out_len);
        jpeg_dec_close(jd);
        return false;
    }
    io.inbuf = (uint8_t *)mem;
    io.inbuf_len = size;
    io.inbuf_remain = size;
    io.outbuf = buf;
    io.out_size = out_len;
    jpeg_error_t ret = jpeg_dec_process(jd, &io);
    jpeg_dec_close(jd);
    if (ret != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "%s: jpeg_dec_process failed (%d)", name, (int)ret);
        heap_caps_free(buf);
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->header.magic = LV_IMAGE_HEADER_MAGIC;
    out->header.cf = LV_COLOR_FORMAT_RGB565;
    out->header.flags = 0;
    out->header.w = (uint32_t)exp_w;
    out->header.h = (uint32_t)exp_h;
    out->header.stride = (uint32_t)exp_w * 2u;
    out->data_size = (uint32_t)out_len;
    out->data = buf;
    ESP_LOGI(TAG, "%s decoded: %dx%d rgb565 (%d bytes, psram)", name, exp_w, exp_h, out_len);
    return true;
}

esp_err_t ui_fonts_init(void)
{
    if (s_assets != NULL) {
        return ESP_OK;
    }

    mmap_assets_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.partition_label = "assets";
    cfg.max_files = MMAP_ASSETS_FILES;
    cfg.checksum = MMAP_ASSETS_CHECKSUM;
    cfg.flags.mmap_enable = 1;
    cfg.flags.app_bin_check = 0;

    esp_err_t ret = mmap_assets_new(&cfg, &s_assets);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "mmap_assets_new(assets) failed: %s", esp_err_to_name(ret));
        s_assets = NULL;
        return ret;
    }

    s_font_en16 = load_font_from_assets(MMAP_ASSETS_EN16_BIN, "en16.bin");
    s_font_en20 = load_font_from_assets(MMAP_ASSETS_EN20_BIN, "en20.bin");
    s_font_en40 = load_font_from_assets(MMAP_ASSETS_EN40_BIN, "en40.bin");
    s_font_icon20 = load_font_from_assets(MMAP_ASSETS_ICON20_BIN, "icon20.bin");
    s_font_cn16 = load_font_from_assets(MMAP_ASSETS_SC16_BIN, "sc16.bin");
    s_font_cn22 = load_font_from_assets(MMAP_ASSETS_SC22_BIN, "sc22.bin");

    if (!s_font_en16 || !s_font_en20 || !s_font_en40 || !s_font_icon20 || !s_font_cn16 || !s_font_cn22) {
        ESP_LOGE(TAG, "one or more UI fonts failed to load");
        return ESP_FAIL;
    }

    /* 回退链：英文缺字 -> 中文 16（含 ASCII）-> 图标；中文 22 缺字 -> 英文 16 */
    s_font_en16->fallback = s_font_cn16;
    s_font_en20->fallback = s_font_cn16;
    s_font_en40->fallback = s_font_en20;
    s_font_cn16->fallback = s_font_icon20;
    s_font_cn22->fallback = s_font_en16;

    /* LVGL 默认字体 = en16（同时具备中文回退），替代全部内置 Montserrat */
    g_ui_font_default = *s_font_en16;

    /* 固定封面：黑胶唱片 210x210 RGB565A8 */
    s_vinyl_ok = bind_rgb565a8(MMAP_ASSETS_VINYL_DISC_BIN, "vinyl_disc.bin",
                               VINYL_W, VINYL_H, &s_vinyl_dsc);

    /* 桌面图标 84x84 RGB565A8 */
    s_icon_music_ok = bind_rgb565a8(MMAP_ASSETS_ICON_MUSIC_BIN, "icon_music.bin",
                                    ICON_W, ICON_H, &s_icon_music_dsc);
    s_icon_ebook_ok = bind_rgb565a8(MMAP_ASSETS_ICON_EBOOK_BIN, "icon_ebook.bin",
                                    ICON_W, ICON_H, &s_icon_ebook_dsc);
    s_icon_album_ok = bind_rgb565a8(MMAP_ASSETS_ICON_ALBUM_BIN, "icon_album.bin",
                                    ICON_W, ICON_H, &s_icon_album_dsc);
    s_icon_settings_ok = bind_rgb565a8(MMAP_ASSETS_ICON_SETTINGS_BIN, "icon_settings.bin",
                                       ICON_W, ICON_H, &s_icon_settings_dsc);

    /* 桌面 GIF：包装成 image dsc，data 直接指向 assets 分区里的 GIF 原始字节 */
    {
        const uint8_t *gmem = mmap_assets_get_mem(s_assets, MMAP_ASSETS_GIF_CAT_BIN);
        const int gsize = mmap_assets_get_size(s_assets, MMAP_ASSETS_GIF_CAT_BIN);
        if (gmem && gsize > 0) {
            memset(&s_gif_cat_dsc, 0, sizeof(s_gif_cat_dsc));
            s_gif_cat_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
            s_gif_cat_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
            s_gif_cat_dsc.data_size = (uint32_t)gsize;
            s_gif_cat_dsc.data = gmem;
            s_gif_cat_ok = true;
        } else {
            ESP_LOGW(TAG, "gif_cat.bin missing (size=%d)", gsize);
        }
    }

    /* 加载页/桌面背景：JPEG 解码到 PSRAM（各 800x480 RGB565 ≈ 750KB） */
    s_bg_loading_ok = decode_jpeg_asset(MMAP_ASSETS_BG_LOADING_BIN, "bg_loading.bin",
                                        BG_W, BG_H, &s_bg_loading_dsc);
    s_bg_desktop_ok = decode_jpeg_asset(MMAP_ASSETS_BG_DESKTOP_BIN, "bg_desktop.bin",
                                        BG_W, BG_H, &s_bg_desktop_dsc);

    ESP_LOGI(TAG, "UI assets ready (vinyl=%d icons=%d/%d/%d/%d gif=%d bg=%d/%d)",
             (int)s_vinyl_ok, (int)s_icon_music_ok, (int)s_icon_ebook_ok, (int)s_icon_album_ok,
             (int)s_icon_settings_ok,
             (int)s_gif_cat_ok, (int)s_bg_loading_ok, (int)s_bg_desktop_ok);
    return ESP_OK;
}

lv_font_t *ui_font_en16(void)
{
    return s_font_en16;
}

lv_font_t *ui_font_en20(void)
{
    return s_font_en20;
}

lv_font_t *ui_font_en40(void)
{
    return s_font_en40;
}

lv_font_t *ui_font_cn16(void)
{
    return s_font_cn16;
}

lv_font_t *ui_font_cn22(void)
{
    return s_font_cn22;
}

lv_font_t *ui_font_icon20(void)
{
    return s_font_icon20;
}

const lv_image_dsc_t *ui_asset_vinyl_disc(void)
{
    return s_vinyl_ok ? &s_vinyl_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_bg_loading(void)
{
    return s_bg_loading_ok ? &s_bg_loading_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_bg_desktop(void)
{
    return s_bg_desktop_ok ? &s_bg_desktop_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_icon_music(void)
{
    return s_icon_music_ok ? &s_icon_music_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_icon_ebook(void)
{
    return s_icon_ebook_ok ? &s_icon_ebook_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_icon_album(void)
{
    return s_icon_album_ok ? &s_icon_album_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_icon_settings(void)
{
    return s_icon_settings_ok ? &s_icon_settings_dsc : NULL;
}

const lv_image_dsc_t *ui_asset_gif_cat(void)
{
    return s_gif_cat_ok ? &s_gif_cat_dsc : NULL;
}
