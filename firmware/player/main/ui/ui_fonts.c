#include "ui_fonts.h"

#include <string.h>

#include "esp_log.h"
#include "esp_mmap_assets.h"
#include "mmap_generate_assets.h"

#define VINYL_W 210
#define VINYL_H 210

static const char *TAG = "ui_fonts";

/* LVGL 默认字体对象（LV_FONT_DEFAULT 通过 ui_font_default.h 指向它） */
lv_font_t g_ui_font_default;

static mmap_assets_handle_t s_assets = NULL;
static lv_font_t *s_font_en16 = NULL;
static lv_font_t *s_font_cn16 = NULL;
static lv_font_t *s_font_cn22 = NULL;
static lv_font_t *s_font_icon20 = NULL;
static lv_image_dsc_t s_vinyl_dsc;
static bool s_vinyl_ok = false;

/* 从 assets 分区加载一个 LVGL 二进制字体。
 * dynamic_glyph_load=true：只把字形描述符读进 RAM，位图仍留在 assets 分区（mmap），
 * 渲染缺字时通过 LVGL memfs 按需读取，避免把 450KB/810KB 位图整份复制到堆。 */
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
    s_font_icon20 = load_font_from_assets(MMAP_ASSETS_ICON20_BIN, "icon20.bin");
    s_font_cn16 = load_font_from_assets(MMAP_ASSETS_SC16_BIN, "sc16.bin");
    s_font_cn22 = load_font_from_assets(MMAP_ASSETS_SC22_BIN, "sc22.bin");

    if (!s_font_en16 || !s_font_icon20 || !s_font_cn16 || !s_font_cn22) {
        ESP_LOGE(TAG, "one or more UI fonts failed to load");
        return ESP_FAIL;
    }

    /* 回退链：英文缺字 -> 中文 16（含 ASCII）-> 图标；中文 22 缺字 -> 英文 16 */
    s_font_en16->fallback = s_font_cn16;
    s_font_cn16->fallback = s_font_icon20;
    s_font_cn22->fallback = s_font_en16;

    /* LVGL 默认字体 = en16（同时具备中文回退），替代全部内置 Montserrat */
    g_ui_font_default = *s_font_en16;

    /* 固定封面：assets 中是 RGB565A8 裸像素（颜色表 w*h*2 + Alpha 表 w*h） */
    const uint8_t *vmem = mmap_assets_get_mem(s_assets, MMAP_ASSETS_VINYL_DISC_BIN);
    const int vsize = mmap_assets_get_size(s_assets, MMAP_ASSETS_VINYL_DISC_BIN);
    if (vmem && vsize >= VINYL_W * VINYL_H * 3) {
        memset(&s_vinyl_dsc, 0, sizeof(s_vinyl_dsc));
        s_vinyl_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_vinyl_dsc.header.cf = LV_COLOR_FORMAT_RGB565A8;
        s_vinyl_dsc.header.flags = 0;
        s_vinyl_dsc.header.w = VINYL_W;
        s_vinyl_dsc.header.h = VINYL_H;
        s_vinyl_dsc.header.stride = VINYL_W * 2;
        s_vinyl_dsc.data_size = (uint32_t)(VINYL_W * VINYL_H * 3);
        s_vinyl_dsc.data = vmem;
        s_vinyl_ok = true;
    } else {
        ESP_LOGW(TAG, "vinyl_disc.bin missing or too small (size=%d)", vsize);
    }

    ESP_LOGI(TAG, "UI assets ready");
    return ESP_OK;
}

lv_font_t *ui_font_en16(void)
{
    return s_font_en16;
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
