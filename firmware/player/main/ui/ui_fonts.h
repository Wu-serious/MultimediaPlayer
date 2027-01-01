#pragma once

#include "lvgl.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 挂载 assets 分区（mmap）并加载 UI 字库与图片资源。
 *
 * 需在 bsp_display_start() 之后、创建任何 LVGL 对象之前调用（ui_init 内、持锁后调用）。
 * assets 文件：en16/en20/en40/icon20/sc16/sc22.bin（字库），
 *   vinyl_disc.bin、icon_music/ebook/album.bin（RGB565A8），
 *   bg_loading/bg_desktop.bin（JPEG，解到 PSRAM RGB565），gif_cat.bin（GIF 原始字节）。
 */
esp_err_t ui_fonts_init(void);

/** 英文/数字 16px（Montserrat Medium），fallback 到中文 16px */
lv_font_t *ui_font_en16(void);

/** 英文/数字 20px（Montserrat Medium，列表序号/音量数字），fallback 到中文 16px */
lv_font_t *ui_font_en20(void);

/** 大号数字 40px（Montserrat Medium，仅 0-9 : - 与空格；桌面时钟），fallback en20 */
lv_font_t *ui_font_en40(void);

/** 中文正文 16px（Noto Sans SC，GB2312 全集 + ASCII + 符号） */
lv_font_t *ui_font_cn16(void);

/** 中文小字 12px / 14px（Noto Sans SC，W14 网易云 UI 用的精简子集，缺字回退 16px） */
lv_font_t *ui_font_cn12(void);
lv_font_t *ui_font_cn14(void);

/** 中文标题/歌词 22px（Noto Sans SC） */
lv_font_t *ui_font_cn22(void);

/** W14 S1：按 key 读取 SD 封面缓存（/sdcard/online/cover/<key>.jpg），解码到 PSRAM 并 LRU 缓存；
 *  未缓存/解码失败返回 NULL（调用方显示占位）。 */
const lv_image_dsc_t *ui_cover_get(const char *key);

/** W14 卡顿修复：仅查内存 LRU 缓存，不访问 SD、不解码；用于列表构建与逐帧绑定 */
const lv_image_dsc_t *ui_cover_peek(const char *key);

/** 图标 20px（FontAwesome，LV_SYMBOL_*） */
lv_font_t *ui_font_icon20(void);

/** 固定封面：黑胶唱片图（210x210 RGB565A8，直接指向 assets 分区 mmap 内存） */
const lv_image_dsc_t *ui_asset_vinyl_disc(void);

/** 加载页背景 800x480（JPEG 解码后的 RGB565，位于 PSRAM；失败返回 NULL） */
const lv_image_dsc_t *ui_asset_bg_loading(void);

/** 桌面背景 800x480（JPEG 解码后的 RGB565，位于 PSRAM；失败返回 NULL） */
const lv_image_dsc_t *ui_asset_bg_desktop(void);

/** 桌面图标 84x84 RGB565A8（指向 assets mmap 内存） */
const lv_image_dsc_t *ui_asset_icon_music(void);
const lv_image_dsc_t *ui_asset_icon_ebook(void);
const lv_image_dsc_t *ui_asset_icon_album(void);
const lv_image_dsc_t *ui_asset_icon_settings(void);

/** 桌面 GIF 原始字节（lv_gif_set_src 用的 image dsc 包装，data 指向 assets mmap） */
const lv_image_dsc_t *ui_asset_gif_cat(void);

#ifdef __cplusplus
}
#endif
