#include "ui.h"
#include "audio.h"
#include "bt_ctrl.h"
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
static lv_obj_t *s_info_label = NULL;
static lv_obj_t *s_list = NULL;
static lv_obj_t *s_rows[AUDIO_MAX_TRACKS];
static uint32_t s_last_gen = 0xFFFFFFFFu;
static int      s_last_current = -2;   /* 上次高亮行，-2 表示强制刷新 */
static char     s_last_status[96] = "";
static uint32_t s_last_status_col = 0xFFFFFFFFu;
static char     s_last_info[128] = "";
static lv_obj_t *s_loop_lab = NULL;      /* 循环模式按钮文字 */
static int      s_last_repeat_mode = -1;
static audio_snapshot_t s_snap;

/* W07：蓝牙测试页（简单页面，仅用于验证扫描/连接；W8 前会重做完整 UI） */
static lv_obj_t *s_player_scr = NULL;
static lv_obj_t *s_bt_scr = NULL;
static lv_obj_t *s_bt_status = NULL;
static lv_obj_t *s_bt_list = NULL;
static uint32_t  s_bt_last_gen = 0xFFFFFFFFu;
static char      s_bt_last_status[128] = "";
static bt_snapshot_t s_bt_snap;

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

/* W05：带参数命令（定位秒数等），高 16 位存 cmd、低 16 位存 arg */
static void btn_arg_event_cb(lv_event_t *e)
{
    intptr_t packed = (intptr_t)lv_event_get_user_data(e);
    audio_cmd_t cmd = (audio_cmd_t)(packed >> 16);
    int arg = (int)(packed & 0xFFFF);
    audio_send_cmd_arg(cmd, arg);
}

/* 循环模式切换：连续播放(LOOP: ALL) <-> 单曲循环(LOOP: ONE) */
static void repeat_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_send_cmd(AUDIO_CMD_CYCLE_MODE);
}

/* W06：睡眠定时开关（未设 -> 设 2 分钟；已设 -> 取消） */
static void sleep_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_snapshot_t s;
    audio_get_snapshot(&s);
    if (s.sleep_left_sec > 0) {
        audio_send_cmd(AUDIO_CMD_SLEEP_CANCEL);
    } else {
        audio_send_cmd_arg(AUDIO_CMD_SLEEP_SET, 2);
    }
}

static lv_obj_t *create_button_common(lv_obj_t *parent, const char *text,
                                      int32_t x, int32_t y, int32_t w, int32_t h)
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
    return btn;
}

static lv_obj_t *create_button(lv_obj_t *parent, const char *text,
                               int32_t x, int32_t y, int32_t w, int32_t h,
                               audio_cmd_t cmd)
{
    lv_obj_t *btn = create_button_common(parent, text, x, y, w, h);
    lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cmd);
    return btn;
}

/* W05：带参数按钮（定位等），把 cmd/arg 打包进 user_data */
static lv_obj_t *create_button_arg(lv_obj_t *parent, const char *text,
                                   int32_t x, int32_t y, int32_t w, int32_t h,
                                   audio_cmd_t cmd, int arg)
{
    lv_obj_t *btn = create_button_common(parent, text, x, y, w, h);
    intptr_t packed = ((intptr_t)cmd << 16) | (intptr_t)(arg & 0xFFFF);
    lv_obj_add_event_cb(btn, btn_arg_event_cb, LV_EVENT_CLICKED, (void *)packed);
    return btn;
}

/* ===== W07 蓝牙测试页回调 ===== */
static void bt_action_cb(lv_event_t *e)
{
    int action = (int)(intptr_t)lv_event_get_user_data(e);
    switch (action) {
    case 0: bt_ctrl_scan_start();   break;   /* SCAN */
    case 1: bt_ctrl_scan_stop();    break;   /* STOP */
    case 2: bt_ctrl_disconnect();   break;   /* DISCONNECT */
    case 3: lv_screen_load(s_player_scr); break; /* BACK */
    case 4: lv_screen_load(s_bt_scr);     break; /* BT PAGE */
    default: break;
    }
}

static void bt_dev_event_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    bt_ctrl_connect(idx);
}

static lv_obj_t *bt_create_btn(lv_obj_t *parent, const char *text,
                               int32_t x, int32_t y, int32_t w, int32_t h,
                               int action, uint32_t color)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_center(lab);
    lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(COL_BTN_TEXT), 0);
    lv_obj_add_event_cb(btn, bt_action_cb, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    return btn;
}

/* 按发现列表重建蓝牙设备行 */
static void bt_rebuild_list(void)
{
    lv_obj_clean(s_bt_list);
    if (s_bt_snap.dev_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_bt_list);
        lv_label_set_text(lab, s_bt_snap.discovering ? "Scanning for headphones..." :
                          "No device found - tap SCAN, then power on iKF earbuds");
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        return;
    }
    for (int i = 0; i < s_bt_snap.dev_count && i < BT_MAX_DEVICES; i++) {
        const bt_device_t *d = &s_bt_snap.devs[i];
        lv_obj_t *row = lv_btn_create(s_bt_list);
        lv_obj_set_size(row, 744, 42);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_BTN), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_pad_ver(row, 2, 0);

        char name_disp[BT_DEV_NAME_LEN + 8];
        if (d->name[0]) {
            snprintf(name_disp, sizeof(name_disp), "%s", d->name);
        } else {
            /* 附近不广播名称的其他蓝牙设备（非耳机改名）：带 MAC 尾号便于区分 */
            snprintf(name_disp, sizeof(name_disp), "Unknown-%02x%02x", d->addr[4], d->addr[5]);
        }
        char txt[96];
        snprintf(txt, sizeof(txt), "%02d  %-24s  %02x:%02x:%02x:%02x:%02x:%02x  %lddBm",
                 i + 1, name_disp,
                 d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5],
                 (long)d->rssi);
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, txt);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_set_style_text_font(lab, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_BTN_TEXT), 0);
        lv_obj_add_event_cb(row, bt_dev_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

/* 蓝牙页状态刷新（仅内容变化时重绘） */
static void bt_page_refresh(void)
{
    bt_ctrl_get_snapshot(&s_bt_snap);
    if (s_bt_snap.generation != s_bt_last_gen) {
        s_bt_last_gen = s_bt_snap.generation;
        bt_rebuild_list();
    }
    if (!s_bt_status) {
        return;
    }
    char buf[128];
    uint32_t col = COL_TEXT;
    if (s_bt_snap.connected) {
        snprintf(buf, sizeof(buf), "CONNECTED: %s (%s)",
                 s_bt_snap.conn_name[0] ? s_bt_snap.conn_name : "headset",
                 s_bt_snap.conn_addr);
        col = 0x1B5E20;
    } else if (s_bt_snap.discovering) {
        snprintf(buf, sizeof(buf), "SCANNING... found %d device(s)", s_bt_snap.dev_count);
        col = COL_WARN;
    } else {
        snprintf(buf, sizeof(buf), "BT IDLE - tap SCAN to discover iKF earbuds");
    }
    if (strcmp(buf, s_bt_last_status) != 0) {
        snprintf(s_bt_last_status, sizeof(s_bt_last_status), "%s", buf);
        lv_label_set_text(s_bt_status, buf);
        lv_obj_set_style_text_color(s_bt_status, lv_color_hex(col), 0);
    }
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

/* 每 150ms 读取播放器状态，刷新标题、列表高亮与状态栏（仅内容变化时重绘） */
static void status_timer_cb(lv_timer_t *t)
{
    (void)t;
    /* 当前在蓝牙测试页时只刷蓝牙页，避免无谓的播放器页重绘 */
    if (s_bt_scr && lv_screen_active() == s_bt_scr) {
        bt_page_refresh();
        return;
    }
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

    /* W05/W06：播放信息行（进度 / 章节 / 书名 / 睡眠定时） */
    if (s_info_label) {
        char ibuf[128];
        if (s_snap.track_count <= 0) {
            ibuf[0] = '\0';
        } else {
            char pos_s[16], dur_s[16], sleep_s[24] = "";
            int pos = s_snap.pos_sec;
            int dur = s_snap.dur_sec;
            snprintf(pos_s, sizeof(pos_s), "%02d:%02d", pos / 60, pos % 60);
            if (dur > 0) {
                snprintf(dur_s, sizeof(dur_s), "%02d:%02d", dur / 60, dur % 60);
            } else {
                snprintf(dur_s, sizeof(dur_s), "--:--");
            }
            if (s_snap.sleep_left_sec > 0) {
                snprintf(sleep_s, sizeof(sleep_s), "  SLEEP %ds", s_snap.sleep_left_sec);
            }
            snprintf(ibuf, sizeof(ibuf), "pos %s / %s   ch %d/%d   %s%s",
                     pos_s, dur_s, s_snap.chapter, s_snap.chapter_count,
                     s_snap.book, sleep_s);
        }
        if (strcmp(ibuf, s_last_info) != 0) {
            snprintf(s_last_info, sizeof(s_last_info), "%s", ibuf);
            lv_label_set_text(s_info_label, ibuf);
        }
    }

    /* 循环模式按钮文字：仅在模式变化时更新 */
    if (s_loop_lab && s_snap.repeat_mode != s_last_repeat_mode) {
        s_last_repeat_mode = s_snap.repeat_mode;
        lv_label_set_text(s_loop_lab, s_snap.repeat_mode == 1 ? "LOOP: ONE" : "LOOP: ALL");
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
        if (s_snap.bt_out) {
            snprintf(buf, sizeof(buf), "BT %s   Vol: %d%%", st, s_snap.volume);
        } else {
            snprintf(buf, sizeof(buf), "%s   Vol: %d%%", st, s_snap.volume);
        }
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
    s_player_scr = scr;

    /* 顶部标题 */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Media Player - SD WAV/MP3");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);

    /* W07：右上角进入蓝牙测试页 */
    lv_obj_t *bt_entry = lv_btn_create(scr);
    lv_obj_set_pos(bt_entry, 660, 6);
    lv_obj_set_size(bt_entry, 112, 34);
    lv_obj_set_style_bg_color(bt_entry, lv_color_hex(0x00897B), 0);
    lv_obj_set_style_bg_opa(bt_entry, LV_OPA_COVER, 0);
    lv_obj_t *bt_entry_lab = lv_label_create(bt_entry);
    lv_label_set_text(bt_entry_lab, "BT PAGE");
    lv_obj_center(bt_entry_lab);
    lv_obj_set_style_text_font(bt_entry_lab, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(bt_entry_lab, lv_color_hex(COL_BTN_TEXT), 0);
    lv_obj_add_event_cb(bt_entry, bt_action_cb, LV_EVENT_CLICKED, (void *)(intptr_t)4);

    /* 状态栏 */
    s_status_label = lv_label_create(scr);
    lv_label_set_text(s_status_label, "Scanning SD card...");
    lv_obj_align(s_status_label, LV_ALIGN_TOP_MID, 0, 48);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_status_label, lv_color_hex(COL_TEXT), 0);

    /* 播放信息行（W05/W06）：进度 / 章节 / 书名 / 睡眠定时 */
    s_info_label = lv_label_create(scr);
    lv_label_set_text(s_info_label, "");
    lv_obj_align(s_info_label, LV_ALIGN_TOP_MID, 0, 80);
    lv_obj_set_style_text_font(s_info_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_info_label, lv_color_hex(COL_TEXT), 0);

    /* 曲目列表容器（超过 7 项时可上下滑动） */
    s_list = lv_obj_create(scr);
    lv_obj_set_pos(s_list, 28, 108);
    lv_obj_set_size(s_list, 744, 230);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_list, 0, 0);
    lv_obj_set_style_pad_all(s_list, 0, 0);
    lv_obj_set_style_pad_row(s_list, 3, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);

    /* 第一行按钮（W05/W07）：章节切换、10 秒定位与循环模式切换（与第二行 5 列对齐） */
    create_button(scr, "PREV CH", 28, 344, 142, 38, AUDIO_CMD_CH_PREV);
    create_button(scr, "NEXT CH", 178, 344, 142, 38, AUDIO_CMD_CH_NEXT);
    create_button_arg(scr, "-10s", 328, 344, 142, 38, AUDIO_CMD_SEEK_BACK, 10);
    create_button_arg(scr, "+10s", 478, 344, 142, 38, AUDIO_CMD_SEEK_FWD, 10);

    lv_obj_t *loop_btn = lv_btn_create(scr);
    lv_obj_set_pos(loop_btn, 628, 344);
    lv_obj_set_size(loop_btn, 142, 38);
    lv_obj_set_style_bg_color(loop_btn, lv_color_hex(COL_BTN), 0);
    lv_obj_set_style_bg_opa(loop_btn, LV_OPA_COVER, 0);
    s_loop_lab = lv_label_create(loop_btn);
    lv_label_set_text(s_loop_lab, "LOOP: ALL");
    lv_obj_center(s_loop_lab);
    lv_obj_set_style_text_font(s_loop_lab, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_loop_lab, lv_color_hex(COL_BTN_TEXT), 0);
    lv_obj_add_event_cb(loop_btn, repeat_btn_cb, LV_EVENT_CLICKED, NULL);

    /* 第二行按钮：播放/暂停、音量、重扫、睡眠定时开关（W06） */
    create_button(scr, "PLAY/PAUSE", 28, 390, 142, 38, AUDIO_CMD_TOGGLE);
    create_button(scr, "VOL -", 178, 390, 142, 38, AUDIO_CMD_VOL_DOWN);
    create_button(scr, "VOL +", 328, 390, 142, 38, AUDIO_CMD_VOL_UP);
    create_button(scr, "RESCAN", 478, 390, 142, 38, AUDIO_CMD_RESCAN);

    lv_obj_t *sleep_btn = lv_btn_create(scr);
    lv_obj_set_pos(sleep_btn, 628, 390);
    lv_obj_set_size(sleep_btn, 142, 38);
    lv_obj_set_style_bg_color(sleep_btn, lv_color_hex(COL_BTN), 0);
    lv_obj_set_style_bg_opa(sleep_btn, LV_OPA_COVER, 0);
    lv_obj_t *sleep_lab = lv_label_create(sleep_btn);
    lv_label_set_text(sleep_lab, "SLEEP 2m");
    lv_obj_center(sleep_lab);
    lv_obj_set_style_text_font(sleep_lab, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(sleep_lab, lv_color_hex(COL_BTN_TEXT), 0);
    lv_obj_add_event_cb(sleep_btn, sleep_btn_cb, LV_EVENT_CLICKED, NULL);

    /* ===== W07 蓝牙测试页（简单页面，仅用于扫描/连接功能验证） ===== */
    s_bt_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_bt_scr, lv_color_hex(COL_SCREEN), 0);
    lv_obj_set_style_bg_opa(s_bt_scr, LV_OPA_COVER, 0);

    lv_obj_t *bt_title = lv_label_create(s_bt_scr);
    lv_label_set_text(bt_title, "Bluetooth Test - A2DP Source");
    lv_obj_align(bt_title, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_set_style_text_font(bt_title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(bt_title, lv_color_hex(COL_TEXT), 0);

    s_bt_status = lv_label_create(s_bt_scr);
    lv_label_set_text(s_bt_status, "BT IDLE - tap SCAN to discover iKF earbuds");
    lv_obj_align(s_bt_status, LV_ALIGN_TOP_MID, 0, 50);
    lv_obj_set_style_text_font(s_bt_status, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_bt_status, lv_color_hex(COL_TEXT), 0);

    s_bt_list = lv_obj_create(s_bt_scr);
    lv_obj_set_pos(s_bt_list, 28, 88);
    lv_obj_set_size(s_bt_list, 744, 280);
    lv_obj_set_style_bg_opa(s_bt_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_bt_list, 0, 0);
    lv_obj_set_style_pad_all(s_bt_list, 0, 0);
    lv_obj_set_style_pad_row(s_bt_list, 3, 0);
    lv_obj_set_flex_flow(s_bt_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_bt_list, LV_DIR_VER);

    bt_create_btn(s_bt_scr, "SCAN",       28, 390, 170, 42, 0, 0x00897B);
    bt_create_btn(s_bt_scr, "STOP",      206, 390, 130, 42, 1, COL_BTN);
    bt_create_btn(s_bt_scr, "DISCONNECT", 344, 390, 190, 42, 2, COL_WARN);
    bt_create_btn(s_bt_scr, "BACK",      542, 390, 230, 42, 3, 0x455A64);

    /* 定时刷新状态显示（150ms，缩短点击后的界面反馈延迟），并立即刷一次首屏 */
    lv_timer_create(status_timer_cb, 150, NULL);
    status_timer_cb(NULL);

    bsp_display_unlock();
}
