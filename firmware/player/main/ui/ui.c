#include "ui.h"
#include "audio.h"
#include "bsp/display.h"   /* bsp_display_lock / unlock */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define COL_BTN        0x2196F3
#define COL_BTN_ACTIVE 0xFF9800
#define COL_WARN       0xB26A00
#define COL_ERROR      0xD32F2F
#define COL_TEXT       0x000000
#define COL_SCREEN     0xFFFFFF
#define COL_BTN_TEXT   0xFFFFFF

static lv_obj_t *s_status_label = NULL;
static lv_obj_t *s_list = NULL;
static lv_obj_t *s_rows[AUDIO_MAX_TRACKS];
static uint32_t s_last_gen = 0xFFFFFFFFu;
static int      s_last_current = -2;   /* 上次高亮行，-2 表示强制刷新 */
static char     s_last_status[96] = "";
static uint32_t s_last_status_col = 0xFFFFFFFFu;
static audio_snapshot_t s_snap;

/* 曲目行点击：按列表下标播放 */
static void track_event_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    audio_play_index(idx);
}

/* 控制按钮回调：把 user_data 里的命令发给音频任务 */
static void btn_event_cb(lv_event_t *e)
{
    audio_cmd_t cmd = (audio_cmd_t)(intptr_t)lv_event_get_user_data(e);
    audio_send_cmd(cmd);
}

static lv_obj_t *create_button(lv_obj_t *parent, const char *text,
                               int32_t x, int32_t y, int32_t w, int32_t h,
                               audio_cmd_t cmd)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(COL_BTN), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);

    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_center(lab);
    lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(COL_BTN_TEXT), 0);

    lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cmd);
    return btn;
}

/* 按扫描结果重建曲目菜单 */
static void rebuild_list(const audio_snapshot_t *s)
{
    lv_obj_clean(s_list);
    memset(s_rows, 0, sizeof(s_rows));

    if (s->scanning) {
        lv_obj_t *lab = lv_label_create(s_list);
        lv_label_set_text(lab, "Scanning SD card...");
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        return;
    }
    if (!s->mount_ok) {
        lv_obj_t *lab = lv_label_create(s_list);
        lv_label_set_text(lab, "No SD card - insert FAT32 card, then tap RESCAN");
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        return;
    }
    if (s->track_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_list);
        lv_label_set_text(lab, "No WAV/MP3 files in SD card root");
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        return;
    }

    for (int i = 0; i < s->track_count && i < AUDIO_MAX_TRACKS; i++) {
        lv_obj_t *row = lv_btn_create(s_list);
        lv_obj_set_size(row, 744, 30);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_BTN), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_pad_ver(row, 2, 0);

        lv_obj_t *lab = lv_label_create(row);
        char txt[80];
        snprintf(txt, sizeof(txt), "%02d  %s", i + 1, s->names[i]);
        lv_label_set_text(lab, txt);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_BTN_TEXT), 0);

        lv_obj_add_event_cb(row, track_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_rows[i] = row;
    }
}

/* 每 300ms 读取播放器状态，刷新标题、列表高亮与状态栏 */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    audio_get_snapshot(&s_snap);

    if (s_snap.generation != s_last_gen) {
        s_last_gen = s_snap.generation;
        rebuild_list(&s_snap);
        s_last_current = -2;   /* 列表重建后强制刷新一次高亮 */
    }

    /* 当前曲目高亮：仅当 current 变化时改旧行与新行两处，
       避免每 300ms 无条件刷 20 行产生大面积无效重绘（滑屏时与音频抢 PSRAM 带宽） */
    if (s_snap.current != s_last_current) {
        if (s_last_current >= 0 && s_last_current < AUDIO_MAX_TRACKS && s_rows[s_last_current]) {
            lv_obj_set_style_bg_color(s_rows[s_last_current], lv_color_hex(COL_BTN), 0);
        }
        if (s_snap.current >= 0 && s_snap.current < AUDIO_MAX_TRACKS && s_rows[s_snap.current]) {
            lv_obj_set_style_bg_color(s_rows[s_snap.current], lv_color_hex(COL_BTN_ACTIVE), 0);
        }
        s_last_current = s_snap.current;
    }

    if (!s_status_label) {
        return;
    }

    char buf[96];
    uint32_t col = COL_TEXT;
    if (s_snap.scanning) {
        snprintf(buf, sizeof(buf), "Scanning SD card...");
    } else if (!s_snap.mount_ok) {
        snprintf(buf, sizeof(buf), "NO SD CARD");
        col = COL_WARN;
    } else if (s_snap.track_count <= 0) {
        snprintf(buf, sizeof(buf), "NO AUDIO FILES");
        col = COL_WARN;
    } else if (s_snap.state == AUDIO_STATE_ERROR) {
        snprintf(buf, sizeof(buf), "ERROR: %s", s_snap.message);
        col = COL_ERROR;
    } else {
        const char *st = "STOPPED";
        if (s_snap.state == AUDIO_STATE_PLAYING) {
            st = "PLAYING";
        } else if (s_snap.state == AUDIO_STATE_PAUSED) {
            st = "PAUSED";
        }
        snprintf(buf, sizeof(buf), "%s   Vol: %d%%", st, s_snap.volume);
    }
    /* 状态栏内容与颜色均无变化时不触发重绘 */
    if (strcmp(buf, s_last_status) != 0 || col != s_last_status_col) {
        snprintf(s_last_status, sizeof(s_last_status), "%s", buf);
        s_last_status_col = col;
        lv_label_set_text(s_status_label, buf);
        lv_obj_set_style_text_color(s_status_label, lv_color_hex(col), 0);
    }
}

void ui_init(void)
{
    /* main 任务调用 LVGL API 必须持锁，与 LVGL 渲染任务串行化，
       否则 lv_inv_area 会因 rendering_in_progress 触发断言/死循环 */
    bsp_display_lock(-1);

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_SCREEN), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_screen_load(scr);

    /* 顶部标题 */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Media Player - SD WAV/MP3");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);

    /* 状态栏 */
    s_status_label = lv_label_create(scr);
    lv_label_set_text(s_status_label, "Scanning SD card...");
    lv_obj_align(s_status_label, LV_ALIGN_TOP_MID, 0, 48);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(COL_TEXT), 0);

    /* 曲目列表容器（超过 10 项时可上下滑动） */
    s_list = lv_obj_create(scr);
    lv_obj_set_pos(s_list, 28, 86);
    lv_obj_set_size(s_list, 744, 336);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 3, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);

    /* 底部控制按钮：PLAY/PAUSE、VOL-、VOL+、RESCAN */
    create_button(scr, "PLAY/PAUSE", 70, 432, 180, 40, AUDIO_CMD_TOGGLE);
    create_button(scr, "VOL -",      260, 432, 120, 40, AUDIO_CMD_VOL_DOWN);
    create_button(scr, "VOL +",      390, 432, 120, 40, AUDIO_CMD_VOL_UP);
    create_button(scr, "RESCAN",     520, 432, 180, 40, AUDIO_CMD_RESCAN);

    /* 定时刷新状态显示，并立即刷一次首屏 */
    lv_timer_create(status_timer_cb, 300, NULL);
    status_timer_cb(NULL);

    bsp_display_unlock();
}
