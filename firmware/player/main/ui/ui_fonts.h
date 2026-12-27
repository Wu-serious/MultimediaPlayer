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
 * assets 文件：en16.bin / icon20.bin / sc16.bin / sc22.bin / vinyl_disc.bin
 */
esp_err_t ui_fonts_init(void);

/** 英文/数字 16px（Montserrat Medium），fallback 到中文 16px */
lv_font_t *ui_font_en16(void);

/** 中文正文 16px（Noto Sans SC，常用 3500 字 + ASCII + 符号） */
lv_font_t *ui_font_cn16(void);

/** 中文标题/歌词 22px（Noto Sans SC） */
lv_font_t *ui_font_cn22(void);

/** 图标 20px（FontAwesome，LV_SYMBOL_*） */
lv_font_t *ui_font_icon20(void);

/** 固定封面：黑胶唱片图（210x210 RGB565A8，直接指向 assets 分区 mmap 内存） */
const lv_image_dsc_t *ui_asset_vinyl_disc(void);

#ifdef __cplusplus
}
#endif
