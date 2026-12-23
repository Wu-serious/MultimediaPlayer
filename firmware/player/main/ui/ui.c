#include "ui.h"

void ui_init(void)
{
    /* 新建一个 screen 并设为当前活动屏 */
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_screen_load(scr);

    /* 居中显示一个 label */
    lv_obj_t *label = lv_label_create(scr);
    lv_label_set_text(label, "Hello LVGL");
    lv_obj_center(label);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_46, 0);
}
