#include "ui.h"
#include "audio.h"
#include "bsp/display.h"   /* bsp_display_lock / unlock */
#include <stdio.h>
#include <stdint.h>

static lv_obj_t *s_status_label = NULL;

/* 按钮回调：把 user_data 里的命令发给音频任务 */
static void btn_event_cb(lv_event_t *e)
{
    audio_cmd_t cmd = (audio_cmd_t)(intptr_t)lv_event_get_user_data(e);
    audio_send_cmd(cmd);
}

/* 每 500ms 读音频状态并刷新标签 */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_status_label) return;
    bool playing;
    int vol;
    audio_get_status(&playing, &vol);
    char buf[64];
    snprintf(buf, sizeof(buf), "%s   Vol: %d%%", playing ? "PLAYING" : "PAUSED", vol);
    lv_label_set_text(s_status_label, buf);
}

/* 创建一个按钮，返回按钮对象 */
static lv_obj_t *create_btn(lv_obj_t *parent, const char *text,
                            int32_t x, int32_t y, audio_cmd_t cmd)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 180, 90);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2196F3), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);

    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_center(lab);
    lv_obj_set_style_text_font(lab, &lv_font_montserrat_24, 0);

    lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cmd);
    return btn;
}

void ui_init(void)
{
    /* main 任务调用 LVGL API 必须持锁，与 LVGL 渲染任务串行化，
       否则 lv_inv_area 会因 rendering_in_progress 触发断言/死循环 */
    bsp_display_lock(-1);

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_screen_load(scr);

    /* 顶部标题 */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Media Player");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 30);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);

    /* 状态标签 */
    s_status_label = lv_label_create(scr);
    lv_label_set_text(s_status_label, "PAUSED   Vol: 55%");
    lv_obj_align(s_status_label, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_24, 0);

    /* 三个触摸控制按钮：横排在中部 */
    create_btn(scr, "PLAY/PAUSE", 100, 220, AUDIO_CMD_TOGGLE);
    create_btn(scr, "VOL -",      310, 220, AUDIO_CMD_VOL_DOWN);
    create_btn(scr, "VOL +",      520, 220, AUDIO_CMD_VOL_UP);

    /* 定时刷新状态显示 */
    lv_timer_create(status_timer_cb, 500, NULL);

    bsp_display_unlock();
}
