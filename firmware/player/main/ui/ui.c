#include "ui.h"
#include "ui_fonts.h"
#include "ui_lyrics.h"
#include "mp3_meta.h"
#include "time_sync.h"
#include "sd_store.h"
#include "audio.h"
#include "bt_ctrl.h"
#include "bsp/display.h"   /* bsp_display_lock / unlock */
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

/* ============================================================
 *  W08：实机 UI（移植自模拟器 ui_test.c 的深色播放器界面）
 *    - 播放页：渐变底 + 黑胶唱片(assets mmap 图，播放时旋转) + 唱臂(落下/抬起)
 *              + 歌名/副标题 + 状态信息区(6 行渐隐) + 进度条 + 7 键控制排 + 竖音量条
 *    - 曲目列表页：真实 SD 曲目，点击切歌；重新扫描
 *    - 蓝牙页：扫描/连接/断开真实蓝牙耳机
 *    数据全部来自 audio_snapshot_t / bt_snapshot_t，定时器 150ms 增量刷新
 * ============================================================ */

#define COL_BG_TOP    0x132536
#define COL_BG_BOT    0x0A0F16
#define COL_CARD      0x102C46
#define COL_CARD_BD   0x1D5C8A
#define COL_HL        0x63C5FF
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

/* 唱臂几何（移植自模拟器 ui_test.c，单位 px / 0.1°） */
#define ARM_ANG_OFF  (-100)
#define ARM_ANG_ON   (336)
#define ARM_PX      169
#define ARM_PY      66
#define ARM_POX     40
#define ARM_POY     60

/* ---- 页面与控件 ---- */
static lv_obj_t *s_player_scr = NULL;
static lv_obj_t *s_bt_scr     = NULL;
static lv_obj_t *s_list_scr   = NULL;

static lv_obj_t *s_title_label = NULL;
static lv_obj_t *s_sub_label   = NULL;
static lv_obj_t *s_clock_label = NULL;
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
static lv_timer_t *s_vol_timer = NULL;

static lv_obj_t *s_disc        = NULL;
static lv_obj_t *s_arm_pivot   = NULL;
static int32_t   s_disc_ang    = 0;
static int32_t   s_arm_angle   = ARM_ANG_OFF;
static int       s_arm_on      = 0;
static lv_timer_t *s_disc_timer = NULL;

/* ---- 列表页 / 蓝牙页 ---- */
static lv_obj_t *s_list_card = NULL;
static lv_obj_t *s_list_hint = NULL;
static lv_obj_t *s_list_rows[AUDIO_MAX_TRACKS];
static lv_obj_t *s_bt_status = NULL;
static lv_obj_t *s_bt_list   = NULL;
static lv_obj_t *s_bt_rows[BT_MAX_DEVICES];

/* ---- 状态与增量刷新缓存 ---- */
static audio_snapshot_t s_snap;
static bt_snapshot_t    s_bt_snap;
static uint32_t s_last_gen       = 0xFFFFFFFFu;
static uint32_t s_bt_last_gen    = 0xFFFFFFFFu;
static int      s_last_current   = -2;
static int      s_last_state     = -1;
static int      s_last_vol       = -1;
static int      s_last_dur       = -1;
static int      s_last_pos       = -1;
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
static char     s_last_sleep_note[48] = "";
static char     s_last_bt_status[128] = "";
static char     s_last_list_hint[96] = "";

/* ---- W08：歌名/歌手（ID3 标签优先，回退 LRC [ti:]/[ar:] 与文件名） ---- */
static int      s_meta_track     = -2;
static uint32_t s_meta_gen       = 0xFFFFFFFFu;
static char     s_meta_title[MP3_META_TEXT_MAX]  = "";
static char     s_meta_artist[MP3_META_TEXT_MAX] = "";

/* ---- W08：滚动歌词状态 ---- */
static int      s_lyric_track     = -2;       /* 已加载歌词对应的曲目下标 */
static uint32_t s_lyric_gen       = 0xFFFFFFFFu;
static ui_lyrics_status_t s_lyric_status = UI_LYRICS_NONE;
static int      s_lyric_last_line = -2;       /* 上次高亮行下标（日志用） */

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

/* 圆角文字按钮卡（中文 16px） */
static lv_obj_t *make_card_btn(lv_obj_t *parent, const char *text,
                               lv_color_t bg, lv_color_t fg)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn, 8, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_t *lab = lv_label_create(btn);
    lv_label_set_text(lab, text);
    lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
    lv_obj_set_style_text_color(lab, fg, 0);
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
    lv_obj_set_style_text_font(l, ui_font_icon20(), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_obj_center(l);
    if (out_lab) {
        *out_lab = l;
    }
    return b;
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

/* 唱片转/停 + 唱针落/抬：仅在播放中且停留在播放页时转动，其余暂停省 CPU */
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

/* 文件名回退显示（参考 ESP32S31-StreamMusicPlayer 的 split_title_artist）：
   去 .mp3、去开头序号（"01 " / "01_" / "01-" / "01."）、去首尾空白；
   按 "歌手-歌名"（网易云下载命名，允许 "-" 两侧无空格，也兼容 " - " / 全角横线）
   拆出歌手与歌名；拆不出时整串当歌名、歌手留空 */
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
                /* '-' 或 UTF-8 全角/长横线起始字节（－ U+FF0D / — U+2014 / – U+2013） */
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
 *    当前行固定在 6 行区第 3 行（22px 高亮），随进度自动向上滚动，
 *    上方 2 行、下方 3 行显示前后歌词；无 .lrc 显示“无歌词”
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
        int disp = (cur < 0) ? 0 : cur;    /* 前奏阶段先高亮首行 */
        int top = disp - 2;                /* 当前行固定显示在第 3 行（row 2） */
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

/* W08：切歌时读当前 MP3 的 ID3 标签（歌名/歌手）；失败/无标签则留空由上层回退 */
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
 *  播放器页刷新
 * ============================================================ */
static void player_refresh(void)
{
    const audio_snapshot_t *s = &s_snap;
    bool playing = (s->state == AUDIO_STATE_PLAYING);

    /* 先加载当前曲目的歌词与 MP3 标签（歌名/歌手显示要用） */
    lyric_sync_load(s);
    meta_sync_load(s);

    /* 标题 / 副标题：右上角上方歌名（22px）、下方歌手（16px 半透明） */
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
        /* 文件名回退："歌手 - 歌名" 形式可同时拆出两者 */
        char fn_title[64], fn_artist[64];
        filename_split(s->names[s->current], fn_title, sizeof(fn_title),
                       fn_artist, sizeof(fn_artist));
        /* 歌名：ID3 TIT2 → LRC [ti:] → 文件名 */
        if (s_meta_title[0]) {
            snprintf(title, sizeof(title), "%s", s_meta_title);
        } else if (ui_lyrics_title()[0]) {
            snprintf(title, sizeof(title), "%s", ui_lyrics_title());
        } else {
            snprintf(title, sizeof(title), "%s", fn_title);
        }
        /* 歌手：ID3 TPE1 → LRC [ar:] → 文件名"歌手 - "前缀；听书多章仍显示书名/章 */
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

    /* 滚动歌词区（6 行，当前行固定第 3 行放大，前后歌词随进度滚动） */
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
        if (val < 0)   val = 0;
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

    /* 睡眠定时：图标高亮 + 顶部剩余时间；到期后复位循环档位 */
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

    /* 音量图标与音量条 */
    int vol = s->volume;
    if (vol != s_last_vol) {
        s_last_vol = vol;
        if (s_vol_icon) {
            const char *sym = (vol == 0) ? LV_SYMBOL_MUTE
                            : (vol < 50) ? LV_SYMBOL_VOLUME_MID
                                         : LV_SYMBOL_VOLUME_MAX;
            lv_label_set_text(s_vol_icon, sym);
            lv_obj_set_style_text_color(s_vol_icon,
                lv_color_hex(vol == 0 ? COL_FAINT : COL_TEXT), 0);
        }
        if (s_vol_bar && !lv_obj_has_state(s_vol_bar, LV_STATE_PRESSED)) {
            lv_slider_set_value(s_vol_bar, vol, LV_ANIM_OFF);
        }
    }
}

/* ============================================================
 *  曲目列表页
 * ============================================================ */
static void list_row_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    audio_play_index(idx);
    lv_screen_load(s_player_scr);
}

static void list_rebuild(void)
{
    if (!s_list_card) {
        return;
    }
    lv_obj_clean(s_list_card);
    memset(s_list_rows, 0, sizeof(s_list_rows));
    s_last_current = -2;

    if (s_snap.scanning) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "正在扫描 SD 卡...");
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        return;
    }
    if (!s_snap.mount_ok) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "未检测到 SD 卡，插入后点“重新扫描”");
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        return;
    }
    if (s_snap.track_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_list_card);
        lv_label_set_text(lab, "存储卡根目录没有 MP3 文件");
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_WARN), 0);
        return;
    }

    for (int i = 0; i < s_snap.track_count && i < AUDIO_MAX_TRACKS; i++) {
        lv_obj_t *row = lv_btn_create(s_list_card);
        lv_obj_set_size(row, 744, 44);
        lv_obj_set_style_bg_color(row, lv_color_hex(i == s_snap.current ? COL_HL_DK : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_50, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);

        char txt[80];
        snprintf(txt, sizeof(txt), "%02d  %s", i + 1, s_snap.names[i]);
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, txt);
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 12, 0);
        lv_obj_add_event_cb(row, list_row_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_list_rows[i] = row;
    }
    s_last_current = s_snap.current;
}

static void list_refresh(void)
{
    if (s_snap.generation != s_last_gen) {
        s_last_gen = s_snap.generation;
        list_rebuild();
    }
    /* 当前曲目高亮：只改旧、新两行，避免整表重绘 */
    if (s_snap.current != s_last_current) {
        if (s_last_current >= 0 && s_last_current < AUDIO_MAX_TRACKS && s_list_rows[s_last_current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_last_current], lv_color_hex(COL_CARD), 0);
        }
        if (s_snap.current >= 0 && s_snap.current < AUDIO_MAX_TRACKS && s_list_rows[s_snap.current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_snap.current], lv_color_hex(COL_HL_DK), 0);
        }
        s_last_current = s_snap.current;
    }
    if (s_list_hint) {
        char hint[96] = "";
        if (s_snap.track_count > 0) {
            snprintf(hint, sizeof(hint), "共 %d 首 · 点击曲目开始播放", s_snap.track_count);
        }
        set_cached_text(s_list_hint, s_last_list_hint, sizeof(s_last_list_hint), hint);
    }
}

/* ============================================================
 *  蓝牙页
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
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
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
        lv_obj_set_size(row, 744, 46);
        lv_obj_set_style_bg_color(row, lv_color_hex(is_conn ? COL_OK : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, is_conn ? LV_OPA_60 : LV_OPA_50, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);

        char txt[112];
        snprintf(txt, sizeof(txt), "%02d  %s   %02x:%02x:%02x:%02x:%02x:%02x   %lddBm",
                 i + 1, name_disp,
                 d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5],
                 (long)d->rssi);
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, txt);
        lv_obj_set_style_text_font(lab, ui_font_cn16(), 0);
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

/* ============================================================
 *  定时刷新（150ms，增量更新）
 * ============================================================ */
static void ui_refresh(void)
{
    audio_get_snapshot(&s_snap);
    bt_ctrl_get_snapshot(&s_bt_snap);

    /* 左上角现实时间（SNTP 对时成功后 HH:MM，未对时 --:--），每分钟变化时才重设文本 */
    if (s_clock_label) {
        char clk[16];
        time_sync_get_clock(clk, sizeof(clk));
        set_cached_text(s_clock_label, s_last_clock, sizeof(s_last_clock), clk);
    }

    lv_obj_t *act = lv_screen_active();
    if (act == s_bt_scr) {
        bt_refresh();
    } else if (act == s_list_scr) {
        list_refresh();
    } else {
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
 *  回调：控制排
 * ============================================================ */
static void play_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_send_cmd(AUDIO_CMD_TOGGLE);
}

/* 上一首/下一首：听书按章节切换；普通音乐按列表循环切歌 */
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

/* ---- 音量条：点喇叭弹出，3 秒后自动收起 ---- */
static void vol_hide_cb(lv_timer_t *t)
{
    if (s_vol_bar) {
        lv_obj_add_flag(s_vol_bar, LV_OBJ_FLAG_HIDDEN);
    }
    lv_timer_pause(t);
}

static void vol_slider_cb(lv_event_t *e)
{
    (void)e;
    if (!s_vol_bar || !lv_obj_has_state(s_vol_bar, LV_STATE_PRESSED)) {
        return;   /* 只响应手拖；程序同步音量时不回发命令 */
    }
    int v = (int)lv_slider_get_value(s_vol_bar);
    if (v != s_last_vol) {
        s_last_vol = v;
        audio_send_cmd_arg(AUDIO_CMD_VOL_SET, v);
        if (s_vol_icon) {
            const char *sym = (v == 0) ? LV_SYMBOL_MUTE
                            : (v < 50) ? LV_SYMBOL_VOLUME_MID
                                       : LV_SYMBOL_VOLUME_MAX;
            lv_label_set_text(s_vol_icon, sym);
            lv_obj_set_style_text_color(s_vol_icon,
                lv_color_hex(v == 0 ? COL_FAINT : COL_TEXT), 0);
        }
    }
    if (s_vol_timer) {
        lv_timer_reset(s_vol_timer);
        lv_timer_resume(s_vol_timer);
    }
}

static void vol_icon_cb(lv_event_t *e)
{
    (void)e;
    if (!s_vol_bar) {
        return;
    }
    if (lv_obj_has_flag(s_vol_bar, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(s_vol_bar, LV_OBJ_FLAG_HIDDEN);
        if (s_vol_timer) {
            lv_timer_reset(s_vol_timer);
            lv_timer_resume(s_vol_timer);
        }
    } else {
        lv_obj_add_flag(s_vol_bar, LV_OBJ_FLAG_HIDDEN);
        if (s_vol_timer) {
            lv_timer_pause(s_vol_timer);
        }
    }
}

/* ---- 进度条拖动定位 ---- */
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

/* ---- 列表页 / 蓝牙页按钮 ---- */
static void rescan_btn_cb(lv_event_t *e)
{
    (void)e;
    audio_send_cmd(AUDIO_CMD_RESCAN);
}

static void goto_list_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_list_scr);
    ui_refresh();
}

static void back_to_player_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_player_scr);
    ui_refresh();
}

static void goto_bt_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load(s_bt_scr);
    ui_refresh();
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

/* ============================================================
 *  构建：播放页
 * ============================================================ */
static void build_player_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_player_scr = scr;
    style_screen(scr);

    /* 顶部栏：返回图标 + 现实时间 + 睡眠提示 + 蓝牙入口 */
    lv_obj_t *back = lv_label_create(scr);
    lv_label_set_text(back, LV_SYMBOL_LEFT);
    lv_obj_set_pos(back, 36, 24);
    lv_obj_set_style_text_font(back, ui_font_icon20(), 0);
    lv_obj_set_style_text_color(back, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(back, LV_OPA_70, 0);

    /* 左上角：现实时间（联网 SNTP 对时成功后显示 HH:MM，否则 --:--） */
    s_clock_label = lv_label_create(scr);
    lv_label_set_text(s_clock_label, "--:--");
    lv_obj_set_pos(s_clock_label, 64, 26);
    lv_obj_set_style_text_font(s_clock_label, ui_font_en16(), 0);
    lv_obj_set_style_text_color(s_clock_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_clock_label, LV_OPA_70, 0);

    s_sleep_note = lv_label_create(scr);
    lv_label_set_text(s_sleep_note, "");
    lv_obj_set_pos(s_sleep_note, 214, 27);
    lv_obj_set_style_text_font(s_sleep_note, ui_font_cn16(), 0);
    lv_obj_set_style_text_color(s_sleep_note, lv_color_hex(COL_HL), 0);

    lv_obj_t *bt_entry = make_sym_btn(scr, LV_SYMBOL_BLUETOOTH, 740, 34, 44, LV_OPA_70, NULL);
    lv_obj_add_event_cb(bt_entry, goto_bt_cb, LV_EVENT_CLICKED, NULL);

    /* 左上：封面卡（透明）承载唱片 */
    lv_obj_t *cover = lv_obj_create(scr);
    lv_obj_set_pos(cover, 64, 128);
    lv_obj_set_size(cover, 210, 210);
    lv_obj_set_style_bg_opa(cover, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    lv_obj_set_style_radius(cover, 0, 0);
    lv_obj_set_style_shadow_width(cover, 0, 0);
    lv_obj_set_style_pad_all(cover, 0, 0);
    lv_obj_set_scroll_dir(cover, LV_DIR_NONE);

    /* 黑胶唱片：assets 分区内 210x210 RGB565A8 图，以圆心为轴旋转 */
    const lv_image_dsc_t *vinyl = ui_asset_vinyl_disc();
    if (vinyl) {
        s_disc = lv_image_create(cover);
        lv_image_set_src(s_disc, vinyl);
        lv_obj_set_pos(s_disc, 0, 0);
        lv_obj_set_size(s_disc, 210, 210);
        lv_image_set_pivot(s_disc, 105, 105);
        lv_image_set_antialias(s_disc, true);
        s_disc_ang = 0;
        /* 每 25ms 转 1°（40°/s）；播放且停留在播放页时才运行 */
        s_disc_timer = lv_timer_create(disc_spin_cb, 25, NULL);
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

    /* 折角臂管 */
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

    /* 轴芯 + 小点 */
    lv_obj_t *ring = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(ring, 16, 16);
    lv_obj_set_pos(ring, ARM_POX - 8, ARM_POY - 8);
    lv_obj_set_style_bg_color(ring, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 0, 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_set_style_shadow_width(ring, 0, 0);
    lv_obj_set_scroll_dir(ring, LV_DIR_NONE);

    lv_obj_t *cap = lv_obj_create(s_arm_pivot);
    lv_obj_set_size(cap, 6, 6);
    lv_obj_set_pos(cap, ARM_POX - 3, ARM_POY - 3);
    lv_obj_set_style_bg_color(cap, lv_color_hex(0xC9D8E6), 0);
    lv_obj_set_style_bg_opa(cap, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(cap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(cap, 0, 0);
    lv_obj_set_style_pad_all(cap, 0, 0);
    lv_obj_set_style_shadow_width(cap, 0, 0);
    lv_obj_set_scroll_dir(cap, LV_DIR_NONE);

    /* 唱头主体 18x10 */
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

    /* 唱头小孔 */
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

    /* 尾端针尖块 12x10 */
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

    /* 歌名（右上） */
    s_title_label = lv_label_create(scr);
    lv_label_set_text(s_title_label, "未选择曲目");
    lv_label_set_long_mode(s_title_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_title_label, 400, 32);
    lv_obj_set_pos(s_title_label, 336, 58);
    lv_obj_set_style_text_font(s_title_label, ui_font_cn22(), 0);
    lv_obj_set_style_text_color(s_title_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_align(s_title_label, LV_TEXT_ALIGN_RIGHT, 0);

    /* 副标题（右上，书名/章或曲目序号） */
    s_sub_label = lv_label_create(scr);
    lv_label_set_text(s_sub_label, "");
    lv_label_set_long_mode(s_sub_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_sub_label, 400, 24);
    lv_obj_set_pos(s_sub_label, 336, 92);
    lv_obj_set_style_text_font(s_sub_label, ui_font_cn16(), 0);
    lv_obj_set_style_text_color(s_sub_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_sub_label, LV_OPA_60, 0);
    lv_obj_set_style_text_align(s_sub_label, LV_TEXT_ALIGN_RIGHT, 0);

    /* 状态信息区 6 行渐隐（布局同模拟器歌词区，中部为 22px 状态大字） */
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
        lv_obj_set_style_text_font(ly, (ly_sz[i] == 22) ? ui_font_cn22() : ui_font_cn16(), 0);
        s_info_lines[i] = ly;
        s_last_lines[i][0] = '\0';
    }

    /* 底部进度条 */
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

    /* 时间行 */
    s_time_cur = lv_label_create(scr);
    lv_label_set_text(s_time_cur, "00:00");
    lv_obj_set_pos(s_time_cur, 64, 398);
    lv_obj_set_style_text_font(s_time_cur, ui_font_en16(), 0);
    lv_obj_set_style_text_color(s_time_cur, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_time_cur, LV_OPA_50, 0);

    s_time_tot = lv_label_create(scr);
    lv_label_set_text(s_time_tot, "--:--");
    lv_obj_set_pos(s_time_tot, UI_W - 64 - 48, 398);
    lv_obj_set_style_text_font(s_time_tot, ui_font_en16(), 0);
    lv_obj_set_style_text_color(s_time_tot, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_opa(s_time_tot, LV_OPA_50, 0);

    /* 控制排 7 键：列表 / 循环 / 上一首 / 播放暂停 / 下一首 / 睡眠 / 音量 */
    lv_obj_t *info_btn = make_sym_btn(scr, LV_SYMBOL_LIST, 100, 422, 44, LV_OPA_60, NULL);
    lv_obj_t *loop_btn = make_sym_btn(scr, LV_SYMBOL_LOOP, 200, 422, 44, LV_OPA_60, &s_loop_icon);
    lv_obj_t *prev_btn = make_sym_btn(scr, LV_SYMBOL_PREV, 300, 422, 44, LV_OPA_90, NULL);
    lv_obj_t *next_btn = make_sym_btn(scr, LV_SYMBOL_NEXT, 500, 422, 44, LV_OPA_90, NULL);
    lv_obj_t *sleep_btn = make_sym_btn(scr, LV_SYMBOL_BELL, 600, 422, 44, LV_OPA_60, &s_sleep_icon);
    lv_obj_t *vol_btn = make_sym_btn(scr, LV_SYMBOL_VOLUME_MAX, 700, 422, 44, LV_OPA_60, &s_vol_icon);

    /* 中央播放/暂停键 */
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
    lv_obj_set_style_text_font(s_play_icon, ui_font_icon20(), 0);
    lv_obj_set_style_text_color(s_play_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(s_play_icon);

    /* 音量竖条：默认隐藏，点喇叭弹出，3 秒后自动收起 */
    s_vol_bar = lv_slider_create(scr);
    lv_slider_set_orientation(s_vol_bar, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_obj_set_size(s_vol_bar, 10, 240);
    lv_obj_set_pos(s_vol_bar, 770, 120);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_20, 0);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_vol_bar, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_vol_bar, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(s_vol_bar, 5, 0);
    lv_obj_set_style_radius(s_vol_bar, 5, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_vol_bar, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_width(s_vol_bar, 36, LV_PART_KNOB);
    lv_obj_set_style_height(s_vol_bar, 36, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_vol_bar, 0, 0);
    lv_slider_set_range(s_vol_bar, 0, 100);
    lv_slider_set_value(s_vol_bar, 55, LV_ANIM_OFF);
    lv_obj_add_flag(s_vol_bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_vol_bar, vol_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s_vol_timer = lv_timer_create(vol_hide_cb, 3000, NULL);
    lv_timer_pause(s_vol_timer);

    /* 事件绑定 */
    lv_obj_add_event_cb(info_btn, goto_list_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(loop_btn, loop_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(prev_btn, nav_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(-1));
    lv_obj_add_event_cb(next_btn, nav_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(+1));
    lv_obj_add_event_cb(play, play_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(sleep_btn, sleep_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(vol_btn, vol_icon_cb, LV_EVENT_CLICKED, NULL);
}

/* ============================================================
 *  构建：曲目列表页
 * ============================================================ */
static void build_list_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_list_scr = scr;
    style_screen(scr);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "曲目列表");
    lv_obj_set_pos(tl, 24, 12);
    lv_obj_set_style_text_font(tl, ui_font_cn22(), 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *rescan = make_card_btn(scr, "重新扫描", lv_color_hex(COL_BTN), lv_color_hex(COL_TEXT));
    lv_obj_set_size(rescan, 100, 32);
    lv_obj_set_pos(rescan, 578, 14);
    lv_obj_add_event_cb(rescan, rescan_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *back = make_card_btn(scr, "返回", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(back, 90, 32);
    lv_obj_set_pos(back, UI_W - 114, 14);
    lv_obj_add_event_cb(back, back_to_player_cb, LV_EVENT_CLICKED, NULL);

    s_list_card = lv_obj_create(scr);
    lv_obj_set_pos(s_list_card, 20, 64);
    lv_obj_set_size(s_list_card, 760, 372);
    style_card(s_list_card, COL_CARD, COL_CARD_BD);
    lv_obj_set_style_pad_row(s_list_card, 6, 0);
    lv_obj_set_flex_flow(s_list_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list_card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list_card, LV_SCROLLBAR_MODE_AUTO);

    s_list_hint = lv_label_create(scr);
    lv_label_set_text(s_list_hint, "");
    lv_obj_set_pos(s_list_hint, 24, 444);
    lv_obj_set_style_text_font(s_list_hint, ui_font_cn16(), 0);
    lv_obj_set_style_text_color(s_list_hint, lv_color_hex(COL_DIM), 0);
}

/* ============================================================
 *  构建：蓝牙页
 * ============================================================ */
static void build_bt_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_bt_scr = scr;
    style_screen(scr);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "蓝牙 · A2DP");
    lv_obj_set_pos(tl, 24, 12);
    lv_obj_set_style_text_font(tl, ui_font_cn22(), 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *back = make_card_btn(scr, "返回", lv_color_hex(COL_HL_DK), lv_color_hex(COL_HL));
    lv_obj_set_size(back, 90, 32);
    lv_obj_set_pos(back, UI_W - 114, 14);
    lv_obj_add_event_cb(back, back_to_player_cb, LV_EVENT_CLICKED, NULL);

    s_bt_status = lv_label_create(scr);
    lv_label_set_text(s_bt_status, "蓝牙空闲 - 点击扫描搜索耳机");
    lv_obj_set_pos(s_bt_status, 24, 56);
    lv_obj_set_style_text_font(s_bt_status, ui_font_cn16(), 0);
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
 *  入口
 * ============================================================ */
void ui_init(void)
{
    /* main 任务调用 LVGL API 必须持锁，与 LVGL 渲染任务串行化 */
    bsp_display_lock(-1);

    /* 字体/唱片图全部来自 assets 分区，创建任何控件前先挂载并加载 */
    esp_err_t assets_ret = ui_fonts_init();
    if (assets_ret != ESP_OK) {
        printf("[UI] assets init failed: %s\r\n", esp_err_to_name(assets_ret));
    }

    build_player_screen();
    build_list_screen();
    build_bt_screen();
    lv_screen_load(s_player_scr);

    /* 首帧刷新 + 150ms 周期刷新（状态增量更新、唱片动画由独立 25ms 定时器驱动） */
    ui_refresh();
    lv_timer_create(ui_timer_cb, 150, NULL);

    bsp_display_unlock();
}
