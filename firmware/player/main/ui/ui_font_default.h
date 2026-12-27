/*
 * ui_font_default.h —— 通过 Kconfig(LV_FONT_CUSTOM_INCLUDE) 注入 LVGL 的默认字体声明
 *
 * 实机不再编入任何 LVGL 内置 Montserrat 字体，LV_FONT_DEFAULT 指向 ui_fonts.c
 * 里的全局字体对象 g_ui_font_default；启动时 ui_fonts_init() 会把 assets 分区里
 * 加载到的 en16 字体复制进去（fallback 链指向中文 16px）。
 * 该头文件会在所有包含 lvgl.h 的文件中生效，因此只做前向声明，不引入 lvgl 头。
 */
#ifndef UI_FONT_DEFAULT_H
#define UI_FONT_DEFAULT_H

#ifdef __cplusplus
extern "C" {
#endif

struct _lv_font_t;
extern struct _lv_font_t g_ui_font_default;

#ifdef LV_FONT_DEFAULT
#undef LV_FONT_DEFAULT
#endif
#define LV_FONT_DEFAULT (&g_ui_font_default)

#ifdef __cplusplus
}
#endif

#endif /* UI_FONT_DEFAULT_H */
