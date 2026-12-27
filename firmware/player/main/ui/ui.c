#include "ui.h"
#include "ui_fonts.h"
#include "ui_lyrics.h"
#include "mp3_meta.h"
#include "time_sync.h"
#include "sd_store.h"
#include "audio.h"
#include "bt_ctrl.h"
#include "reader.h"
#include "esp_timer.h"
#include "bsp/display.h"   /* bsp_display_lock / unlock */
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

/* ============================================================
 *  W09：多页面 UI（移植自模拟器 ui_test2.c 的界面设计）
 *    流程：加载页（全屏背景图 + 正在加载中）
 *          → 桌面（背景图 + 时钟时分秒 + 右上角 GIF 动图 + 音乐/电子书/相册图标）
 *          → 音乐：播放器页（黑胶唱片+唱臂+滚动歌词+控制排+竖音量胶囊）
 *                  曲目列表页（真实 SD 曲目，单列 6 行可视滚动）/ 蓝牙页（真实扫描连接）
 *          → 电子书：目录页（单列 6 行可视滚动选书）→ 阅读页（卷页翻面、底部控制条、
 *                    章节目录浮层；数据来自 reader.c 真实 TXT 分页）
 *          → 相册：仅图标，点击给出“暂未开放”轻提示
 *    音乐数据全部来自 audio_snapshot_t / bt_snapshot_t，150ms 定时增量刷新
 * ============================================================ */

/* ---- 配色（照参考稿）---- */
#define COL_BG_TOP    0x132536
#define COL_BG_BOT    0x0A0F16
#define COL_CARD      0x102C46
#define COL_CARD_BD   0x1D5C8A
#define COL_HL        0x63C5FF
#define COL_HL2       0x38A3DF
#define COL_HL_DK     0x1D5C8A
#define COL_TEXT      0xFFFFFF
#define COL_DIM       0x8FA3B8
#define COL_FAINT     0x5F7A94
#define COL_OK        0x4CAF50
#define COL_WARN      0xFF9800
#define COL_ERR       0xD32F2F
#define COL_BTN       0x1D5C8A

#define UI_W 800
#define UI_H 480

/* 曲目列表页：单列 6 行宽行（一屏 6 首，上下滚动看其余） */
#define TRACK_ROW_H     54
#define TRACK_ROW_GAP   6
#define TRACK_ROW_STEP  (TRACK_ROW_H + TRACK_ROW_GAP)
#define TRACK_VIEW_Y    58
#define TRACK_VIEW_H    368

/* 唱臂角度（0.1°，正值=屏幕顺时针摆向唱片，负值=逆时针抬出唱片外侧） */
#define ARM_ANG_OFF  (-100)
#define ARM_ANG_ON   (336)
#define ARM_PX      169
#define ARM_PY      66
#define ARM_POX     40
#define ARM_POY     60

/* 阅读页纸面色：之前的 0xF7F1E3 在 RGB565 屏上过浅，接近白色，这里加深为明显米黄 */
#define EBOOK_PAPER  0xF3E7CC
#define EBOOK_INK    0x2F2A22
#define EBOOK_TAN    0x9C8A66
#define EBOOK_PAGE_X 0
#define EBOOK_PAGE_Y 0
#define EBOOK_PAGE_W UI_W
#define EBOOK_PAGE_H UI_H

/* 字体快捷（例如 FONT_CN16 用作 lv_obj_set_style_text_font 参数） */
#define FONT_CN16  ui_font_cn16()
#define FONT_CN22  ui_font_cn22()
#define FONT_EN16  ui_font_en16()
#define FONT_EN20  ui_font_en20()
#define FONT_EN40  ui_font_en40()
#define FONT_ICON  ui_font_icon20()

/* ---- 页面 ---- */
static lv_obj_t *s_loading_scr = NULL;
static lv_obj_t *s_home_scr    = NULL;
static lv_obj_t *s_player_scr  = NULL;
static lv_obj_t *s_bt_scr      = NULL;
static lv_obj_t *s_list_scr    = NULL;
static lv_obj_t *s_ebook_scr   = NULL;   /* 电子书目录（6 行可视滚动选书） */
static lv_obj_t *s_reader_scr  = NULL;   /* 小说阅读页 */

static void ui_refresh(void);

/* ---- 时钟 / 加载 / 主界面 ---- */
static lv_obj_t *s_home_clock = NULL;
#define MAX_CLK_LABELS 8
static lv_obj_t *s_clk_labs[MAX_CLK_LABELS];
static int       s_clk_cnt = 0;
static lv_timer_t *s_clock_timer = NULL;
static lv_timer_t *s_load_timer = NULL;
static lv_obj_t *s_home_gif = NULL;
static bool      s_gif_running = false;
static lv_obj_t *s_home_toast = NULL;
static lv_timer_t *s_toast_timer = NULL;

/* 桌面分页：第 1 页为图标页（图标层整页横滑），第 2 页空白（背景/时钟/GIF 常驻） */
static lv_obj_t *s_home_layer = NULL;
static lv_obj_t *s_home_dots[2] = { NULL, NULL };
static int s_home_page = 0;        /* 0 = 图标页，1 = 空白页 */
static int s_home_dragging = 0;    /* 本次按压是否在跟踪横滑 */
static lv_point_t s_home_press_pt;

/* ---- 播放器页 ---- */
static lv_obj_t *s_title_label = NULL;
static lv_obj_t *s_sub_label   = NULL;
static lv_obj_t *s_info_lines[6];
static lv_obj_t *s_time_cur    = NULL;
static lv_obj_t *s_time_tot    = NULL;
static lv_obj_t *s_progress    = NULL;
static lv_obj_t *s_play_icon   = NULL;
static lv_obj_t *s_loop_icon   = NULL;
static lv_obj_t *s_sleep_icon  = NULL;
static lv_obj_t *s_vol_icon    = NULL;
static lv_obj_t *s_sleep_note  = NULL;
static lv_obj_t *s_vol_bar     = NULL;
static lv_obj_t *s_vol_lab     = NULL;   /* 音量胶囊顶部数值 */
static lv_obj_t *s_vol_pill_icon = NULL; /* 音量胶囊底部小喇叭 */
static lv_timer_t *s_vol_timer = NULL;

static lv_obj_t *s_disc        = NULL;
static lv_obj_t *s_arm_pivot   = NULL;
static int32_t   s_disc_ang    = 0;
static int32_t   s_arm_angle   = ARM_ANG_OFF;
static int       s_arm_on      = 0;
static lv_timer_t *s_disc_timer = NULL;

/* ---- 曲目列表页 / 蓝牙页 ---- */
static lv_obj_t *s_list_card = NULL;
static lv_obj_t *s_list_rows[AUDIO_MAX_TRACKS];
static int       s_list_row_count = 0;
static lv_obj_t *s_bt_status = NULL;
static lv_obj_t *s_bt_list   = NULL;
static lv_obj_t *s_bt_rows[BT_MAX_DEVICES];

/* ---- 电子书目录页 ---- */
static lv_obj_t *s_ebook_list = NULL;
static lv_obj_t *s_ebook_hint = NULL;
static book_file_t s_book_files[BOOK_MAX_FILES];
static int s_book_count = 0;

/* ---- 阅读页 ---- */
static lv_obj_t *s_ebook_chap     = NULL;  /* 页眉章节名 */
static lv_obj_t *s_ebook_body     = NULL;  /* 正文 */
static lv_obj_t *s_ebook_page_lab = NULL;  /* 页码 */
static lv_obj_t *s_ebook_prev_btn = NULL;
static lv_obj_t *s_ebook_next_btn = NULL;
static lv_obj_t *s_reader_page    = NULL;  /* 底层当前页纸卡 */
static lv_obj_t *s_flip_page      = NULL;  /* 翻动页纸卡（覆盖在底层上） */
static lv_obj_t *s_flip_chap      = NULL;
static lv_obj_t *s_flip_body      = NULL;
static lv_obj_t *s_flip_shadow    = NULL;  /* 翻动页右侧落在底层上的阴影 */
static lv_obj_t *s_rd_botbar      = NULL;  /* 底部控制条 */
static lv_obj_t *s_rd_toc         = NULL;  /* 小说章节目录浮层 */
static lv_obj_t *s_rd_toc_sub     = NULL;  /* 目录浮层副标题 */
static lv_obj_t *s_toc_list       = NULL;  /* 目录浮层内的可滚动章节列表 */
static int s_toc_open     = 0;
static int s_touch_x0     = 0;
static int s_touch_y0     = 0;
static int s_touch_drag   = 0;
static int s_swipe_suppress = 0;
static lv_timer_t *s_flip_timer = NULL;
static int s_ebook_page  = 0;
static int s_flipping    = 0;
static int s_flip_dir    = 0;
static int s_flip_prog   = 0;
static int64_t s_flip_t0 = 0;   /* 翻页动画起始时刻（真实时间驱动） */
static int s_flip_target = 0;
static int s_reader_ui   = 0;

/* ---- 状态与增量刷新缓存 ---- */
static audio_snapshot_t s_snap;
static bt_snapshot_t    s_bt_snap;
static uint32_t s_last_gen       = 0xFFFFFFFFu;
static uint32_t s_bt_last_gen    = 0xFFFFFFFFu;
static int      s_last_current   = -2;
static int      s_last_state     = -1;
static int      s_last_vol       = -1;
static int      s_last_playing   = -1;
static int      s_last_loop_on   = -1;
static int      s_last_sleep_on  = -1;
static int      s_sleep_sel      = 0;   /* 0=关, 1=15分, 2=30分, 3=60分 */
static char     s_last_title[64] = "";
static char     s_last_sub[96]   = "";
static char     s_last_lines[6][UI_LYRIC_TEXT_MAX];
static char     s_last_time_cur[16] = "";
static char     s_last_time_tot[16] = "";
static char     s_last_clock[16]    = "";
static char     s_last_clock_ss[16] = "";
static char     s_last_sleep_note[48] = "";
static char     s_last_bt_status[128] = "";

/* ---- W08：歌名/歌手（ID3 标签优先，回退 LRC [ti:]/[ar:] 与文件名） ---- */
static int      s_meta_track     = -2;
static uint32_t s_meta_gen       = 0xFFFFFFFFu;
static char     s_meta_title[MP3_META_TEXT_MAX]  = "";
static char     s_meta_artist[MP3_META_TEXT_MAX] = "";

/* ---- W08：滚动歌词状态 ---- */
static int      s_lyric_track     = -2;
static uint32_t s_lyric_gen       = 0xFFFFFFFFu;
static ui_lyrics_status_t s_lyric_status = UI_LYRICS_NONE;
static int      s_lyric_last_line = -2;

/* ============================================================
 *  样式辅助
 * ============================================================ */
static void style_card(lv_obj_t *o, uint32_t bg, uint32_t bd)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_50, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(bd), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, 12, 0);
    lv_obj_set_style_pad_all(o, 8, 0);
}

static void style_screen(lv_obj_t *scr)
{
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG_TOP), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(COL_BG_BOT), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
}

/* 圆角按钮卡（中文 16px） */
static lv_obj_t *make_card_btn(lv_obj_t *parent, const char *text,
                               lv_color_t bg, lv_color_t fg)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn, 8, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 10, 0);
    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_set_style_text_color(lab, fg, 0);
    lv_obj_set_style_text_font(lab, FONT_CN16, 0);
    lv_obj_center(lab);
    return btn;
}

/* 圆形图标按钮：中心 (cx,cy)、边长 size；label 通过 out_lab 返回以便切换颜色/符号 */
static lv_obj_t *make_sym_btn(lv_obj_t *parent, const char *sym, int cx, int cy,
                              int size, lv_opa_t opa, lv_obj_t **out_lab)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_set_pos(b, cx - size / 2, cy - size / 2);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, FONT_ICON, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_obj_center(l);
    if (out_lab) {
        *out_lab = l;
    }
    return b;
}

/* ============================================================
 *  全局时间：桌面大时钟 HH:MM:SS，各功能页左上角 HH:MM
 * ============================================================ */
static void clock_refresh_all(void)
{
    char hm[12];
    char hms[16];
    time_sync_get_clock(hm, sizeof(hm));
    time_sync_get_clock_ss(hms, sizeof(hms));
    if (strcmp(hm, s_last_clock) != 0) {
        snprintf(s_last_clock, sizeof(s_last_clock), "%s", hm);
        for (int i = 0; i < s_clk_cnt; i++) {
            if (s_clk_labs[i]) {
                lv_label_set_text(s_clk_labs[i], hm);
            }
        }
    }
    if (s_home_clock && strcmp(hms, s_last_clock_ss) != 0) {
        snprintf(s_last_clock_ss, sizeof(s_last_clock_ss), "%s", hms);
        lv_label_set_text(s_home_clock, hms);
    }
}

static void clock_tick_cb(lv_timer_t *t)
{
    (void)t;
    clock_refresh_all();
}

/* 功能页左上角时间：22px 浅色字 + 深色细描边（红/蓝底都清晰） */
static void add_clock_label(lv_obj_t *scr, int x, int y)
{
    lv_obj_t *lab = lv_label_create(scr);
    lv_label_set_text(lab, "--:--");
    lv_obj_set_pos(lab, x, y);
    lv_obj_set_style_text_font(lab, FONT_CN22, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_outline_stroke_width(lab, 1, 0);
    lv_obj_set_style_text_outline_stroke_color(lab, lv_color_hex(0x0A1A2E), 0);
    lv_obj_set_style_text_outline_stroke_opa(lab, LV_OPA_70, 0);
    if (s_clk_cnt < MAX_CLK_LABELS) {
        s_clk_labs[s_clk_cnt++] = lab;
    }
    clock_refresh_all();
}

/* 深色文字时钟：给米黄纸面阅读页/电子书目录页用（无描边，墨色字） */
static void add_dark_clock_label(lv_obj_t *scr, int x, int y)
{
    lv_obj_t *lab = lv_label_create(scr);
    lv_label_set_text(lab, "--:--");
    lv_obj_set_pos(lab, x, y);
    lv_obj_set_style_text_font(lab, FONT_CN22, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(EBOOK_INK), 0);
    if (s_clk_cnt < MAX_CLK_LABELS) {
        s_clk_labs[s_clk_cnt++] = lab;
    }
    clock_refresh_all();
}

/* ============================================================
 *  黑胶唱片旋转 + 唱针落下/抬起
 * ============================================================ */
static void disc_spin_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_disc) {
        return;
    }
    s_disc_ang = (s_disc_ang + 10) % 3600;
    lv_image_set_rotation(s_disc, s_disc_ang);
}

static void arm_angle_exec_cb(void *obj, int32_t v)
{
    s_arm_angle = v;
    lv_obj_set_style_transform_rotation((lv_obj_t *)obj, v, 0);
}

static void arm_set(int on)
{
    if (s_arm_on == on) {
        return;
    }
    s_arm_on = on;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_arm_pivot);
    lv_anim_set_exec_cb(&a, arm_angle_exec_cb);
    lv_anim_set_values(&a, s_arm_angle, on ? ARM_ANG_ON : ARM_ANG_OFF);
    lv_anim_set_duration(&a, 400);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* 唱片转/停 + 唱针落/抬：仅在播放页且正在播放时转动，其余暂停省 CPU */
static void vinyl_apply(bool spin)
{
    if (s_last_playing == (int)spin) {
        return;
    }
    s_last_playing = (int)spin;
    if (s_disc_timer) {
        if (spin) {
            lv_timer_resume(s_disc_timer);
        } else {
            lv_timer_pause(s_disc_timer);
        }
    }
    arm_set(spin);
}

/* ============================================================
 *  通用小工具
 * ============================================================ */
static void fmt_time(char *buf, size_t n, int sec)
{
    if (sec < 0) {
        sec = 0;
    }
    snprintf(buf, n, "%02d:%02d", sec / 60, sec % 60);
}

/* 文件名回退显示（W08）：去 .mp3、去开头序号、按 "歌手-歌名" 拆出歌手与歌名 */
static void filename_split(const char *name, char *title, size_t title_sz,
                           char *artist, size_t artist_sz)
{
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s", name ? name : "");
    size_t l = strlen(tmp);
    if (l > 4 && strcasecmp(tmp + l - 4, ".mp3") == 0) {
        tmp[l - 4] = '\0';
    }
    char *p = tmp;
    if (isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1])
        && (p[2] == ' ' || p[2] == '_' || p[2] == '-' || p[2] == '.' || p[2] == '\0')) {
        p += (p[2] == '\0') ? 2 : 3;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    size_t pl = strlen(p);
    while (pl > 0 && (p[pl - 1] == ' ' || p[pl - 1] == '\t')) {
        p[--pl] = '\0';
    }

    /* 找分隔符：优先 " - "，其次第一个 '-' / 全角横线 */
    char *sep = strstr(p, " - ");
    size_t seplen = 3;
    if (!sep) {
        for (char *q = p; *q; q++) {
            if (*q == '-' || (unsigned char)q[0] == 0xEF
                || (unsigned char)q[0] == 0xE2) {
                if (*q == '-') {
                    sep = q;
                    seplen = 1;
                    break;
                }
                if ((unsigned char)q[0] == 0xEF && (unsigned char)q[1] == 0xBC
                    && (unsigned char)q[2] == 0x8D) {
                    sep = q;
                    seplen = 3;
                    break;
                }
                if ((unsigned char)q[0] == 0xE2 && (unsigned char)q[1] == 0x80
                    && ((unsigned char)q[2] == 0x94 || (unsigned char)q[2] == 0x93)) {
                    sep = q;
                    seplen = 3;
                    break;
                }
            }
        }
    }

    artist[0] = '\0';
    char *tstart = p;
    if (sep && sep != p) {
        size_t alen = (size_t)(sep - p);
        while (alen > 0 && (p[alen - 1] == ' ' || p[alen - 1] == '\t')) {
            alen--;
        }
        char *rest = sep + seplen;
        while (*rest == ' ' || *rest == '\t') {
            rest++;
        }
        if (alen > 0 && *rest) {
            if (alen >= artist_sz) {
                alen = artist_sz - 1;
            }
            memcpy(artist, p, alen);
            artist[alen] = '\0';
            tstart = rest;
        }
    }
    snprintf(title, title_sz, "%s", *tstart ? tstart : (name ? name : ""));
    for (char *q = title; *q; q++) {
        if (*q == '_') {
            *q = ' ';
        }
    }
}

static void set_cached_text(lv_obj_t *lab, char *cache, size_t cache_sz, const char *txt)
{
    if (strcmp(cache, txt) == 0) {
        return;
    }
    snprintf(cache, cache_sz, "%.*s", (int)(cache_sz - 1), txt);
    lv_label_set_text(lab, txt);
}

/* ============================================================
 *  W08：滚动歌词（同名 .lrc，仅 UTF-8）
 * ============================================================ */
static void lyric_sync_load(const audio_snapshot_t *s)
{
    bool has_track = (!s->scanning && s->mount_ok && s->track_count > 0
                      && s->current >= 0 && s->current < s->track_count);
    if (has_track) {
        if (s->current != s_lyric_track || s->generation != s_lyric_gen) {
            s_lyric_track = s->current;
            s_lyric_gen = s->generation;
            char mp3_path[SD_STORE_PATH_LEN];
            sd_store_music_path(s->names[s->current], mp3_path, sizeof(mp3_path));
            s_lyric_status = ui_lyrics_load_for_mp3(mp3_path);
            s_lyric_last_line = -2;
        }
    } else if (s_lyric_track != -1) {
        ui_lyrics_reset();
        s_lyric_track = -1;
        s_lyric_gen = s->generation;
        s_lyric_status = UI_LYRICS_NONE;
        s_lyric_last_line = -2;
    }
}

static void lyric_refresh_area(const audio_snapshot_t *s)
{
    char rows[6][UI_LYRIC_TEXT_MAX];
    memset(rows, 0, sizeof(rows));

    if (s->scanning) {
        snprintf(rows[2], sizeof(rows[2]), "正在扫描...");
    } else if (!s->mount_ok) {
        snprintf(rows[2], sizeof(rows[2]), "未检测到 SD 卡");
    } else if (s->track_count <= 0) {
        snprintf(rows[2], sizeof(rows[2]), "没有可播放的曲目");
    } else if (s->state == AUDIO_STATE_ERROR) {
        snprintf(rows[2], sizeof(rows[2]), "播放出错");
    } else if (s->current < 0 || s->current >= s->track_count) {
        snprintf(rows[2], sizeof(rows[2]), "请选择曲目");
    } else if (s_lyric_status == UI_LYRICS_BAD_ENC) {
        snprintf(rows[2], sizeof(rows[2]), "歌词仅支持 UTF-8");
    } else if (s_lyric_status != UI_LYRICS_OK || ui_lyrics_count() <= 0) {
        snprintf(rows[2], sizeof(rows[2]), "无歌词");
    } else {
        int cur = ui_lyrics_index_at(s->pos_ms);
        int disp = (cur < 0) ? 0 : cur;
        int top = disp - 2;
        for (int row = 0; row < 6; row++) {
            int idx = top + row;
            if (idx >= 0 && idx < ui_lyrics_count()) {
                snprintf(rows[row], sizeof(rows[row]), "%s", ui_lyrics_line(idx));
            }
        }
        if (cur != s_lyric_last_line) {
            s_lyric_last_line = cur;
            printf("[UI] lyric line=%d/%d disp=%d pos=%dms\r\n",
                   cur + 1, ui_lyrics_count(), disp + 1, s->pos_ms);
        }
    }

    for (int i = 0; i < 6; i++) {
        set_cached_text(s_info_lines[i], s_last_lines[i], sizeof(s_last_lines[i]), rows[i]);
    }
}

/* W08：切歌时读当前 MP3 的 ID3 标签（歌名/歌手） */
static void meta_sync_load(const audio_snapshot_t *s)
{
    bool has_track = (!s->scanning && s->mount_ok && s->track_count > 0
                      && s->current >= 0 && s->current < s->track_count);
    if (!has_track) {
        if (s_meta_track != -1) {
            s_meta_track = -1;
            s_meta_gen = s->generation;
            s_meta_title[0] = '\0';
            s_meta_artist[0] = '\0';
        }
        return;
    }
    if (s->current == s_meta_track && s->generation == s_meta_gen) {
        return;
    }
    s_meta_track = s->current;
    s_meta_gen = s->generation;
    s_meta_title[0] = '\0';
    s_meta_artist[0] = '\0';

    char path[SD_STORE_PATH_LEN];
    sd_store_music_path(s->names[s->current], path, sizeof(path));
    mp3_meta_t meta;
    if (mp3_meta_read(path, &meta)) {
        snprintf(s_meta_title, sizeof(s_meta_title), "%s", meta.title);
        snprintf(s_meta_artist, sizeof(s_meta_artist), "%s", meta.artist);
    }
    printf("[UI] meta %s: title=[%s] artist=[%s]\r\n",
           s->names[s->current], s_meta_title, s_meta_artist);
}

/* ============================================================
 *  音量胶囊：同步音量条 + 数值 + 喇叭 + 控制排喇叭图标
 * ============================================================ */
static void vol_update_ui(int vol)
{
    if (vol < 0) {
        vol = 0;
    }
    if (vol > 100) {
        vol = 100;
    }
    if (s_vol_bar && !lv_obj_has_state(s_vol_bar, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_vol_bar, vol, LV_ANIM_OFF);
    }
    if (s_vol_lab) {
        char vbuf[8];
        snprintf(vbuf, sizeof(vbuf), "%d", vol);
        lv_label_set_text(s_vol_lab, vbuf);
        /* 高音量时白色填充到达顶部，数值改深色保证可读 */
        lv_obj_set_style_text_color(s_vol_lab,
            lv_color_hex(vol >= 80 ? 0x132536 : 0xFFFFFF), 0);
    }
    if (s_vol_pill_icon) {
        lv_label_set_text(s_vol_pill_icon, (vol == 0) ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
        lv_obj_set_style_text_color(s_vol_pill_icon,
            lv_color_hex(vol >= 20 ? 0x132536 : 0xFFFFFF), 0);
    }
    if (s_vol_icon) {
        const char *sym = (vol == 0) ? LV_SYMBOL_MUTE
                        : (vol < 50) ? LV_SYMBOL_VOLUME_MID
                                     : LV_SYMBOL_VOLUME_MAX;
        lv_label_set_text(s_vol_icon, sym);
        lv_obj_set_style_text_color(s_vol_icon, lv_color_hex(vol == 0 ? COL_FAINT : COL_TEXT), 0);
    }
}

static void vol_hide_cb(lv_timer_t *t)
{
    if (s_vol_bar) {
        lv_obj_set_hidden(s_vol_bar, true);
    }
    lv_timer_pause(t);
}

static void vol_show_bar(void)
{
    if (!s_vol_bar) {
        return;
    }
    lv_obj_set_hidden(s_vol_bar, false);
    if (s_vol_timer) {
        lv_timer_reset(s_vol_timer);
        lv_timer_resume(s_vol_timer);
    }
}

static void vol_slider_cb(lv_event_t *e)
{
    (void)e;
    if (!s_vol_bar || !lv_obj_has_state(s_vol_bar, LV_STATE_PRESSED)) {
        return;   /* 只响应手拖；程序同步音量时不回发命令 */
    }
    int v = (int)lv_slider_get_value(s_vol_bar);
    vol_update_ui(v);
    if (v != s_last_vol) {
        s_last_vol = v;
        audio_send_cmd_arg(AUDIO_CMD_VOL_SET, v);
    }
    if (s_vol_timer) {
        lv_timer_reset(s_vol_timer);
        lv_timer_resume(s_vol_timer);
    }
}

static void vol_icon_cb(lv_event_t *e)
{
    (void)e;
    vol_show_bar();
}

/* ============================================================
 *  播放器页刷新
 * ============================================================ */
static void player_refresh(void)
{
    const audio_snapshot_t *s = &s_snap;
    bool playing = (s->state == AUDIO_STATE_PLAYING);

    lyric_sync_load(s);
    meta_sync_load(s);

    /* 标题 / 副标题：歌名（22px）在上，歌手（16px 半透明）在下 */
    char title[64] = "";
    char sub[96] = "";
    if (s->scanning) {
        snprintf(title, sizeof(title), "正在扫描...");
        snprintf(sub, sizeof(sub), "请稍候");
    } else if (!s->mount_ok) {
        snprintf(title, sizeof(title), "未检测到 SD 卡");
        snprintf(sub, sizeof(sub), "请插入存储卡后重新扫描");
    } else if (s->track_count <= 0) {
        snprintf(title, sizeof(title), "没有可播放的曲目");
        snprintf(sub, sizeof(sub), "请将 MP3 文件放入存储卡根目录");
    } else if (s->current >= 0 && s->current < s->track_count) {
        char fn_title[64], fn_artist[64];
        filename_split(s->names[s->current], fn_title, sizeof(fn_title),
                       fn_artist, sizeof(fn_artist));
        if (s_meta_title[0]) {
            snprintf(title, sizeof(title), "%s", s_meta_title);
        } else if (ui_lyrics_title()[0]) {
            snprintf(title, sizeof(title), "%s", ui_lyrics_title());
        } else {
            snprintf(title, sizeof(title), "%s", fn_title);
        }
        if (s->chapter_count > 1) {
            snprintf(sub, sizeof(sub), "《%s》 第 %d / %d 章", s->book,
                     s->chapter, s->chapter_count);
        } else if (s_meta_artist[0]) {
            snprintf(sub, sizeof(sub), "%s", s_meta_artist);
        } else if (ui_lyrics_artist()[0]) {
            snprintf(sub, sizeof(sub), "%s", ui_lyrics_artist());
        } else if (fn_artist[0]) {
            snprintf(sub, sizeof(sub), "%s", fn_artist);
        } else {
            snprintf(sub, sizeof(sub), "未知歌手");
        }
    } else {
        snprintf(title, sizeof(title), "未选择曲目");
        snprintf(sub, sizeof(sub), "共 %d 首曲目", s->track_count);
    }
    set_cached_text(s_title_label, s_last_title, sizeof(s_last_title), title);
    set_cached_text(s_sub_label, s_last_sub, sizeof(s_last_sub), sub);

    lyric_refresh_area(s);

    /* 时间与进度条 */
    char tcur[16], ttot[16];
    fmt_time(tcur, sizeof(tcur), s->pos_sec);
    if (s->dur_sec > 0) {
        fmt_time(ttot, sizeof(ttot), s->dur_sec);
    } else {
        snprintf(ttot, sizeof(ttot), "--:--");
    }
    set_cached_text(s_time_cur, s_last_time_cur, sizeof(s_last_time_cur), tcur);
    set_cached_text(s_time_tot, s_last_time_tot, sizeof(s_last_time_tot), ttot);

    if (s_progress && !lv_obj_has_state(s_progress, LV_STATE_PRESSED)) {
        int32_t val = (s->dur_sec > 0) ? (int32_t)((int64_t)s->pos_sec * 1000 / s->dur_sec) : 0;
        if (val < 0)    val = 0;
        if (val > 1000) val = 1000;
        lv_slider_set_value(s_progress, val, LV_ANIM_OFF);
    }

    /* 播放/暂停图标 */
    if (s_last_state != (int)s->state) {
        s_last_state = (int)s->state;
        if (s_play_icon) {
            lv_label_set_text(s_play_icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        }
    }

    /* 循环模式高亮 */
    int loop_on = (s->repeat_mode == 1) ? 1 : 0;
    if (s_loop_icon && loop_on != s_last_loop_on) {
        s_last_loop_on = loop_on;
        lv_obj_set_style_text_color(s_loop_icon, lv_color_hex(loop_on ? COL_HL : COL_TEXT), 0);
        lv_obj_set_style_text_opa(s_loop_icon, loop_on ? LV_OPA_COVER : LV_OPA_60, 0);
    }

    /* 睡眠定时：图标高亮 + 顶部剩余时间 */
    if (s->sleep_left_sec <= 0) {
        s_sleep_sel = 0;
    }
    int sleep_on = (s->sleep_left_sec > 0) ? 1 : 0;
    if (s_sleep_icon && sleep_on != s_last_sleep_on) {
        s_last_sleep_on = sleep_on;
        lv_obj_set_style_text_color(s_sleep_icon, lv_color_hex(sleep_on ? COL_HL : COL_TEXT), 0);
        lv_obj_set_style_text_opa(s_sleep_icon, sleep_on ? LV_OPA_COVER : LV_OPA_60, 0);
    }
    if (s_sleep_note) {
        char note[48] = "";
        if (s->sleep_left_sec > 0) {
            char trem[16];
            fmt_time(trem, sizeof(trem), s->sleep_left_sec);
            snprintf(note, sizeof(note), "睡眠定时 %s", trem);
        }
        set_cached_text(s_sleep_note, s_last_sleep_note, sizeof(s_last_sleep_note), note);
    }

    /* 音量（控制排喇叭 + 弹出胶囊） */
    int vol = s->volume;
    if (vol != s_last_vol) {
        s_last_vol = vol;
        vol_update_ui(vol);
    }
}

/* ============================================================
 *  曲目列表页（单列 6 行宽行卡片，真实 SD 曲目）
 * ============================================================ */
static void list_row_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    audio_play_index(idx);
    lv_screen_load(s_player_scr);
}

static void list_scroll_to_current(void)
{
    if (!s_list_card || s_list_row_count <= 0 || s_snap.current < 0) {
        return;
    }
    lv_obj_update_layout(s_list_card);
    int sy = 8 + s_snap.current * TRACK_ROW_STEP - 2 * TRACK_ROW_STEP;
    if (sy < 0) {
        sy = 0;
    }
    int max_scroll = 8 + s_list_row_count * TRACK_ROW_STEP - TRACK_VIEW_H;
    if (max_scroll < 0) {
        max_scroll = 0;
    }
    if (sy > max_scroll) {
        sy = max_scroll;
    }
    lv_obj_scroll_to_y(s_list_card, sy, LV_ANIM_OFF);
}

static void list_rebuild(void)
{
    if (!s_list_card) {
        return;
    }
    lv_obj_clean(s_list_card);
    memset(s_list_rows, 0, sizeof(s_list_rows));
    s_list_row_count = 0;

    if (s_snap.scanning) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "正在扫描 SD 卡...");
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        lv_obj_align(lab, LV_ALIGN_TOP_MID, 0, 18);
        return;
    }
    if (!s_snap.mount_ok) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "未检测到 SD 卡");
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        lv_obj_align(lab, LV_ALIGN_TOP_MID, 0, 18);
        return;
    }
    if (s_snap.track_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "存储卡 music 目录没有 MP3 文件");
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        lv_obj_align(lab, LV_ALIGN_TOP_MID, 0, 18);
        return;
    }

    int n = s_snap.track_count;
    if (n > AUDIO_MAX_TRACKS) {
        n = AUDIO_MAX_TRACKS;
    }
    for (int i = 0; i < n; i++) {
        lv_obj_t *row = lv_btn_create(s_list_card);
        lv_obj_set_pos(row, 12, 8 + i * TRACK_ROW_STEP);
        lv_obj_set_size(row, 650, TRACK_ROW_H);
        lv_obj_set_style_bg_color(row, lv_color_hex(i == s_snap.current ? COL_HL_DK : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_70, 0);
        lv_obj_set_style_bg_grad_dir(row, LV_GRAD_DIR_NONE, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1E4C72), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(row, lv_color_hex(COL_CARD_BD), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        s_list_rows[i] = row;

        /* 左侧曲目序号 */
        char nb[16];
        snprintf(nb, sizeof(nb), "%02d", i + 1);
        lv_obj_t *num = lv_label_create(row);
        lv_label_set_text(num, nb);
        lv_obj_set_style_text_font(num, FONT_EN20, 0);
        lv_obj_set_style_text_color(num, lv_color_hex(COL_HL), 0);
        lv_obj_set_style_text_opa(num, LV_OPA_80, 0);
        lv_obj_align(num, LV_ALIGN_LEFT_MID, 22, 0);

        /* 曲名（去歌手前缀/扩展名） */
        char fn_title[64], fn_artist[64];
        filename_split(s_snap.names[i], fn_title, sizeof(fn_title), fn_artist, sizeof(fn_artist));
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, fn_title[0] ? fn_title : s_snap.names[i]);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(lab, 470);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 66, 0);

        /* 右侧时长：仅当前播放曲目有真实时长，其余显示 --:-- */
        char db[16];
        if (i == s_snap.current && s_snap.dur_sec > 0) {
            snprintf(db, sizeof(db), "%d:%02d", s_snap.dur_sec / 60, s_snap.dur_sec % 60);
        } else {
            snprintf(db, sizeof(db), "--:--");
        }
        lv_obj_t *dl = lv_label_create(row);
        lv_label_set_text(dl, db);
        lv_obj_set_style_text_font(dl, FONT_EN16, 0);
        lv_obj_set_style_text_color(dl, lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_opa(dl, LV_OPA_80, 0);
        lv_obj_align(dl, LV_ALIGN_RIGHT_MID, -22, 0);

        lv_obj_add_event_cb(row, list_row_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    s_list_row_count = n;
    s_last_current = s_snap.current;
}

static void list_refresh(void)
{
    if (s_snap.generation != s_last_gen) {
        s_last_gen = s_snap.generation;
        list_rebuild();
    }
    if (s_snap.current != s_last_current) {
        if (s_last_current >= 0 && s_last_current < AUDIO_MAX_TRACKS && s_list_rows[s_last_current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_last_current], lv_color_hex(COL_CARD), 0);
        }
        if (s_snap.current >= 0 && s_snap.current < AUDIO_MAX_TRACKS && s_list_rows[s_snap.current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_snap.current], lv_color_hex(COL_HL_DK), 0);
        }
        s_last_current = s_snap.current;
    }
}

static void list_goto_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_list_scr);
    ui_refresh();
    list_scroll_to_current();
}

static void list_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_player_scr);
    ui_refresh();
}

/* ============================================================
 *  蓝牙页（真实扫描/连接）
 * ============================================================ */
static void bt_dev_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    bt_ctrl_connect(idx);
}

static void bt_rebuild_list(void)
{
    if (!s_bt_list) {
        return;
    }
    lv_obj_clean(s_bt_list);
    memset(s_bt_rows, 0, sizeof(s_bt_rows));

    if (s_bt_snap.dev_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_bt_list);
        lv_label_set_text(lab, s_bt_snap.discovering ? "正在搜索附近蓝牙设备..."
                          : "未发现设备，点击“扫描”搜索耳机");
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_DIM), 0);
        return;
    }
    for (int i = 0; i < s_bt_snap.dev_count && i < BT_MAX_DEVICES; i++) {
        const bt_device_t *d = &s_bt_snap.devs[i];
        char name_disp[BT_DEV_NAME_LEN + 8];
        if (d->name[0]) {
            snprintf(name_disp, sizeof(name_disp), "%s", d->name);
        } else {
            snprintf(name_disp, sizeof(name_disp), "未知设备-%02x%02x", d->addr[4], d->addr[5]);
        }
        bool is_conn = s_bt_snap.connected
                       && memcmp(d->addr, s_bt_snap.conn_bda, 6) == 0;

        lv_obj_t *row = lv_btn_create(s_bt_list);
        lv_obj_set_size(row, 744, 50);
        lv_obj_set_style_bg_color(row, lv_color_hex(is_conn ? COL_HL_DK : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_60, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);

        char txt[128];
        snprintf(txt, sizeof(txt), "%02d  %s   %02x:%02x:%02x:%02x:%02x:%02x   %lddBm",
                 i + 1, name_disp,
                 d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5],
                 (long)d->rssi);
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, txt);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_add_event_cb(row, bt_dev_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_bt_rows[i] = row;
    }
}

static void bt_refresh(void)
{
    if (s_bt_snap.generation != s_bt_last_gen) {
        s_bt_last_gen = s_bt_snap.generation;
        bt_rebuild_list();
    }
    if (!s_bt_status) {
        return;
    }
    char buf[128];
    uint32_t col = COL_DIM;
    if (s_bt_snap.connected) {
        snprintf(buf, sizeof(buf), "已连接：%s (%s)",
                 s_bt_snap.conn_name[0] ? s_bt_snap.conn_name : "耳机",
                 s_bt_snap.conn_addr);
        col = COL_OK;
    } else if (s_bt_snap.discovering) {
        snprintf(buf, sizeof(buf), "正在扫描... 已发现 %d 台设备", s_bt_snap.dev_count);
        col = COL_WARN;
    } else if (s_bt_snap.dev_count > 0) {
        snprintf(buf, sizeof(buf), "扫描完成，发现 %d 台设备，点击连接", s_bt_snap.dev_count);
    } else {
        snprintf(buf, sizeof(buf), "蓝牙空闲 - 点击扫描搜索耳机");
    }
    if (strcmp(buf, s_last_bt_status) != 0) {
        snprintf(s_last_bt_status, sizeof(s_last_bt_status), "%s", buf);
        lv_label_set_text(s_bt_status, buf);
    }
    lv_obj_set_style_text_color(s_bt_status, lv_color_hex(col), 0);
}

static void bt_scan_cb(lv_event_t *e)
{
    (void)e;
    bt_ctrl_scan_start();
}

static void bt_stop_cb(lv_event_t *e)
{
    (void)e;
    bt_ctrl_scan_stop();
}

static void bt_disconnect_cb(lv_event_t *e)
{
    (void)e;
    bt_ctrl_disconnect();
}

static void bt_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_player_scr);
    ui_refresh();
}

/* ============================================================
 *  定时刷新（150ms，增量更新）
 * ============================================================ */
static void ui_refresh(void)
{
    audio_get_snapshot(&s_snap);
    bt_ctrl_get_snapshot(&s_bt_snap);

    lv_obj_t *act = lv_screen_active();

    /* 桌面 GIF 只在桌面页播放，离页暂停省 CPU */
    if (s_home_gif) {
        bool on_home = (act == s_home_scr);
        if (on_home && !s_gif_running) {
            lv_gif_resume(s_home_gif);
            s_gif_running = true;
        } else if (!on_home && s_gif_running) {
            lv_gif_pause(s_home_gif);
            s_gif_running = false;
        }
    }

    if (act == s_list_scr) {
        list_refresh();
    } else if (act == s_bt_scr) {
        bt_refresh();
    } else if (act == s_reader_scr) {
        book_tick();
    } else if (act == s_player_scr) {
        player_refresh();
    }

    /* 唱片只在播放页且正在播放时旋转/落针，切页或暂停自动停 */
    bool spin = (act == s_player_scr) && (s_snap.state == AUDIO_STATE_PLAYING);
    vinyl_apply(spin);
}

static void ui_timer_cb(lv_timer_t *t)
{
    (void)t;
    ui_refresh();
}

/* ============================================================
 *  回调：播放器控制排
 * ============================================================ */
static void play_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_send_cmd(AUDIO_CMD_TOGGLE);
}

static void nav_btn_cb(lv_event_t *e)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(e);
    audio_snapshot_t s;
    audio_get_snapshot(&s);
    if (s.track_count <= 0) {
        return;
    }
    if (s.current >= 0 && s.chapter_count > 1) {
        audio_send_cmd(dir < 0 ? AUDIO_CMD_CH_PREV : AUDIO_CMD_CH_NEXT);
        return;
    }
    int idx = (s.current < 0) ? 0 : s.current + dir;
    if (idx < 0) {
        idx = s.track_count - 1;
    } else if (idx >= s.track_count) {
        idx = 0;
    }
    audio_play_index(idx);
}

static void loop_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_send_cmd(AUDIO_CMD_CYCLE_MODE);
}

static void sleep_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_get_snapshot(&s_snap);
    if (s_snap.sleep_left_sec <= 0) {
        s_sleep_sel = 0;
    }
    s_sleep_sel = (s_sleep_sel + 1) % 4;   /* 关 -> 15 -> 30 -> 60 -> 关 */
    if (s_sleep_sel == 0) {
        audio_send_cmd(AUDIO_CMD_SLEEP_CANCEL);
    } else {
        static const int mins[3] = { 15, 30, 60 };
        audio_send_cmd_arg(AUDIO_CMD_SLEEP_SET, mins[s_sleep_sel - 1]);
    }
    s_last_sleep_on = -1;
}

/* 进度条拖动定位 */
static void progress_cb(lv_event_t *e)
{
    (void)e;
    audio_snapshot_t s;
    audio_get_snapshot(&s);
    if (s.dur_sec <= 0 || s.current < 0) {
        return;
    }
    int32_t val = lv_slider_get_value(s_progress);
    int target = (int)((int64_t)val * s.dur_sec / 1000);
    int delta = target - s.pos_sec;
    if (delta >= 2) {
        audio_send_cmd_arg(AUDIO_CMD_SEEK_FWD, delta);
    } else if (delta <= -2) {
        audio_send_cmd_arg(AUDIO_CMD_SEEK_BACK, -delta);
    }
}

/* ============================================================
 *  回调：页面切换（返回主界面 / 蓝牙入口）
 * ============================================================ */
static void subpage_back_home_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void goto_bt_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_bt_scr);
    ui_refresh();
}

/* ============================================================
 *  构建：加载页（全屏背景图 + 正在加载中）
 * ============================================================ */
static void build_loading_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_loading_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x06090F), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);

    const lv_image_dsc_t *bg_dsc = ui_asset_bg_loading();
    if (bg_dsc) {
        lv_obj_t *bg = lv_image_create(scr);
        lv_image_set_src(bg, bg_dsc);
        lv_obj_set_pos(bg, 0, 0);
        lv_obj_set_size(bg, UI_W, UI_H);
    }

    lv_obj_t *pill = lv_obj_create(scr);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(pill, 0, 0);
    lv_obj_set_style_pad_hor(pill, 20, 0);
    lv_obj_set_style_pad_ver(pill, 8, 0);
    lv_obj_set_style_bg_color(pill, lv_color_hex(0x0D1622), 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_80, 0);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(0x2B3E52), 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_shadow_width(pill, 0, 0);
    lv_obj_set_scroll_dir(pill, LV_DIR_NONE);
    lv_obj_align(pill, LV_ALIGN_CENTER, 0, 132);

    lv_obj_t *lab = lv_label_create(pill);
    lv_label_set_text(lab, "正在加载中...");
    lv_obj_set_style_text_font(lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(0xD7E2EE), 0);
    lv_obj_center(lab);
}

/* ============================================================
 *  构建：主界面（桌面）
 * ============================================================ */
#define HOME_COLS     5
#define ICON_CELL_W   144
#define ICON_CELL_H   128
#define ICON_IMG      84
#define GRID_X0       40
#define GRID_Y0       196
#define GRID_STEP_X   144
#define GRID_STEP_Y   132
static int home_cell_x(int col) { return GRID_X0 + ICON_CELL_W / 2 + col * GRID_STEP_X; }
static int home_cell_y(int row) { return GRID_Y0 + row * GRID_STEP_Y; }

/* 桌面图标：圆角图片 + 下方名称（返回可点击按钮） */
static lv_obj_t *make_desktop_icon(lv_obj_t *parent, int cx, int y,
                                   const lv_image_dsc_t *src, const char *name)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, cx - ICON_CELL_W / 2, y);
    lv_obj_set_size(btn, ICON_CELL_W, ICON_CELL_H);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xFFFFFF), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_style_radius(btn, 16, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_outline_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);

    if (src) {
        lv_obj_t *img = lv_image_create(btn);
        lv_image_set_src(img, src);
        lv_obj_set_size(img, ICON_IMG, ICON_IMG);
        lv_obj_align(img, LV_ALIGN_TOP_MID, 0, 2);
    }

    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, name);
    lv_obj_set_style_text_font(lab, FONT_CN22, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(lab, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(lab, 0, 0);
    lv_obj_align(lab, LV_ALIGN_TOP_MID, 0, ICON_IMG + 8);

    return btn;
}

/* 底部轻提示：1.6 秒后自动消失 */
static void toast_hide_cb(lv_timer_t *t)
{
    if (s_home_toast) {
        lv_obj_set_hidden(s_home_toast, true);
    }
    lv_timer_pause(t);
}

static void toast_show(const char *msg)
{
    if (!s_home_toast) {
        return;
    }
    lv_label_set_text(s_home_toast, msg);
    lv_obj_set_hidden(s_home_toast, false);
    if (s_toast_timer) {
        lv_timer_reset(s_toast_timer);
        lv_timer_resume(s_toast_timer);
    }
}

/* ---- 主界面回调 ---- */
static void home_music_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_player_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

static void home_ebook_cb(lv_event_t *e);
static void home_album_cb(lv_event_t *e)
{
    (void)e;
    toast_show("相册功能暂未开放");
}

/* 加载页：2.4 秒后淡入主界面 */
static void loading_done_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    s_load_timer = NULL;
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_FADE_IN, 320, 0, false);
}

/* ---- 桌面分页：第 1 页图标层横滑进出，第 2 页空白（背景/时钟/GIF 常驻） ---- */
static void home_update_dots(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_home_dots[i]) {
            lv_obj_set_style_bg_opa(s_home_dots[i],
                (i == s_home_page) ? LV_OPA_90 : LV_OPA_30, 0);
        }
    }
}

static void home_layer_anim_done_cb(lv_anim_t *a)
{
    (void)a;
    if (s_home_layer) {
        lv_obj_set_hidden(s_home_layer, s_home_page == 1);
    }
}

static void home_goto_page(int page, int anim)
{
    if (!s_home_layer) {
        return;
    }
    if (page < 0) {
        page = 0;
    }
    if (page > 1) {
        page = 1;
    }
    if (page == s_home_page) {
        return;
    }
    s_home_page = page;

    lv_anim_delete(s_home_layer, (lv_anim_exec_xcb_t)lv_obj_set_x);
    int from = (page == 1) ? 0 : -UI_W;
    int to = (page == 1) ? -UI_W : 0;

    if (anim) {
        lv_obj_set_hidden(s_home_layer, false);
        lv_obj_set_x(s_home_layer, from);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_home_layer);
        lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_x);
        lv_anim_set_values(&a, from, to);
        lv_anim_set_duration(&a, 240);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_set_completed_cb(&a, home_layer_anim_done_cb);
        lv_anim_start(&a);
    } else {
        lv_obj_set_x(s_home_layer, to);
        lv_obj_set_hidden(s_home_layer, page == 1);
    }
    home_update_dots();
}

/* 桌面空白处左右滑动翻页（左滑下一页 / 右滑上一页） */
static void home_press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        s_home_dragging = 1;
        s_home_press_pt = p;
    } else if (code == LV_EVENT_PRESSING) {
        if (!s_home_dragging) {
            return;
        }
        int dx = p.x - s_home_press_pt.x;
        int dy = p.y - s_home_press_pt.y;
        int adx = (dx < 0) ? -dx : dx;
        int ady = (dy < 0) ? -dy : dy;
        if (adx >= 56 && adx > ady) {
            home_goto_page(dx < 0 ? s_home_page + 1 : s_home_page - 1, 1);
            s_home_dragging = 0;
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_home_dragging = 0;
    }
}

/* 回到桌面时默认回第 1 页（图标页） */
static void home_screen_loaded_cb(lv_event_t *e)
{
    (void)e;
    home_goto_page(0, 0);
}

static void build_home_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_home_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0A0F16), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);

    /* 全屏桌面背景 */
    const lv_image_dsc_t *bg_dsc = ui_asset_bg_desktop();
    if (bg_dsc) {
        lv_obj_t *bg = lv_image_create(scr);
        lv_image_set_src(bg, bg_dsc);
        lv_obj_set_pos(bg, 0, 0);
        lv_obj_set_size(bg, UI_W, UI_H);
    }

    /* 顶部正中央时钟：时:分:秒（每秒刷新，深色描边保证浅色背景可读） */
    s_home_clock = lv_label_create(scr);
    lv_label_set_text(s_home_clock, "--:--:--");
    lv_obj_set_style_text_font(s_home_clock, FONT_EN40, 0);
    lv_obj_set_style_text_color(s_home_clock, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_outline_stroke_width(s_home_clock, 2, 0);
    lv_obj_set_style_text_outline_stroke_color(s_home_clock, lv_color_hex(0x0A1A2E), 0);
    lv_obj_set_style_text_outline_stroke_opa(s_home_clock, LV_OPA_70, 0);
    lv_obj_align(s_home_clock, LV_ALIGN_TOP_MID, 0, 34);
    clock_refresh_all();

    /* 右上角 GIF 动图（104x104）；创建后先暂停，进入桌面才播放 */
    const lv_image_dsc_t *gif_dsc = ui_asset_gif_cat();
    if (gif_dsc) {
        s_home_gif = lv_gif_create(scr);
        lv_gif_set_src(s_home_gif, gif_dsc);
        lv_obj_set_size(s_home_gif, 104, 104);
        lv_obj_set_pos(s_home_gif, UI_W - 104 - 14, 10);
        lv_gif_pause(s_home_gif);
        s_gif_running = false;
    }

    /* 桌面分页：屏幕可接收空白处按压/滑动事件；切回桌面时默认第 1 页 */
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, home_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, home_press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, home_press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr, home_press_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(scr, home_screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);

    /* 图标层：整页透明容器（不拦截空白处点击），翻页时整层水平横滑 */
    s_home_layer = lv_obj_create(scr);
    lv_obj_set_pos(s_home_layer, 0, 0);
    lv_obj_set_size(s_home_layer, UI_W, UI_H);
    lv_obj_set_style_bg_opa(s_home_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_home_layer, 0, 0);
    lv_obj_set_style_shadow_width(s_home_layer, 0, 0);
    lv_obj_set_style_pad_all(s_home_layer, 0, 0);
    lv_obj_set_style_radius(s_home_layer, 0, 0);
    lv_obj_set_scroll_dir(s_home_layer, LV_DIR_NONE);
    lv_obj_set_clickable(s_home_layer, false);

    /* 桌面图标：音乐 / 电子书 / 相册（第一行前三列） */
    lv_obj_t *ic_music = make_desktop_icon(s_home_layer, home_cell_x(0), home_cell_y(0),
                                           ui_asset_icon_music(), "音乐");
    lv_obj_t *ic_ebook = make_desktop_icon(s_home_layer, home_cell_x(1), home_cell_y(0),
                                           ui_asset_icon_ebook(), "电子书");
    lv_obj_t *ic_album = make_desktop_icon(s_home_layer, home_cell_x(2), home_cell_y(0),
                                           ui_asset_icon_album(), "相册");

    lv_obj_add_event_cb(ic_music, home_music_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_ebook, home_ebook_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_album, home_album_cb, LV_EVENT_CLICKED, NULL);

    /* 底部页码指示点（第 2 页无图标，仅背景/时钟/GIF 常驻） */
    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = lv_obj_create(scr);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_pos(dot, 386 + i * 20, 444);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(dot, (i == 0) ? LV_OPA_90 : LV_OPA_30, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_shadow_width(dot, 0, 0);
        lv_obj_set_style_pad_all(dot, 0, 0);
        lv_obj_set_scroll_dir(dot, LV_DIR_NONE);
        lv_obj_set_clickable(dot, false);
        s_home_dots[i] = dot;
    }
    s_home_page = 0;
    home_update_dots();

    /* 底部轻提示（相册未开放等） */
    s_home_toast = lv_label_create(scr);
    lv_label_set_text(s_home_toast, "");
    lv_obj_set_style_bg_color(s_home_toast, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_home_toast, LV_OPA_70, 0);
    lv_obj_set_style_radius(s_home_toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(s_home_toast, 18, 0);
    lv_obj_set_style_pad_ver(s_home_toast, 7, 0);
    lv_obj_set_style_text_font(s_home_toast, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_home_toast, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_home_toast, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_set_hidden(s_home_toast, true);

    s_toast_timer = lv_timer_create(toast_hide_cb, 1600, NULL);
    lv_timer_pause(s_toast_timer);
}

/* ============================================================
 *  构建：播放器页（布局照 ui_test2）
 * ============================================================ */
static void build_player_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_player_scr = scr;
    style_screen(scr);

    /* ----- 顶部栏：返回 + 时间 + 睡眠提示 + 蓝牙入口 ----- */
    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 18, 12);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *back = lv_label_create(back_btn);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, FONT_ICON, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(back, LV_OPA_70, 0);
    lv_obj_center(back);
    lv_obj_add_event_cb(back_btn, subpage_back_home_cb, LV_EVENT_CLICKED, NULL);

    add_clock_label(scr, 66, 22);

    s_sleep_note = lv_label_create(scr);
    lv_label_set_text(s_sleep_note, "");
    lv_obj_set_pos(s_sleep_note, 214, 27);
    lv_obj_set_style_text_font(s_sleep_note, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_sleep_note, lv_color_hex(COL_HL), 0);

    lv_obj_t *bt_entry = make_sym_btn(scr, LV_SYMBOL_BLUETOOTH, 740, 34, 44, LV_OPA_70, NULL);
    lv_obj_add_event_cb(bt_entry, goto_bt_cb, LV_EVENT_CLICKED, NULL);

    /* ----- 左侧：黑胶唱片 + 唱臂 ----- */
    lv_obj_t *cover = lv_obj_create(scr);
    lv_obj_set_pos(cover, 64, 128);
    lv_obj_set_size(cover, 210, 210);
    lv_obj_set_style_bg_opa(cover, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    lv_obj_set_style_radius(cover, 0, 0);
    lv_obj_set_style_shadow_width(cover, 0, 0);
    lv_obj_set_style_pad_all(cover, 0, 0);
    lv_obj_set_scroll_dir(cover, LV_DIR_NONE);

    const lv_image_dsc_t *vinyl = ui_asset_vinyl_disc();
    if (vinyl) {
        s_disc = lv_image_create(cover);
        lv_image_set_src(s_disc, vinyl);
        lv_obj_set_pos(s_disc, 0, 0);
        lv_obj_set_size(s_disc, 210, 210);
        lv_image_set_pivot(s_disc, 105, 105);
        lv_image_set_antialias(s_disc, true);
        s_disc_ang = 0;
        s_disc_timer = lv_timer_create(disc_spin_cb, 25, NULL);   /* 每 25ms 转 1° */
        lv_timer_pause(s_disc_timer);
    }

    /* 唱臂容器（以枢轴为旋转原点） */
    s_arm_pivot = lv_obj_create(scr);
    lv_obj_set_size(s_arm_pivot, 200, 230);
    lv_obj_set_pos(s_arm_pivot, ARM_PX - ARM_POX, ARM_PY - ARM_POY);
    lv_obj_set_style_bg_opa(s_arm_pivot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_arm_pivot, 0, 0);
    lv_obj_set_style_pad_all(s_arm_pivot, 0, 0);
    lv_obj_set_style_radius(s_arm_pivot, 0, 0);
    lv_obj_set_style_shadow_width(s_arm_pivot, 0, 0);
    lv_obj_set_scroll_dir(s_arm_pivot, LV_DIR_NONE);
    lv_obj_set_style_transform_pivot_x(s_arm_pivot, ARM_POX, 0);
    lv_obj_set_style_transform_pivot_y(s_arm_pivot, ARM_POY, 0);
    s_arm_angle = ARM_ANG_OFF;

    static const lv_point_precise_t arm_pts[] = {
        { 0, 0 }, { 58, 45 }, { 92, 51 },
    };
    lv_obj_t *tube = lv_line_create(s_arm_pivot);
    lv_obj_set_size(tube, 100, 56);
    lv_obj_set_pos(tube, ARM_POX, ARM_POY);
    lv_line_set_points(tube, arm_pts, 3);
    lv_obj_set_style_line_color(tube, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_line_width(tube, 6, 0);
    lv_obj_set_style_line_rounded(tube, true, 0);
    lv_obj_set_style_line_opa(tube, LV_OPA_COVER, 0);

    lv_obj_t *base = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(base, 40, 40);
    lv_obj_set_pos(base, ARM_POX - 20, ARM_POY - 20);
    lv_obj_set_style_bg_opa(base, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(base, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(base, 0, 0);
    lv_obj_set_style_pad_all(base, 0, 0);
    lv_obj_set_style_shadow_width(base, 0, 0);
    lv_obj_set_scroll_dir(base, LV_DIR_NONE);

    lv_obj_t *ring = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(ring, 24, 24);
    lv_obj_set_pos(ring, ARM_POX - 12, ARM_POY - 12);
    lv_obj_set_style_bg_color(ring, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 0, 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_set_style_shadow_width(ring, 0, 0);
    lv_obj_set_scroll_dir(ring, LV_DIR_NONE);

    lv_obj_t *cap = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(cap, 8, 8);
    lv_obj_set_pos(cap, ARM_POX - 4, ARM_POY - 4);
    lv_obj_set_style_bg_color(cap, lv_color_hex(0xC9D8E6), 0);
    lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(cap, 0, 0);
    lv_obj_set_style_pad_all(cap, 0, 0);
    lv_obj_set_style_shadow_width(cap, 0, 0);
    lv_obj_set_scroll_dir(cap, LV_DIR_NONE);

    lv_obj_t *head = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(head, 18, 10);
    lv_obj_set_pos(head, ARM_POX + 97 - 9, ARM_POY + 52 - 5);
    lv_obj_set_style_bg_color(head, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(head, 3, 0);
    lv_obj_set_style_border_width(head, 0, 0);
    lv_obj_set_style_pad_all(head, 0, 0);
    lv_obj_set_style_shadow_width(head, 0, 0);
    lv_obj_set_scroll_dir(head, LV_DIR_NONE);
    lv_obj_set_style_transform_pivot_x(head, 9, 0);
    lv_obj_set_style_transform_pivot_y(head, 5, 0);
    lv_obj_set_style_transform_rotation(head, 100, 0);

    lv_obj_t *screw = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(screw, 6, 6);
    lv_obj_set_pos(screw, ARM_POX + 97 - 3, ARM_POY + 52 - 3);
    lv_obj_set_style_bg_color(screw, lv_color_hex(0x2A3F55), 0);
    lv_obj_set_style_bg_opa(screw, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(screw, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(screw, 0, 0);
    lv_obj_set_style_pad_all(screw, 0, 0);
    lv_obj_set_style_shadow_width(screw, 0, 0);
    lv_obj_set_scroll_dir(screw, LV_DIR_NONE);

    lv_obj_t *tip = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(tip, 12, 10);
    lv_obj_set_pos(tip, ARM_POX + 112 - 6, ARM_POY + 55 - 5);
    lv_obj_set_style_bg_color(tip, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(tip, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tip, 3, 0);
    lv_obj_set_style_border_width(tip, 0, 0);
    lv_obj_set_style_pad_all(tip, 0, 0);
    lv_obj_set_style_shadow_width(tip, 0, 0);
    lv_obj_set_scroll_dir(tip, LV_DIR_NONE);
    lv_obj_set_style_transform_pivot_x(tip, 6, 0);
    lv_obj_set_style_transform_pivot_y(tip, 5, 0);
    lv_obj_set_style_transform_rotation(tip, 100, 0);

    lv_obj_set_style_transform_rotation(s_arm_pivot, ARM_ANG_OFF, 0);

    /* 歌名（右上，22px 右对齐）+ 歌手（16px 半透明） */
    s_title_label = lv_label_create(scr);
    lv_label_set_text(s_title_label, "未选择曲目");
    lv_label_set_long_mode(s_title_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_title_label, 400, 32);
    lv_obj_set_pos(s_title_label, 336, 58);
    lv_obj_set_style_text_font(s_title_label, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_title_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_align(s_title_label, LV_TEXT_ALIGN_RIGHT, 0);

    s_sub_label = lv_label_create(scr);
    lv_label_set_text(s_sub_label, "");
    lv_label_set_long_mode(s_sub_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_sub_label, 400, 24);
    lv_obj_set_pos(s_sub_label, 336, 92);
    lv_obj_set_style_text_font(s_sub_label, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_sub_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_sub_label, LV_OPA_60, 0);
    lv_obj_set_style_text_align(s_sub_label, LV_TEXT_ALIGN_RIGHT, 0);

    /* 歌词区：6 行渐隐（当前行固定第 3 行 22px 高亮） */
    static const int ly_y[6]    = { 136, 172, 212, 254, 290, 326 };
    static const int ly_sz[6]   = { 16, 16, 22, 16, 16, 16 };
    static const lv_opa_t ly_op[6] = { LV_OPA_30, LV_OPA_40, LV_OPA_COVER,
                                       LV_OPA_40, LV_OPA_30, LV_OPA_20 };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *ly = lv_label_create(scr);
        lv_label_set_text(ly, "");
        lv_label_set_long_mode(ly, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_size(ly, 400, (ly_sz[i] == 22) ? 32 : 24);
        lv_obj_set_pos(ly, 336, ly_y[i]);
        lv_obj_set_style_text_color(ly, lv_color_hex(COL_TEXT), 0);
        lv_obj_set_style_text_opa(ly, ly_op[i], 0);
        lv_obj_set_style_text_font(ly, (ly_sz[i] == 22) ? FONT_CN22 : FONT_CN16, 0);
        s_info_lines[i] = ly;
        s_last_lines[i][0] = '\0';
    }

    /* 进度条 */
    s_progress = lv_slider_create(scr);
    lv_obj_set_size(s_progress, 672, 8);
    lv_obj_set_pos(s_progress, 64, 382);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_progress, LV_OPA_20, 0);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_progress, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_progress, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_progress, 0, 0);
    lv_obj_set_style_radius(s_progress, 3, 0);
    lv_obj_set_style_radius(s_progress, 3, LV_PART_INDICATOR);
    lv_slider_set_range(s_progress, 0, 1000);
    lv_slider_set_value(s_progress, 0, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_progress, progress_cb, LV_EVENT_RELEASED, NULL);

    /* 时间行：左当前 / 右总时长 */
    s_time_cur = lv_label_create(scr);
    lv_label_set_text(s_time_cur, "00:00");
    lv_obj_set_pos(s_time_cur, 64, 398);
    lv_obj_set_style_text_font(s_time_cur, FONT_EN16, 0);
    lv_obj_set_style_text_color(s_time_cur, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(s_time_cur, LV_OPA_50, 0);

    s_time_tot = lv_label_create(scr);
    lv_label_set_text(s_time_tot, "--:--");
    lv_obj_set_pos(s_time_tot, UI_W - 64 - 48, 398);
    lv_obj_set_style_text_font(s_time_tot, FONT_EN16, 0);
    lv_obj_set_style_text_color(s_time_tot, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(s_time_tot, LV_OPA_50, 0);

    /* 控制排 7 键（中心 x = 100/200/300/400/500/600/700） */
    lv_obj_t *info_btn = make_sym_btn(scr, LV_SYMBOL_LIST, 100, 422, 44, LV_OPA_60, NULL);
    lv_obj_t *loop_btn = make_sym_btn(scr, LV_SYMBOL_LOOP, 200, 422, 44, LV_OPA_60, &s_loop_icon);
    lv_obj_t *prev_btn = make_sym_btn(scr, LV_SYMBOL_PREV, 300, 422, 44, LV_OPA_90, NULL);
    lv_obj_t *next_btn = make_sym_btn(scr, LV_SYMBOL_NEXT, 500, 422, 44, LV_OPA_90, NULL);
    lv_obj_t *sleep_btn = make_sym_btn(scr, LV_SYMBOL_BELL, 600, 422, 44, LV_OPA_60, &s_sleep_icon);
    lv_obj_t *vol_btn = make_sym_btn(scr, LV_SYMBOL_VOLUME_MAX, 700, 422, 44, LV_OPA_60, &s_vol_icon);

    /* 音量条：竖向胶囊（透明槽 + 白描边 + 白色填充 + 顶部数值 + 底部喇叭），
     * 贴右边居中（724..788, 134..334），点喇叭弹出 3 秒后自动收起 */
    s_vol_bar = lv_slider_create(scr);
    lv_slider_set_orientation(s_vol_bar, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_obj_set_size(s_vol_bar, 64, 200);
    lv_obj_set_pos(s_vol_bar, 724, 134);
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(s_vol_bar, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(s_vol_bar, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_vol_bar, 3, 0);
    lv_obj_set_style_radius(s_vol_bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(s_vol_bar, 0, 0);
    lv_obj_set_style_pad_all(s_vol_bar, 5, 0);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_vol_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    /* 滑块圆点隐藏（只保留胶囊填充 + 数值） */
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(s_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(s_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_width(s_vol_bar, 8, LV_PART_KNOB);
    lv_obj_set_style_height(s_vol_bar, 8, LV_PART_KNOB);
    lv_obj_set_style_radius(s_vol_bar, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_slider_set_range(s_vol_bar, 0, 100);
    lv_slider_set_value(s_vol_bar, 0, LV_ANIM_OFF);

    s_vol_lab = lv_label_create(s_vol_bar);
    lv_label_set_text(s_vol_lab, "0");
    lv_obj_set_style_text_font(s_vol_lab, FONT_EN20, 0);
    lv_obj_set_style_text_color(s_vol_lab, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_vol_lab, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(s_vol_lab, 4, 0);
    lv_obj_set_style_pad_ver(s_vol_lab, 1, 0);
    lv_obj_align(s_vol_lab, LV_ALIGN_TOP_MID, 0, 10);

    s_vol_pill_icon = lv_label_create(s_vol_bar);
    lv_label_set_text(s_vol_pill_icon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_font(s_vol_pill_icon, FONT_ICON, 0);
    lv_obj_set_style_text_color(s_vol_pill_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_vol_pill_icon, LV_ALIGN_BOTTOM_MID, 0, -10);

    lv_obj_set_hidden(s_vol_bar, true);
    lv_obj_add_event_cb(s_vol_bar, vol_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s_vol_timer = lv_timer_create(vol_hide_cb, 3000, NULL);
    lv_timer_pause(s_vol_timer);

    /* 中央播放/暂停键：48x48 白 16% 圆 + 20px 白图标 */
    lv_obj_t *play = lv_btn_create(scr);
    lv_obj_set_size(play, 48, 48);
    lv_obj_set_pos(play, 400 - 24, 422 - 24);
    lv_obj_set_style_radius(play, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(play, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(play, (lv_opa_t)40, 0);
    lv_obj_set_style_shadow_width(play, 0, 0);
    lv_obj_set_style_border_width(play, 0, 0);
    lv_obj_set_style_pad_all(play, 0, 0);
    s_play_icon = lv_label_create(play);
    lv_label_set_text(s_play_icon, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_font(s_play_icon, FONT_ICON, 0);
    lv_obj_set_style_text_color(s_play_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(s_play_icon);

    /* 事件绑定 */
    lv_obj_add_event_cb(info_btn, list_goto_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(loop_btn, loop_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(prev_btn, nav_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(-1));
    lv_obj_add_event_cb(next_btn, nav_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(+1));
    lv_obj_add_event_cb(play, play_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(sleep_btn, sleep_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(vol_btn, vol_icon_cb, LV_EVENT_CLICKED, NULL);
}

/* ============================================================
 *  构建：曲目列表页（单列 6 行宽行卡片，上下滚动）
 * ============================================================ */
static void build_list_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_list_scr = scr;
    style_screen(scr);

    /* 左上角返回箭头（与播放器页一致，返回播放器）+ 时间 + 居中标题 */
    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 18, 12);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *back_ic = lv_label_create(back_btn);
    lv_label_set_text(back_ic, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back_ic, FONT_ICON, 0);
    lv_obj_set_style_text_color(back_ic, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(back_ic, LV_OPA_70, 0);
    lv_obj_center(back_ic);
    lv_obj_add_event_cb(back_btn, list_back_cb, LV_EVENT_CLICKED, NULL);

    add_clock_label(scr, 66, 22);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "曲目列表");
    lv_obj_set_size(tl, 200, 32);
    lv_obj_set_pos(tl, 300, 20);
    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(tl, FONT_CN22, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);

    s_list_card = lv_obj_create(scr);
    lv_obj_set_pos(s_list_card, 60, TRACK_VIEW_Y);
    lv_obj_set_size(s_list_card, 680, TRACK_VIEW_H);
    style_card(s_list_card, COL_CARD, COL_CARD_BD);
    lv_obj_set_style_pad_all(s_list_card, 0, 0);
    lv_obj_set_style_radius(s_list_card, 14, 0);
    lv_obj_set_scroll_dir(s_list_card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list_card, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_elastic(s_list_card, true);
    lv_obj_set_scroll_momentum(s_list_card, true);
    lv_obj_set_clickable(s_list_card, true);
    lv_obj_set_style_bg_color(s_list_card, lv_color_hex(COL_HL), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_list_card, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_list_card, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_list_card, 3, LV_PART_SCROLLBAR);
}

/* ============================================================
 *  构建：蓝牙页
 * ============================================================ */
static void build_bt_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_bt_scr = scr;
    style_screen(scr);

    add_clock_label(scr, 24, 13);
    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "蓝牙 - A2DP");
    lv_obj_set_pos(tl, 100, 12);
    lv_obj_set_style_text_font(tl, FONT_CN22, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *back = make_card_btn(scr, "返回", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(back, 90, 32);
    lv_obj_set_pos(back, UI_W - 114, 14);
    lv_obj_add_event_cb(back, bt_back_cb, LV_EVENT_CLICKED, NULL);

    s_bt_status = lv_label_create(scr);
    lv_label_set_text(s_bt_status, "蓝牙空闲 - 点击扫描搜索耳机");
    lv_obj_set_pos(s_bt_status, 24, 56);
    lv_obj_set_style_text_font(s_bt_status, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_bt_status, lv_color_hex(COL_DIM), 0);

    s_bt_list = lv_obj_create(scr);
    lv_obj_set_pos(s_bt_list, 20, 88);
    lv_obj_set_size(s_bt_list, 760, 300);
    style_card(s_bt_list, COL_CARD, COL_CARD_BD);
    lv_obj_set_style_pad_row(s_bt_list, 6, 0);
    lv_obj_set_flex_flow(s_bt_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_bt_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_bt_list, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *b_scan = make_card_btn(scr, "扫描", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(b_scan, 170, 46);
    lv_obj_set_pos(b_scan, 24, 408);
    lv_obj_add_event_cb(b_scan, bt_scan_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_stop = make_card_btn(scr, "停止", lv_color_hex(COL_BTN), lv_color_hex(COL_TEXT));
    lv_obj_set_size(b_stop, 170, 46);
    lv_obj_set_pos(b_stop, 210, 408);
    lv_obj_add_event_cb(b_stop, bt_stop_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b_disc = make_card_btn(scr, "断开连接", lv_color_hex(COL_BTN), lv_color_hex(COL_TEXT));
    lv_obj_set_size(b_disc, 350, 46);
    lv_obj_set_pos(b_disc, 396, 408);
    lv_obj_add_event_cb(b_disc, bt_disconnect_cb, LV_EVENT_CLICKED, NULL);
}

/* ============================================================
 *  电子书：目录选书（6 行可视滚动）+ 阅读页（卷页翻面）
 * ============================================================ */
static void ebook_refresh_base(void);
static void ebook_start_flip(int dir);

/* 显示 / 隐藏阅读控制条（平常只留纸页与文字，点击纸面切换） */
static void reader_set_ui(int on)
{
    s_reader_ui = on;
    if (s_rd_botbar) {
        lv_obj_set_hidden(s_rd_botbar, !on);
    }
}

static void ebook_toggle_ui_cb(lv_event_t *e)
{
    (void)e;
    if (s_swipe_suppress) { s_swipe_suppress = 0; return; } /* 边缘滑动翻页不弹界面 */
    if (s_flipping || s_toc_open) return;
    reader_set_ui(!s_reader_ui);
}

/* 把当前书当前页写到下层纸卡 + 页码 + 按钮可用状态（数据来自 reader.c） */
static void ebook_refresh_base(void)
{
    if (!s_ebook_body || !s_ebook_page_lab) {
        return;
    }
    const book_status_t *st = book_get_status();
    if (!st->opened || st->page_count <= 0) {
        return;
    }
    if (s_ebook_page < 0) {
        s_ebook_page = 0;
    }
    if (s_ebook_page >= st->page_count) {
        s_ebook_page = st->page_count - 1;
    }

    lv_label_set_text(s_ebook_body, book_page_text(s_ebook_page));
    if (s_ebook_chap) {
        lv_label_set_text(s_ebook_chap, book_page_chapter(s_ebook_page));
    }

    char b[48];
    snprintf(b, sizeof(b), "第 %d / %d 页", s_ebook_page + 1, st->page_count);
    lv_label_set_text(s_ebook_page_lab, b);

    lv_obj_t *pl = s_ebook_prev_btn ? lv_obj_get_child(s_ebook_prev_btn, 0) : NULL;
    if (pl) {
        lv_obj_set_style_text_color(pl,
            lv_color_hex((s_ebook_page == 0) ? COL_FAINT : COL_HL), 0);
    }
    lv_obj_t *nl = s_ebook_next_btn ? lv_obj_get_child(s_ebook_next_btn, 0) : NULL;
    if (nl) {
        lv_obj_set_style_text_color(nl,
            lv_color_hex((s_ebook_page >= st->page_count - 1) ? COL_FAINT : COL_HL), 0);
    }
}

/* 取消翻页（切换目录/退出时防残留） */
static void ebook_cancel_flip(void)
{
    if (s_flip_timer) {
        lv_timer_delete(s_flip_timer);
        s_flip_timer = NULL;
    }
    s_flipping = 0;
    s_flip_dir = 0;
    if (s_flip_page)   lv_obj_set_hidden(s_flip_page, true);
    if (s_flip_shadow) lv_obj_set_hidden(s_flip_shadow, true);
}

/* 翻页动画：卷起的纸面从右向左收走（下一页）/ 从左侧卷回展开（上一页）
 * 用真实经过时间插值（200ms），帧率低时自动跳帧，不会拖成秒级。 */
static void flip_anim_cb(lv_timer_t *t)
{
    (void)t;
    const int DUR = 200;
    int elapsed = (int)((esp_timer_get_time() - s_flip_t0) / 1000);
    if (elapsed < 0) {
        elapsed = 0;
    }
    if (elapsed > DUR) {
        elapsed = DUR;
    }
    if (elapsed == s_flip_prog) {
        return;                 /* 同一时间片内重复回调，跳过重绘 */
    }
    s_flip_prog = elapsed;

    float p = (float)elapsed / (float)DUR;
    float e = p * p * (3.0f - 2.0f * p);          /* smoothstep 缓入缓出 */

    int w;
    if (s_flip_dir > 0) {
        w = (int)(EBOOK_PAGE_W * (1.0f - e));     /* 当前页向左卷走 */
    } else {
        w = (int)(EBOOK_PAGE_W * e);              /* 上一页向左展开回来 */
    }
    if (w < 1) {
        w = 1;
    }
    lv_obj_set_width(s_flip_page, w);

    /* 卷边阴影跟着纸张边缘移动，落在下方纸面上 */
    int edge_x = EBOOK_PAGE_X + w;
    if (edge_x > EBOOK_PAGE_X + 6 && edge_x < EBOOK_PAGE_X + EBOOK_PAGE_W - 2) {
        lv_obj_set_hidden(s_flip_shadow, false);
        lv_obj_set_pos(s_flip_shadow, edge_x - 16, EBOOK_PAGE_Y);
    } else {
        lv_obj_set_hidden(s_flip_shadow, true);
    }

    if (s_flip_prog >= DUR) {
        if (s_flip_dir < 0) {
            /* 上一页展开完毕：底层切到目标页，再撤掉覆盖层 */
            s_ebook_page = s_flip_target;
            ebook_refresh_base();
            book_set_page(s_ebook_page);
        }
        lv_obj_set_hidden(s_flip_page, true);
        lv_obj_set_hidden(s_flip_shadow, true);
        lv_timer_delete(s_flip_timer);
        s_flip_timer = NULL;
        printf("[UI] flip -> page %d done in %lld ms\r\n", s_ebook_page,
               (long long)((esp_timer_get_time() - s_flip_t0) / 1000));
        s_flipping = 0;
        s_flip_dir = 0;
    }
}

/* 开始翻页（dir=+1 下一页 / -1 上一页） */
static void ebook_start_flip(int dir)
{
    if (s_flipping) {
        return;
    }
    const book_status_t *st = book_get_status();
    if (!st->opened || st->page_count <= 0) {
        return;
    }
    int target = s_ebook_page + dir;
    if (target < 0 || target >= st->page_count) {
        return;
    }

    s_flip_dir = dir;
    s_flip_target = target;
    s_flip_prog = 0;
    s_flip_t0 = esp_timer_get_time();
    s_flipping = 1;

    if (dir > 0) {
        /* 下一页：覆盖层显示“当前页”，底层立刻换成下一页，覆盖层从右向左收走 */
        lv_label_set_text(s_flip_chap, book_page_chapter(s_ebook_page));
        lv_label_set_text(s_flip_body, book_page_text(s_ebook_page));
        s_ebook_page = target;
        ebook_refresh_base();
        book_set_page(s_ebook_page);
        lv_obj_set_pos(s_flip_page, EBOOK_PAGE_X, EBOOK_PAGE_Y);
        lv_obj_set_width(s_flip_page, EBOOK_PAGE_W);
    } else {
        /* 上一页：底层保持当前页，覆盖层显示“上一页”并从左向右展开盖住 */
        lv_label_set_text(s_flip_chap, book_page_chapter(target));
        lv_label_set_text(s_flip_body, book_page_text(target));
        lv_obj_set_pos(s_flip_page, EBOOK_PAGE_X, EBOOK_PAGE_Y);
        lv_obj_set_width(s_flip_page, 1);
    }
    lv_obj_set_hidden(s_flip_shadow, true);
    lv_obj_set_hidden(s_flip_page, false);

    if (s_flip_timer) {
        lv_timer_delete(s_flip_timer);
        s_flip_timer = NULL;
    }
    s_flip_timer = lv_timer_create(flip_anim_cb, 16, NULL);
}

static void ebook_prev_cb(lv_event_t *e)
{
    (void)e;
    ebook_start_flip(-1);
}

static void ebook_next_cb(lv_event_t *e)
{
    (void)e;
    ebook_start_flip(+1);
}

/* ---- 小说章节目录浮层：右侧抽屉列出当前书识别出的章节 ---- */
static void reader_toc_close(void)
{
    s_toc_open = 0;
    if (s_rd_toc) {
        lv_obj_set_hidden(s_rd_toc, true);
    }
}

static void reader_toc_chapter_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= book_chapter_count()) {
        return;
    }
    reader_toc_close();
    if (s_flipping) {
        ebook_cancel_flip();
    }
    int page = book_chapter_page(idx);
    s_ebook_page = page;
    book_set_page(s_ebook_page);
    ebook_refresh_base();
}

/* 打开目录时按当前书章节重新构建列表 */
static void reader_toc_rebuild(void)
{
    if (!s_toc_list) {
        return;
    }
    lv_obj_clean(s_toc_list);
    const book_status_t *st = book_get_status();
    int n = book_chapter_count();
    if (s_rd_toc_sub) {
        char b[96];
        if (st->opened) {
            snprintf(b, sizeof(b), "%s · 共 %d 章", st->title, n);
        } else {
            snprintf(b, sizeof(b), "未打开书籍");
        }
        lv_label_set_text(s_rd_toc_sub, b);
    }
    if (n <= 0) {
        lv_obj_t *lab = lv_label_create(s_toc_list);
        lv_label_set_text(lab, st->opened ? "未识别到章节（第…章）" : "请先打开一本书");
        lv_obj_set_pos(lab, 26, 14);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(0x8A7A62), 0);
        return;
    }
    int cur = book_chapter_index_for_page(s_ebook_page);
    for (int i = 0; i < n; i++) {
        lv_obj_t *row = lv_btn_create(s_toc_list);
        lv_obj_set_pos(row, 12, 8 + i * 60);
        lv_obj_set_size(row, 306, 52);
        bool is_cur = (i == cur);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xEFE3CB), 0);
        lv_obj_set_style_bg_opa(row, is_cur ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xE3D3B2), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_add_event_cb(row, reader_toc_chapter_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, book_chapter_title(i));
        lv_obj_set_pos(lab, 18, 14);
        lv_obj_set_size(lab, 270, 24);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(is_cur ? 0x8A5A1E : 0x4A4236), 0);
    }
}

static void reader_toc_close_cb(lv_event_t *e)
{
    (void)e;
    reader_toc_close();
}

static void reader_toc_open_cb(lv_event_t *e)
{
    (void)e;
    if (s_flipping || !s_rd_toc) {
        return;
    }
    reader_toc_rebuild();
    s_toc_open = 1;
    lv_obj_set_hidden(s_rd_toc, false);
}

/* ---- 左右边缘滑动翻页：滑动只翻页，不弹出控制条 ---- */
static void reader_press_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    s_touch_x0 = p.x;
    s_touch_y0 = p.y;
    s_touch_drag = 0;
    s_swipe_suppress = 0;
}

static void reader_pressing_cb(lv_event_t *e)
{
    (void)e;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    int dx = p.x - s_touch_x0;
    int dy = p.y - s_touch_y0;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > 20 && dx > dy) {
        s_touch_drag = 1;
    }
}

static void reader_release_cb(lv_event_t *e)
{
    (void)e;
    if (!s_touch_drag) {
        return;
    }
    s_touch_drag = 0;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(ind, &p);
    int dx = p.x - s_touch_x0;
    /* 仅屏幕左右两侧 150px 边缘区域内的横向滑动生效 */
    int in_edge = (s_touch_x0 <= 150 || s_touch_x0 >= UI_W - 150);
    if (!in_edge || (dx > -44 && dx < 44)) {
        return;
    }
    s_swipe_suppress = 1;
    if (s_flipping || s_toc_open) {
        return;
    }
    if (dx < 0) {
        ebook_start_flip(+1);   /* 向左滑 → 下一页 */
    } else {
        ebook_start_flip(-1);   /* 向右滑 → 上一页 */
    }
}

/* 回到目录页 */
static void reader_exit_cb(lv_event_t *e)
{
    (void)e;
    if (s_flipping) {
        ebook_cancel_flip();
    }
    reader_toc_close();
    book_flush_bookmark();
    lv_screen_load_anim(s_ebook_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

/* 选书列表中点选小说 → 打开真实 TXT（可能恢复书签），进入阅读页 */
static void ebook_book_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_book_count) {
        return;
    }
    book_file_t *bf = &s_book_files[idx];
    bool ok = book_open(bf->path, bf->name);
    if (!ok) {
        if (s_ebook_hint) {
            lv_label_set_text(s_ebook_hint, "打开失败，编码或文件损坏");
            lv_obj_set_style_text_color(s_ebook_hint, lv_color_hex(0xC0392B), 0);
        }
        return;
    }
    if (s_ebook_hint) {
        char hb[48];
        snprintf(hb, sizeof(hb), "共 %d 本 · 上下滑动", s_book_count);
        lv_label_set_text(s_ebook_hint, hb);
        lv_obj_set_style_text_color(s_ebook_hint, lv_color_hex(EBOOK_TAN), 0);
    }
    ebook_cancel_flip();
    reader_toc_close();
    const book_status_t *st = book_get_status();
    s_ebook_page = (st->page >= 0) ? st->page : 0;
    reader_set_ui(0);
    ebook_refresh_base();
    lv_screen_load_anim(s_reader_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ---- 构建：电子书目录页（6 行可视滚动选书） ---- */
static const uint32_t k_cover_cols[8] = {
    0x9C6B3F, 0x6E8C6A, 0x7C7FA8, 0x9C7AA6,
    0xB0895A, 0x4F8A8B, 0x8A7C6A, 0xA6785A,
};

static void ebook_list_rebuild(void)
{
    if (!s_ebook_list) {
        return;
    }
    lv_obj_clean(s_ebook_list);
    s_book_count = book_scan(s_book_files, BOOK_MAX_FILES);

    if (s_ebook_hint) {
        char hint[64];
        if (s_book_count > 0) {
            snprintf(hint, sizeof(hint), "共 %d 本 · 上下滑动", s_book_count);
        } else {
            snprintf(hint, sizeof(hint), "books 目录暂无 TXT");
        }
        lv_label_set_text(s_ebook_hint, hint);
        lv_obj_set_style_text_color(s_ebook_hint, lv_color_hex(EBOOK_TAN), 0);
    }

    if (s_book_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_ebook_list);
        lv_label_set_text(lab, "将 UTF-8 编码的 .txt 小说放入存储卡 books 目录");
        lv_obj_set_pos(lab, 26, 20);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(0x8B7B65), 0);
        return;
    }

    for (int i = 0; i < s_book_count; i++) {
        const book_file_t *bf = &s_book_files[i];

        /* 书名与作者：文件名去 .txt；若形如 "书名 - 作者" 则拆分作者 */
        char base[BOOK_NAME_MAX];
        memcpy(base, bf->name, sizeof(base));
        base[sizeof(base) - 1] = '\0';
        size_t bl = strlen(base);
        if (bl > 4 && strcasecmp(base + bl - 4, ".txt") == 0) {
            base[bl - 4] = '\0';
        }
        char title[BOOK_NAME_MAX];
        const char *author = NULL;
        char *dash = strstr(base, " - ");
        if (dash && dash != base) {
            *dash = '\0';
            author = dash + 3;
            while (*author == ' ') {
                author++;
            }
        }
        snprintf(title, sizeof(title), "%s", base);

        lv_obj_t *row = lv_btn_create(s_ebook_list);
        lv_obj_set_pos(row, 12, 8 + i * 61);
        lv_obj_set_size(row, 650, 56);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xFBF7EC), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xEFE3CB), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(row, lv_color_hex(0xE4D9C3), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_radius(row, 12, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_ext_click_area(row, 2);
        lv_obj_add_event_cb(row, ebook_book_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* 左侧序号封面块 */
        lv_obj_t *thumb = lv_obj_create(row);
        lv_obj_set_pos(thumb, 12, 7);
        lv_obj_set_size(thumb, 40, 42);
        lv_obj_set_style_bg_color(thumb, lv_color_hex(k_cover_cols[i % 8]), 0);
        lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(thumb, 8, 0);
        lv_obj_set_style_border_width(thumb, 0, 0);
        lv_obj_set_style_shadow_width(thumb, 0, 0);
        lv_obj_set_style_pad_all(thumb, 0, 0);
        lv_obj_set_scroll_dir(thumb, LV_DIR_NONE);
        lv_obj_set_clickable(thumb, false);
        lv_obj_t *num = lv_label_create(thumb);
        char nb[16];
        snprintf(nb, sizeof(nb), "%02d", i + 1);
        lv_label_set_text(num, nb);
        lv_obj_set_style_text_font(num, FONT_EN16, 0);
        lv_obj_set_style_text_color(num, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(num, LV_OPA_90, 0);
        lv_obj_center(num);

        /* 书名 */
        lv_obj_t *bt = lv_label_create(row);
        lv_label_set_text(bt, title);
        lv_obj_set_pos(bt, 64, 1);
        lv_obj_set_size(bt, 480, 28);
        lv_label_set_long_mode(bt, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(bt, FONT_CN22, 0);
        lv_obj_set_style_text_color(bt, lv_color_hex(EBOOK_INK), 0);

        /* 副标题：作者（若文件名带 " - "）或 文件大小 */
        char sub[64];
        if (author && *author) {
            snprintf(sub, sizeof(sub), "%s", author);
        } else if (bf->size >= 1024u * 1024u) {
            snprintf(sub, sizeof(sub), "%u.%u MB", (unsigned)(bf->size / (1024u * 1024u)),
                     (unsigned)((bf->size / (1024u * 102u)) % 10u));
        } else {
            snprintf(sub, sizeof(sub), "%u KB", (unsigned)((bf->size + 1023u) / 1024u));
        }
        lv_obj_t *bs = lv_label_create(row);
        lv_label_set_text(bs, sub);
        lv_obj_set_pos(bs, 66, 29);
        lv_obj_set_size(bs, 500, 22);
        lv_label_set_long_mode(bs, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(bs, FONT_CN16, 0);
        lv_obj_set_style_text_color(bs, lv_color_hex(0x8B7B65), 0);

        /* 右侧箭头 */
        lv_obj_t *arrow = lv_label_create(row);
        lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(arrow, FONT_ICON, 0);
        lv_obj_set_style_text_color(arrow, lv_color_hex(EBOOK_TAN), 0);
        lv_obj_set_style_text_opa(arrow, LV_OPA_80, 0);
        lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -16, 0);
    }
}

static void home_ebook_cb(lv_event_t *e)
{
    (void)e;
    ebook_list_rebuild();
    if (s_ebook_list) {
        lv_obj_scroll_to_y(s_ebook_list, 0, LV_ANIM_OFF);
    }
    lv_screen_load_anim(s_ebook_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

static void build_ebook_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_ebook_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(EBOOK_PAPER), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);

    /* 顶栏：返回 + 左上时间 + 居中标题 + 右侧提示 */
    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 18, 12);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *back = lv_label_create(back_btn);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, FONT_ICON, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(EBOOK_INK), 0);
    lv_obj_set_style_text_opa(back, LV_OPA_80, 0);
    lv_obj_center(back);
    lv_obj_add_event_cb(back_btn, subpage_back_home_cb, LV_EVENT_CLICKED, NULL);

    add_dark_clock_label(scr, 66, 22);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "电子书");
    lv_obj_set_size(tl, 200, 32);
    lv_obj_set_pos(tl, 300, 20);
    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(tl, FONT_CN22, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(EBOOK_INK), 0);

    s_ebook_hint = lv_label_create(scr);
    lv_label_set_text(s_ebook_hint, "");
    lv_obj_set_size(s_ebook_hint, 210, 22);
    lv_obj_set_pos(s_ebook_hint, 560, 26);
    lv_obj_set_style_text_align(s_ebook_hint, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(s_ebook_hint, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_ebook_hint, lv_color_hex(EBOOK_TAN), 0);

    /* 选书列表容器：可视高度正好 6 行，上下滚动 */
    s_ebook_list = lv_obj_create(scr);
    lv_obj_set_pos(s_ebook_list, 60, 58);
    lv_obj_set_size(s_ebook_list, 680, 373);
    lv_obj_set_style_bg_color(s_ebook_list, lv_color_hex(0xFBF7EC), 0);
    lv_obj_set_style_bg_opa(s_ebook_list, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_ebook_list, 14, 0);
    lv_obj_set_style_border_color(s_ebook_list, lv_color_hex(0xE4D9C3), 0);
    lv_obj_set_style_border_width(s_ebook_list, 1, 0);
    lv_obj_set_style_shadow_width(s_ebook_list, 0, 0);
    lv_obj_set_style_pad_all(s_ebook_list, 0, 0);
    lv_obj_set_scroll_dir(s_ebook_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_ebook_list, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_elastic(s_ebook_list, true);
    lv_obj_set_scroll_momentum(s_ebook_list, true);
    lv_obj_set_clickable(s_ebook_list, true);
    lv_obj_set_style_bg_color(s_ebook_list, lv_color_hex(0xC9B896), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_ebook_list, LV_OPA_80, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_ebook_list, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_ebook_list, 3, LV_PART_SCROLLBAR);
}

/* ---- 构建：阅读页（整屏米黄纸面 + 翻动页 + 底部控制条 + 章节目录） ---- */
static lv_obj_t *make_reader_page(lv_obj_t *parent, lv_obj_t **chap, lv_obj_t **body)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_pos(page, EBOOK_PAGE_X, EBOOK_PAGE_Y);
    lv_obj_set_size(page, EBOOK_PAGE_W, EBOOK_PAGE_H);
    lv_obj_set_style_bg_color(page, lv_color_hex(EBOOK_PAPER), 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_set_style_shadow_width(page, 0, 0);
    lv_obj_set_scroll_dir(page, LV_DIR_NONE);
    lv_obj_set_clickable(page, false);   /* 点击/滑动交给屏幕统一处理 */

    /* 页眉：章节名 + 细分割线（避开左上角返回箭头与时间） */
    *chap = lv_label_create(page);
    lv_label_set_text(*chap, "");
    lv_obj_set_pos(*chap, 52, 82);
    lv_obj_set_style_text_font(*chap, FONT_CN16, 0);
    lv_obj_set_style_text_color(*chap, lv_color_hex(EBOOK_TAN), 0);

    lv_obj_t *rule = lv_obj_create(page);
    lv_obj_set_pos(rule, 52, 114);
    lv_obj_set_size(rule, UI_W - 104, 1);
    lv_obj_set_style_bg_color(rule, lv_color_hex(0xE4D9C3), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(rule, 0, 0);
    lv_obj_set_style_border_width(rule, 0, 0);
    lv_obj_set_style_pad_all(rule, 0, 0);
    lv_obj_set_style_shadow_width(rule, 0, 0);
    lv_obj_set_scroll_dir(rule, LV_DIR_NONE);
    lv_obj_set_clickable(rule, false);

    /* 正文：16px 行距 11，按页宽断行，底部给控制条留空 */
    *body = lv_label_create(page);
    lv_label_set_text(*body, "");
    lv_obj_set_pos(*body, 52, 126);
    lv_obj_set_size(*body, UI_W - 104, 276);
    lv_label_set_long_mode(*body, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_font(*body, FONT_CN16, 0);
    lv_obj_set_style_text_color(*body, lv_color_hex(EBOOK_INK), 0);
    lv_obj_set_style_text_line_space(*body, 11, 0);

    return page;
}

static void build_reader_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_reader_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(EBOOK_PAPER), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, ebook_toggle_ui_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, reader_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, reader_pressing_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, reader_release_cb, LV_EVENT_RELEASED, NULL);

    /* 底层纸页：当前/目标页（整屏） */
    s_reader_page = make_reader_page(scr, &s_ebook_chap, &s_ebook_body);

    /* 卷页阴影：位于底层纸面之上、翻动页之下 */
    s_flip_shadow = lv_obj_create(scr);
    lv_obj_set_pos(s_flip_shadow, EBOOK_PAGE_X, EBOOK_PAGE_Y);
    lv_obj_set_size(s_flip_shadow, 32, EBOOK_PAGE_H);
    lv_obj_set_style_bg_color(s_flip_shadow, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_flip_shadow, LV_OPA_30, 0);
    lv_obj_set_style_radius(s_flip_shadow, 0, 0);
    lv_obj_set_style_border_width(s_flip_shadow, 0, 0);
    lv_obj_set_style_pad_all(s_flip_shadow, 0, 0);
    lv_obj_set_style_shadow_width(s_flip_shadow, 0, 0);
    lv_obj_set_scroll_dir(s_flip_shadow, LV_DIR_NONE);
    lv_obj_set_clickable(s_flip_shadow, false);
    lv_obj_set_hidden(s_flip_shadow, true);

    /* 翻动纸页：覆盖在底层上，宽度从 800→0（下一页卷走）/ 0→800（上一页展开） */
    s_flip_page = make_reader_page(scr, &s_flip_chap, &s_flip_body);
    lv_obj_t *fold = lv_obj_create(s_flip_page);
    lv_obj_set_size(fold, 30, EBOOK_PAGE_H);
    lv_obj_align(fold, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(fold, lv_color_hex(EBOOK_PAPER), 0);
    lv_obj_set_style_bg_grad_color(fold, lv_color_hex(EBOOK_TAN), 0);
    lv_obj_set_style_bg_grad_dir(fold, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_opa(fold, LV_OPA_60, 0);
    lv_obj_set_style_radius(fold, 0, 0);
    lv_obj_set_style_border_width(fold, 0, 0);
    lv_obj_set_style_pad_all(fold, 0, 0);
    lv_obj_set_style_shadow_width(fold, 0, 0);
    lv_obj_set_scroll_dir(fold, LV_DIR_NONE);
    lv_obj_set_clickable(fold, false);
    lv_obj_set_hidden(s_flip_page, true);

    /* 底部控制条（默认隐藏，点纸面弹出）：目录 / 上一页 / 页码 / 下一页 */
    s_rd_botbar = lv_obj_create(scr);
    lv_obj_set_pos(s_rd_botbar, 0, 420);
    lv_obj_set_size(s_rd_botbar, UI_W, 60);
    lv_obj_set_style_bg_color(s_rd_botbar, lv_color_hex(0x08111C), 0);
    lv_obj_set_style_bg_opa(s_rd_botbar, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_rd_botbar, 0, 0);
    lv_obj_set_style_border_width(s_rd_botbar, 0, 0);
    lv_obj_set_style_pad_all(s_rd_botbar, 0, 0);
    lv_obj_set_style_shadow_width(s_rd_botbar, 0, 0);
    lv_obj_set_scroll_dir(s_rd_botbar, LV_DIR_NONE);
    lv_obj_set_clickable(s_rd_botbar, false);

    lv_obj_t *toc_btn = make_card_btn(s_rd_botbar, "目录", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(toc_btn, 92, 36);
    lv_obj_set_pos(toc_btn, 28, 12);
    lv_obj_set_style_radius(toc_btn, 18, 0);
    lv_obj_add_event_cb(toc_btn, reader_toc_open_cb, LV_EVENT_CLICKED, NULL);

    s_ebook_prev_btn = make_card_btn(s_rd_botbar, "上一页", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(s_ebook_prev_btn, 118, 36);
    lv_obj_set_pos(s_ebook_prev_btn, 215, 12);
    lv_obj_set_style_radius(s_ebook_prev_btn, 18, 0);
    lv_obj_add_event_cb(s_ebook_prev_btn, ebook_prev_cb, LV_EVENT_CLICKED, NULL);

    s_ebook_next_btn = make_card_btn(s_rd_botbar, "下一页", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(s_ebook_next_btn, 118, 36);
    lv_obj_set_pos(s_ebook_next_btn, 467, 12);
    lv_obj_set_style_radius(s_ebook_next_btn, 18, 0);
    lv_obj_add_event_cb(s_ebook_next_btn, ebook_next_cb, LV_EVENT_CLICKED, NULL);

    s_ebook_page_lab = lv_label_create(s_rd_botbar);
    lv_label_set_text(s_ebook_page_lab, "第 0 / 0 页");
    lv_obj_set_size(s_ebook_page_lab, 120, 22);
    lv_obj_set_pos(s_ebook_page_lab, 340, 20);
    lv_obj_set_style_text_align(s_ebook_page_lab, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_ebook_page_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_ebook_page_lab, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_ebook_page_lab, LV_OPA_80, 0);

    /* 左上角返回箭头：与音乐页相同的 44x44 点击区 / 位置，返回选书列表 */
    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 18, 12);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *back = lv_label_create(back_btn);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(back, FONT_ICON, 0);
    lv_obj_set_style_text_color(back, lv_color_hex(EBOOK_INK), 0);
    lv_obj_set_style_text_opa(back, LV_OPA_80, 0);
    lv_obj_center(back);
    lv_obj_add_event_cb(back_btn, reader_exit_cb, LV_EVENT_CLICKED, NULL);

    /* 左上角时间 HH:MM（返回箭头右侧，墨色字） */
    add_dark_clock_label(scr, 66, 22);

    /* ---- 章节目录浮层（最顶层，默认隐藏）：遮罩 + 右侧抽屉 ---- */
    s_rd_toc = lv_obj_create(scr);
    lv_obj_set_pos(s_rd_toc, 0, 0);
    lv_obj_set_size(s_rd_toc, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_rd_toc, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_rd_toc, LV_OPA_30, 0);
    lv_obj_set_style_radius(s_rd_toc, 0, 0);
    lv_obj_set_style_border_width(s_rd_toc, 0, 0);
    lv_obj_set_style_pad_all(s_rd_toc, 0, 0);
    lv_obj_set_style_shadow_width(s_rd_toc, 0, 0);
    lv_obj_set_scroll_dir(s_rd_toc, LV_DIR_NONE);
    lv_obj_set_clickable(s_rd_toc, true);
    lv_obj_add_event_cb(s_rd_toc, reader_toc_close_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *panel = lv_obj_create(s_rd_toc);
    lv_obj_set_pos(panel, 470, 0);
    lv_obj_set_size(panel, 330, UI_H);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0xFBF7EC), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, 0, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_pad_all(panel, 0, 0);
    lv_obj_set_style_shadow_width(panel, 28, 0);
    lv_obj_set_style_shadow_color(panel, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(panel, LV_OPA_20, 0);
    lv_obj_set_style_shadow_offset_x(panel, -6, 0);
    lv_obj_set_style_shadow_offset_y(panel, 0, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_NONE);
    lv_obj_set_clickable(panel, true);   /* 吞掉面板内空白点击，不关闭目录 */

    lv_obj_t *toc_title = lv_label_create(panel);
    lv_label_set_text(toc_title, "目录");
    lv_obj_set_pos(toc_title, 26, 24);
    lv_obj_set_style_text_font(toc_title, FONT_CN22, 0);
    lv_obj_set_style_text_color(toc_title, lv_color_hex(EBOOK_INK), 0);

    s_rd_toc_sub = lv_label_create(panel);
    lv_label_set_text(s_rd_toc_sub, "");
    lv_obj_set_pos(s_rd_toc_sub, 26, 64);
    lv_obj_set_size(s_rd_toc_sub, 280, 22);
    lv_label_set_long_mode(s_rd_toc_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_rd_toc_sub, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_rd_toc_sub, lv_color_hex(EBOOK_TAN), 0);

    lv_obj_t *toc_rule = lv_obj_create(panel);
    lv_obj_set_pos(toc_rule, 26, 98);
    lv_obj_set_size(toc_rule, 280, 1);
    lv_obj_set_style_bg_color(toc_rule, lv_color_hex(0xE4D9C3), 0);
    lv_obj_set_style_bg_opa(toc_rule, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(toc_rule, 0, 0);
    lv_obj_set_style_border_width(toc_rule, 0, 0);
    lv_obj_set_style_pad_all(toc_rule, 0, 0);
    lv_obj_set_style_shadow_width(toc_rule, 0, 0);
    lv_obj_set_scroll_dir(toc_rule, LV_DIR_NONE);
    lv_obj_set_clickable(toc_rule, false);

    /* 章节列表：可上下滚动，容纳多章 */
    s_toc_list = lv_obj_create(panel);
    lv_obj_set_pos(s_toc_list, 0, 108);
    lv_obj_set_size(s_toc_list, 330, 322);
    lv_obj_set_style_bg_opa(s_toc_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_toc_list, 0, 0);
    lv_obj_set_style_pad_all(s_toc_list, 0, 0);
    lv_obj_set_style_shadow_width(s_toc_list, 0, 0);
    lv_obj_set_style_radius(s_toc_list, 0, 0);
    lv_obj_set_scroll_dir(s_toc_list, LV_DIR_VER);
    lv_obj_set_scroll_elastic(s_toc_list, true);
    lv_obj_set_scroll_momentum(s_toc_list, true);
    lv_obj_set_style_bg_color(s_toc_list, lv_color_hex(0xC9B896), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_toc_list, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_toc_list, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_toc_list, 3, LV_PART_SCROLLBAR);

    lv_obj_t *toc_hint = lv_label_create(panel);
    lv_label_set_text(toc_hint, "点选章节跳转 · 点空白处关闭");
    lv_obj_set_pos(toc_hint, 26, 442);
    lv_obj_set_style_text_font(toc_hint, FONT_CN16, 0);
    lv_obj_set_style_text_color(toc_hint, lv_color_hex(0xA79B86), 0);

    lv_obj_set_hidden(s_rd_toc, true);
    s_toc_open = 0;

    /* 默认：只显示纸面与文字，底部控制条隐藏 */
    lv_obj_set_hidden(s_rd_botbar, true);
    s_reader_ui = 0;
    s_ebook_page = 0;
}

/* ============================================================
 *  入口
 * ============================================================ */
void ui_init(void)
{
    /* main 任务调用 LVGL API 必须持锁，与 LVGL 渲染任务串行化 */
    bsp_display_lock(-1);

    /* 字体/图片全部来自 assets 分区，创建任何控件前先挂载并加载 */
    esp_err_t assets_ret = ui_fonts_init();
    if (assets_ret != ESP_OK) {
        printf("[UI] assets init failed: %s\r\n", esp_err_to_name(assets_ret));
    }

    build_loading_screen();
    build_home_screen();
    build_ebook_screen();
    build_reader_screen();
    build_player_screen();
    build_bt_screen();
    build_list_screen();

    /* 启动先停留在加载页，2.4 秒后自动淡入主界面 */
    lv_screen_load(s_loading_scr);

    /* 时钟每秒刷新（桌面时分秒 + 各页时分） */
    clock_refresh_all();
    s_clock_timer = lv_timer_create(clock_tick_cb, 1000, NULL);
    s_load_timer = lv_timer_create(loading_done_cb, 2400, NULL);

    /* 首帧刷新 + 150ms 周期刷新 */
    ui_refresh();
    lv_timer_create(ui_timer_cb, 150, NULL);

    bsp_display_unlock();
}
