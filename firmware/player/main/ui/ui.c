#include "ui.h"
#include "ui_fonts.h"
#include "ui_lyrics.h"
#include "mp3_meta.h"
#include "time_sync.h"
#include "sd_store.h"
#include "audio.h"
#include "voice.h"
#include "bt_ctrl.h"
#include "wifi_mgr.h"
#include "resource_manifest.h"
#include "ota_update.h"
#include "download_mgr.h"
#include "online_music.h"
#include "nm_pinyin_dict.h"
#include "qrcodegen.h"
#include "icon_netease.h"
#include "reader.h"
#include "photo_cache.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "bsp/display.h"   /* bsp_display_lock / unlock */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <ctype.h>
#include <stdio.h>
#include <time.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

/* ============================================================
 *  W09：多页面 UI（移植自模拟器 ui_test2.c 的界面设计）
 *    流程：加载页（全屏背景图 + 正在加载中）
 *          → 桌面（背景图 + 时钟时分秒 + 右上角 GIF 动图 + 音乐/电子书/相册图标）
 *          → 音乐：播放器页（黑胶唱片+唱臂+滚动歌词+控制排+竖音量胶囊）
 *                  曲目列表页（真实 SD 曲目，单列 6 行可视滚动）/ 蓝牙页（真实扫描连接）
 *          → 电子书：目录页（单列 6 行可视滚动选书）→ 阅读页（卷页翻面、底部控制条、
 *                    章节目录浮层；数据来自 reader.c 真实 TXT 分页）
 *          → 相册（W10）：整屏照片浏览器（移植自模拟器 album 页；数据改为真实 SD /photos 下
 *                    JPEG，左右跟手滑动/吸附、底部文件名/原图尺寸·大小/页码/指示点；
 *                    缺图/坏图/过大/无卡给明确提示）
 *    音乐数据全部来自 audio_snapshot_t / bt_snapshot_t，150ms 定时增量刷新
 * ============================================================ */

/* ---- 配色（照参考稿）---- */
#define COL_BG_TOP    0x132536
#define COL_BG_BOT    0x0A0F16
#define COL_CARD      0x102C46
#define COL_CARD_BD   0x1D5C8A
/* 曲目列表滚动用不透明等效色（原半透明 COL_CARD 50%/70% 叠在渐变背景上，滚动每帧做 alpha 混合很卡） */
#define COL_LIST_CARD 0x102336
#define COL_LIST_ROW  0x102941
#define COL_LIST_ROW_HL 0x194B71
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

/* 设置页 / 蓝牙页 / WiFi 页：亮色主题（浅蓝白底 + 白卡片 + 蓝强调，照模拟器 ui_test2） */
#define COL_SET_BG_TOP  0xF5F8FC
#define COL_SET_BG_BOT  0xE4EEF9
#define COL_SET_CARD    0xFFFFFF
#define COL_SET_ROW     0xEDF4FC
#define COL_SET_CARD_BD 0xC6D8EC
#define COL_SET_TEXT    0x1E2A38
#define COL_SET_DIM     0x5E7288
#define COL_SET_HL      0x1E88E5
#define COL_SET_HL2     0x38A3DF
#define COL_SET_HL_DK   0xD3E7FB
#define COL_SET_OK      0x2E9E5B
#define COL_SET_WARN    0xD97A00
#define COL_SET_SW_OFF  0xB9C9DA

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
static lv_obj_t *s_set_scr     = NULL;   /* 设置页 */
static lv_obj_t *s_wifi_scr    = NULL;   /* WiFi 页 */
static lv_obj_t *s_res_scr     = NULL;   /* 在线资源页（W11） */
static lv_obj_t *s_fw_scr      = NULL;   /* 固件管理与升级页（W11 OTA，独立入口） */
static lv_obj_t *s_voice_scr   = NULL;   /* 语音测试页（W15） */
static lv_obj_t *s_list_scr    = NULL;
static lv_obj_t *s_list_title  = NULL;
static lv_obj_t *s_om_scr      = NULL;   /* 网易云音乐在线页（W14） */
static lv_obj_t *s_om_toast = NULL;
static lv_obj_t *s_om_det_toast = NULL;
static lv_obj_t *s_om_artist_toast = NULL;
static lv_obj_t *s_om_play_toast = NULL;
static lv_obj_t *s_om_det_scr = NULL;
static lv_obj_t *s_om_artist_scr = NULL;
static lv_obj_t *s_om_play_scr = NULL;
static EXT_RAM_BSS_ATTR om_snapshot_t s_om_tmp;   /* 在线快照暂存（放 PSRAM，省内部 RAM） */
/* W14 P1：快照版本号——未变化时跳过 25KB 整块 memcpy */
static uint32_t s_nm_seen_snap_ver = 0;
static lv_obj_t *s_ebook_scr   = NULL;   /* 电子书目录（6 行可视滚动选书） */
static lv_obj_t *s_reader_scr  = NULL;   /* 小说阅读页 */
static lv_obj_t *s_album_scr   = NULL;   /* 相册浏览页（W10） */
static lv_obj_t *s_album_list_scr = NULL; /* 相册目录页（进入相册首屏，懒创建） */
static lv_obj_t *s_album_list_box = NULL; /* 相册目录滚动列表容器 */

static void ui_refresh(void);
static void local_lyrics_refresh(void);
static lv_obj_t *s_om_lyric_scr;   /* 前置声明：ui_refresh 判断全屏歌词页（定义在网易云段落，初始化为 NULL） */
static lv_obj_t *s_om_sres_scr;    /* W14：独立搜索结果页（前置声明，定义在网易云段落） */

/* ---- 时钟 / 加载 / 主界面 ---- */
static lv_obj_t *s_home_clock = NULL;
#define MAX_CLK_LABELS 12
static lv_obj_t *s_clk_labs[MAX_CLK_LABELS];
static int       s_clk_cnt = 0;
static lv_timer_t *s_clock_timer = NULL;
static lv_timer_t *s_load_timer = NULL;
static lv_obj_t *s_home_gif = NULL;
static bool      s_gif_running = false;
static lv_obj_t *s_home_wifi_ic = NULL;
static bool      s_home_wifi_shown = false;
static lv_obj_t *s_home_bt_ic = NULL;
static bool      s_home_bt_shown = false;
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
/* ---- 设置 / WiFi / 蓝牙页（亮色主题，首次进入懒创建） ---- */
static lv_obj_t *s_wifi_switch = NULL, *s_wifi_knob = NULL, *s_wifi_state_lab = NULL;
static lv_obj_t *s_wifi_body = NULL;
static lv_obj_t *s_wifi_saved_row = NULL, *s_wifi_saved_lab = NULL;
static lv_obj_t *s_wifi_avail_tip = NULL, *s_wifi_scan_btn = NULL, *s_wifi_scan_lab = NULL;
static lv_obj_t *s_wifi_avail_box = NULL;
static lv_obj_t *s_wifi_avail_rows[4];
static lv_obj_t *s_wifi_avail_labs[4];
static wifi_mgr_snapshot_t s_wifi_snap;
static char s_wifi_hint[64] = "";
static bool s_wifi_was_scanning = false;

static lv_obj_t *s_bt_switch = NULL, *s_bt_knob = NULL, *s_bt_state_lab = NULL;
static lv_obj_t *s_bt_body = NULL;
static lv_obj_t *s_bt_paired_box = NULL, *s_bt_avail_box = NULL;
static lv_obj_t *s_bt_avail_tip = NULL, *s_bt_scan_btn = NULL, *s_bt_scan_lab = NULL;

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

/* ---- 相册页（W10：真实 SD /photos JPEG 整屏浏览器，移植自模拟器 album 页） ---- */
#define ALBUM_MAX_PHOTOS   SD_STORE_MAX_FILES
#define ALBUM_SWIPE_MIN    70            /* 横向滑动超过 70px 松手翻到相邻照片 */
#define ALBUM_PAGE_IDLE    0             /* 未加载（显示“正在加载…”） */
#define ALBUM_PAGE_READY   1             /* 已挂上解码槽 */
#define ALBUM_PAGE_ERROR   2             /* 明确错误页（再次选中会重试） */
#define ALBUM_THUMB_W      48            /* 相册目录缩略图尺寸 */
#define ALBUM_THUMB_H      48
#define ALBUM_THUMB_BYTES  (ALBUM_THUMB_W * ALBUM_THUMB_H * 2)
#define ALBUM_THUMB_NONE   0
#define ALBUM_THUMB_BUSY   1             /* 已排队/解码中 */
#define ALBUM_THUMB_READY  2
#define ALBUM_THUMB_FAIL   3

typedef struct {
    lv_obj_t *page;      /* 800x480 单页容器（轨道子对象） */
    lv_obj_t *img;       /* 照片（lv_image，引用 photo_cache 槽缓冲） */
    lv_obj_t *msg;       /* 加载中 / 错误文案 */
    int       state;
    uint32_t  src_w, src_h;  /* 原图宽高，0=未知 */
} album_page_t;

static lv_obj_t *s_album_track      = NULL;  /* 横向照片轨道（宽 800×张数） */
static lv_obj_t *s_album_empty      = NULL;  /* 空态/无卡提示层 */
static lv_obj_t *s_album_empty_main = NULL;
static lv_obj_t *s_album_empty_sub  = NULL;
static lv_obj_t *s_album_title      = NULL;  /* 底部文件名 */
static lv_obj_t *s_album_sub        = NULL;  /* 底部 原图尺寸 · 大小 */
static lv_obj_t *s_album_counter    = NULL;  /* 底部 页码 */
static lv_obj_t *s_album_dots_box   = NULL;  /* 指示点容器 */
static lv_obj_t *s_album_dots[ALBUM_MAX_PHOTOS];
static int       s_album_dot_cnt    = 0;
/* 文件表与页表放 PSRAM 懒分配：启动时不占内部 RAM（内部 RAM 紧张会影响 WiFi 初始化） */
static sd_file_t   *s_album_files   = NULL;
static album_page_t *s_album_pages  = NULL;
static int       s_album_num        = 0;     /* 照片总数 */
static int       s_album_idx        = 0;     /* 当前照片下标（再次进入保留） */
static int       s_album_dragging   = 0;
static int       s_album_anim       = 0;     /* 吸附动画进行中 */
static int       s_album_base_x     = 0;
static lv_point_t s_album_press_pt;

/* 相册目录缩略图缓存（PSRAM 懒分配，内部 RAM 只留小指针表） */
static uint8_t        *s_album_thumbs      = NULL;  /* 32 × 48×48×2 */
static lv_image_dsc_t *s_album_thumb_dsc   = NULL;  /* 32 × dsc */
static char           *s_album_thumb_path  = NULL;  /* 32 × 路径（按路径校验失效） */
static uint8_t        *s_album_thumb_state = NULL;  /* 32 × 状态（worker 只写状态与像素） */
static lv_obj_t *s_album_list_th_box[ALBUM_MAX_PHOTOS];
static lv_obj_t *s_album_list_th_img[ALBUM_MAX_PHOTOS];
static lv_obj_t *s_album_list_th_lab[ALBUM_MAX_PHOTOS];

/* 相册后台解码（W10 修复：解码挪到独立任务，LVGL 任务不再被 JPEG 解码/SD 读卡阻塞，
 * 滑动跟手和吸附动画始终流畅；预取仍在后台进行，页就绪后由 30ms 定时器挂图） */
typedef struct {
    bool     has;
    bool     thumb;                       /* true=目录 48×48 缩略图任务 */
    int      prio;                        /* 1=当前页（可覆盖预取） 0=预取邻近 */
    uint32_t gen;                         /* album_rebuild 代号，过期的请求/结果丢弃 */
    int      photo;
    char     path[SD_STORE_PATH_LEN];
    char     name[SD_STORE_NAME_LEN];
} album_job_t;

typedef struct {
    bool           pending;
    uint32_t       gen;
    int            photo;
    int            status;                /* photo_status_t */
    photo_slot_t  *slot;
    int            evicted;
    uint32_t       src_w, src_h, w, h;
    int            dt_ms;
    char           name[SD_STORE_NAME_LEN];
} album_result_t;

static album_job_t    s_album_job;
static album_result_t s_album_result;
static portMUX_TYPE   s_album_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t   s_album_task = NULL;
static SemaphoreHandle_t s_album_ack = NULL;  /* 结果被 LVGL 任务消费后唤醒解码任务 */
static volatile bool  s_album_worker_busy = false;
static volatile uint32_t s_album_gen = 0;
static volatile int   s_album_view_idx = 0;   /* LVGL 任务当前展示页，供解码任务算 LRU 保护 */
static int            s_album_inflight_photo = -1; /* 已请求/解码中/待应用的照片 */
static lv_timer_t    *s_album_bg_timer = NULL;

/* ---- 状态与增量刷新缓存 ---- */
static EXT_RAM_BSS_ATTR audio_snapshot_t s_snap;   /* 10KB 级（W14 在线列表 200 首）放 PSRAM */
static EXT_RAM_BSS_ATTR audio_snapshot_t s_ui_tmp;  /* 回调里替局部快照，避免压爆 LVGL 任务栈 */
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

/* ---- W08：歌名/歌手（ID3 标签优先，回退 LRC [ti:]/[ar:] 与文件名） ---- */
static int      s_meta_track     = -2;
static uint32_t s_meta_gen       = 0xFFFFFFFFu;
static char     s_meta_title[MP3_META_TEXT_MAX]  = "";
static char     s_meta_artist[MP3_META_TEXT_MAX] = "";

/* ---- W08：滚动歌词状态 ---- */
static int      s_lyric_track     = -2;
static char     s_lyric_om_id[20] = "";
static uint32_t s_lyric_gen       = 0xFFFFFFFFu;
static ui_lyrics_status_t s_lyric_status = UI_LYRICS_NONE;
static int      s_lyric_last_line = -2;

/* W14：本地音乐全屏歌词页 */
static lv_obj_t *s_local_lyric_scr = NULL;
static lv_obj_t *s_local_ly_box = NULL;
static lv_obj_t *s_local_ly_sc = NULL;    /* 外层滚动容器（真正滚动的对象） */
static lv_obj_t *s_local_ly_rows[120];
static int      s_local_ly_row_cnt = 0;
static int      s_local_ly_cur = -2;
static int      s_local_ly_track = -2;
static ui_lyrics_status_t s_local_ly_status = UI_LYRICS_NONE;
static uint32_t s_local_ly_gen = 0xFFFFFFFFu;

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

/* 新时钟标签直接取当前时间填一次：clock_refresh_all 只在分钟变化时才刷新缓存中的标签，
 * 懒创建的页面（相册）在启动后才建标签，若只靠它会把 --:-- 一直留到下一个整分钟 */
static void clock_label_set_now(lv_obj_t *lab)
{
    char hm[12];
    time_sync_get_clock(hm, sizeof(hm));
    lv_label_set_text(lab, hm);
}

/* 功能页左上角时间：22px 浅色字 + 深色细描边（红/蓝底都清晰） */
static void add_clock_label(lv_obj_t *scr, int x, int y)
{
    lv_obj_t *lab = lv_label_create(scr);
    clock_label_set_now(lab);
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
    clock_label_set_now(lab);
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
        bool om_changed = s->is_online && strcmp(s_lyric_om_id, s->online_id) != 0;
        bool om_mode_changed = (s->is_online != (s_lyric_om_id[0] != '\0')) ||
                               (!s->is_online && s_lyric_om_id[0] != '\0');
        if (s->current != s_lyric_track || s->generation != s_lyric_gen || om_changed || om_mode_changed) {
            s_lyric_track = s->current;
            s_lyric_gen = s->generation;
            snprintf(s_lyric_om_id, sizeof(s_lyric_om_id), "%s", s->is_online ? s->online_id : "");
            if (s->is_online) {
                char lrc_path[SD_STORE_PATH_LEN];
                online_music_get_lrc_hint_by_id(s->online_id, lrc_path, sizeof(lrc_path));
                s_lyric_status = lrc_path[0] ? ui_lyrics_load_lrc_path(lrc_path) : UI_LYRICS_NONE;
            } else {
                char mp3_path[SD_STORE_PATH_LEN];
                sd_store_music_path(s->names[s->current], mp3_path, sizeof(mp3_path));
                s_lyric_status = ui_lyrics_load_for_mp3(mp3_path);
            }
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

/* S1：在线歌词文件就绪/切换曲目后强制重载（按 online_id 与 lrc_serial 驱动） */
static void lyric_online_reload(const audio_snapshot_t *s, const char *online_id)
{
    s_lyric_track = s->current;
    s_lyric_gen = s->generation;
    snprintf(s_lyric_om_id, sizeof(s_lyric_om_id), "%s", online_id ? online_id : "");
    char lrc_path[SD_STORE_PATH_LEN] = "";
    if (s->is_online) online_music_get_lrc_hint_by_id(s->online_id, lrc_path, sizeof(lrc_path));
    ui_lyrics_reset();
    s_lyric_status = (lrc_path[0] && online_id && online_id[0]) ? ui_lyrics_load_lrc_path(lrc_path) : UI_LYRICS_NONE;
    s_lyric_last_line = -2;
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

/* ============================================================
 *  W14：本地音乐全屏歌词页（与在线版同结构，深色主题）
 * ============================================================ */
static void local_lyrics_back_cb(lv_event_t *e)
{
    (void)e;
    if (s_player_scr)
        lv_screen_load_anim(s_player_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
}

static void build_local_lyrics_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_local_lyric_scr = scr;
    style_screen(scr);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);

    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 18, 12);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *bl = lv_label_create(back_btn);
    lv_label_set_text(bl, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(bl, FONT_ICON, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(bl, LV_OPA_70, 0);
    lv_obj_center(bl);
    lv_obj_add_event_cb(back_btn, local_lyrics_back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_ext_click_area(back_btn, 4);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "歌词");
    lv_obj_set_size(tl, 200, 32);
    lv_obj_set_pos(tl, 300, 20);
    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(tl, FONT_CN22, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);

    lv_obj_t *sc = lv_obj_create(scr);
    lv_obj_set_pos(sc, 0, 64);
    lv_obj_set_size(sc, UI_W, 416);
    lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sc, 0, 0);
    lv_obj_set_style_shadow_width(sc, 0, 0);
    lv_obj_set_style_pad_all(sc, 0, 0);
    lv_obj_set_style_radius(sc, 0, 0);
    lv_obj_set_scroll_dir(sc, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sc, LV_SCROLLBAR_MODE_AUTO);

    lv_obj_t *box = lv_obj_create(sc);
    lv_obj_set_pos(box, 0, 0);
    lv_obj_set_size(box, UI_W, 360);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_shadow_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_radius(box, 0, 0);
    lv_obj_set_scroll_dir(box, LV_DIR_NONE);
    s_local_ly_box = box;
    s_local_ly_sc = sc;
}

/* 将当前歌词行滚动到滚动容器可视区中部 */
static void lyrics_scroll_center(lv_obj_t *sc, lv_obj_t *box, lv_obj_t *row)
{
    if (!sc || !box || !row) return;
    lv_coord_t sc_h = lv_obj_get_height(sc);
    lv_coord_t box_h = lv_obj_get_height(box);
    lv_coord_t row_y = lv_obj_get_y(row);
    lv_coord_t row_h = lv_obj_get_height(row);
    if (sc_h <= 0 || row_h <= 0) return;
    if (box_h <= sc_h) { lv_obj_scroll_to_y(sc, 0, LV_ANIM_OFF); return; }
    lv_coord_t target = row_y + row_h / 2 - sc_h / 2;
    if (target < 0) target = 0;
    if (target > box_h - sc_h) target = box_h - sc_h;
    lv_obj_scroll_to_y(sc, target, LV_ANIM_ON);
}

static void local_lyrics_rebuild(void)
{
    if (!s_local_ly_box) return;
    lv_obj_clean(s_local_ly_box);
    s_local_ly_row_cnt = 0;
    s_local_ly_cur = -2;

    bool has_track = (!s_snap.scanning && s_snap.mount_ok && s_snap.track_count > 0 &&
                      s_snap.current >= 0 && s_snap.current < s_snap.track_count);
    int cnt = 0;
    if (has_track && s_lyric_status == UI_LYRICS_OK) cnt = ui_lyrics_count();
    if (cnt <= 0) {
        const char *txt = "暂无歌词";
        if (!s_snap.scanning && !s_snap.mount_ok) txt = "未检测到 SD 卡";
        else if (has_track && s_lyric_status == UI_LYRICS_BAD_ENC) txt = "歌词仅支持 UTF-8";
        lv_obj_t *l = lv_label_create(s_local_ly_box);
        lv_label_set_text(l, txt);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_pos(l, 40, 150);
        lv_obj_set_size(l, 720, 32);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(l, FONT_CN16, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(COL_TEXT), 0);
        lv_obj_set_style_text_opa(l, LV_OPA_50, 0);
        lv_obj_set_height(s_local_ly_box, 360);
        return;
    }
    if (cnt > 120) cnt = 120;
    int y = 20;
    for (int i = 0; i < cnt; i++) {
        const char *l = ui_lyrics_line(i);
        if (!l) l = "";
        lv_obj_t *lab = lv_label_create(s_local_ly_box);
        lv_label_set_text(lab, l);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_pos(lab, 40, y);
        lv_obj_set_size(lab, 720, 36);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_TEXT), 0);
        lv_obj_set_style_text_opa(lab, LV_OPA_50, 0);
        s_local_ly_rows[s_local_ly_row_cnt++] = lab;
        int len = (int)strlen(l);
        y += (len > 36) ? 68 : 44;
    }
    lv_obj_set_height(s_local_ly_box, y + 40);
}

static void local_lyrics_refresh(void)
{
    if (!s_local_lyric_scr || !s_local_ly_box) return;
    lyric_sync_load(&s_snap);   /* 停留在全屏歌词页期间切歌，也要同步加载新歌词 */
    if (s_snap.current != s_local_ly_track || s_lyric_status != s_local_ly_status ||
        s_snap.generation != s_local_ly_gen) {
        s_local_ly_track = s_snap.current;
        s_local_ly_status = s_lyric_status;
        s_local_ly_gen = s_snap.generation;
        local_lyrics_rebuild();
    }
    if (s_local_ly_row_cnt <= 0) return;
    int active = ui_lyrics_index_at(s_snap.pos_ms);
    if (active < 0) active = 0;
    if (active >= s_local_ly_row_cnt) active = s_local_ly_row_cnt - 1;
    if (active == s_local_ly_cur) return;
    s_local_ly_cur = active;
    for (int i = 0; i < s_local_ly_row_cnt; i++) {
        bool cur = (i == active);
        lv_obj_set_style_text_font(s_local_ly_rows[i], cur ? FONT_CN22 : FONT_CN16, 0);
        lv_obj_set_style_text_color(s_local_ly_rows[i], lv_color_hex(cur ? COL_HL : COL_TEXT), 0);
        lv_obj_set_style_text_opa(s_local_ly_rows[i], cur ? LV_OPA_COVER : LV_OPA_50, 0);
    }
    lyrics_scroll_center(s_local_ly_sc, s_local_ly_box, s_local_ly_rows[active]);
}

static void local_lyrics_open(void)
{
    if (!s_local_lyric_scr) build_local_lyrics_screen();
    if (!s_local_lyric_scr) return;
    s_local_ly_track = -2;   /* 强制按当前曲目重建 */
    local_lyrics_refresh();
    lv_screen_load_anim(s_local_lyric_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
    local_lyrics_refresh();
}

static void local_lyrics_click_cb(lv_event_t *e)
{
    (void)e;
    local_lyrics_open();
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
    audio_get_snapshot(&s_ui_tmp);
    if (s_ui_tmp.is_online) {
        online_music_play_index(idx);
    } else {
        audio_play_local_index(idx); /* 明确走本地曲目（若原处于在线会话会自动退出） */
    }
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
        lv_obj_set_style_bg_color(row, lv_color_hex(i == s_snap.current ? COL_LIST_ROW_HL : COL_LIST_ROW), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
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

static void om_open_cb(lv_event_t *e);
static void set_label_if_changed(lv_obj_t *lab, const char *txt);

static void list_refresh(void)
{
    if (s_list_title) {
        if (s_snap.is_online) {
            if (online_music_snapshot_version() != s_nm_seen_snap_ver) {
                s_nm_seen_snap_ver = online_music_snapshot_version();
                online_music_get_snapshot(&s_om_tmp);
            }
            char tb[64];
            snprintf(tb, sizeof(tb), "在线 · %.24s", s_om_tmp.list_title[0] ? s_om_tmp.list_title : "歌单");
            set_label_if_changed(s_list_title, tb);
        } else {
            set_label_if_changed(s_list_title, "曲目列表");
        }
    }
    if (s_snap.generation != s_last_gen) {
        s_last_gen = s_snap.generation;
        list_rebuild();
    }
    if (s_snap.current != s_last_current) {
        if (s_last_current >= 0 && s_last_current < AUDIO_MAX_TRACKS && s_list_rows[s_last_current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_last_current], lv_color_hex(COL_LIST_ROW), 0);
        }
        if (s_snap.current >= 0 && s_snap.current < AUDIO_MAX_TRACKS && s_list_rows[s_snap.current]) {
            lv_obj_set_style_bg_color(s_list_rows[s_snap.current], lv_color_hex(COL_LIST_ROW_HL), 0);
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
 *  设置页 / WiFi 页 / 蓝牙页（亮色主题，照模拟器 ui_test2；首次进入懒创建）
 *    状态与自动连接由 wifi_mgr / bt_ctrl 完成，这里只做界面与回调
 * ============================================================ */
static void build_settings_screen(void);
static void build_wifi_screen(void);
static void build_bt_screen(void);
static void build_resource_screen(void);
static void build_firmware_screen(void);
static void online_music_page_refresh(void);
static void om_open_cb(lv_event_t *e);
static void wifi_page_refresh(void);
static void bt_page_refresh(void);
static void resource_page_refresh(void);
static void fw_page_refresh(void);
static void settings_open(void);
static void wifi_open(void);
static void bt_open(void);
static void res_open(void);
static void fw_open(void);
static void voice_open(void);
static void set_res_cb(lv_event_t *e);
static void set_fw_cb(lv_event_t *e);
static void set_voice_cb(lv_event_t *e);

static void set_label_if_changed(lv_obj_t *lab, const char *txt)
{
    if (!lab || !txt) return;
    const char *cur = lv_label_get_text(lab);
    if (!cur || strcmp(cur, txt) != 0) {
        lv_label_set_text(lab, txt);
    }
}

static void set_light_theme(lv_obj_t *scr)
{
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(COL_SET_BG_TOP), 0);
    lv_obj_set_style_bg_grad_color(scr, lv_color_hex(COL_SET_BG_BOT), 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);
}

static lv_obj_t *make_light_back_btn(lv_obj_t *scr, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_btn_create(scr);
    lv_obj_set_size(b, 44, 44);
    lv_obj_set_pos(b, 18, 12);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(l, FONT_ICON, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(COL_SET_TEXT), 0);
    lv_obj_set_style_text_opa(l, LV_OPA_80, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static lv_obj_t *make_light_title(lv_obj_t *scr, const char *text)
{
    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, text);
    lv_obj_set_size(t, 300, 30);
    lv_obj_set_pos(t, 250, 20);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(t, FONT_CN22, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(COL_SET_TEXT), 0);
    return t;
}

static lv_obj_t *make_light_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(COL_SET_CARD), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_60, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(COL_SET_CARD_BD), 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_radius(o, 14, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_scroll_dir(o, LV_DIR_NONE);
    lv_obj_set_clickable(o, false);
    return o;
}

static void make_light_switch_row(lv_obj_t *scr, const char *sym, const char *name,
                                  lv_obj_t **out_sw, lv_obj_t **out_knob, lv_obj_t **out_lab,
                                  lv_event_cb_t cb)
{
    lv_obj_t *row = make_light_card(scr, 60, 62, 680, 68);
    lv_obj_t *ic = lv_label_create(row);
    lv_label_set_text(ic, sym);
    lv_obj_set_style_text_font(ic, FONT_ICON, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(COL_SET_HL), 0);
    lv_obj_set_pos(ic, 22, 22);

    lv_obj_t *nm = lv_label_create(row);
    lv_label_set_text(nm, name);
    lv_obj_set_style_text_font(nm, FONT_CN22, 0);
    lv_obj_set_style_text_color(nm, lv_color_hex(COL_SET_TEXT), 0);
    lv_obj_set_pos(nm, 56, 20);

    lv_obj_t *st = lv_label_create(row);
    lv_label_set_text(st, "已关闭");
    lv_obj_set_style_text_font(st, FONT_CN16, 0);
    lv_obj_set_style_text_color(st, lv_color_hex(COL_SET_DIM), 0);
    lv_obj_align(st, LV_ALIGN_RIGHT_MID, -96, 0);

    lv_obj_t *sw = lv_btn_create(row);
    lv_obj_set_size(sw, 56, 30);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -18, 0);
    lv_obj_set_style_bg_color(sw, lv_color_hex(COL_SET_SW_OFF), 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(sw, lv_color_hex(COL_SET_CARD_BD), 0);
    lv_obj_set_style_border_width(sw, 1, 0);
    lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(sw, 0, 0);
    lv_obj_set_style_pad_all(sw, 0, 0);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *knob = lv_obj_create(sw);
    lv_obj_set_size(knob, 22, 22);
    lv_obj_set_pos(knob, 4, 3);
    lv_obj_set_style_bg_color(knob, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(knob, 0, 0);
    lv_obj_set_style_shadow_width(knob, 0, 0);
    lv_obj_set_style_pad_all(knob, 0, 0);
    lv_obj_set_scroll_dir(knob, LV_DIR_NONE);
    lv_obj_set_clickable(knob, false);

    *out_sw = sw;
    *out_knob = knob;
    *out_lab = st;
}

static void light_switch_apply(lv_obj_t *sw, lv_obj_t *knob, lv_obj_t *lab, bool on)
{
    if (sw) {
        lv_obj_set_style_bg_color(sw, lv_color_hex(on ? COL_SET_HL2 : COL_SET_SW_OFF), 0);
        lv_obj_set_style_border_color(sw, lv_color_hex(on ? COL_SET_HL : COL_SET_CARD_BD), 0);
    }
    if (knob) lv_obj_set_x(knob, on ? 26 : 4);
    if (lab) {
        lv_label_set_text(lab, on ? "已开启" : "已关闭");
        lv_obj_set_style_text_color(lab, lv_color_hex(on ? COL_SET_OK : COL_SET_DIM), 0);
    }
}

/* ---- 设置页 ---- */
static void set_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void set_wifi_cb(lv_event_t *e)
{
    (void)e;
    wifi_open();
}

static void set_bt_cb(lv_event_t *e)
{
    (void)e;
    bt_open();
}

static void set_voice_cb(lv_event_t *e)
{
    (void)e;
    voice_open();
}

/* 圆形“上箭头”固件图标（对应模拟器 make_fw_icon） */
static lv_obj_t *make_fw_icon(lv_obj_t *parent, int x, int y, int size)
{
    lv_obj_t *ring = lv_obj_create(parent);
    lv_obj_set_pos(ring, x, y);
    lv_obj_set_size(ring, size, size);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(COL_SET_HL), 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_width(ring, 0, 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_set_scroll_dir(ring, LV_DIR_NONE);
    lv_obj_set_clickable(ring, false);
    lv_obj_t *lab = lv_label_create(ring);
    lv_label_set_text(lab, LV_SYMBOL_UP);
    lv_obj_set_style_text_font(lab, FONT_ICON, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_HL), 0);
    lv_obj_center(lab);
    return ring;
}

static void make_settings_entry(lv_obj_t *scr, int y, const char *sym, const char *name,
                                const char *sub, lv_event_cb_t cb, bool ring_icon)
{
    lv_obj_t *row = make_light_card(scr, 60, y, 680, 64);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(row, LV_OPA_60, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(COL_SET_HL_DK), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);

    if (ring_icon) {
        make_fw_icon(row, 16, 12, 40);
    } else {
        lv_obj_t *ic = lv_obj_create(row);
        lv_obj_set_pos(ic, 16, 12);
        lv_obj_set_size(ic, 40, 40);
        lv_obj_set_style_bg_color(ic, lv_color_hex(COL_SET_HL_DK), 0);
        lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(ic, 0, 0);
        lv_obj_set_style_shadow_width(ic, 0, 0);
        lv_obj_set_style_pad_all(ic, 0, 0);
        lv_obj_set_scroll_dir(ic, LV_DIR_NONE);
        lv_obj_set_clickable(ic, false);
        lv_obj_t *il = lv_label_create(ic);
        lv_label_set_text(il, sym);
        lv_obj_set_style_text_font(il, FONT_ICON, 0);
        lv_obj_set_style_text_color(il, lv_color_hex(COL_SET_HL), 0);
        lv_obj_center(il);
    }

    lv_obj_t *nm = lv_label_create(row);
    lv_label_set_text(nm, name);
    lv_obj_set_pos(nm, 74, 8);
    lv_obj_set_style_text_font(nm, FONT_CN22, 0);
    lv_obj_set_style_text_color(nm, lv_color_hex(COL_SET_TEXT), 0);

    lv_obj_t *sb = lv_label_create(row);
    lv_label_set_text(sb, sub);
    lv_obj_set_pos(sb, 74, 34);
    lv_obj_set_style_text_font(sb, FONT_CN16, 0);
    lv_obj_set_style_text_color(sb, lv_color_hex(COL_SET_DIM), 0);

    lv_obj_t *ar = lv_label_create(row);
    lv_label_set_text(ar, LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_font(ar, FONT_ICON, 0);
    lv_obj_set_style_text_color(ar, lv_color_hex(COL_SET_DIM), 0);
    lv_obj_align(ar, LV_ALIGN_RIGHT_MID, -22, 0);
}

static void build_settings_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_set_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, set_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "设置");
    make_settings_entry(scr, 80, LV_SYMBOL_WIFI, "WiFi", "管理 WiFi 开关与网络", set_wifi_cb, false);
    make_settings_entry(scr, 150, LV_SYMBOL_BLUETOOTH, "蓝牙", "管理蓝牙开关与设备", set_bt_cb, false);
    make_settings_entry(scr, 220, LV_SYMBOL_DOWNLOAD, "在线资源", "资源清单与文件下载", set_res_cb, false);
    make_settings_entry(scr, 290, LV_SYMBOL_UP, "固件管理与升级", "检查更新与固件升级", set_fw_cb, true);
    make_settings_entry(scr, 360, LV_SYMBOL_VOLUME_MAX, "语音测试", "麦克风录音 60 秒与回放（W15）", set_voice_cb, false);
}

/* ============================================================
 *  语音测试页（W15 T1：16kHz 双通道 60s 录音 → w15_rec.wav）
 *    入口：设置 → 语音测试；首次进入懒创建
 * ============================================================ */
static lv_obj_t *s_voice_state_lab = NULL;
static lv_obj_t *s_voice_ch_lab = NULL;
static lv_timer_t *s_voice_timer = NULL;
static int       s_voice_seen_state = -999;
static uint32_t  s_voice_seen_ms = 0xFFFFFFFFu;
static int       s_voice_seen_wakes = -1;

static void voice_back_cb(lv_event_t *e)
{
    (void)e;
    if (s_set_scr) lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void voice_rec_cb(lv_event_t *e)
{
    (void)e;
    voice_rec_start(60);
}

static void voice_stop_cb(lv_event_t *e)
{
    (void)e;
    voice_rec_stop();
    voice_monitor_stop();
}

static void voice_mon_cb(lv_event_t *e)
{
    (void)e;
    voice_monitor_start();
}

static void voice_page_refresh(void)
{
    voice_snapshot_t v;
    if (!voice_get_snapshot(&v)) return;
    char b[128];
    if (v.state != s_voice_seen_state || v.elapsed_ms != (int)s_voice_seen_ms ||
        v.wake_count != s_voice_seen_wakes) {
        s_voice_seen_state = (int)v.state;
        s_voice_seen_ms = (uint32_t)v.elapsed_ms;
        s_voice_seen_wakes = v.wake_count;
        switch (v.state) {
            case VOICE_STATE_RECORDING:
                snprintf(b, sizeof(b), "录制中  %.1f / %.0f 秒", v.elapsed_ms / 1000.0, v.duration_ms / 1000.0);
                break;
            case VOICE_STATE_MONITORING:
                snprintf(b, sizeof(b), "监听中  %.1f 秒（说「你好小智」）", v.elapsed_ms / 1000.0);
                break;
            case VOICE_STATE_DONE:
                snprintf(b, sizeof(b), "录音完成（%.1f 秒）", v.elapsed_ms / 1000.0);
                break;
            case VOICE_STATE_ERROR:
                snprintf(b, sizeof(b), "失败：%s", v.msg);
                break;
            default:
                snprintf(b, sizeof(b), "%s", v.msg[0] ? v.msg : "空闲");
                break;
        }
        set_label_if_changed(s_voice_state_lab, b);
        if (v.state == VOICE_STATE_MONITORING) {
            snprintf(b, sizeof(b), "已唤醒 %d 次   已监听 %.1f 秒", v.wake_count, v.elapsed_ms / 1000.0);
        } else {
            snprintf(b, sizeof(b), "通道电平  左(ch0) RMS=%d pk=%d   右(ch1) RMS=%d pk=%d",
                     v.ch0_rms, v.peak0, v.ch1_rms, v.peak1);
        }
        set_label_if_changed(s_voice_ch_lab, b);
    }
}

static void voice_page_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (s_voice_scr && lv_screen_active() == s_voice_scr) {
        voice_page_refresh();
    }
}

static void build_voice_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_voice_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, voice_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "语音测试");

    lv_obj_t *card = make_light_card(scr, 60, 84, 680, 150);
    s_voice_state_lab = lv_label_create(card);
    lv_label_set_text(s_voice_state_lab, "");
    lv_obj_set_pos(s_voice_state_lab, 20, 18);
    lv_obj_set_size(s_voice_state_lab, 640, 36);
    lv_obj_set_style_text_font(s_voice_state_lab, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_voice_state_lab, lv_color_hex(COL_SET_TEXT), 0);

    s_voice_ch_lab = lv_label_create(card);
    lv_label_set_text(s_voice_ch_lab, "");
    lv_obj_set_pos(s_voice_ch_lab, 20, 78);
    lv_obj_set_size(s_voice_ch_lab, 640, 40);
    lv_obj_set_style_text_font(s_voice_ch_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_voice_ch_lab, lv_color_hex(COL_SET_DIM), 0);

    lv_obj_t *btn_rec = make_card_btn(scr, "开始录音 60 秒",
                                      lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(btn_rec, 300, 52);
    lv_obj_set_pos(btn_rec, 60, 252);
    lv_obj_add_event_cb(btn_rec, voice_rec_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_stop = make_card_btn(scr, "停止",
                                       lv_color_hex(0xC0392B), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(btn_stop, 130, 52);
    lv_obj_set_pos(btn_stop, 372, 252);
    lv_obj_add_event_cb(btn_stop, voice_stop_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_mon = make_card_btn(scr, "唤醒测试",
                                      lv_color_hex(0x2D6A4F), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(btn_mon, 150, 52);
    lv_obj_set_pos(btn_mon, 514, 252);
    lv_obj_add_event_cb(btn_mon, voice_mon_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *hint = lv_label_create(scr);
    lv_label_set_text(hint,
        "录音：按 60 秒录制并保存为 music/w15_rec.wav，可在「音乐」回放验证。\n"
        "唤醒测试：点「唤醒测试」后在约 1 米处清楚说「你好小智」，页面显示唤醒次数与耗时。");
    lv_obj_set_pos(hint, 62, 330);
    lv_obj_set_size(hint, 676, 80);
    lv_obj_set_style_text_font(hint, FONT_CN16, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(COL_SET_DIM), 0);

    if (!s_voice_timer) {
        s_voice_timer = lv_timer_create(voice_page_timer_cb, 200, NULL);
    }
    voice_page_refresh();
}

static void voice_open(void)
{
    if (!s_voice_scr) build_voice_screen();
    voice_page_refresh();
    lv_screen_load_anim(s_voice_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ---- WiFi 页 ---- */
static void wifi_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void wifi_switch_cb(lv_event_t *e)
{
    (void)e;
    wifi_mgr_set_on(!wifi_mgr_is_on());
    wifi_mgr_get_snapshot(&s_wifi_snap);
    wifi_page_refresh();
}

static void wifi_scan_cb(lv_event_t *e)
{
    (void)e;
    wifi_mgr_get_snapshot(&s_wifi_snap);
    if (s_wifi_snap.scanning) {
        wifi_mgr_scan_stop();
    } else {
        s_wifi_hint[0] = '\0';
        wifi_mgr_scan_start();
    }
    wifi_mgr_get_snapshot(&s_wifi_snap);
    wifi_page_refresh();
}

static void wifi_saved_click_cb(lv_event_t *e)
{
    (void)e;
    wifi_mgr_get_snapshot(&s_wifi_snap);
    if (s_wifi_snap.state == WIFI_MGR_STATE_CONNECTED) {
        wifi_mgr_disconnect();
    } else {
        wifi_mgr_connect_saved();
    }
    wifi_mgr_get_snapshot(&s_wifi_snap);
    wifi_page_refresh();
}

static void wifi_avail_click_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    wifi_mgr_get_snapshot(&s_wifi_snap);
    if (i < 0 || i >= s_wifi_snap.ap_count) return;
    const char *ssid = s_wifi_snap.aps[i].ssid;
    if (s_wifi_snap.ssid[0] && strcmp(ssid, s_wifi_snap.ssid) == 0) {
        if (s_wifi_snap.state == WIFI_MGR_STATE_CONNECTED) wifi_mgr_disconnect();
        else wifi_mgr_connect_saved();
    } else {
        snprintf(s_wifi_hint, sizeof(s_wifi_hint), "请在配置文件中添加该网络：%s", ssid);
    }
    wifi_mgr_get_snapshot(&s_wifi_snap);
    wifi_page_refresh();
}

static void wifi_page_refresh(void)
{
    if (!s_wifi_scr) return;
    wifi_mgr_snapshot_t *w = &s_wifi_snap;
    bool on = w->on;
    light_switch_apply(s_wifi_switch, s_wifi_knob, s_wifi_state_lab, on);
    if (s_wifi_body) lv_obj_set_hidden(s_wifi_body, !on);
    if (!on) {
        s_wifi_hint[0] = '\0';
        s_wifi_was_scanning = false;
        return;
    }
    bool connected = (w->state == WIFI_MGR_STATE_CONNECTED && w->ip[0]);
    bool connecting = (w->state == WIFI_MGR_STATE_CONNECTING);
    if (s_wifi_saved_row && s_wifi_saved_lab) {
        lv_obj_set_style_bg_color(s_wifi_saved_row,
            lv_color_hex(connected ? COL_SET_HL_DK : COL_SET_CARD), 0);
        lv_obj_set_style_border_color(s_wifi_saved_row,
            lv_color_hex(connected ? COL_SET_HL : COL_SET_CARD_BD), 0);
        lv_obj_set_style_bg_opa(s_wifi_saved_row, connected ? LV_OPA_COVER : LV_OPA_60, 0);
        char b[96];
        if (w->ssid[0] == '\0') {
            snprintf(b, sizeof(b), "未配置网络（编辑 config/wifi.txt）");
        } else if (connected) {
            snprintf(b, sizeof(b), "%.32s   已连接", w->ssid);
        } else if (connecting) {
            snprintf(b, sizeof(b), "%.32s   正在连接…", w->ssid);
        } else {
            snprintf(b, sizeof(b), "%.32s", w->ssid);
        }
        set_label_if_changed(s_wifi_saved_lab, b);
    }
    /* 可用网络：滤掉已保存网络，最多显示 4 行 */
    int shown = 0;
    for (int i = 0; i < w->ap_count && shown < 4; i++) {
        if (w->ssid[0] && strcmp(w->aps[i].ssid, w->ssid) == 0) continue;
        char b[80];
        snprintf(b, sizeof(b), "%s   %ddBm", w->aps[i].ssid, w->aps[i].rssi);
        if (s_wifi_avail_labs[shown]) set_label_if_changed(s_wifi_avail_labs[shown], b);
        if (s_wifi_avail_rows[shown]) lv_obj_set_hidden(s_wifi_avail_rows[shown], false);
        shown++;
    }
    for (int k = shown; k < 4; k++) {
        if (s_wifi_avail_rows[k]) lv_obj_set_hidden(s_wifi_avail_rows[k], true);
    }
    if (s_wifi_avail_box) lv_obj_set_hidden(s_wifi_avail_box, !(shown > 0 && !w->scanning));

    if (s_wifi_was_scanning && !w->scanning) s_wifi_hint[0] = '\0';
    s_wifi_was_scanning = w->scanning;
    if (s_wifi_avail_tip) {
        char b[96];
        uint32_t col = COL_SET_DIM;
        if (w->scanning) {
            snprintf(b, sizeof(b), "扫描中…");
            col = COL_SET_WARN;
        } else if (s_wifi_hint[0]) {
            snprintf(b, sizeof(b), "%.80s", s_wifi_hint);
            col = COL_SET_WARN;
        } else if (w->state == WIFI_MGR_STATE_NO_CFG) {
            snprintf(b, sizeof(b), "未配置网络：请在 config/wifi.txt 填写");
            col = COL_SET_WARN;
        } else if (w->state == WIFI_MGR_STATE_FAILED && w->last_error[0]) {
            snprintf(b, sizeof(b), "%.80s", w->last_error);
            col = COL_SET_WARN;
        } else if (w->ap_count > 0) {
            snprintf(b, sizeof(b), "发现 %d 个网络", w->ap_count);
        } else {
            snprintf(b, sizeof(b), "点击扫描搜索附近网络");
        }
        set_label_if_changed(s_wifi_avail_tip, b);
        lv_obj_set_style_text_color(s_wifi_avail_tip, lv_color_hex(col), 0);
    }
    if (s_wifi_scan_lab) {
        set_label_if_changed(s_wifi_scan_lab, w->scanning ? "停止" : "扫描");
    }
}

static void build_wifi_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_wifi_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, wifi_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "WiFi");

    make_light_switch_row(scr, LV_SYMBOL_WIFI, "WiFi",
                          &s_wifi_switch, &s_wifi_knob, &s_wifi_state_lab, wifi_switch_cb);

    s_wifi_body = lv_obj_create(scr);
    lv_obj_set_pos(s_wifi_body, 60, 138);
    lv_obj_set_size(s_wifi_body, 680, 338);
    lv_obj_set_style_bg_opa(s_wifi_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_wifi_body, 0, 0);
    lv_obj_set_style_radius(s_wifi_body, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_body, 0, 0);
    lv_obj_set_style_shadow_width(s_wifi_body, 0, 0);
    lv_obj_set_scroll_dir(s_wifi_body, LV_DIR_NONE);
    lv_obj_set_clickable(s_wifi_body, false);

    lv_obj_t *pt = lv_label_create(s_wifi_body);
    lv_label_set_text(pt, "已保存网络");
    lv_obj_set_pos(pt, 2, 0);
    lv_obj_set_style_text_font(pt, FONT_CN16, 0);
    lv_obj_set_style_text_color(pt, lv_color_hex(COL_SET_HL), 0);

    lv_obj_t *srow = lv_btn_create(s_wifi_body);
    lv_obj_set_pos(srow, 0, 26);
    lv_obj_set_size(srow, 680, 36);
    lv_obj_set_style_bg_color(srow, lv_color_hex(COL_SET_CARD), 0);
    lv_obj_set_style_bg_opa(srow, LV_OPA_60, 0);
    lv_obj_set_style_border_color(srow, lv_color_hex(COL_SET_CARD_BD), 0);
    lv_obj_set_style_border_width(srow, 1, 0);
    lv_obj_set_style_radius(srow, 10, 0);
    lv_obj_set_style_shadow_width(srow, 0, 0);
    lv_obj_set_style_pad_all(srow, 0, 0);
    lv_obj_add_event_cb(srow, wifi_saved_click_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sic = lv_label_create(srow);
    lv_label_set_text(sic, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(sic, FONT_ICON, 0);
    lv_obj_set_style_text_color(sic, lv_color_hex(COL_SET_HL), 0);
    lv_obj_set_style_text_opa(sic, LV_OPA_70, 0);
    lv_obj_align(sic, LV_ALIGN_LEFT_MID, 16, 0);
    lv_obj_t *sl = lv_label_create(srow);
    lv_label_set_text(sl, "");
    lv_obj_set_style_text_font(sl, FONT_CN16, 0);
    lv_obj_set_style_text_color(sl, lv_color_hex(COL_SET_TEXT), 0);
    lv_obj_align(sl, LV_ALIGN_LEFT_MID, 46, 0);
    s_wifi_saved_row = srow;
    s_wifi_saved_lab = sl;

    lv_obj_t *at = lv_label_create(s_wifi_body);
    lv_label_set_text(at, "可用网络");
    lv_obj_set_pos(at, 2, 156);
    lv_obj_set_style_text_font(at, FONT_CN16, 0);
    lv_obj_set_style_text_color(at, lv_color_hex(COL_SET_HL), 0);

    s_wifi_avail_tip = lv_label_create(s_wifi_body);
    lv_label_set_text(s_wifi_avail_tip, "点击扫描搜索附近网络");
    lv_obj_set_pos(s_wifi_avail_tip, 86, 158);
    lv_obj_set_style_text_font(s_wifi_avail_tip, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_wifi_avail_tip, lv_color_hex(COL_SET_DIM), 0);

    s_wifi_scan_btn = make_card_btn(s_wifi_body, "扫描",
                                    lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_wifi_scan_btn, 96, 32);
    lv_obj_set_pos(s_wifi_scan_btn, 584, 148);
    lv_obj_set_style_radius(s_wifi_scan_btn, 17, 0);
    lv_obj_add_event_cb(s_wifi_scan_btn, wifi_scan_cb, LV_EVENT_CLICKED, NULL);
    s_wifi_scan_lab = lv_obj_get_child(s_wifi_scan_btn, 0);

    s_wifi_avail_box = lv_obj_create(s_wifi_body);
    lv_obj_set_pos(s_wifi_avail_box, 0, 188);
    lv_obj_set_size(s_wifi_avail_box, 680, 122);
    lv_obj_set_style_bg_opa(s_wifi_avail_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_wifi_avail_box, 0, 0);
    lv_obj_set_style_radius(s_wifi_avail_box, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_avail_box, 0, 0);
    lv_obj_set_style_shadow_width(s_wifi_avail_box, 0, 0);
    lv_obj_set_scroll_dir(s_wifi_avail_box, LV_DIR_NONE);
    lv_obj_set_clickable(s_wifi_avail_box, false);

    for (int i = 0; i < 4; i++) {
        lv_obj_t *row = lv_btn_create(s_wifi_avail_box);
        lv_obj_set_pos(row, 0, i * 29);
        lv_obj_set_size(row, 680, 26);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_SET_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_40, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_add_event_cb(row, wifi_avail_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lab = lv_label_create(row);
        lv_label_set_text(lab, "");
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_TEXT), 0);
        lv_obj_align(lab, LV_ALIGN_LEFT_MID, 16, 0);
        s_wifi_avail_rows[i] = row;
        s_wifi_avail_labs[i] = lab;
    }
}

/* ---- 蓝牙页 ---- */
static void bt_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void bt_switch_cb(lv_event_t *e)
{
    (void)e;
    bt_ctrl_set_power(!bt_ctrl_is_on());
    bt_ctrl_get_snapshot(&s_bt_snap);
    bt_page_refresh();
}

static void bt_scan_cb(lv_event_t *e)
{
    (void)e;
    bt_ctrl_get_snapshot(&s_bt_snap);
    if (s_bt_snap.discovering) bt_ctrl_scan_stop();
    else bt_ctrl_scan_start();
    bt_ctrl_get_snapshot(&s_bt_snap);
    bt_page_refresh();
}

static void bt_saved_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    bt_ctrl_connect_saved(idx);
    bt_ctrl_get_snapshot(&s_bt_snap);
    bt_page_refresh();
}

static void bt_avail_click_cb(lv_event_t *e)
{
    int dev_idx = (int)(intptr_t)lv_event_get_user_data(e);
    bt_ctrl_get_snapshot(&s_bt_snap);
    if (dev_idx < 0 || dev_idx >= s_bt_snap.dev_count) return;
    bool is_conn = s_bt_snap.connected
                   && memcmp(s_bt_snap.devs[dev_idx].addr, s_bt_snap.conn_bda, 6) == 0;
    if (is_conn) bt_ctrl_disconnect();
    else bt_ctrl_connect(dev_idx);
    bt_ctrl_get_snapshot(&s_bt_snap);
    bt_page_refresh();
}

static bool bt_addr_saved(const uint8_t addr[6])
{
    for (int i = 0; i < s_bt_snap.saved_count && i < BT_SAVED_MAX; i++) {
        if (memcmp(s_bt_snap.saved[i].addr, addr, 6) == 0) return true;
    }
    return false;
}

static void bt_rebuild_rows(void)
{
    if (!s_bt_paired_box || !s_bt_avail_box) return;
    lv_obj_clean(s_bt_paired_box);
    lv_obj_clean(s_bt_avail_box);

    /* 已配对/保存设备（最多 BT_SAVED_MAX 行） */
    if (s_bt_snap.saved_count <= 0) {
        lv_obj_t *lab = lv_label_create(s_bt_paired_box);
        lv_label_set_text(lab, "暂无已配对设备，扫描后点击连接");
        lv_obj_set_pos(lab, 8, 10);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_DIM), 0);
    } else {
        for (int i = 0; i < s_bt_snap.saved_count && i < BT_SAVED_MAX; i++) {
            const bt_device_t *d = &s_bt_snap.saved[i];
            bool conn = s_bt_snap.connected
                        && memcmp(d->addr, s_bt_snap.conn_bda, 6) == 0;
            lv_obj_t *row = lv_btn_create(s_bt_paired_box);
            lv_obj_set_pos(row, 0, i * 38);
            lv_obj_set_size(row, 680, 34);
            lv_obj_set_style_bg_color(row, lv_color_hex(conn ? COL_SET_HL_DK : COL_SET_CARD), 0);
            lv_obj_set_style_bg_opa(row, conn ? LV_OPA_COVER : LV_OPA_60, 0);
            lv_obj_set_style_border_color(row, lv_color_hex(conn ? COL_SET_HL : COL_SET_CARD_BD), 0);
            lv_obj_set_style_border_width(row, 1, 0);
            lv_obj_set_style_radius(row, 10, 0);
            lv_obj_set_style_shadow_width(row, 0, 0);
            lv_obj_set_style_pad_all(row, 0, 0);
            lv_obj_add_event_cb(row, bt_saved_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *ic = lv_label_create(row);
            lv_label_set_text(ic, LV_SYMBOL_BLUETOOTH);
            lv_obj_set_style_text_font(ic, FONT_ICON, 0);
            lv_obj_set_style_text_color(ic, lv_color_hex(COL_SET_HL), 0);
            lv_obj_set_style_text_opa(ic, LV_OPA_70, 0);
            lv_obj_align(ic, LV_ALIGN_LEFT_MID, 16, 0);
            lv_obj_t *lab = lv_label_create(row);
            char b[80];
            char nm[BT_DEV_NAME_LEN];
            if (d->name[0] && strcmp(d->name, "蓝牙设备") != 0) {
                snprintf(nm, sizeof(nm), "%s", d->name);
            } else {
                snprintf(nm, sizeof(nm), "未知设备-%02x%02x", d->addr[4], d->addr[5]);
            }
            snprintf(b, sizeof(b), "%s%s", nm, conn ? "   已连接" : "");
            lv_label_set_text(lab, b);
            lv_obj_set_style_text_font(lab, FONT_CN16, 0);
            lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_TEXT), 0);
            lv_obj_align(lab, LV_ALIGN_LEFT_MID, 46, 0);
        }
    }

    /* 可用设备：滤掉已配对设备，最多 4 行 */
    int shown = 0;
    bool show_box = s_bt_snap.power_on && !s_bt_snap.discovering && s_bt_snap.dev_count > 0;
    if (show_box) {
        for (int i = 0; i < s_bt_snap.dev_count && i < BT_MAX_DEVICES && shown < 4; i++) {
            const bt_device_t *d = &s_bt_snap.devs[i];
            if (bt_addr_saved(d->addr)) continue;
            bool conn = s_bt_snap.connected
                        && memcmp(d->addr, s_bt_snap.conn_bda, 6) == 0;
            lv_obj_t *row = lv_btn_create(s_bt_avail_box);
            lv_obj_set_pos(row, 0, shown * 29);
            lv_obj_set_size(row, 680, 26);
            lv_obj_set_style_bg_color(row, lv_color_hex(conn ? COL_SET_HL_DK : COL_SET_CARD), 0);
            lv_obj_set_style_bg_opa(row, conn ? LV_OPA_COVER : LV_OPA_40, 0);
            lv_obj_set_style_border_width(row, 0, 0);
            lv_obj_set_style_radius(row, 8, 0);
            lv_obj_set_style_shadow_width(row, 0, 0);
            lv_obj_set_style_pad_all(row, 0, 0);
            lv_obj_add_event_cb(row, bt_avail_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *lab = lv_label_create(row);
            char name_disp[BT_DEV_NAME_LEN + 16];
            if (d->name[0]) {
                snprintf(name_disp, sizeof(name_disp), "%s   %lddBm", d->name, (long)d->rssi);
            } else {
                snprintf(name_disp, sizeof(name_disp), "未知设备-%02x%02x   %lddBm",
                         d->addr[4], d->addr[5], (long)d->rssi);
            }
            lv_label_set_text(lab, name_disp);
            lv_obj_set_style_text_font(lab, FONT_CN16, 0);
            lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_TEXT), 0);
            lv_obj_align(lab, LV_ALIGN_LEFT_MID, 16, 0);
            shown++;
        }
    }
    lv_obj_set_hidden(s_bt_avail_box, shown == 0);
}

static void bt_page_refresh(void)
{
    if (!s_bt_scr) return;
    bt_snapshot_t *b = &s_bt_snap;
    bool on = b->power_on;
    light_switch_apply(s_bt_switch, s_bt_knob, s_bt_state_lab, on);
    if (s_bt_body) lv_obj_set_hidden(s_bt_body, !on);
    if (!on) return;

    if (b->generation != s_bt_last_gen) {
        s_bt_last_gen = b->generation;
        bt_rebuild_rows();
    }

    if (s_bt_avail_tip) {
        char tip[64];
        uint32_t col = COL_SET_DIM;
        if (b->discovering) {
            snprintf(tip, sizeof(tip), "扫描中…");
            col = COL_SET_WARN;
        } else if (b->dev_count > 0) {
            snprintf(tip, sizeof(tip), "发现 %d 个设备", b->dev_count);
        } else {
            snprintf(tip, sizeof(tip), "点击扫描搜索附近设备");
        }
        set_label_if_changed(s_bt_avail_tip, tip);
        lv_obj_set_style_text_color(s_bt_avail_tip, lv_color_hex(col), 0);
    }
    if (s_bt_scan_lab) {
        set_label_if_changed(s_bt_scan_lab, b->discovering ? "停止" : "扫描");
    }
}

static void build_bt_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_bt_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, bt_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "蓝牙");

    make_light_switch_row(scr, LV_SYMBOL_BLUETOOTH, "蓝牙",
                          &s_bt_switch, &s_bt_knob, &s_bt_state_lab, bt_switch_cb);

    s_bt_body = lv_obj_create(scr);
    lv_obj_set_pos(s_bt_body, 60, 138);
    lv_obj_set_size(s_bt_body, 680, 338);
    lv_obj_set_style_bg_opa(s_bt_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_bt_body, 0, 0);
    lv_obj_set_style_radius(s_bt_body, 0, 0);
    lv_obj_set_style_pad_all(s_bt_body, 0, 0);
    lv_obj_set_style_shadow_width(s_bt_body, 0, 0);
    lv_obj_set_scroll_dir(s_bt_body, LV_DIR_NONE);
    lv_obj_set_clickable(s_bt_body, false);

    lv_obj_t *pt = lv_label_create(s_bt_body);
    lv_label_set_text(pt, "已配对设备");
    lv_obj_set_pos(pt, 2, 0);
    lv_obj_set_style_text_font(pt, FONT_CN16, 0);
    lv_obj_set_style_text_color(pt, lv_color_hex(COL_SET_HL), 0);

    s_bt_paired_box = lv_obj_create(s_bt_body);
    lv_obj_set_pos(s_bt_paired_box, 0, 26);
    lv_obj_set_size(s_bt_paired_box, 680, 150);
    lv_obj_set_style_bg_opa(s_bt_paired_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_bt_paired_box, 0, 0);
    lv_obj_set_style_radius(s_bt_paired_box, 0, 0);
    lv_obj_set_style_pad_all(s_bt_paired_box, 0, 0);
    lv_obj_set_style_shadow_width(s_bt_paired_box, 0, 0);
    lv_obj_set_scroll_dir(s_bt_paired_box, LV_DIR_NONE);
    lv_obj_set_clickable(s_bt_paired_box, false);

    lv_obj_t *at = lv_label_create(s_bt_body);
    lv_label_set_text(at, "可用设备");
    lv_obj_set_pos(at, 2, 184);
    lv_obj_set_style_text_font(at, FONT_CN16, 0);
    lv_obj_set_style_text_color(at, lv_color_hex(COL_SET_HL), 0);

    s_bt_avail_tip = lv_label_create(s_bt_body);
    lv_label_set_text(s_bt_avail_tip, "点击扫描搜索附近设备");
    lv_obj_set_pos(s_bt_avail_tip, 86, 186);
    lv_obj_set_style_text_font(s_bt_avail_tip, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_bt_avail_tip, lv_color_hex(COL_SET_DIM), 0);

    s_bt_scan_btn = make_card_btn(s_bt_body, "扫描",
                                  lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_bt_scan_btn, 96, 32);
    lv_obj_set_pos(s_bt_scan_btn, 584, 176);
    lv_obj_set_style_radius(s_bt_scan_btn, 17, 0);
    lv_obj_add_event_cb(s_bt_scan_btn, bt_scan_cb, LV_EVENT_CLICKED, NULL);
    s_bt_scan_lab = lv_obj_get_child(s_bt_scan_btn, 0);

    s_bt_avail_box = lv_obj_create(s_bt_body);
    lv_obj_set_pos(s_bt_avail_box, 0, 214);
    lv_obj_set_size(s_bt_avail_box, 680, 120);
    lv_obj_set_style_bg_opa(s_bt_avail_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_bt_avail_box, 0, 0);
    lv_obj_set_style_radius(s_bt_avail_box, 0, 0);
    lv_obj_set_style_pad_all(s_bt_avail_box, 0, 0);
    lv_obj_set_style_shadow_width(s_bt_avail_box, 0, 0);
    lv_obj_set_scroll_dir(s_bt_avail_box, LV_DIR_NONE);
    lv_obj_set_clickable(s_bt_avail_box, false);

    s_bt_last_gen = 0xFFFFFFFFu;
}

static void settings_open(void)
{
    if (!s_set_scr) build_settings_screen();
    lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

static void wifi_open(void)
{
    if (!s_wifi_scr) build_wifi_screen();
    wifi_mgr_get_snapshot(&s_wifi_snap);
    wifi_page_refresh();
    lv_screen_load_anim(s_wifi_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

static void bt_open(void)
{
    if (!s_bt_scr) build_bt_screen();
    bt_ctrl_get_snapshot(&s_bt_snap);
    bt_page_refresh();
    lv_screen_load_anim(s_bt_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ============================================================
 *  在线资源页（W11/W12：HTTPS 资源清单 + 资源下载；不含固件升级）
 *    入口：设置 → 在线资源；首次进入懒创建
 * ============================================================ */
static lv_obj_t *s_res_net_lab = NULL;
static lv_obj_t *s_res_url_lab = NULL;
static lv_obj_t *s_res_refresh_btn = NULL;
static lv_obj_t *s_res_status_lab = NULL;
static lv_obj_t *s_res_list_box = NULL;
static lv_obj_t *s_res_dl_lab = NULL;      /* W12：下载状态/进度行 */
static lv_obj_t *s_res_cancel_btn = NULL;  /* W13：下载中取消按钮 */
static lv_obj_t *s_res_row_sub[RES_MANIFEST_MAX_ITEMS];
static EXT_RAM_BSS_ATTR res_item_t s_res_rows[RES_MANIFEST_MAX_ITEMS];
static int       s_res_list_count = 0;
static uint32_t s_res_seen_serial = 0xFFFFFFFFu;
static bool     s_res_seen_busy = false;
static int      s_res_seen_status = -999;

static void set_res_cb(lv_event_t *e)
{
    (void)e;
    res_open();
}

static void res_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void res_refresh_cb(lv_event_t *e)
{
    (void)e;
    resource_manifest_refresh();
    resource_page_refresh();
}

static void res_row_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (ota_update_is_busy() || download_mgr_is_busy()) return;
    if (idx < 0 || idx >= s_res_list_count) return;
    res_item_t it = s_res_rows[idx];
    if (it.type == RES_TYPE_FIRMWARE || it.type == RES_TYPE_UNKNOWN) return;
    download_mgr_start(&it);
    resource_page_refresh();
}

/* W13：下载中取消 */
static void res_cancel_cb(lv_event_t *e)
{
    (void)e;
    download_mgr_cancel();
}

/* 可下载资源项数量（不含固件项） */
static int res_downloadable_count(void)
{
    int n = resource_manifest_count(), c = 0;
    for (int i = 0; i < n; i++) {
        res_item_t it;
        if (resource_manifest_get_item(i, &it) && it.type != RES_TYPE_FIRMWARE
            && it.type != RES_TYPE_UNKNOWN) {
            c++;
        }
    }
    return c;
}

/* 更新单行副标题：W12 下载状态（已下载/下载中/失败/点击下载） */
static void res_update_row_status(int idx, const res_item_t *it)
{
    if (idx < 0 || idx >= RES_MANIFEST_MAX_ITEMS || !s_res_row_sub[idx] || !it) return;
    char b[128];
    unsigned long kb = (unsigned long)((it->size + 1023u) / 1024u);
    uint32_t col = COL_SET_DIM;
    download_snapshot_t ds;
    download_mgr_get_snapshot(&ds);
    bool active = (ds.state == DL_STATE_RUNNING || ds.state == DL_STATE_VERIFY) &&
                  strcmp(ds.active_id, it->id) == 0;
    char st[32];
    if (active) {
        if (ds.state == DL_STATE_RUNNING) {
            snprintf(st, sizeof(st), "下载中 %d%%", ds.progress < 0 ? 0 : ds.progress);
        } else {
            snprintf(st, sizeof(st), "校验中…");
        }
        col = COL_SET_WARN;
    } else if (download_mgr_is_downloaded(it->id)) {
        snprintf(st, sizeof(st), "已下载");
        col = COL_SET_OK;
    } else if ((ds.state == DL_STATE_FAILED || ds.state == DL_STATE_CANCELLED) &&
               strcmp(ds.active_id, it->id) == 0) {
        snprintf(st, sizeof(st), ds.state == DL_STATE_CANCELLED ? "已取消·点击重试" : "下载失败·点击重试");
        col = COL_SET_WARN;
    } else {
        snprintf(st, sizeof(st), "点击下载");
    }
    snprintf(b, sizeof(b), "%.23s · %lu KB · %s", it->id, kb, st);
    set_label_if_changed(s_res_row_sub[idx], b);
    lv_obj_set_style_text_color(s_res_row_sub[idx], lv_color_hex(col), 0);
}

static void res_update_row_statuses(void)
{
    for (int i = 0; i < s_res_list_count && i < RES_MANIFEST_MAX_ITEMS; i++) {
        if (s_res_row_sub[i]) {
            res_update_row_status(i, &s_res_rows[i]);
        }
    }
}

static void res_rebuild_list(void)
{
    if (!s_res_list_box) return;
    lv_obj_clean(s_res_list_box);
    for (int i = 0; i < RES_MANIFEST_MAX_ITEMS; i++) s_res_row_sub[i] = NULL;
    int n = resource_manifest_count();
    s_res_list_count = 0;
    int shown = 0;
    for (int i = 0; i < n && shown < RES_MANIFEST_MAX_ITEMS; i++) {
        res_item_t it;
        if (!resource_manifest_get_item(i, &it)) continue;
        if (it.type == RES_TYPE_FIRMWARE || it.type == RES_TYPE_UNKNOWN) continue;
        lv_obj_t *row = lv_obj_create(s_res_list_box);
        lv_obj_set_pos(row, 0, shown * 64);
        lv_obj_set_size(row, 660, 58);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_SET_CARD), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_60, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(COL_SET_CARD_BD), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_scroll_dir(row, LV_DIR_NONE);
        lv_obj_set_clickable(row, true);
        lv_obj_add_event_cb(row, res_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)shown);
        lv_obj_set_style_bg_color(row, lv_color_hex(COL_SET_HL_DK), LV_STATE_PRESSED);

        lv_obj_t *nm = lv_label_create(row);
        lv_label_set_text(nm, it.name);
        lv_obj_set_pos(nm, 16, 4);
        lv_obj_set_size(nm, 560, 28);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(nm, FONT_CN22, 0);
        lv_obj_set_style_text_color(nm, lv_color_hex(COL_SET_TEXT), 0);

        lv_obj_t *ty = lv_label_create(row);
        lv_label_set_text(ty, it.type_name);
        lv_obj_set_style_text_font(ty, FONT_CN16, 0);
        lv_obj_set_style_text_color(ty, lv_color_hex(COL_SET_HL), 0);
        lv_obj_align(ty, LV_ALIGN_TOP_RIGHT, -16, 8);

        lv_obj_t *sub = lv_label_create(row);
        lv_label_set_text(sub, "");
        lv_obj_set_pos(sub, 16, 32);
        lv_obj_set_size(sub, 620, 20);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(sub, FONT_CN16, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(COL_SET_DIM), 0);
        s_res_row_sub[shown] = sub;
        s_res_rows[shown] = it;
        shown++;
    }
    s_res_list_count = shown;
    if (shown == 0) {
        lv_obj_t *lab = lv_label_create(s_res_list_box);
        lv_label_set_text(lab, "暂无资源，点击上方“刷新清单”获取");
        lv_obj_set_pos(lab, 12, 12);
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_SET_DIM), 0);
    } else {
        res_update_row_statuses();
    }
    lv_obj_scroll_to_y(s_res_list_box, 0, LV_ANIM_OFF);
}

static void resource_page_refresh(void)
{
    if (!s_res_scr) return;
    wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    bool net_ok = w.on && w.state == WIFI_MGR_STATE_CONNECTED && w.ip[0] != '\0';
    if (s_res_net_lab) {
        char b[96];
        if (!w.on) snprintf(b, sizeof(b), "WiFi：已关闭（请到 设置→WiFi 打开）");
        else if (net_ok) snprintf(b, sizeof(b), "WiFi：已连接 %.32s（%.15s）", w.ssid, w.ip);
        else if (w.state == WIFI_MGR_STATE_CONNECTING) snprintf(b, sizeof(b), "WiFi：正在连接 %.32s…", w.ssid);
        else snprintf(b, sizeof(b), "WiFi：未连接（请到 设置→WiFi 连接）");
        set_label_if_changed(s_res_net_lab, b);
        lv_obj_set_style_text_color(s_res_net_lab,
            lv_color_hex(net_ok ? COL_SET_OK : COL_SET_WARN), 0);
    }
    if (s_res_url_lab) {
        set_label_if_changed(s_res_url_lab, resource_manifest_url());
    }

    bool busy = resource_manifest_is_busy();
    res_status_t rst = resource_manifest_last_status();
    uint32_t serial = resource_manifest_serial();
    if (s_res_status_lab) {
        char b[160];
        uint32_t col = COL_SET_DIM;
        int dc = res_downloadable_count();
        if (busy) {
            snprintf(b, sizeof(b), "正在获取资源清单…");
            col = COL_SET_WARN;
        } else if (rst != RES_OK) {
            snprintf(b, sizeof(b), "%.150s", resource_manifest_last_error());
            col = COL_SET_WARN;
        } else if (dc > 0) {
            snprintf(b, sizeof(b), "资源清单获取成功：共 %d 项 · 版本 %lu",
                     dc, (unsigned long)resource_manifest_version());
            col = COL_SET_OK;
        } else if (resource_manifest_count() > 0) {
            snprintf(b, sizeof(b), "资源清单获取成功：共 0 项可下载资源 · 版本 %lu",
                     (unsigned long)resource_manifest_version());
            col = COL_SET_OK;
        } else {
            snprintf(b, sizeof(b), "尚未获取资源清单，点击“刷新清单”");
        }
        set_label_if_changed(s_res_status_lab, b);
        lv_obj_set_style_text_color(s_res_status_lab, lv_color_hex(col), 0);
    }
    if (s_res_seen_serial != serial || s_res_seen_busy != busy || s_res_seen_status != (int)rst) {
        s_res_seen_serial = serial;
        s_res_seen_busy = busy;
        s_res_seen_status = (int)rst;
        res_rebuild_list();
    }

    res_update_row_statuses();

    download_snapshot_t ds;
    download_mgr_get_snapshot(&ds);
    if (s_res_dl_lab) {
        char b[160];
        uint32_t col = COL_SET_DIM;
        switch (ds.state) {
            case DL_STATE_RUNNING:
                if (ds.progress >= 0) {
                    snprintf(b, sizeof(b), "下载中：%.36s %d%%（%llu/%llu KB）",
                             ds.active_name, ds.progress,
                             (unsigned long long)(ds.received / 1024),
                             (unsigned long long)(ds.total / 1024));
                } else {
                    snprintf(b, sizeof(b), "下载中：%.36s（已接收 %llu KB）",
                             ds.active_name, (unsigned long long)(ds.received / 1024));
                }
                col = COL_SET_WARN;
                break;
            case DL_STATE_VERIFY:
                snprintf(b, sizeof(b), "正在校验：%.36s…", ds.active_name);
                col = COL_SET_WARN;
                break;
            case DL_STATE_DONE:
                if (strstr(ds.message, "跳过")) {
                    snprintf(b, sizeof(b), "重复资源已跳过：%.36s（已下载）", ds.active_name);
                } else {
                    snprintf(b, sizeof(b), "下载完成：%.24s → %.64s", ds.active_name, ds.active_path);
                }
                col = COL_SET_OK;
                break;
            case DL_STATE_FAILED:
                snprintf(b, sizeof(b), "下载失败：%.100s", ds.message);
                col = COL_SET_WARN;
                break;
            case DL_STATE_CANCELLED:
                snprintf(b, sizeof(b), "已取消：%.36s，可点击重试", ds.active_name);
                col = COL_SET_WARN;
                break;
            default:
                snprintf(b, sizeof(b), "点击上方资源行下载音乐/电子书/图片");
                break;
        }
        set_label_if_changed(s_res_dl_lab, b);
        lv_obj_set_style_text_color(s_res_dl_lab, lv_color_hex(col), 0);
    }

    /* W13：下载中显示「取消」按钮 */
    if (s_res_cancel_btn) {
        bool dl_busy = download_mgr_is_busy();
        bool show = (ds.state == DL_STATE_RUNNING || ds.state == DL_STATE_VERIFY) && dl_busy;
        lv_obj_set_hidden(s_res_cancel_btn, !show);
    }

    if (s_res_refresh_btn) {
        lv_obj_t *lab = lv_obj_get_child(s_res_refresh_btn, 0);
        if (lab) set_label_if_changed(lab, busy ? "获取中…" : "刷新清单");
    }
}

static void build_resource_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_res_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, res_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "在线资源");

    /* 顶部：网络状态 + 清单地址 + 刷新按钮（680x66 @60,62） */
    lv_obj_t *net_card = make_light_card(scr, 60, 62, 680, 66);
    s_res_net_lab = lv_label_create(net_card);
    lv_label_set_text(s_res_net_lab, "WiFi：检测中…");
    lv_obj_set_pos(s_res_net_lab, 16, 8);
    lv_obj_set_size(s_res_net_lab, 520, 22);
    lv_label_set_long_mode(s_res_net_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_res_net_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_res_net_lab, lv_color_hex(COL_SET_DIM), 0);

    s_res_url_lab = lv_label_create(net_card);
    lv_label_set_text(s_res_url_lab, resource_manifest_url());
    lv_obj_set_pos(s_res_url_lab, 16, 34);
    lv_obj_set_size(s_res_url_lab, 520, 20);
    lv_label_set_long_mode(s_res_url_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_res_url_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_res_url_lab, lv_color_hex(COL_SET_DIM), 0);

    s_res_refresh_btn = make_card_btn(net_card, "刷新清单",
                                      lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_res_refresh_btn, 112, 34);
    lv_obj_set_pos(s_res_refresh_btn, 680 - 112 - 14, 16);
    lv_obj_set_style_radius(s_res_refresh_btn, 17, 0);
    lv_obj_add_event_cb(s_res_refresh_btn, res_refresh_cb, LV_EVENT_CLICKED, NULL);

    /* 状态行 @62,134 */
    s_res_status_lab = lv_label_create(scr);
    lv_label_set_text(s_res_status_lab, "");
    lv_obj_set_pos(s_res_status_lab, 62, 134);
    lv_obj_set_size(s_res_status_lab, 676, 22);
    lv_label_set_long_mode(s_res_status_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_res_status_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_res_status_lab, lv_color_hex(COL_SET_DIM), 0);

    /* 可滚动资源列表（680x262 @60,160） */
    s_res_list_box = lv_obj_create(scr);
    lv_obj_set_pos(s_res_list_box, 60, 160);
    lv_obj_set_size(s_res_list_box, 680, 262);
    lv_obj_set_style_bg_opa(s_res_list_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_res_list_box, 0, 0);
    lv_obj_set_style_radius(s_res_list_box, 0, 0);
    lv_obj_set_style_pad_all(s_res_list_box, 0, 0);
    lv_obj_set_style_shadow_width(s_res_list_box, 0, 0);
    lv_obj_set_scroll_dir(s_res_list_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_res_list_box, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_elastic(s_res_list_box, true);
    lv_obj_set_scroll_momentum(s_res_list_box, true);
    lv_obj_set_clickable(s_res_list_box, true);
    lv_obj_set_style_bg_color(s_res_list_box, lv_color_hex(COL_SET_HL), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_res_list_box, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_res_list_box, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_res_list_box, 3, LV_PART_SCROLLBAR);

    /* 下载状态行 @62,434；右侧留取消按钮 */
    s_res_dl_lab = lv_label_create(scr);
    lv_label_set_text(s_res_dl_lab, "点击上方资源行下载音乐/电子书/图片");
    lv_obj_set_pos(s_res_dl_lab, 62, 434);
    lv_obj_set_size(s_res_dl_lab, 570, 22);
    lv_label_set_long_mode(s_res_dl_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_res_dl_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_res_dl_lab, lv_color_hex(COL_SET_DIM), 0);

    /* W13：下载中取消按钮（默认隐藏） */
    s_res_cancel_btn = make_card_btn(scr, "取消", lv_color_hex(0xC0392B), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_res_cancel_btn, 96, 30);
    lv_obj_set_pos(s_res_cancel_btn, 644, 430);
    lv_obj_set_style_radius(s_res_cancel_btn, 15, 0);
    lv_obj_add_event_cb(s_res_cancel_btn, res_cancel_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_res_cancel_btn, true);

    resource_page_refresh();
}

static void res_open(void)
{
    if (!s_res_scr) build_resource_screen();
    if (!resource_manifest_is_busy()) {
        resource_manifest_refresh();
    }
    resource_page_refresh();
    lv_screen_load_anim(s_res_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ============================================================
 *  固件管理与升级页（W11 最小 OTA，从在线资源页拆出独立入口）
 *    入口：设置 → 固件管理与升级；首次进入懒创建
 * ============================================================ */
static lv_obj_t *s_fw_ver_lab = NULL;
static lv_obj_t *s_fw_dev_lab = NULL;
static lv_obj_t *s_fw_check_btn = NULL;
static lv_obj_t *s_fw_status_lab = NULL;
static lv_obj_t *s_fw_new_card = NULL;
static lv_obj_t *s_fw_new_title = NULL;
static lv_obj_t *s_fw_new_sub = NULL;
static lv_obj_t *s_fw_upg_btn = NULL;
static lv_obj_t *s_fw_bar = NULL;
static lv_obj_t *s_fw_prog_lab = NULL;
static lv_obj_t *s_fw_note_lab = NULL;
static res_item_t s_fw_item;
static bool s_fw_has_item = false;
static uint32_t s_fw_seen_serial = 0xFFFFFFFFu;

static void set_fw_cb(lv_event_t *e)
{
    (void)e;
    fw_open();
}

static void fw_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_set_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void fw_check_cb(lv_event_t *e)
{
    (void)e;
    if (ota_update_is_busy() || resource_manifest_is_busy()) return;
    resource_manifest_refresh();
    fw_page_refresh();
}

static void fw_upgrade_cb(lv_event_t *e)
{
    (void)e;
    if (!s_fw_has_item || ota_update_is_busy() || download_mgr_is_busy()) return;
    ota_update_start(&s_fw_item);
    fw_page_refresh();
}

static void fw_update_item(void)
{
    s_fw_has_item = false;
    int n = resource_manifest_count();
    for (int i = 0; i < n; i++) {
        res_item_t it;
        if (resource_manifest_get_item(i, &it) && it.type == RES_TYPE_FIRMWARE) {
            s_fw_item = it;
            s_fw_has_item = true;
            break;
        }
    }
}

static void fw_page_refresh(void)
{
    if (!s_fw_scr) return;
    uint32_t serial = resource_manifest_serial();
    if (serial != s_fw_seen_serial) {
        s_fw_seen_serial = serial;
        fw_update_item();
    }

    ota_snapshot_t o;
    ota_update_get_snapshot(&o);
    const char *cur = ota_update_current_version();
    bool checking = resource_manifest_is_busy();
    res_status_t rst = resource_manifest_last_status();
    bool upgrading = ota_update_is_busy() || o.state == OTA_STATE_RUNNING;
    bool failed = (o.state == OTA_STATE_FAILED);
    bool success = (o.state == OTA_STATE_SUCCESS);
    bool has_newer = s_fw_has_item && strcmp(s_fw_item.version, cur) != 0;
    char b[192];

    if (s_fw_ver_lab) {
        snprintf(b, sizeof(b), "当前固件版本：v%s", cur);
        set_label_if_changed(s_fw_ver_lab, b);
    }
    if (s_fw_dev_lab) {
        set_label_if_changed(s_fw_dev_lab, "设备：ESP32-S31-Korvo-1 · 固件包：factory_demo");
    }
    if (s_fw_check_btn) {
        lv_obj_t *lab = lv_obj_get_child(s_fw_check_btn, 0);
        if (lab) set_label_if_changed(lab, checking ? "检查中…" : "检查更新");
        lv_obj_set_hidden(s_fw_check_btn, upgrading || success);
    }

    if (s_fw_status_lab) {
        uint32_t col = COL_SET_DIM;
        if (checking) {
            snprintf(b, sizeof(b), "正在检查更新…");
            col = COL_SET_WARN;
        } else if (rst != RES_OK) {
            snprintf(b, sizeof(b), "检查失败：%.120s", resource_manifest_last_error());
            col = COL_SET_WARN;
        } else if (upgrading) {
            snprintf(b, sizeof(b), "正在升级到 v%.23s… 请勿断电", s_fw_item.version);
            col = COL_SET_WARN;
        } else if (failed) {
            snprintf(b, sizeof(b), "升级失败：%.120s", o.message);
            col = COL_SET_WARN;
        } else if (success) {
            snprintf(b, sizeof(b), "升级完成，正在重启到 v%.23s…", s_fw_item.version);
            col = COL_SET_OK;
        } else if (has_newer) {
            unsigned long kb = (unsigned long)((s_fw_item.size + 1023u) / 1024u);
            snprintf(b, sizeof(b), "发现新固件 v%.23s（%lu KB），可立即升级", s_fw_item.version, kb);
            col = COL_SET_OK;
        } else if (s_fw_has_item) {
            snprintf(b, sizeof(b), "当前已是最新版本 v%.23s", cur);
            col = COL_SET_OK;
        } else if (resource_manifest_count() > 0) {
            snprintf(b, sizeof(b), "当前固件版本 v%.23s（清单中无固件项）", cur);
        } else {
            snprintf(b, sizeof(b), "点击“检查更新”获取最新固件");
        }
        set_label_if_changed(s_fw_status_lab, b);
        lv_obj_set_style_text_color(s_fw_status_lab, lv_color_hex(col), 0);
    }

    bool show_new = s_fw_has_item && (has_newer || upgrading || success || failed);
    if (s_fw_new_card) lv_obj_set_hidden(s_fw_new_card, !show_new);
    if (show_new) {
        if (s_fw_new_title) {
            snprintf(b, sizeof(b), "新固件 v%.23s", s_fw_item.version);
            set_label_if_changed(s_fw_new_title, b);
        }
        if (s_fw_new_sub) {
            if (success) {
                set_label_if_changed(s_fw_new_sub, "升级完成，等待设备重启");
            } else if (upgrading) {
                if (o.progress >= 0) snprintf(b, sizeof(b), "正在升级… %d%%", o.progress);
                else snprintf(b, sizeof(b), "正在升级…");
                set_label_if_changed(s_fw_new_sub, b);
            } else if (failed) {
                snprintf(b, sizeof(b), "升级失败：%.60s", o.message);
                set_label_if_changed(s_fw_new_sub, b);
            } else {
                unsigned long kb = (unsigned long)((s_fw_item.size + 1023u) / 1024u);
                snprintf(b, sizeof(b), "%lu KB · 含最新资源与功能修复", kb);
                set_label_if_changed(s_fw_new_sub, b);
            }
        }
    }
    if (s_fw_upg_btn) {
        lv_obj_set_hidden(s_fw_upg_btn, !has_newer || upgrading || success);
    }

    int prog = o.progress < 0 ? 0 : (o.progress > 100 ? 100 : o.progress);
    if (success) prog = 100;
    bool show_bar = upgrading || success;
    if (s_fw_bar) {
        lv_obj_set_hidden(s_fw_bar, !show_bar);
        if (show_bar) lv_bar_set_value(s_fw_bar, prog, LV_ANIM_OFF);
    }
    if (s_fw_prog_lab) {
        if (show_bar) {
            snprintf(b, sizeof(b), "升级进度：%d%%", prog);
            set_label_if_changed(s_fw_prog_lab, b);
            lv_obj_set_hidden(s_fw_prog_lab, false);
        } else {
            lv_obj_set_hidden(s_fw_prog_lab, true);
        }
    }
    if (s_fw_note_lab) lv_obj_set_hidden(s_fw_note_lab, !show_bar);
}

static void build_firmware_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_fw_scr = scr;
    set_light_theme(scr);
    make_light_back_btn(scr, fw_back_cb);
    add_dark_clock_label(scr, 66, 22);
    make_light_title(scr, "固件管理与升级");

    /* 当前版本卡片（680x112 @60,62）：图标 + 版本 + 设备信息 + 检查更新 */
    lv_obj_t *ver_card = make_light_card(scr, 60, 62, 680, 112);
    make_fw_icon(ver_card, 18, 20, 56);

    s_fw_ver_lab = lv_label_create(ver_card);
    lv_label_set_text(s_fw_ver_lab, "");
    lv_obj_set_pos(s_fw_ver_lab, 90, 22);
    lv_obj_set_size(s_fw_ver_lab, 560, 26);
    lv_label_set_long_mode(s_fw_ver_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_ver_lab, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_fw_ver_lab, lv_color_hex(COL_SET_TEXT), 0);

    s_fw_dev_lab = lv_label_create(ver_card);
    lv_label_set_text(s_fw_dev_lab, "");
    lv_obj_set_pos(s_fw_dev_lab, 90, 54);
    lv_obj_set_size(s_fw_dev_lab, 440, 22);
    lv_label_set_long_mode(s_fw_dev_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_dev_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_fw_dev_lab, lv_color_hex(COL_SET_DIM), 0);

    s_fw_check_btn = make_card_btn(ver_card, "检查更新",
                                   lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_fw_check_btn, 112, 34);
    lv_obj_set_pos(s_fw_check_btn, 680 - 112 - 16, 14);
    lv_obj_set_style_radius(s_fw_check_btn, 17, 0);
    lv_obj_add_event_cb(s_fw_check_btn, fw_check_cb, LV_EVENT_CLICKED, NULL);

    /* 状态行 @62,190 */
    s_fw_status_lab = lv_label_create(scr);
    lv_label_set_text(s_fw_status_lab, "");
    lv_obj_set_pos(s_fw_status_lab, 62, 190);
    lv_obj_set_size(s_fw_status_lab, 676, 22);
    lv_label_set_long_mode(s_fw_status_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_status_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_fw_status_lab, lv_color_hex(COL_SET_DIM), 0);

    /* 新版本卡片（680x96 @60,224）：标题 + 副标题 + 立即升级 */
    s_fw_new_card = make_light_card(scr, 60, 224, 680, 96);

    s_fw_new_title = lv_label_create(s_fw_new_card);
    lv_label_set_text(s_fw_new_title, "");
    lv_obj_set_pos(s_fw_new_title, 20, 16);
    lv_obj_set_size(s_fw_new_title, 420, 30);
    lv_label_set_long_mode(s_fw_new_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_new_title, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_fw_new_title, lv_color_hex(COL_SET_TEXT), 0);

    s_fw_new_sub = lv_label_create(s_fw_new_card);
    lv_label_set_text(s_fw_new_sub, "");
    lv_obj_set_pos(s_fw_new_sub, 20, 52);
    lv_obj_set_size(s_fw_new_sub, 420, 22);
    lv_label_set_long_mode(s_fw_new_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_new_sub, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_fw_new_sub, lv_color_hex(COL_SET_DIM), 0);

    s_fw_upg_btn = make_card_btn(s_fw_new_card, "立即升级",
                                 lv_color_hex(COL_SET_HL), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(s_fw_upg_btn, 136, 40);
    lv_obj_set_pos(s_fw_upg_btn, 680 - 136 - 18, 28);
    lv_obj_set_style_radius(s_fw_upg_btn, 20, 0);
    lv_obj_add_event_cb(s_fw_upg_btn, fw_upgrade_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_fw_upg_btn, true);

    /* 升级进度条（640x10 @80,350）+ 进度文字 + 说明 */
    s_fw_bar = lv_bar_create(scr);
    lv_obj_set_pos(s_fw_bar, 80, 350);
    lv_obj_set_size(s_fw_bar, 640, 10);
    lv_bar_set_range(s_fw_bar, 0, 100);
    lv_bar_set_value(s_fw_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_fw_bar, lv_color_hex(COL_SET_HL_DK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_fw_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s_fw_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_fw_bar, lv_color_hex(COL_SET_HL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_fw_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_fw_bar, 5, LV_PART_INDICATOR);
    lv_obj_set_hidden(s_fw_bar, true);

    s_fw_prog_lab = lv_label_create(scr);
    lv_label_set_text(s_fw_prog_lab, "");
    lv_obj_set_pos(s_fw_prog_lab, 80, 368);
    lv_obj_set_size(s_fw_prog_lab, 640, 22);
    lv_obj_set_style_text_font(s_fw_prog_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_fw_prog_lab, lv_color_hex(COL_SET_HL), 0);
    lv_obj_set_hidden(s_fw_prog_lab, true);

    s_fw_note_lab = lv_label_create(scr);
    lv_label_set_text(s_fw_note_lab, "升级期间请保持供电与 WiFi 连接，完成后设备会自动重启。");
    lv_obj_set_pos(s_fw_note_lab, 80, 396);
    lv_obj_set_size(s_fw_note_lab, 640, 22);
    lv_label_set_long_mode(s_fw_note_lab, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_fw_note_lab, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_fw_note_lab, lv_color_hex(COL_SET_DIM), 0);
    lv_obj_set_hidden(s_fw_note_lab, true);

    fw_page_refresh();
}

static void fw_open(void)
{
    if (!s_fw_scr) build_firmware_screen();
    if (!ota_update_is_busy() && !resource_manifest_is_busy()) {
        resource_manifest_refresh();
    }
    fw_page_refresh();
    lv_screen_load_anim(s_fw_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ============================================================
 *  定时刷新（150ms，增量更新）
 * ============================================================ */
static void ui_refresh(void)
{
    audio_get_snapshot(&s_snap);
    bt_ctrl_get_snapshot(&s_bt_snap);
    wifi_mgr_get_snapshot(&s_wifi_snap);

    /* W13：运行期插卡检测——SD 未挂载且当前在在线资源页时，每 2s 尝试重挂一次；
     * 挂载成功后自动重新拉取清单，避免「先开机后插卡」拿到空配置报 404。 */
    {
        static uint32_t s_sd_probe_tick = 0;
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (s_res_scr && lv_screen_active() == s_res_scr && !sd_store_is_mounted() &&
            now_ms - s_sd_probe_tick > 2000) {
            s_sd_probe_tick = now_ms;
            if (sd_store_mount() == ESP_OK) {
                printf("[RES] SD card hot-mounted, refresh manifest\r\n");
                if (!resource_manifest_is_busy()) resource_manifest_refresh();
            }
        }
    }

    /* 桌面右上角 WiFi 图标：已连接才显示 */
    if (s_home_wifi_ic) {
        bool wifi_conn = s_wifi_snap.on && (s_wifi_snap.state == WIFI_MGR_STATE_CONNECTED);
        if (wifi_conn != s_home_wifi_shown) {
            s_home_wifi_shown = wifi_conn;
            lv_obj_set_hidden(s_home_wifi_ic, !wifi_conn);
        }
    }
    /* 桌面右上角蓝牙图标：已连接耳机才显示（在 WiFi 图标左侧） */
    if (s_home_bt_ic) {
        bool bt_conn = s_bt_snap.connected;
        if (bt_conn != s_home_bt_shown) {
            s_home_bt_shown = bt_conn;
            lv_obj_set_hidden(s_home_bt_ic, !bt_conn);
        }
    }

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
        bt_page_refresh();
    } else if (act == s_wifi_scr) {
        wifi_page_refresh();
    } else if (act == s_res_scr) {
        resource_page_refresh();
    } else if (act == s_fw_scr) {
        fw_page_refresh();
    } else if (act == s_om_scr || act == s_om_det_scr || act == s_om_artist_scr || act == s_om_play_scr ||
               (s_om_lyric_scr && act == s_om_lyric_scr) ||
               (s_om_sres_scr && act == s_om_sres_scr)) {
        online_music_page_refresh();
    } else if (act == s_reader_scr) {
        book_tick();
    } else if (act == s_player_scr) {
        player_refresh();
    } else if (s_local_lyric_scr && act == s_local_lyric_scr) {
        local_lyrics_refresh();
    }

    /* 唱片只在播放页且正在播放时旋转/落针，切页或暂停自动停 */
    bool spin = (act == s_player_scr) && (s_snap.state == AUDIO_STATE_PLAYING);
    vinyl_apply(spin);
}

static void ui_timer_cb(lv_timer_t *t)
{
    (void)t;
    uint32_t t0 = lv_tick_get();
    ui_refresh();
    uint32_t dt = lv_tick_elaps(t0);
    if (dt >= 60) printf("[ui] slow tick %lums\r\n", (unsigned long)dt);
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
    audio_get_snapshot(&s_ui_tmp);
    if (s_ui_tmp.track_count <= 0) {
        return;
    }
    if (s_ui_tmp.current >= 0 && s_ui_tmp.chapter_count > 1) {
        audio_send_cmd(dir < 0 ? AUDIO_CMD_CH_PREV : AUDIO_CMD_CH_NEXT);
        return;
    }
    int idx = (s_ui_tmp.current < 0) ? 0 : s_ui_tmp.current + dir;
    if (idx < 0) {
        idx = s_ui_tmp.track_count - 1;
    } else if (idx >= s_ui_tmp.track_count) {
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
    audio_get_snapshot(&s_ui_tmp);
    if (s_ui_tmp.dur_sec <= 0 || s_ui_tmp.current < 0) {
        return;
    }
    int32_t val = lv_slider_get_value(s_progress);
    int target = (int)((int64_t)val * s_ui_tmp.dur_sec / 1000);
    int delta = target - s_ui_tmp.pos_sec;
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
    if (s_home_toast) lv_obj_set_hidden(s_home_toast, true);
    if (s_om_toast) lv_obj_set_hidden(s_om_toast, true);
    if (s_om_det_toast) lv_obj_set_hidden(s_om_det_toast, true);
    if (s_om_artist_toast) lv_obj_set_hidden(s_om_artist_toast, true);
    if (s_om_play_toast) lv_obj_set_hidden(s_om_play_toast, true);
    lv_timer_pause(t);
}

__attribute__((unused)) static void toast_show(const char *msg)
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
static void album_list_open(void);
static void home_album_cb(lv_event_t *e)
{
    (void)e;
    /* 进入相册先显示目录页，选图后再进浏览页 */
    album_list_open();
}

static void home_settings_cb(lv_event_t *e)
{
    (void)e;
    settings_open();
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
        lv_obj_set_pos(s_home_gif, 14, 10);
        lv_gif_pause(s_home_gif);
        s_gif_running = false;
    }

    /* 右上角 WiFi 状态图标：仅当 WiFi 已连接时显示 */
    s_home_wifi_ic = lv_label_create(scr);
    lv_label_set_text(s_home_wifi_ic, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(s_home_wifi_ic, FONT_ICON, 0);
    lv_obj_set_style_text_color(s_home_wifi_ic, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_outline_stroke_width(s_home_wifi_ic, 2, 0);
    lv_obj_set_style_text_outline_stroke_color(s_home_wifi_ic, lv_color_hex(0x0A1A2E), 0);
    lv_obj_set_style_text_outline_stroke_opa(s_home_wifi_ic, LV_OPA_70, 0);
    lv_obj_set_style_transform_scale(s_home_wifi_ic, 256, 0);
    lv_obj_align(s_home_wifi_ic, LV_ALIGN_TOP_RIGHT, -20, 24);
    lv_obj_set_hidden(s_home_wifi_ic, true);
    s_home_wifi_shown = false;

    /* 右上角蓝牙状态图标：仅当已连接耳机时显示（在 WiFi 图标左侧） */
    s_home_bt_ic = lv_label_create(scr);
    lv_label_set_text(s_home_bt_ic, LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_font(s_home_bt_ic, FONT_ICON, 0);
    lv_obj_set_style_text_color(s_home_bt_ic, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_outline_stroke_width(s_home_bt_ic, 2, 0);
    lv_obj_set_style_text_outline_stroke_color(s_home_bt_ic, lv_color_hex(0x0A1A2E), 0);
    lv_obj_set_style_text_outline_stroke_opa(s_home_bt_ic, LV_OPA_70, 0);
    lv_obj_set_style_transform_scale(s_home_bt_ic, 256, 0);
    lv_obj_align(s_home_bt_ic, LV_ALIGN_TOP_RIGHT, -48, 24);
    lv_obj_set_hidden(s_home_bt_ic, true);
    s_home_bt_shown = false;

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

    /* 桌面图标：音乐 / 电子书 / 相册 / 设置 / 网易云音乐（第一行五列） */
    lv_obj_t *ic_music = make_desktop_icon(s_home_layer, home_cell_x(0), home_cell_y(0),
                                           ui_asset_icon_music(), "音乐");
    lv_obj_t *ic_ebook = make_desktop_icon(s_home_layer, home_cell_x(1), home_cell_y(0),
                                           ui_asset_icon_ebook(), "电子书");
    lv_obj_t *ic_album = make_desktop_icon(s_home_layer, home_cell_x(2), home_cell_y(0),
                                           ui_asset_icon_album(), "相册");
    lv_obj_t *ic_settings = make_desktop_icon(s_home_layer, home_cell_x(3), home_cell_y(0),
                                              ui_asset_icon_settings(), "设置");
    lv_obj_t *ic_netease = make_desktop_icon(s_home_layer, home_cell_x(4), home_cell_y(0),
                                             &s_icon_netease_dsc, "网易云音乐");

    lv_obj_add_event_cb(ic_music, home_music_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_ebook, home_ebook_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_album, home_album_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_settings, home_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(ic_netease, om_open_cb, LV_EVENT_CLICKED, NULL);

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

    /* 歌词区点击打开全屏歌词页 */
    lv_obj_t *ly_hit = lv_obj_create(scr);
    lv_obj_set_pos(ly_hit, 330, 128);
    lv_obj_set_size(ly_hit, 412, 232);
    lv_obj_set_style_bg_opa(ly_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ly_hit, 0, 0);
    lv_obj_set_style_shadow_width(ly_hit, 0, 0);
    lv_obj_set_style_pad_all(ly_hit, 0, 0);
    lv_obj_set_style_radius(ly_hit, 0, 0);
    lv_obj_set_scroll_dir(ly_hit, LV_DIR_NONE);
    lv_obj_set_clickable(ly_hit, true);
    lv_obj_add_event_cb(ly_hit, local_lyrics_click_cb, LV_EVENT_CLICKED, NULL);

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
    lv_obj_set_size(tl, 260, 32);
    lv_obj_set_pos(tl, 270, 20);
    lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(tl, FONT_CN22, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(COL_TEXT), 0);
    s_list_title = tl;

    /* 右上角「网易云音乐」入口 */
    lv_obj_t *om_btn = make_card_btn(scr, "网易云音乐", lv_color_hex(0xD91B26), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(om_btn, 132, 38);
    lv_obj_set_pos(om_btn, 650, 14);
    lv_obj_set_style_radius(om_btn, 19, 0);
    lv_obj_add_event_cb(om_btn, om_open_cb, LV_EVENT_CLICKED, NULL);

    s_list_card = lv_obj_create(scr);
    lv_obj_set_pos(s_list_card, 60, TRACK_VIEW_Y);
    lv_obj_set_size(s_list_card, 680, TRACK_VIEW_H);
    style_card(s_list_card, COL_LIST_CARD, COL_CARD_BD);
    lv_obj_set_style_bg_color(s_list_card, lv_color_hex(COL_LIST_CARD), 0);
    lv_obj_set_style_bg_opa(s_list_card, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_list_card, 0, 0);
    lv_obj_set_style_radius(s_list_card, 14, 0);
    lv_obj_set_scroll_dir(s_list_card, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list_card, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_elastic(s_list_card, false);
    lv_obj_set_scroll_momentum(s_list_card, true);
    lv_obj_set_clickable(s_list_card, true);
    lv_obj_set_style_bg_color(s_list_card, lv_color_hex(COL_HL), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_list_card, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_list_card, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_list_card, 3, LV_PART_SCROLLBAR);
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
 *  相册页（W10：移植自模拟器 ui_test2.c 的整屏照片浏览器）
 *    深色整屏 + N 张照片横向轨道跟手滑动（首末页阻尼、松手吸附翻页）
 *    底部文件名 / 原图尺寸·大小 / 页码 / 指示点；上下黑渐变蒙层保证白字可读
 *    数据改为真实 SD 卡 photos 目录下的 jpg/jpeg（sd_store_scan_photos），
 *    解码交给 photo_cache（esp_new_jpeg 缩到 ≤800×480 + 3 槽 PSRAM LRU）
 *    缺文件/坏图/过大/内存不足给明确错误页；无照片/无卡显示空态提示
 * ============================================================ */

static void album_alloc(void);
static void album_list_refresh(void);
static void build_album_list_screen(void);
static void album_thumb_apply(void);
static void album_thumb_schedule(void);

/* 把槽里已解码好的图像挂到第 idx 页 */
static void album_attach_page(int idx, photo_slot_t *slot)
{
    if (idx < 0 || idx >= s_album_num) return;
    album_page_t *pg = &s_album_pages[idx];
    if (!pg->img || !slot || !slot->buf) return;

    lv_image_set_src(pg->img, &slot->dsc);
    lv_obj_set_size(pg->img, (int32_t)slot->w, (int32_t)slot->h);
    lv_obj_set_pos(pg->img, (UI_W - (int32_t)slot->w) / 2, (UI_H - (int32_t)slot->h) / 2);
    lv_obj_set_hidden(pg->img, false);
    lv_obj_set_hidden(pg->msg, true);
    pg->state = ALBUM_PAGE_READY;
    pg->src_w = slot->src_w;
    pg->src_h = slot->src_h;
}

/* 页面不再引用槽缓冲：隐藏图像并回到“正在加载…” */
static void album_detach_page(int idx)
{
    if (idx < 0 || idx >= s_album_num) return;
    album_page_t *pg = &s_album_pages[idx];
    if (!pg->img) return;
    lv_obj_set_hidden(pg->img, true);
    lv_label_set_text(pg->msg, "正在加载…");
    lv_obj_set_hidden(pg->msg, false);
    pg->state = ALBUM_PAGE_IDLE;
    pg->src_w = 0;
    pg->src_h = 0;
}

/* 明确错误页（已删/损坏/过大/内存不足） */
static void album_set_page_error(int idx, photo_status_t st)
{
    if (idx < 0 || idx >= s_album_num) return;
    album_page_t *pg = &s_album_pages[idx];
    const char *text = "图片已损坏，无法显示";
    switch (st) {
        case PHOTO_ERR_MISSING:   text = "图片已删除"; break;
        case PHOTO_ERR_TOO_LARGE: text = "图片过大，无法显示"; break;
        case PHOTO_ERR_NOMEM:     text = "内存不足，无法显示"; break;
        case PHOTO_ERR_CORRUPT:
        default:                  text = "图片已损坏，无法显示"; break;
    }
    lv_obj_set_hidden(pg->img, true);
    lv_label_set_text(pg->msg, text);
    lv_obj_set_hidden(pg->msg, false);
    pg->state = ALBUM_PAGE_ERROR;
    pg->src_w = 0;
    pg->src_h = 0;
}

/* 某张照片的槽作废（不触碰页面控件状态） */
static void album_forget_slot(int idx)
{
    for (int i = 0; i < PHOTO_SLOTS; i++) {
        photo_slot_t *sl = photo_cache_get(i);
        if (sl && sl->photo == idx) {
            sl->photo = -1;
            sl->path[0] = '\0';
        }
    }
}

/* 刷新底部信息：标题/副标题/页码/指示点；0 张时全部隐藏 */
static void album_update_ui(void)
{
    if (s_album_num <= 0) {
        if (s_album_title) lv_obj_set_hidden(s_album_title, true);
        if (s_album_sub) lv_obj_set_hidden(s_album_sub, true);
        if (s_album_counter) lv_obj_set_hidden(s_album_counter, true);
        if (s_album_dots_box) lv_obj_set_hidden(s_album_dots_box, true);
        return;
    }
    if (s_album_title) lv_obj_set_hidden(s_album_title, false);
    if (s_album_sub) lv_obj_set_hidden(s_album_sub, false);
    if (s_album_counter) lv_obj_set_hidden(s_album_counter, false);
    if (s_album_dots_box) lv_obj_set_hidden(s_album_dots_box, false);

    if (s_album_idx < 0) s_album_idx = 0;
    if (s_album_idx > s_album_num - 1) s_album_idx = s_album_num - 1;

    const album_page_t *pg = &s_album_pages[s_album_idx];
    const sd_file_t *f = &s_album_files[s_album_idx];

    /* 标题：文件名（去掉扩展名） */
    char title[SD_STORE_NAME_LEN];
    snprintf(title, sizeof(title), "%s", f->name);
    char *dot = strrchr(title, '.');
    if (dot && dot != title) *dot = '\0';
    lv_label_set_text(s_album_title, title);

    /* 副标题：原图宽高 · 文件大小（尺寸在解码完成前未知，先只显示大小） */
    char b[48];
    unsigned long kb = (unsigned long)((f->size + 1023u) / 1024u);
    if (pg->src_w > 0 && pg->src_h > 0) {
        snprintf(b, sizeof(b), "%lu×%lu · %lu KB",
                 (unsigned long)pg->src_w, (unsigned long)pg->src_h, kb);
    } else if (kb > 0) {
        snprintf(b, sizeof(b), "%lu KB", kb);
    } else {
        b[0] = '\0';
    }
    lv_label_set_text(s_album_sub, b);

    snprintf(b, sizeof(b), "%d / %d", s_album_idx + 1, s_album_num);
    lv_label_set_text(s_album_counter, b);

    for (int i = 0; i < s_album_dot_cnt; i++) {
        if (!s_album_dots[i]) continue;
        lv_obj_set_style_bg_opa(s_album_dots[i], (i == s_album_idx) ? LV_OPA_90 : LV_OPA_40, 0);
    }
}

/* ---------- 后台解码任务（解码 + SD 读取全部在工作任务里做，LVGL 任务只挂图/翻页） ---------- */

/* 真正做解码：只碰 photo_cache 槽，不碰任何 LVGL 对象/页面状态 */
static void album_decode_core(int photo, const char *path, const char *name,
                              uint32_t gen, album_result_t *out)
{
    memset(out, 0, sizeof(*out));
    out->gen = gen;
    out->photo = photo;
    out->status = PHOTO_ERR_NOMEM;
    out->slot = NULL;
    out->evicted = -1;
    snprintf(out->name, sizeof(out->name), "%s", name ? name : "");

    /* LRU 保护：目标页、当前展示页、当前页另一侧邻居（3 槽正好覆盖当前±1） */
    int view = s_album_view_idx;
    int protect[3];
    protect[0] = photo;
    protect[1] = view;
    protect[2] = (photo == view + 1) ? (view - 1) : (view + 1);

    photo_slot_t *slot = NULL;
    int evicted = -1;
    int64_t t0 = esp_timer_get_time();
    photo_status_t st = photo_cache_load(photo, path, protect, 3, &slot, &evicted);
    out->dt_ms = (int)((esp_timer_get_time() - t0) / 1000);
    out->status = (int)st;
    out->evicted = evicted;
    if (st == PHOTO_OK && slot) {
        out->slot  = slot;
        out->src_w = slot->src_w;
        out->src_h = slot->src_h;
        out->w     = slot->w;
        out->h     = slot->h;
    } else {
        out->slot = NULL;
    }
}

static void album_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        album_job_t job;
        bool got = false;
        taskENTER_CRITICAL(&s_album_mux);
        if (s_album_job.has) {
            job = s_album_job;
            s_album_job.has = false;
            got = true;
        }
        taskEXIT_CRITICAL(&s_album_mux);
        if (!got) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (job.thumb) {
            taskENTER_CRITICAL(&s_album_mux);
            s_album_worker_busy = true;
            taskEXIT_CRITICAL(&s_album_mux);
            uint8_t *dst = (s_album_thumbs && job.photo >= 0 && job.photo < ALBUM_MAX_PHOTOS)
                               ? s_album_thumbs + (size_t)job.photo * ALBUM_THUMB_BYTES
                               : NULL;
            photo_status_t st = dst ? photo_cache_make_thumb(job.path, (uint16_t *)dst,
                                                             ALBUM_THUMB_W, ALBUM_THUMB_H)
                                    : PHOTO_ERR_NOMEM;
            taskENTER_CRITICAL(&s_album_mux);
            s_album_worker_busy = false;
            taskEXIT_CRITICAL(&s_album_mux);
            if (s_album_thumb_state && job.photo >= 0 && job.photo < ALBUM_MAX_PHOTOS) {
                s_album_thumb_state[job.photo] = (st == PHOTO_OK) ? ALBUM_THUMB_READY : ALBUM_THUMB_FAIL;
            }
            continue;
        }
        if (job.gen != s_album_gen) continue;

        /* 预取还没开始解码就被新的当前页请求挤掉：丢弃；同时再核一次代号 */
        bool drop = false;
        taskENTER_CRITICAL(&s_album_mux);
        if (job.prio == 0 && s_album_job.has) drop = true;
        else if (job.gen != s_album_gen) drop = true;
        else s_album_worker_busy = true;
        taskEXIT_CRITICAL(&s_album_mux);
        if (drop) continue;

        album_result_t res;
        album_decode_core(job.photo, job.path, job.name, job.gen, &res);

        taskENTER_CRITICAL(&s_album_mux);
        s_album_worker_busy = false;
        s_album_result = res;
        s_album_result.pending = true;
        taskEXIT_CRITICAL(&s_album_mux);

        /* 等 LVGL 任务把结果挂到页面上（槽缓冲在消费前不会被下一次解码覆盖） */
        if (s_album_ack) xSemaphoreTake(s_album_ack, portMAX_DELAY);
    }
}

/* 应用一条解码结果（LVGL 任务内调用）：先解除被淘汰旧页，再挂新图/错误页 */
static void album_apply_one(const album_result_t *res)
{
    if (res->gen != s_album_gen) return;

    if (res->evicted >= 0 && res->evicted < s_album_num) {
        if (s_album_pages[res->evicted].state == ALBUM_PAGE_READY) {
            album_detach_page(res->evicted);
        }
    }
    if (res->photo < 0 || res->photo >= s_album_num) return;
    album_page_t *pg = &s_album_pages[res->photo];

    if (res->status == PHOTO_OK && res->slot) {
        if (pg->state != ALBUM_PAGE_READY) {
            album_attach_page(res->photo, res->slot);
            printf("[ALBUM] decode %d/%d ok %lux%lu -> %lux%lu %dms (%s)\r\n",
                   res->photo + 1, s_album_num,
                   (unsigned long)res->src_w, (unsigned long)res->src_h,
                   (unsigned long)res->w, (unsigned long)res->h, res->dt_ms,
                   res->name);
        }
    } else if (pg->state == ALBUM_PAGE_IDLE) {
        album_set_page_error(res->photo, (photo_status_t)res->status);
        printf("[ALBUM] decode %d/%d FAIL st=%d %dms (%s)\r\n",
               res->photo + 1, s_album_num, res->status, res->dt_ms, res->name);
    }
    if (res->photo == s_album_idx) album_update_ui();
}

/* 取出并应用后台解码结果；应用完才放行解码任务写下一张 */
static void album_apply_result(void)
{
    album_result_t res;
    bool got = false;
    taskENTER_CRITICAL(&s_album_mux);
    if (s_album_result.pending) {
        res = s_album_result;
        s_album_result.pending = false;
        got = true;
    }
    taskEXIT_CRITICAL(&s_album_mux);
    if (!got) return;

    if (res.photo == s_album_inflight_photo) s_album_inflight_photo = -1;
    album_apply_one(&res);
    if (s_album_ack) xSemaphoreGive(s_album_ack);
}

/* 请求解码某页：prio=1 当前页（覆盖排队中的预取），prio=0 后台预取（一次只排一张） */
static void album_request(int idx, int prio)
{
    if (idx < 0 || idx >= s_album_num || !s_album_files || !s_album_pages) return;
    if (s_album_pages[idx].state != ALBUM_PAGE_IDLE) return;
    if (!photo_cache_init()) {
        album_set_page_error(idx, PHOTO_ERR_NOMEM);
        if (idx == s_album_idx) album_update_ui();
        printf("[ALBUM] decode %d/%d FAIL: no psram\r\n", idx + 1, s_album_num);
        return;
    }
    if (!s_album_task) {
        /* 解码任务创建失败才退回同步解码（保持功能可用） */
        album_result_t r;
        album_decode_core(idx, s_album_files[idx].path, s_album_files[idx].name,
                          s_album_gen, &r);
        album_apply_one(&r);
        return;
    }
    if (idx == s_album_inflight_photo) return;
    if (prio == 0 && s_album_inflight_photo >= 0) return;

    album_job_t job;
    memset(&job, 0, sizeof(job));
    job.has = true;
    job.prio = prio;
    job.gen = s_album_gen;
    job.photo = idx;
    snprintf(job.path, sizeof(job.path), "%s", s_album_files[idx].path);
    snprintf(job.name, sizeof(job.name), "%s", s_album_files[idx].name);

    bool post = false;
    taskENTER_CRITICAL(&s_album_mux);
    if (prio > 0 || !s_album_job.has || s_album_job.gen != s_album_gen) {
        s_album_job = job;
        s_album_inflight_photo = idx;
        post = true;
    }
    taskEXIT_CRITICAL(&s_album_mux);
    if (post) xTaskNotifyGive(s_album_task);
}

/* 空闲时安排解码：当前页优先，其次下一张，再上一张（后台进行，不阻塞 UI） */
static void album_schedule(void)
{
    if (s_album_num <= 0 || s_album_inflight_photo >= 0) return;
    if (s_album_pages[s_album_idx].state == ALBUM_PAGE_IDLE) {
        album_request(s_album_idx, 1);
        return;
    }
    int cand[2] = { s_album_idx + 1, s_album_idx - 1 };
    for (int k = 0; k < 2; k++) {
        int i = cand[k];
        if (i < 0 || i >= s_album_num) continue;
        if (s_album_pages[i].state == ALBUM_PAGE_IDLE) {
            album_request(i, 0);
            return;
        }
    }
}

/* 30ms 定时器：相册浏览页应用解码结果并预取；目录页推进缩略图生成/回填 */
static void album_bg_tick_cb(lv_timer_t *t)
{
    (void)t;
    lv_obj_t *act = lv_screen_active();
    if (act == s_album_scr) {
        album_apply_result();
        album_schedule();
    } else if (act == s_album_list_scr) {
        album_apply_result();   /* 浏览页残留结果也要消费掉，放行解码任务 */
        album_thumb_apply();
        album_thumb_schedule();
    }
}

static void album_snap_anim_done_cb(lv_anim_t *a)
{
    (void)a;
    s_album_anim = 0;
}

/* 再次选中某页时核对文件：已删则翻成明确错误；错误页重置以便重试 */
static void album_validate_page(int idx)
{
    if (idx < 0 || idx >= s_album_num) return;
    album_page_t *pg = &s_album_pages[idx];
    if (pg->state == ALBUM_PAGE_ERROR) {
        album_detach_page(idx);
        album_forget_slot(idx);
    } else if (pg->state == ALBUM_PAGE_READY) {
        if (!photo_cache_file_exists(s_album_files[idx].path)) {
            album_detach_page(idx);
            album_forget_slot(idx);
            album_set_page_error(idx, PHOTO_ERR_MISSING);
            printf("[ALBUM] %d/%d missing: %s\r\n",
                   idx + 1, s_album_num, s_album_files[idx].name);
        }
    }
}

/* 吸附到第 idx 张：无动画直接到位，有动画 240ms ease_out（照模拟器） */
static void album_snap_to(int idx, int from_x, int anim)
{
    if (!s_album_track || s_album_num <= 0) return;
    if (idx < 0) idx = 0;
    if (idx > s_album_num - 1) idx = s_album_num - 1;
    s_album_idx = idx;
    s_album_view_idx = idx;
    album_validate_page(idx);
    album_request(idx, 1);
    album_update_ui();

    int to = -idx * UI_W;
    lv_anim_delete(s_album_track, (lv_anim_exec_xcb_t)lv_obj_set_x);
    s_album_anim = 0;
    if (!anim || from_x == to) {
        lv_obj_set_x(s_album_track, to);
        return;
    }
    lv_obj_set_x(s_album_track, from_x);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_album_track);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_x);
    lv_anim_set_values(&a, from_x, to);
    lv_anim_set_duration(&a, 240);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, album_snap_anim_done_cb);
    lv_anim_start(&a);
    s_album_anim = 1;
}

/* 离开相册浏览页时释放 27 张页控件，回收内部 RAM 供运行时开启 WiFi 等使用 */
static void album_browser_release(void)
{
    if (!s_album_track) return;
    lv_anim_delete(s_album_track, (lv_anim_exec_xcb_t)lv_obj_set_x);
    s_album_anim = 0;
    s_album_dragging = 0;
    bool had_result = false;
    taskENTER_CRITICAL(&s_album_mux);
    s_album_gen++;
    s_album_job.has = false;
    s_album_inflight_photo = -1;
    if (s_album_result.pending) {
        s_album_result.pending = false;
        had_result = true;
    }
    taskEXIT_CRITICAL(&s_album_mux);
    if (had_result && s_album_ack) xSemaphoreGive(s_album_ack);
    lv_obj_clean(s_album_track);
    lv_obj_clean(s_album_dots_box);
    if (s_album_pages) memset(s_album_pages, 0, sizeof(album_page_t) * ALBUM_MAX_PHOTOS);
    memset(s_album_dots, 0, sizeof(s_album_dots));
    s_album_dot_cnt = 0;
    s_album_idx = 0;
    s_album_view_idx = 0;
}

/* 浏览页左上角箭头 → 返回相册目录页重新选图 */
static void album_back_cb(lv_event_t *e)
{
    (void)e;
    album_browser_release();
    if (!s_album_list_scr) build_album_list_screen();
    album_list_refresh();
    lv_screen_load_anim(s_album_list_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

/* 照片上左右拖动：跟手平移，松手按位移吸附上一张/下一张（照模拟器手势） */
static void album_press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev || !s_album_track || s_album_num <= 0) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    if (code == LV_EVENT_PRESSED) {
        lv_anim_delete(s_album_track, (lv_anim_exec_xcb_t)lv_obj_set_x);
        s_album_anim = 0;
        s_album_dragging = 1;
        s_album_press_pt = p;
        s_album_base_x = lv_obj_get_x(s_album_track);
    } else if (code == LV_EVENT_PRESSING) {
        if (!s_album_dragging) return;
        int dx = p.x - s_album_press_pt.x;
        int dy = p.y - s_album_press_pt.y;
        int adx = (dx < 0) ? -dx : dx;
        int ady = (dy < 0) ? -dy : dy;
        if (ady > adx && ady > 24) return;   /* 竖向滑动不跟手 */
        int want = s_album_base_x + dx;
        int min_x = -(s_album_num - 1) * UI_W;
        if (want > 0) want = want / 3;                              /* 首页继续右滑：阻尼 */
        if (want < min_x) want = min_x + (want - min_x) / 3;        /* 末页继续左滑：阻尼 */
        lv_obj_set_x(s_album_track, want);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (!s_album_dragging) return;
        s_album_dragging = 0;
        int cur  = lv_obj_get_x(s_album_track);
        int base = -s_album_idx * UI_W;
        int delta = cur - base;
        int target = s_album_idx;
        if (delta <= -ALBUM_SWIPE_MIN) target = s_album_idx + 1;        /* 左滑 → 下一张 */
        else if (delta >= ALBUM_SWIPE_MIN) target = s_album_idx - 1;    /* 右滑 → 上一张 */
        album_snap_to(target, cur, 1);
    }
}

/* 进入相册前/重新进入时重建：重新扫 SD、建页、恢复上次已解码槽 */
static void album_rebuild(void)
{
    if (!s_album_track) return;
    lv_anim_delete(s_album_track, (lv_anim_exec_xcb_t)lv_obj_set_x);
    s_album_anim = 0;
    s_album_dragging = 0;

    /* 代号+1：丢弃排队/在途的旧请求与结果；解码任务正忙时本轮不做槽恢复（避免并发读槽） */
    bool had_result = false;
    bool worker_busy = false;
    taskENTER_CRITICAL(&s_album_mux);
    s_album_gen++;
    s_album_job.has = false;
    s_album_inflight_photo = -1;
    if (s_album_result.pending) {
        s_album_result.pending = false;
        had_result = true;
    }
    worker_busy = s_album_worker_busy;
    taskEXIT_CRITICAL(&s_album_mux);
    if (had_result && s_album_ack) xSemaphoreGive(s_album_ack);

    lv_obj_clean(s_album_track);
    lv_obj_clean(s_album_dots_box);
    if (s_album_pages) memset(s_album_pages, 0, sizeof(album_page_t) * ALBUM_MAX_PHOTOS);
    memset(s_album_dots, 0, sizeof(s_album_dots));
    s_album_dot_cnt = 0;
    s_album_num = 0;

    album_alloc();
    bool mounted = sd_store_is_mounted();
    bool alloc_ok = (s_album_files != NULL && s_album_pages != NULL);
    if (mounted && alloc_ok) {
        s_album_num = sd_store_scan_photos(s_album_files, ALBUM_MAX_PHOTOS);
    }
    printf("[ALBUM] scan: mounted=%d alloc=%d photos=%d\r\n",
           mounted ? 1 : 0, alloc_ok ? 1 : 0, s_album_num);

    if (s_album_num <= 0) {
        lv_obj_set_hidden(s_album_track, true);
        if (mounted && !alloc_ok) {
            lv_label_set_text(s_album_empty_main, "内存不足，无法显示");
            lv_label_set_text(s_album_empty_sub, "请重启后再试");
        } else {
            lv_label_set_text(s_album_empty_main, mounted ? "暂无图片" : "存储卡未就绪");
            lv_label_set_text(s_album_empty_sub, mounted ? "请将 JPEG 图片放入 SD 卡的 photos 目录"
                                                         : "请检查存储卡后重新进入相册");
        }
        lv_obj_set_hidden(s_album_empty, false);
        album_update_ui();
        return;
    }

    lv_obj_set_hidden(s_album_empty, true);
    lv_obj_set_hidden(s_album_track, false);
    lv_obj_set_size(s_album_track, UI_W * s_album_num, UI_H);

    if (s_album_idx > s_album_num - 1) s_album_idx = s_album_num - 1;
    if (s_album_idx < 0) s_album_idx = 0;

    /* 每张一个 800×480 容器（图像 + 状态/错误占位），横向排开 */
    for (int i = 0; i < s_album_num; i++) {
        lv_obj_t *page = lv_obj_create(s_album_track);
        lv_obj_set_pos(page, i * UI_W, 0);
        lv_obj_set_size(page, UI_W, UI_H);
        lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(page, 0, 0);
        lv_obj_set_style_radius(page, 0, 0);
        lv_obj_set_style_pad_all(page, 0, 0);
        lv_obj_set_style_shadow_width(page, 0, 0);
        lv_obj_set_scroll_dir(page, LV_DIR_NONE);
        lv_obj_set_clickable(page, false);

        lv_obj_t *img = lv_image_create(page);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_set_size(img, 1, 1);
        lv_obj_set_hidden(img, true);
        lv_obj_set_clickable(img, false);

        lv_obj_t *msg = lv_label_create(page);
        lv_label_set_text(msg, "正在加载…");
        lv_obj_set_style_text_font(msg, FONT_CN22, 0);
        lv_obj_set_style_text_color(msg, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(msg, LV_OPA_70, 0);
        lv_obj_center(msg);

        s_album_pages[i].page = page;
        s_album_pages[i].img = img;
        s_album_pages[i].msg = msg;
        s_album_pages[i].state = ALBUM_PAGE_IDLE;
    }

    /* 上次解码进 PSRAM 槽的照片：文件没变就直接挂回页面，免重复解码 */
    if (!worker_busy && photo_cache_init()) {
        for (int i = 0; i < PHOTO_SLOTS; i++) {
            photo_slot_t *sl = photo_cache_get(i);
            if (!sl || !sl->buf) continue;
            int p = sl->photo;
            if (p >= 0 && p < s_album_num &&
                strcmp(sl->path, s_album_files[p].path) == 0 &&
                s_album_pages[p].state == ALBUM_PAGE_IDLE) {
                album_attach_page(p, sl);
            } else if (p >= 0) {
                sl->photo = -1;
                sl->path[0] = '\0';
            }
        }
    }

    /* 指示点：跨页/多图时缩小点径与间距，整组居中（照片少时同模拟器 8px、gap10） */
    int dot = 8, gap = 10;
    if (s_album_num > 12) { dot = 6; gap = 8; }
    if (s_album_num > 20) { dot = 5; gap = 6; }
    int total = s_album_num * dot + (s_album_num - 1) * gap;
    int x0 = (UI_W - total) / 2;
    int y0 = (8 - dot) / 2;
    for (int i = 0; i < s_album_num; i++) {
        lv_obj_t *d = lv_obj_create(s_album_dots_box);
        lv_obj_set_pos(d, x0 + i * (dot + gap), y0);
        lv_obj_set_size(d, dot, dot);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_40, 0);
        lv_obj_set_style_border_width(d, 0, 0);
        lv_obj_set_style_shadow_width(d, 0, 0);
        lv_obj_set_style_pad_all(d, 0, 0);
        lv_obj_set_scroll_dir(d, LV_DIR_NONE);
        lv_obj_set_clickable(d, false);
        s_album_dots[i] = d;
    }
    s_album_dot_cnt = s_album_num;

    /* 副标题宽度按指示点起点收窄，长文案省略号，不压住指示点 */
    int sub_w = x0 - 33 - 8;
    if (sub_w < 80) sub_w = 80;
    lv_obj_set_width(s_album_sub, sub_w);

    lv_obj_set_x(s_album_track, -s_album_idx * UI_W);
    s_album_view_idx = s_album_idx;
    album_update_ui();
    album_request(s_album_idx, 1);
}

static void build_album_screen(void);

static void album_alloc(void)
{
    if (!s_album_files) {
        s_album_files = heap_caps_calloc(1, sizeof(sd_file_t) * ALBUM_MAX_PHOTOS,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_album_pages) {
        s_album_pages = heap_caps_calloc(1, sizeof(album_page_t) * ALBUM_MAX_PHOTOS,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_album_thumbs) {
        s_album_thumbs = heap_caps_aligned_alloc(64, (size_t)ALBUM_MAX_PHOTOS * ALBUM_THUMB_BYTES,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_album_thumbs) memset(s_album_thumbs, 0, (size_t)ALBUM_MAX_PHOTOS * ALBUM_THUMB_BYTES);
    }
    if (!s_album_thumb_dsc) {
        s_album_thumb_dsc = heap_caps_calloc(ALBUM_MAX_PHOTOS, sizeof(lv_image_dsc_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_album_thumb_path) {
        s_album_thumb_path = heap_caps_calloc(ALBUM_MAX_PHOTOS, SD_STORE_PATH_LEN,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_album_thumb_state) {
        s_album_thumb_state = heap_caps_calloc(1, ALBUM_MAX_PHOTOS,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_album_bg_timer) s_album_bg_timer = lv_timer_create(album_bg_tick_cb, 30, NULL);
    /* 后台解码任务懒创建：只在首次打开相册时占 8KB 内部栈，不影响启动/WiFi */
    if (!s_album_ack) s_album_ack = xSemaphoreCreateBinary();
    if (!s_album_task && s_album_ack) {
        /* 钉在 CPU1：与 LVGL/音频所在的 CPU0 并行，解码不抢占 UI；
         * 前提：.text 跑在 flash（已关 PSRAM XIP），CPU1 取指速度正常 */
        /* W12：WiFi 开启时 CPU1 软件 JPEG 解码异常慢（对照 CPU0 正常），改钉 CPU0；
         * 优先级 4 低于 LVGL/音频/WiFi，解码期间 UI 仍可响应 */
        if (xTaskCreatePinnedToCore(album_worker_task, "album_dec", 8192, NULL, 4, &s_album_task, 0) != pdPASS) {
            s_album_task = NULL;
            printf("[ALBUM] decode task create FAIL, fallback sync\r\n");
        }
    }
}

static void album_open(void)
{
    /* 懒创建：相册页首次进入时才建控件/分配页表，启动时不额外占内部 RAM */
    if (!s_album_scr) build_album_screen();
    album_rebuild();
    lv_screen_load_anim(s_album_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}


/* 上下黑色渐变蒙层：替代模拟器 album_scrim_top/bot.png（args 分区放不下位图，用 LVGL 渐变画） */
static lv_obj_t *album_make_scrim(lv_obj_t *parent, int y, int h,
                                  lv_opa_t top_opa, lv_opa_t bot_opa)
{
    lv_obj_t *s = lv_obj_create(parent);
    lv_obj_set_pos(s, 0, y);
    lv_obj_set_size(s, UI_W, h);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x000000), 0);
    /* 注意：渐变只有 bg_opa>0 才绘制；停靠点透明度由 bg_main_opa / bg_grad_opa 决定 */
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_main_opa(s, top_opa, 0);
    lv_obj_set_style_bg_grad_color(s, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(s, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_opa(s, bot_opa, 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_radius(s, 0, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_shadow_width(s, 0, 0);
    lv_obj_set_style_outline_width(s, 0, 0);
    lv_obj_set_scroll_dir(s, LV_DIR_NONE);
    lv_obj_set_clickable(s, false);
    return s;
}

static void build_album_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_album_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0A0E14), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, album_press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, album_press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, album_press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr, album_press_cb, LV_EVENT_PRESS_LOST, NULL);

    /* 照片轨道：N 张 800×480 横向排开，整条左右移动（宽度在 album_rebuild 按张数设） */
    s_album_track = lv_obj_create(scr);
    lv_obj_set_pos(s_album_track, 0, 0);
    lv_obj_set_size(s_album_track, UI_W, UI_H);
    lv_obj_set_style_bg_opa(s_album_track, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_album_track, 0, 0);
    lv_obj_set_style_radius(s_album_track, 0, 0);
    lv_obj_set_style_pad_all(s_album_track, 0, 0);
    lv_obj_set_style_shadow_width(s_album_track, 0, 0);
    lv_obj_set_scroll_dir(s_album_track, LV_DIR_NONE);
    lv_obj_set_clickable(s_album_track, false);
    lv_obj_set_hidden(s_album_track, true);

    /* 顶部/底部渐变蒙层（y=0 高 96；y=330 高 150，照模拟器 PNG 中心列 alpha 实测） */
    album_make_scrim(scr, 0, 96, 135, 0);
    album_make_scrim(scr, UI_H - 150, 150, 0, 205);

    /* 空态/无卡提示层 */
    s_album_empty = lv_obj_create(scr);
    lv_obj_set_pos(s_album_empty, 0, 0);
    lv_obj_set_size(s_album_empty, UI_W, UI_H);
    lv_obj_set_style_bg_opa(s_album_empty, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_album_empty, 0, 0);
    lv_obj_set_style_radius(s_album_empty, 0, 0);
    lv_obj_set_style_pad_all(s_album_empty, 0, 0);
    lv_obj_set_style_shadow_width(s_album_empty, 0, 0);
    lv_obj_set_scroll_dir(s_album_empty, LV_DIR_NONE);
    lv_obj_set_clickable(s_album_empty, false);
    lv_obj_set_hidden(s_album_empty, true);

    s_album_empty_main = lv_label_create(s_album_empty);
    lv_label_set_text(s_album_empty_main, "暂无图片");
    lv_obj_set_style_text_font(s_album_empty_main, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_album_empty_main, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(s_album_empty_main, LV_ALIGN_CENTER, 0, -18);

    s_album_empty_sub = lv_label_create(s_album_empty);
    lv_label_set_text(s_album_empty_sub, "");
    lv_obj_set_style_text_font(s_album_empty_sub, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_album_empty_sub, lv_color_hex(COL_DIM), 0);
    lv_obj_align(s_album_empty_sub, LV_ALIGN_CENTER, 0, 20);

    /* 顶栏返回 + 时钟（同电子书目录页模板） */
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
    lv_obj_set_style_text_opa(back, LV_OPA_80, 0);
    lv_obj_center(back);
    lv_obj_add_event_cb(back_btn, album_back_cb, LV_EVENT_CLICKED, NULL);

    add_clock_label(scr, 66, 22);

    /* 底部信息：标题 / 副标题 / 页码 / 指示点（照模拟器布局） */
    s_album_title = lv_label_create(scr);
    lv_label_set_text(s_album_title, "");
    lv_obj_set_pos(s_album_title, 32, 350);
    lv_obj_set_size(s_album_title, 600, 30);
    lv_label_set_long_mode(s_album_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_album_title, FONT_CN22, 0);
    lv_obj_set_style_text_color(s_album_title, lv_color_hex(0xFFFFFF), 0);

    s_album_sub = lv_label_create(scr);
    lv_label_set_text(s_album_sub, "");
    lv_obj_set_pos(s_album_sub, 33, 386);
    lv_obj_set_size(s_album_sub, 180, 22);
    lv_label_set_long_mode(s_album_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(s_album_sub, FONT_CN16, 0);
    lv_obj_set_style_text_color(s_album_sub, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(s_album_sub, LV_OPA_70, 0);

    s_album_counter = lv_label_create(scr);
    lv_label_set_text(s_album_counter, "");
    lv_obj_set_pos(s_album_counter, 652, 352);
    lv_obj_set_size(s_album_counter, 120, 26);
    lv_obj_set_style_text_align(s_album_counter, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(s_album_counter, FONT_EN20, 0);
    lv_obj_set_style_text_color(s_album_counter, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_opa(s_album_counter, LV_OPA_80, 0);

    /* 指示点容器：整条 8px 高、y=394 居中（照模拟器） */
    s_album_dots_box = lv_obj_create(scr);
    lv_obj_set_pos(s_album_dots_box, 0, 394);
    lv_obj_set_size(s_album_dots_box, UI_W, 8);
    lv_obj_set_style_bg_opa(s_album_dots_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_album_dots_box, 0, 0);
    lv_obj_set_style_radius(s_album_dots_box, 0, 0);
    lv_obj_set_style_pad_all(s_album_dots_box, 0, 0);
    lv_obj_set_style_shadow_width(s_album_dots_box, 0, 0);
    lv_obj_set_scroll_dir(s_album_dots_box, LV_DIR_NONE);
    lv_obj_set_clickable(s_album_dots_box, false);

    /* 注意：这里不要重置 s_album_idx。首次从目录点选后面的照片时，
     * album_list_pick_cb 已把 s_album_idx 设为所选下标，随后的 album_open()
     * 首次懒创建本页；若在此清零会永远回到第 1 张。 */
    album_update_ui();

    /* 30ms 轮询后台解码结果并安排预取（只在相册页生效）；异步解码不阻塞 LVGL 任务 */
    if (!s_album_bg_timer) s_album_bg_timer = lv_timer_create(album_bg_tick_cb, 30, NULL);
}

/* ============================================================
 *  相册目录页（进入相册首屏；移植自模拟器 build_album_list_screen，
 *    数据改为真实 SD 照片列表：5 行可视、上下滚动，点选进入浏览页定位）
 * ============================================================ */
static const uint32_t k_album_th_cols[8] = {
    0x2B4A66, 0x3A5A7A, 0x4A6B8A, 0x5A7B9A,
    0x2E5D6B, 0x3E6D7B, 0x4A5A8A, 0x5A4A6A,
};

static void album_list_back_cb(lv_event_t *e)
{
    (void)e;
    wifi_mgr_resume();
    /* 返回桌面时清空目录行控件，释放大量小对象占用的内部 RAM */
    if (s_album_list_box) lv_obj_clean(s_album_list_box);
    for (int i = 0; i < ALBUM_MAX_PHOTOS; i++) {
        s_album_list_th_box[i] = NULL;
        s_album_list_th_img[i] = NULL;
        s_album_list_th_lab[i] = NULL;
    }
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void album_list_pick_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_album_idx = idx;
    album_open();
}

/* 把后台已生成的缩略图回填到目录行（LVGL 任务内调用） */
static void album_thumb_apply(void)
{
    if (!s_album_thumb_state || !s_album_thumb_dsc || !s_album_thumbs || !s_album_thumb_path) return;
    for (int i = 0; i < s_album_num && i < ALBUM_MAX_PHOTOS; i++) {
        if (s_album_thumb_state[i] != ALBUM_THUMB_READY) continue;
        const char *tp = s_album_thumb_path + (size_t)i * SD_STORE_PATH_LEN;
        if (strcmp(tp, s_album_files[i].path) != 0) {
            /* 解码期间列表被重扫换了文件：旧结果作废，等下一轮重解 */
            char *tpw = s_album_thumb_path + (size_t)i * SD_STORE_PATH_LEN;
            snprintf(tpw, SD_STORE_PATH_LEN, "%s", s_album_files[i].path);
            memset(&s_album_thumb_dsc[i], 0, sizeof(lv_image_dsc_t));
            s_album_thumb_state[i] = ALBUM_THUMB_NONE;
            continue;
        }
        lv_obj_t *img = s_album_list_th_img[i];
        if (!img || !lv_obj_has_flag(img, LV_OBJ_FLAG_HIDDEN)) continue;

        lv_image_dsc_t *d = &s_album_thumb_dsc[i];
        if (!d->data) {
            memset(d, 0, sizeof(*d));
            d->header.magic = LV_IMAGE_HEADER_MAGIC;
            d->header.cf = LV_COLOR_FORMAT_RGB565;
            d->header.w = ALBUM_THUMB_W;
            d->header.h = ALBUM_THUMB_H;
            d->header.stride = ALBUM_THUMB_W * 2u;
            d->data_size = ALBUM_THUMB_BYTES;
            d->data = s_album_thumbs + (size_t)i * ALBUM_THUMB_BYTES;
        }
        if (s_album_list_th_box[i]) {
            lv_obj_set_style_bg_color(s_album_list_th_box[i], lv_color_hex(0x151B26), 0);
        }
        lv_image_set_src(img, d);
        lv_obj_set_size(img, ALBUM_THUMB_W, ALBUM_THUMB_H);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_set_hidden(img, false);
        if (s_album_list_th_lab[i]) lv_obj_set_hidden(s_album_list_th_lab[i], true);
    }
}

/* 目录页激活时逐张排缩略图任务（一次一张，走同一个后台解码任务） */
static void album_thumb_schedule(void)
{
    if (!s_album_task || !s_album_thumb_state || !s_album_thumb_path ||
        !s_album_files || s_album_num <= 0) return;
    int next = -1;
    for (int i = 0; i < s_album_num && i < ALBUM_MAX_PHOTOS; i++) {
        if (s_album_thumb_state[i] == ALBUM_THUMB_BUSY) return; /* 已有任务在途 */
        if (s_album_thumb_state[i] == ALBUM_THUMB_NONE && next < 0) next = i;
    }
    if (next < 0) return;
    if (s_album_inflight_photo >= 0) return; /* 等浏览页在途解码先结束 */

    snprintf(s_album_thumb_path + (size_t)next * SD_STORE_PATH_LEN, SD_STORE_PATH_LEN,
             "%s", s_album_files[next].path);
    s_album_thumb_state[next] = ALBUM_THUMB_BUSY;

    album_job_t job;
    memset(&job, 0, sizeof(job));
    job.has = true;
    job.thumb = true;
    job.gen = s_album_gen;
    job.photo = next;
    snprintf(job.path, sizeof(job.path), "%s", s_album_files[next].path);
    taskENTER_CRITICAL(&s_album_mux);
    s_album_job = job;
    taskEXIT_CRITICAL(&s_album_mux);
    xTaskNotifyGive(s_album_task);
}

static void album_list_refresh(void)
{
    if (!s_album_list_box) return;
    lv_obj_clean(s_album_list_box);
    album_alloc();
    bool mounted = sd_store_is_mounted();
    bool alloc_ok = (s_album_files != NULL && s_album_pages != NULL);
    if (mounted && alloc_ok) {
        s_album_num = sd_store_scan_photos(s_album_files, ALBUM_MAX_PHOTOS);
    } else {
        s_album_num = 0;
    }
    printf("[ALBUM] list scan: mounted=%d alloc=%d photos=%d\r\n",
           mounted ? 1 : 0, alloc_ok ? 1 : 0, s_album_num);

    for (int i = 0; i < ALBUM_MAX_PHOTOS; i++) {
        s_album_list_th_box[i] = NULL;
        s_album_list_th_img[i] = NULL;
        s_album_list_th_lab[i] = NULL;
    }
    /* 文件路径变化时作废旧缩略图（旧图只清 PSRAM 缓存，不重建已显示的槽） */
    if (s_album_thumb_state && s_album_thumb_path && s_album_files) {
        for (int i = 0; i < s_album_num && i < ALBUM_MAX_PHOTOS; i++) {
            char *tp = s_album_thumb_path + (size_t)i * SD_STORE_PATH_LEN;
            if (strcmp(tp, s_album_files[i].path) != 0) {
                if (s_album_thumb_state[i] != ALBUM_THUMB_BUSY) {
                    s_album_thumb_state[i] = ALBUM_THUMB_NONE;
                    snprintf(tp, SD_STORE_PATH_LEN, "%s", s_album_files[i].path);
                    if (s_album_thumb_dsc) memset(&s_album_thumb_dsc[i], 0, sizeof(lv_image_dsc_t));
                }
            }
        }
    }

    if (s_album_num <= 0) {
        lv_obj_t *lab = lv_label_create(s_album_list_box);
        if (!alloc_ok && mounted) {
            lv_label_set_text(lab, "内存不足，无法显示");
        } else {
            lv_label_set_text(lab, mounted ? "暂无图片，请将 JPEG 图片放入 SD 卡的 photos 目录"
                                           : "存储卡未就绪，请检查存储卡后重新进入相册");
        }
        lv_obj_set_style_text_font(lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(lab, lv_color_hex(COL_DIM), 0);
        lv_obj_set_pos(lab, 26, 20);
        return;
    }

    for (int i = 0; i < s_album_num; i++) {
        const sd_file_t *f = &s_album_files[i];
        lv_obj_t *row = lv_btn_create(s_album_list_box);
        lv_obj_set_pos(row, 0, i * 68);
        lv_obj_set_size(row, 680, 60);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x151B26), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x232C3C), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 14, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_ext_click_area(row, 2);
        lv_obj_add_event_cb(row, album_list_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        /* 48×48 圆角缩略图容器：后台解码完成后显示真实图，未就绪先显示色块 + “图” */
        lv_obj_t *th = lv_obj_create(row);
        lv_obj_set_pos(th, 18, 6);
        lv_obj_set_size(th, ALBUM_THUMB_W, ALBUM_THUMB_H);
        lv_obj_set_style_bg_color(th, lv_color_hex(k_album_th_cols[i % 8]), 0);
        lv_obj_set_style_bg_opa(th, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(th, 10, 0);
        lv_obj_set_style_clip_corner(th, true, 0);
        lv_obj_set_style_border_width(th, 0, 0);
        lv_obj_set_style_shadow_width(th, 0, 0);
        lv_obj_set_style_pad_all(th, 0, 0);
        lv_obj_set_scroll_dir(th, LV_DIR_NONE);
        lv_obj_set_clickable(th, false);

        lv_obj_t *th_img = lv_image_create(th);
        lv_obj_set_pos(th_img, 0, 0);
        lv_obj_set_size(th_img, ALBUM_THUMB_W, ALBUM_THUMB_H);
        lv_obj_set_clickable(th_img, false);
        lv_obj_set_hidden(th_img, true);

        lv_obj_t *th_lab = lv_label_create(th);
        lv_label_set_text(th_lab, "图");
        lv_obj_set_style_text_font(th_lab, FONT_CN16, 0);
        lv_obj_set_style_text_color(th_lab, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(th_lab, LV_OPA_80, 0);
        lv_obj_center(th_lab);

        s_album_list_th_box[i] = th;
        s_album_list_th_img[i] = th_img;
        s_album_list_th_lab[i] = th_lab;

        /* 序号 */
        lv_obj_t *num = lv_label_create(row);
        char nb[16];
        snprintf(nb, sizeof(nb), "%02d", i + 1);
        lv_label_set_text(num, nb);
        lv_obj_set_pos(num, 82, 19);
        lv_obj_set_style_text_font(num, FONT_EN20, 0);
        lv_obj_set_style_text_color(num, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(num, LV_OPA_50, 0);

        /* 标题（文件名去扩展名，长名省略号） */
        char title[SD_STORE_NAME_LEN];
        snprintf(title, sizeof(title), "%s", f->name);
        char *dot = strrchr(title, '.');
        if (dot && dot != title) *dot = '\0';
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, title);
        lv_obj_set_pos(name, 130, 8);
        lv_obj_set_size(name, 470, 28);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(name, FONT_CN22, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0xFFFFFF), 0);

        /* 副标题：JPEG · 文件大小 */
        char sb[32];
        unsigned long kb = (unsigned long)((f->size + 1023u) / 1024u);
        snprintf(sb, sizeof(sb), "JPEG · %lu KB", kb);
        lv_obj_t *sub = lv_label_create(row);
        lv_label_set_text(sub, sb);
        lv_obj_set_pos(sub, 130, 35);
        lv_obj_set_style_text_font(sub, FONT_CN16, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(sub, LV_OPA_60, 0);

        /* 右侧箭头 */
        lv_obj_t *arrow = lv_label_create(row);
        lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(arrow, FONT_ICON, 0);
        lv_obj_set_style_text_color(arrow, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_text_opa(arrow, LV_OPA_40, 0);
        lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -20, 0);
    }
    lv_obj_scroll_to_y(s_album_list_box, 0, LV_ANIM_OFF);
    album_thumb_apply();
}

static void build_album_list_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_album_list_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0A0E14), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);

    /* 左上角返回箭头（回桌面） + 时间 HH:MM */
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
    lv_obj_set_style_text_opa(back, LV_OPA_80, 0);
    lv_obj_center(back);
    lv_obj_add_event_cb(back_btn, album_list_back_cb, LV_EVENT_CLICKED, NULL);

    add_clock_label(scr, 66, 22);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "相册目录");
    lv_obj_set_size(title, 300, 30);
    lv_obj_set_pos(title, 250, 20);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(title, FONT_CN22, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);

    /* 一列 5 行可视（行高 60、间隔 8、680 宽居中），上下滚动看全部照片 */
    s_album_list_box = lv_obj_create(scr);
    lv_obj_set_pos(s_album_list_box, 60, 68);
    lv_obj_set_size(s_album_list_box, 680, 400);
    lv_obj_set_style_bg_opa(s_album_list_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_album_list_box, 0, 0);
    lv_obj_set_style_radius(s_album_list_box, 0, 0);
    lv_obj_set_style_pad_all(s_album_list_box, 0, 0);
    lv_obj_set_style_shadow_width(s_album_list_box, 0, 0);
    lv_obj_set_scroll_dir(s_album_list_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_album_list_box, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_elastic(s_album_list_box, true);
    lv_obj_set_scroll_momentum(s_album_list_box, true);
    lv_obj_set_clickable(s_album_list_box, true);
    lv_obj_set_style_bg_color(s_album_list_box, lv_color_hex(0x5F7A94), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(s_album_list_box, LV_OPA_80, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(s_album_list_box, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(s_album_list_box, 3, LV_PART_SCROLLBAR);
}

static void album_list_open(void)
{
    /* W12：相册离线浏览暂停 WiFi，避免驱动告警风暴拖慢软件 JPEG 解码。
     * W14 修复：在线音乐播放/暂停会话存在时（含网易云 HTTP 流、封面下载、API 请求）
     * 不能关闭 WiFi——音频任务/网络任务正持有 TLS 套接字，esp_wifi_stop 后继续读
     * 会触发 Core1 Load access fault 直接重启（实测：播放网易云点图库必现）。
     * 此时保持 WiFi 在线继续播歌，相册仍可正常浏览（解码稍慢），本地音乐场景照旧挂起。 */
    {
        audio_get_snapshot(&s_ui_tmp);
        if (s_ui_tmp.is_online && s_ui_tmp.state != AUDIO_STATE_STOPPED) {
            printf("[ALBUM] online session active (state=%d), keep WiFi on\r\n",
                   (int)s_ui_tmp.state);
        } else {
            wifi_mgr_suspend();
        }
    }
    /* 懒创建目录页，进入时重新扫描 SD 并重建列表 */
    if (!s_album_list_scr) build_album_list_screen();
    album_list_refresh();
    lv_screen_load_anim(s_album_list_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
}

/* ============================================================
 *  网易云音乐（W14：按模拟器 ui_test2 浅色主题版 1:1 移植，对接真实 online_music）
 *    主页：56px 顶栏 + 368px 胶囊分段控件（推荐/歌单/搜索/账号）
 *          + 四页内容（800 宽全幅）+ 底部 56px 迷你播放条
 *    详情：歌单封面头部 + 64px 歌曲行
 *    歌手：96px 圆形头像 + 关注 + 热门歌曲/专辑/相似歌手
 *    歌词页：封面卡 + 6 行歌词 + 进度条 + 控制排 + 弹出音量条
 *    搜索输入层：自研拼音输入法（nm_pinyin_dict.h）
 *    账号：卡片 + 2×2 功能磁贴 + 切换/退出按钮；扫码登录走真实二维码遮罩
 *    配色：白底 #FFFFFF / 浅灰 #F5F6F8 / 主文字 #1A1A1A / 强调红 #E60026
 * ============================================================ */
#define NM_BG        0xFFFFFF
#define NM_SOFT      0xF5F6F8
#define NM_SOFT2     0xEFEFF2
#define NM_LINE      0xEFEFF2
#define NM_TEXT      0x1A1A1A
#define NM_SUB       0x6B6B70
#define NM_MUTED     0x8A8A8E
#define NM_RED       0xE60026
#define NM_RED_LT    0xFFF0F2
#define NM_RED_PALE  0xFFECEF
#define NM_RED_HI    0xFF4A4A
#define NM_RED_LO    0xC6001E
#define NM_MAX_ROWS  260   /* W14 分页：详情列表最多 200 行 + 搜索/最近等 */
#define NM_MINI_MAX  4

#define FONT_CN14  ui_font_cn14()

/* 列表行引用（正在播放高亮 + 音柱） */
typedef struct {
    lv_obj_t *row;
    lv_obj_t *title;
    lv_obj_t *eq;
    lv_obj_t *bars[3];
    int idx;
    int group;
    char id[OM_ID_LEN];   /* P0：按歌曲 id 高亮，播放期间切列表不串行 */
} nm_row_ref_t;
static EXT_RAM_BSS_ATTR nm_row_ref_t s_nm_rows[NM_MAX_ROWS];   /* 约 15KB，放 PSRAM */
static int s_nm_row_cnt = 0;

/* 迷你播放条引用 */
typedef struct {
    lv_obj_t *title;
    lv_obj_t *sub;
    lv_obj_t *cover;
    lv_obj_t *icon;
    lv_obj_t *prog;
    lv_obj_t *loop;
    lv_obj_t *like;
} nm_mini_ref_t;
static nm_mini_ref_t s_nm_minis[NM_MINI_MAX];
static int s_nm_mini_cnt = 0;

/* 真实数据缓存（从 online_music 快照同步；约 11KB 放 PSRAM） */
static EXT_RAM_BSS_ATTR om_song_t s_nm_songs[OM_MAX_SONGS];
static int s_nm_song_cnt = 0;
static char s_nm_song_title[48] = "";
static om_playlist_t s_nm_pls[OM_MAX_PLAYLISTS];
static int s_nm_pl_cnt = 0;
static uint32_t s_nm_seen_ver = 0xFFFFFFFFu;
static uint32_t s_nm_data_ver = 0;
static int s_nm_busy_last = -1;
static bool s_nm_want_hot = false;
static bool s_nm_built = false;
static int s_nm_tab = 0;
static lv_obj_t *s_nm_page[4] = {NULL, NULL, NULL, NULL};
static lv_obj_t *s_nm_tab_seg[4] = {NULL, NULL, NULL, NULL};
static lv_obj_t *s_nm_tab_lbl[4] = {NULL, NULL, NULL, NULL};
static lv_obj_t *s_nm_artist_back = NULL;
static lv_obj_t *s_nm_play_back = NULL;

/* 主页面动态容器 */
static lv_obj_t *s_nm_rec_hc = NULL;
static lv_obj_t *s_nm_recent_box = NULL;
static lv_obj_t *s_nm_pl_content = NULL;
static lv_obj_t *s_nm_pl_grid = NULL;
static lv_obj_t *s_nm_pl_empty = NULL;
static lv_obj_t *s_nm_chip[2] = {NULL, NULL};
static int s_nm_pl_filter = 0;
static lv_obj_t *s_nm_search_content = NULL;
static lv_obj_t *s_nm_search_res_box = NULL;
static lv_obj_t *s_nm_search_lbl = NULL;
static lv_obj_t *s_nm_hist[4] = {NULL, NULL, NULL, NULL};
static lv_obj_t *s_nm_hist_clear = NULL;
static char s_nm_search_kw[48] = "";

/* 账号页 */
static lv_obj_t *s_nm_acct_name = NULL;
static lv_obj_t *s_nm_acct_pill_lbl = NULL;
static lv_obj_t *s_nm_acct_uid = NULL;
static lv_obj_t *s_nm_acct_stat[3] = {NULL, NULL, NULL};

/* 详情页 */
static lv_obj_t *s_nm_det_title = NULL;
static lv_obj_t *s_nm_det_sub = NULL;
static lv_obj_t *s_nm_det_desc = NULL;
static lv_obj_t *s_nm_det_box = NULL;
static lv_obj_t *s_nm_like_lab = NULL;
static lv_obj_t *s_nm_det_cover = NULL;
static int s_nm_pl_liked = 0;

/* 歌手页 */
static lv_obj_t *s_nm_artist_name = NULL;
static lv_obj_t *s_nm_artist_meta = NULL;
static lv_obj_t *s_nm_follow_lab = NULL;
static lv_obj_t *s_nm_follow_btn = NULL;
static lv_obj_t *s_nm_art_lab[3] = {NULL, NULL, NULL};
static lv_obj_t *s_nm_art_page[3] = {NULL, NULL, NULL};
static lv_obj_t *s_nm_ar_ul = NULL;
static lv_obj_t *s_nm_art_box = NULL;
static lv_obj_t *s_nm_art_content = NULL;
static int s_nm_art_cur = 0;
static int s_nm_followed = 0;
static int s_nm_sim_followed[4] = {0, 0, 0, 0};
static char s_nm_artist_cur[48] = "";

/* 播放页 */
static lv_obj_t *s_nm_pl_cover = NULL;
static lv_obj_t *s_nm_pl_title = NULL;
static lv_obj_t *s_nm_pl_artist = NULL;
static lv_obj_t *s_nm_pl_ly[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
static lv_obj_t *s_nm_pl_slider = NULL;
static lv_obj_t *s_nm_pl_time_cur = NULL;
static lv_obj_t *s_nm_pl_time_tot = NULL;
static lv_obj_t *s_nm_pl_play_icon = NULL;
static lv_obj_t *s_nm_pl_loop_lab = NULL;
static lv_obj_t *s_nm_pl_like_lab = NULL;
static lv_obj_t *s_nm_pl_bell_lab = NULL;
static lv_obj_t *s_nm_pl_vol_lab = NULL;
static lv_obj_t *s_nm_pl_vol_bar = NULL;
static lv_obj_t *s_nm_pl_vol_val = NULL;
static lv_obj_t *s_nm_pl_vol_picon = NULL;
static lv_timer_t *s_nm_pl_vol_timer = NULL;
static int s_nm_pl_syncing = 0;
static int s_nm_pl_vol_syncing = 0;
static int s_nm_prog_skip_slider = 0;
static int s_nm_ui_track = -1;
static int s_nm_ly_active = -2;
static int s_nm_sleep_step = 0;

/* S1：真实封面引用（后台下载完成后补画，不重建列表） */
#define NM_COVER_MAX 256   /* W14 分页：200 行列表 + 其他页面封面引用 */
typedef struct {
    lv_obj_t *img;
    lv_obj_t *lab;
    char key[24];
} nm_cover_ref_t;
static EXT_RAM_BSS_ATTR nm_cover_ref_t s_nm_cov_q[NM_COVER_MAX];   /* 约 9KB，放 PSRAM */
static int s_nm_cov_cnt = 0;

/* S1/S2：按曲目 id 同步播放页（修正仅按下标同步导致切歌不刷新） */
static char s_nm_ui_id[OM_ID_LEN] = "";
static char s_nm_lrc_id[OM_ID_LEN] = "";
static uint32_t s_nm_seen_lrc_serial = 0;
static uint8_t  s_nm_lrc_state = OM_LRC_NONE;
static uint32_t s_nm_seen_meta = 0xFFFFFFFFu;
static uint32_t s_nm_seen_cover = 0xFFFFFFFFu;
static uint32_t s_nm_seen_net = 0xFFFFFFFFu;

/* S2：播放页来源徽标 / 全屏歌词页 */
static lv_obj_t *s_nm_pl_badge = NULL;
static lv_obj_t *s_nm_pl_badge_bg = NULL;
static lv_obj_t *s_nm_art_ava = NULL;
static lv_obj_t *s_nm_acct_avatar = NULL;
static char s_nm_art_ava_key[24] = "";
static char s_nm_acct_avatar_key[24] = "";
static char s_nm_det_cover_key[24] = "";
static lv_obj_t *s_om_lyric_scr = NULL;
/* W14：独立搜索结果页（搜索完成后自动进入） */
static lv_obj_t *s_om_sres_scr = NULL;
static lv_obj_t *s_nm_sres_box = NULL;
static lv_obj_t *s_nm_sres_sc = NULL;
static bool s_nm_search_pending = false;
static bool s_nm_search_started = false;   /* 已观察到本次搜索进入 busy（防止完成帧漏判） */
static uint32_t s_nm_search_base_ver = 0;  /* 点击搜索时的列表版本，用于确认结果已更新 */
static lv_obj_t *s_nm_ly_box = NULL;
static lv_obj_t *s_nm_ly_sc = NULL;      /* 外层滚动容器（真正滚动的对象） */
static lv_obj_t *s_nm_ly_rows[120];
static int s_nm_ly_row_cnt = 0;
static int s_nm_ly_cur = -2;
static char    s_nm_ly_build_id[24] = "";   /* 已构建行对应的曲目 id（空串=本地） */
static uint8_t s_nm_ly_build_st = 0xFF;     /* 已构建行对应的歌词加载状态 */
static uint8_t s_nm_ly_build_lrc = 0xFF;    /* 已构建行对应的在线歌词状态机 */

/* S3：网络状态胶囊 + 诊断面板 */
static lv_obj_t *s_nm_net_dot = NULL;
static lv_obj_t *s_nm_net_lbl = NULL;
static lv_obj_t *s_nm_net_panel = NULL;
static lv_obj_t *s_nm_net_panel_txt = NULL;

/* S4：动态内容区容器与详情封面 key */
static lv_obj_t *s_nm_hist_box = NULL;
static lv_obj_t *s_nm_hot_box = NULL;
static lv_obj_t *s_nm_artist_hc = NULL;
static lv_obj_t *s_nm_art_albums_box = NULL;
static lv_obj_t *s_nm_art_simi_box = NULL;
static char s_nm_detail_key[24] = "";

/* 长按操作面板 */
static lv_obj_t *s_nm_sheet = NULL;
static int s_nm_sheet_idx = -1;

/* 动态补画所需的辅助函数（定义在下方） */
static void nm_cover_apply_all(void);

/* 骨架屏 / toast */
static lv_obj_t *s_nm_skel = NULL;
static lv_timer_t *s_nm_skel_timer = NULL;
static lv_obj_t *s_nm_toast = NULL;
static lv_timer_t *s_nm_toast_timer = NULL;

/* 扫码登录遮罩 */
#define OM_QR_SIDE 220
static lv_obj_t *s_om_qr_mask = NULL;
static lv_obj_t *s_om_qr_canvas = NULL;
static lv_obj_t *s_om_qr_status = NULL;
static lv_obj_t *s_om_qr_hint = NULL;
static uint16_t *s_om_qr_px = NULL;
static char s_om_drawn_qr_url[256] = "";
static uint32_t s_om_qr_ok_tick = 0;

/* IME */
enum {
    NM_KEY_BACKSPACE = 100,
    NM_KEY_SPACE,
    NM_KEY_SEARCH,
    NM_KEY_LANG,
    NM_KEY_FUNC,
};
typedef struct { const char *p; uint8_t len; } nm_cand_t;
static lv_obj_t *s_nm_ime_scr = NULL;
static lv_obj_t *s_nm_ime_ta = NULL;
static lv_obj_t *s_nm_py_lbl = NULL;
static lv_obj_t *s_nm_ime_hint = NULL;
static lv_obj_t *s_nm_cand[6] = {NULL};
static lv_obj_t *s_nm_cand_lbl[6] = {NULL};
static lv_obj_t *s_nm_page_prev = NULL;
static lv_obj_t *s_nm_page_next = NULL;
static lv_obj_t *s_nm_key_letter[26] = {NULL};
static lv_obj_t *s_nm_key_lang = NULL;
static lv_obj_t *s_nm_key_lang_lbl = NULL;
static lv_obj_t *s_nm_key_func = NULL;
static lv_obj_t *s_nm_key_func_lbl = NULL;
static lv_obj_t *s_nm_page_lbl = NULL;
static char s_nm_py[32] = "";
static int s_nm_ime_cn = 1;
static int s_nm_ime_caps = 0;
#define NM_IME_CAND_MAX 160
static nm_cand_t s_nm_cand_list[NM_IME_CAND_MAX];
static int s_nm_cand_cnt = 0;
static int s_nm_cand_page = 0;
static char s_nm_comp_buf[14][80];
static int s_nm_comp_cnt = 0;

#define NM_ROW_GRP_RECENT  1
#define NM_ROW_GRP_SEARCH  2
#define NM_ROW_GRP_DETAIL  3
#define NM_ROW_GRP_ARTIST  4
#define NM_ROW_GRP_SRES    5   /* W14：独立搜索结果页的行 */

/* 音柱四帧高度（3 根 × 4 帧） */
static const int s_nm_eq_h[4][3] = {
    { 8, 15, 10 },
    { 14, 7, 16 },
    { 10, 16, 6 },
    { 16, 9, 13 },
};
static uint32_t s_nm_eq_phase = 0;

/* ---- 前置声明 ---- */
static void nm_tab_switch(int idx);
static void nm_open_hot_detail_cb(lv_event_t *e);
static void nm_open_pl_idx_cb(lv_event_t *e);
static void nm_play_pill_cb(lv_event_t *e);
static void nm_song_click_cb(lv_event_t *e);
static void nm_mini_bar_cb(lv_event_t *e);
static void nm_mini_toggle_cb(lv_event_t *e);
static void nm_mini_prev_cb(lv_event_t *e);
static void nm_mini_next_cb(lv_event_t *e);
static void nm_mini_loop_cb(lv_event_t *e);
static void nm_mini_like_cb(lv_event_t *e);
static void nm_mini_list_cb(lv_event_t *e);
static void nm_open_detail_cb(lv_event_t *e);
/* W14 分页：详情列表滑到底自动加载下一页（由 150ms 刷新读取到的 s_om_tmp 判定状态） */
static void nm_det_scroll_cb(lv_event_t *e)
{
    lv_obj_t *sc = (lv_obj_t *)lv_event_get_target(e);
    if (!sc || !s_nm_built) return;
    if (!s_om_tmp.list_has_more || s_om_tmp.busy) return;
    if (lv_obj_get_scroll_bottom(sc) > 80) return;
    static uint32_t last_ms = 0;
    static int last_cnt = -1;
    uint32_t now = lv_tick_get();
    if (s_om_tmp.list_count == last_cnt && lv_tick_elaps(last_ms) < 1200) return;
    last_ms = now;
    last_cnt = s_om_tmp.list_count;
    online_music_load_more();
}

static void nm_det_back_cb(lv_event_t *e);
static void nm_open_artist_cb(lv_event_t *e);
static void nm_artist_back_cb(lv_event_t *e);
static void nm_pl_back_cb(lv_event_t *e);
static void nm_pl_slider_cb(lv_event_t *e);
static void nm_chip_cb(lv_event_t *e);
static void nm_follow_cb(lv_event_t *e);
static void nm_small_follow_cb(lv_event_t *e);
static void nm_det_like_cb(lv_event_t *e);
static void nm_pl_like_cb(lv_event_t *e);
static void nm_hist_clear_cb(lv_event_t *e);
static void nm_search_kw_cb(lv_event_t *e);
static void nm_search_bar_cb(lv_event_t *e);
static void nm_toast_show(const char *msg);
static void nm_ime_open(void);
static void nm_ime_build(lv_obj_t *parent);
static void nm_ime_update_mode_ui(void);
static void nm_ime_submit(void);
static void nm_build_mini_bar(lv_obj_t *scr);
static void nm_build_topbar(lv_obj_t *scr, const char *title, lv_event_cb_t back_cb);
static void build_netease_play_screen(void);
static void build_netease_detail_screen(void);
static void build_netease_artist_screen(void);
static void build_netease_screen(void);
static void om_refresh_qr_canvas(const char *url);
static void om_open_qr_cb(lv_event_t *e);
static void om_logout_cb(lv_event_t *e);
static void om_qr_retry_cb(lv_event_t *e);
static void om_qr_back_cb(lv_event_t *e);
static void om_back_cb(lv_event_t *e);
static void om_open_cb(lv_event_t *e);
static void online_music_page_refresh(void);
static void nm_refresh_visible_lists(const om_snapshot_t *os);
static void nm_sync_play_state(const om_snapshot_t *os);
static void nm_rebuild_playlists(void);
static void nm_rebuild_detail_list(const om_snapshot_t *os);
static void nm_rebuild_artist_songs(const om_snapshot_t *os);
static void nm_rebuild_search_screen(const om_snapshot_t *os);
static void nm_rebuild_recents(void);

/* ============================================================
 *  基础控件助手
 * ============================================================ */
static lv_obj_t *nm_box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_scroll_dir(o, LV_DIR_NONE);
    lv_obj_set_clickable(o, false);
    return o;
}

static lv_obj_t *nm_cont(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_scroll_dir(o, LV_DIR_NONE);
    lv_obj_set_clickable(o, false);
    return o;
}

static lv_obj_t *nm_label(lv_obj_t *parent, const char *txt, int x, int y, int w, int h,
                          const lv_font_t *font, uint32_t color, lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_pos(l, x, y);
    if (w > 0) lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    return l;
}

static lv_obj_t *nm_label_center(lv_obj_t *parent, const char *txt, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_center(l);
    return l;
}

/* ---- S1：真实封面/头像（SD 缓存 → LRU 解码；无图时渐变占位 + ♪） ---- */
static bool nm_obj_under(lv_obj_t *o, lv_obj_t *root)
{
    while (o) {
        if (o == root) return true;
        o = lv_obj_get_parent(o);
    }
    return false;
}

static void nm_covers_drop_under(lv_obj_t *root)
{
    if (!root) return;
    int w = 0;
    for (int i = 0; i < s_nm_cov_cnt; i++) {
        if (nm_obj_under(s_nm_cov_q[i].img, root)) continue;
        if (w != i) s_nm_cov_q[w] = s_nm_cov_q[i];
        w++;
    }
    s_nm_cov_cnt = w;
}

static void nm_cover_ref_add(lv_obj_t *img, lv_obj_t *lab, const char *key)
{
    if (!img || !key || !key[0]) return;
    for (int i = 0; i < s_nm_cov_cnt; i++) {
        if (s_nm_cov_q[i].img == img) {
            snprintf(s_nm_cov_q[i].key, sizeof(s_nm_cov_q[i].key), "%.20s", key);
            s_nm_cov_q[i].lab = lab;
            return;
        }
    }
    if (s_nm_cov_cnt >= NM_COVER_MAX) return;
    nm_cover_ref_t *r = &s_nm_cov_q[s_nm_cov_cnt++];
    r->img = img;
    r->lab = lab;
    snprintf(r->key, sizeof(r->key), "%.20s", key);
}

/* W14 卡顿修复（搜索跳转/列表卡顿）：封面解码不再同步阻塞在行构建里，也不再在单帧内对所有引用批量解码。
 * 1) 构建行时只查内存 LRU（ui_cover_peek），未命中先显示占位并登记引用；
 * 2) 每 150ms 刷新帧：快速通道把已在 LRU 的引用上屏；慢速通道限预算（≤6 次尝试且 ≤30ms）轮询 SD 解码；
 * 3) 封面下载完成时 om_cov 任务 push key（online_music_take_cover_done），UI 每帧取 1 个立即解码上屏，
 *    与下载速率（150ms/张）对齐，不再出现「一次解码 30 张把 LVGL 任务占住几秒」。 */
static uint16_t s_nm_cov_dec_cursor = 0;

static void nm_cover_bind(nm_cover_ref_t *r, const lv_image_dsc_t *dsc)
{
    lv_image_set_src(r->img, dsc);
    lv_obj_set_style_bg_opa(r->img, LV_OPA_TRANSP, 0);
    if (r->lab) { lv_obj_set_hidden(r->lab, true); r->lab = NULL; }
    r->key[0] = '\0';
}

static void nm_cover_apply_all(void)
{
    int n = s_nm_cov_cnt;
    if (n <= 0) return;
    /* 快速通道：只查内存 LRU（不触碰 SD），已解码的直接上屏 */
    for (int i = 0; i < n; i++) {
        nm_cover_ref_t *r = &s_nm_cov_q[i];
        if (!r->img || !r->key[0]) continue;
        const lv_image_dsc_t *dsc = ui_cover_peek(r->key);
        if (dsc) nm_cover_bind(r, dsc);
    }
    /* 慢速通道：预算内轮流尝试从 SD 解码（本帧最多 6 次尝试、总耗时不超过 30ms） */
    uint32_t t0 = lv_tick_get();
    int tried = 0, steps = 0;
    if (s_nm_cov_dec_cursor >= n) s_nm_cov_dec_cursor = 0;
    while (tried < 6 && steps < n && lv_tick_elaps(t0) < 30) {
        int i = s_nm_cov_dec_cursor;
        s_nm_cov_dec_cursor = (uint16_t)((i + 1 >= n) ? 0 : (i + 1));
        steps++;
        nm_cover_ref_t *r = &s_nm_cov_q[i];
        if (!r->img || !r->key[0]) continue;
        tried++;
        const lv_image_dsc_t *dsc = ui_cover_get(r->key);
        if (dsc) nm_cover_bind(r, dsc);
    }
}

/* 一张封面刚下载完成：解码进 LRU 并立即绑定同 key 的所有引用 */
static void nm_cover_on_downloaded(const char *key)
{
    if (!key || !key[0]) return;
    (void)ui_cover_get(key);
    for (int i = 0; i < s_nm_cov_cnt; i++) {
        nm_cover_ref_t *r = &s_nm_cov_q[i];
        if (!r->img || !r->key[0] || strcmp(r->key, key) != 0) continue;
        const lv_image_dsc_t *dsc = ui_cover_peek(key);
        if (dsc) nm_cover_bind(r, dsc);
    }
}

static lv_obj_t *nm_cover(lv_obj_t *parent, int x, int y, int size, const char *key)
{
    lv_obj_t *im = lv_image_create(parent);
    lv_obj_set_pos(im, x, y);
    lv_obj_set_size(im, size, size);
    lv_obj_set_clickable(im, false);
    lv_image_set_inner_align(im, LV_IMAGE_ALIGN_STRETCH);
    /* 构建期只查 LRU；未命中的由刷新帧按预算异步解码上屏（避免建表时同步解几十张 JPEG） */
    const lv_image_dsc_t *dsc = (key && key[0]) ? ui_cover_peek(key) : NULL;
    if (dsc) {
        lv_image_set_src(im, dsc);
        return im;
    }
    lv_obj_set_style_bg_color(im, lv_color_hex(NM_RED_HI), 0);
    lv_obj_set_style_bg_grad_color(im, lv_color_hex(NM_RED_LO), 0);
    lv_obj_set_style_bg_grad_dir(im, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(im, LV_OPA_COVER, 0);
    lv_obj_t *lab = nm_label_center(im, "♪", FONT_CN22, 0xFFFFFF);
    if (key && key[0]) nm_cover_ref_add(im, lab, key);
    return im;
}

/* 已有封面控件切换 key（播放页/迷你条/详情封面）；保留控件地址不变 */
static void nm_cover_set_key(lv_obj_t *im, lv_obj_t *lab, const char *key)
{
    if (!im) return;
    for (int i = 0; i < s_nm_cov_cnt; i++) {
        if (s_nm_cov_q[i].img == im) { s_nm_cov_q[i].key[0] = '\0'; }
    }
    const lv_image_dsc_t *dsc = (key && key[0]) ? ui_cover_get(key) : NULL;
    if (dsc) {
        lv_image_set_src(im, dsc);
        lv_obj_set_style_bg_opa(im, LV_OPA_TRANSP, 0);
        if (lab) lv_obj_set_hidden(lab, true);
        return;
    }
    lv_image_set_src(im, NULL);
    lv_obj_set_style_bg_opa(im, LV_OPA_COVER, 0);
    if (lab) { lv_obj_set_hidden(lab, false); lv_obj_move_foreground(lab); }
    if (key && key[0]) nm_cover_ref_add(im, lab, key);
}

/* 网易云轻提示：挂到顶层，切页也可见；1.6 秒后自动隐藏 */
static void nm_toast_hide_cb(lv_timer_t *t)
{
    if (s_nm_toast) lv_obj_set_hidden(s_nm_toast, true);
    lv_timer_pause(t);
}

static void nm_toast_show(const char *msg)
{
    if (!msg) return;
    if (!s_nm_toast) {
        lv_obj_t *top = lv_layer_top();
        if (!top) return;
        s_nm_toast = lv_label_create(top);
        lv_label_set_text(s_nm_toast, "");
        lv_obj_set_style_bg_color(s_nm_toast, lv_color_hex(0x1F2125), 0);
        lv_obj_set_style_bg_opa(s_nm_toast, LV_OPA_80, 0);
        lv_obj_set_style_radius(s_nm_toast, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_pad_hor(s_nm_toast, 18, 0);
        lv_obj_set_style_pad_ver(s_nm_toast, 7, 0);
        lv_obj_set_style_text_font(s_nm_toast, FONT_CN16, 0);
        lv_obj_set_style_text_color(s_nm_toast, lv_color_hex(0xFFFFFF), 0);
        lv_obj_align(s_nm_toast, LV_ALIGN_TOP_MID, 0, 166);
        lv_obj_set_clickable(s_nm_toast, false);
        s_nm_toast_timer = lv_timer_create(nm_toast_hide_cb, 1600, NULL);
        lv_timer_pause(s_nm_toast_timer);
    }
    lv_label_set_text(s_nm_toast, msg);
    lv_obj_set_hidden(s_nm_toast, false);
    lv_obj_move_foreground(s_nm_toast);
    if (s_nm_toast_timer) {
        lv_timer_reset(s_nm_toast_timer);
        lv_timer_resume(s_nm_toast_timer);
    }
}

static void nm_demo_feature_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    char buf[64];
    if (name && name[0]) snprintf(buf, sizeof(buf), "%s功能暂未开放", name);
    else snprintf(buf, sizeof(buf), "该功能暂未开放");
    nm_toast_show(buf);
}

static void nm_build_topbar(lv_obj_t *scr, const char *title, lv_event_cb_t back_cb)
{
    lv_obj_t *back_btn = lv_btn_create(scr);
    lv_obj_set_size(back_btn, 44, 44);
    lv_obj_set_pos(back_btn, 8, 6);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(back_btn, 0, 0);
    lv_obj_set_style_shadow_width(back_btn, 0, 0);
    lv_obj_set_style_pad_all(back_btn, 0, 0);
    lv_obj_set_style_radius(back_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(back_btn, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(back_btn, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_t *bl = lv_label_create(back_btn);
    lv_label_set_text(bl, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(bl, FONT_ICON, 0);
    lv_obj_set_style_text_color(bl, lv_color_hex(NM_TEXT), 0);
    lv_obj_center(bl);
    if (back_cb) lv_obj_add_event_cb(back_btn, back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_ext_click_area(back_btn, 4);

    lv_obj_t *tl = nm_label(scr, title, 200, 5, 400, 30, FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_CENTER);
    (void)tl;
    add_dark_clock_label(scr, 66, 22);
}

static lv_obj_t *nm_page_content(lv_obj_t *pg, int h)
{
    lv_obj_t *c = nm_cont(pg, 0, 0, 800, h);
    return c;
}

/* ============================================================
 *  列表行 / 音柱登记
 * ============================================================ */
static void nm_rows_clear_group(int grp)
{
    int w = 0;
    for (int i = 0; i < s_nm_row_cnt; i++) {
        if (s_nm_rows[i].group == grp) continue;
        if (w != i) s_nm_rows[w] = s_nm_rows[i];
        w++;
    }
    s_nm_row_cnt = w;
}

static void nm_song_click_cb(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    int grp = code >> 8;
    int idx = code & 0xff;
    if (grp == NM_ROW_GRP_RECENT) {
        if (idx < 0 || idx >= s_om_tmp.recent_count) return;
        online_music_open_history();
        online_music_play_index(idx);
        return;
    }
    if (idx < 0 || idx >= s_nm_song_cnt) return;
    online_music_play_index(idx);
}

static void nm_sheet_open(int idx);
static void nm_song_long_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e) & 0xff;
    nm_sheet_open(idx);
}

static lv_obj_t *nm_song_row(lv_obj_t *parent, int x, int y, int w, int grp, int idx,
                             const om_song_t *sg, int show_index, int index_num)
{
    lv_obj_t *row = nm_cont(parent, x, y, w, 64);
    lv_obj_set_style_radius(row, 12, 0);
    lv_obj_set_clickable(row, true);
    lv_obj_set_style_bg_color(row, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(row, nm_song_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)((grp << 8) | (idx & 0xff)));
    if (grp != NM_ROW_GRP_RECENT) {
        lv_obj_add_event_cb(row, nm_song_long_cb, LV_EVENT_LONG_PRESSED,
                            (void *)(intptr_t)idx);
    }

    int cover_x = 0;
    int text_x = 60;
    if (show_index) {
        char nb[8];
        snprintf(nb, sizeof(nb), "%02d", index_num);
        nm_label(row, nb, 0, 22, 28, 20, FONT_EN16,
                 index_num <= 3 ? NM_RED : NM_MUTED, LV_TEXT_ALIGN_LEFT);
        cover_x = 32;
        text_x = 92;
    }

    char ck[32];
    snprintf(ck, sizeof(ck), "s%.16s", sg ? sg->id : "");
    nm_cover(row, cover_x, 8, 48, ck);

    lv_obj_t *t = nm_label(row, sg ? sg->name : "", text_x, 10, w - text_x - 104, 22,
                           FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    char sub[128];
    if (sg && sg->album[0]) snprintf(sub, sizeof(sub), "%.*s · %.*s", 24, sg->artist, 20, sg->album);
    else snprintf(sub, sizeof(sub), "%.*s", 52, sg ? sg->artist : "");
    lv_obj_t *sl = nm_label(row, sub, text_x, 35, w - text_x - 104, 20,
                           FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(sl, LV_LABEL_LONG_MODE_DOTS);
    char dur[16] = "";
    if (sg && sg->dur_ms > 0) snprintf(dur, sizeof(dur), "%d:%02d", sg->dur_ms / 60000, (sg->dur_ms / 1000) % 60);
    nm_label(row, dur, w - 72, 23, 56, 18, FONT_EN16, NM_SUB, LV_TEXT_ALIGN_RIGHT);

    if (sg && sg->cached) {
        lv_obj_t *dot = nm_box(row, w - 20, 10, 8, 8, NM_RED, 4);
        (void)dot;
    }

    lv_obj_t *eq = nm_cont(row, w - 102, 22, 20, 20);
    lv_obj_t *bars[3];
    for (int b = 0; b < 3; b++) {
        bars[b] = nm_box(eq, b * 7, 12, 4, 8, NM_RED, 2);
    }
    lv_obj_set_hidden(eq, true);

    if (s_nm_row_cnt < NM_MAX_ROWS) {
        nm_row_ref_t *r = &s_nm_rows[s_nm_row_cnt++];
        r->row = row;
        r->title = t;
        r->eq = eq;
        r->idx = (grp == NM_ROW_GRP_RECENT) ? -1 : idx;
        r->group = grp;
        snprintf(r->id, sizeof(r->id), "%.*s", (int)sizeof(r->id) - 1, sg ? sg->id : "");
        for (int b = 0; b < 3; b++) r->bars[b] = bars[b];
    }
    return row;
}

/* ============================================================
 *  骨架屏
 * ============================================================ */
static void nm_skel_done_cb(lv_timer_t *t)
{
    s_nm_skel_timer = NULL;
    if (s_nm_skel) lv_obj_set_hidden(s_nm_skel, true);
    lv_obj_t *pg = s_nm_page[s_nm_tab];
    if (pg) lv_obj_fade_in(pg, 280, 0);
    lv_timer_delete(t);
}

static void nm_show_skeleton(void)
{
    if (!s_nm_skel) return;
    lv_obj_set_hidden(s_nm_skel, false);
    if (s_nm_skel_timer) {
        lv_timer_delete(s_nm_skel_timer);
        s_nm_skel_timer = NULL;
    }
    s_nm_skel_timer = lv_timer_create(nm_skel_done_cb, 650, NULL);
}

/* ============================================================
 *  页签切换
 * ============================================================ */
static void nm_tab_switch(int idx)
{
    if (idx < 0 || idx > 3) return;
    s_nm_tab = idx;
    for (int i = 0; i < 4; i++) {
        if (s_nm_page[i]) lv_obj_set_hidden(s_nm_page[i], i != idx);
        if (s_nm_tab_seg[i]) {
            lv_obj_set_style_bg_color(s_nm_tab_seg[i], lv_color_hex(NM_RED), 0);
            lv_obj_set_style_bg_opa(s_nm_tab_seg[i], i == idx ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (s_nm_tab_lbl[i])
            lv_obj_set_style_text_color(s_nm_tab_lbl[i], lv_color_hex(i == idx ? 0xFFFFFF : NM_SUB), 0);
    }
}

static void nm_tab_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    nm_tab_switch(idx);
}

static void nm_back_home_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

/* ============================================================
 *  迷你播放条
 * ============================================================ */
static lv_obj_t *nm_mini_ctrl(lv_obj_t *bar, int x, const char *sym, lv_event_cb_t cb,
                              uint32_t color, const lv_font_t *font)
{
    lv_obj_t *b = nm_cont(bar, x, 6, 44, 44);
    lv_obj_set_style_radius(b, 22, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 3);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return nm_label_center(b, sym, font, color);
}

static void nm_build_mini_bar(lv_obj_t *scr)
{
    if (s_nm_mini_cnt >= NM_MINI_MAX) return;
    nm_mini_ref_t *m = &s_nm_minis[s_nm_mini_cnt++];
    lv_obj_t *bar = nm_box(scr, 0, 424, 800, 56, NM_BG, 0);
    lv_obj_set_clickable(bar, true);
    lv_obj_add_event_cb(bar, nm_mini_bar_cb, LV_EVENT_CLICKED, NULL);

    nm_box(bar, 0, 0, 800, 2, 0xE2E3E7, 0);
    lv_obj_t *prog = nm_box(bar, 0, 0, 0, 2, NM_RED, 0);

    lv_obj_t *cover = nm_cover(bar, 16, 9, 40, "");
    lv_obj_t *title = nm_label(bar, "未播放", 68, 6, 171, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *sub = nm_label(bar, "点击选择歌曲", 68, 29, 171, 20, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_MODE_DOTS);

    nm_mini_ctrl(bar, 253, LV_SYMBOL_LIST, nm_mini_list_cb, 0x5A5A60, FONT_ICON);
    lv_obj_t *loop_lab = nm_mini_ctrl(bar, 303, LV_SYMBOL_LOOP, nm_mini_loop_cb,
                                      0x5A5A60, FONT_ICON);
    nm_mini_ctrl(bar, 353, LV_SYMBOL_PREV, nm_mini_prev_cb, NM_TEXT, FONT_ICON);

    lv_obj_t *toggle = nm_box(bar, 403, 6, 44, 44, NM_RED, 22);
    lv_obj_set_clickable(toggle, true);
    lv_obj_set_ext_click_area(toggle, 3);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(NM_RED_LO), LV_STATE_PRESSED);
    lv_obj_add_event_cb(toggle, nm_mini_toggle_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *icon = nm_label_center(toggle, LV_SYMBOL_PLAY, FONT_ICON, 0xFFFFFF);
    lv_obj_align(icon, LV_ALIGN_CENTER, 2, 0);

    nm_mini_ctrl(bar, 453, LV_SYMBOL_NEXT, nm_mini_next_cb, NM_TEXT, FONT_ICON);
    lv_obj_t *like_lab = nm_mini_ctrl(bar, 503, "♡", nm_mini_like_cb, NM_RED, FONT_CN22);

    m->title = title;
    m->sub = sub;
    m->cover = cover;
    m->icon = icon;
    m->prog = prog;
    m->loop = loop_lab;
    m->like = like_lab;
}

/* ============================================================
 *  二维码遮罩（真实扫码登录）
 * ============================================================ */
static void om_refresh_qr_canvas(const char *url)
{
    if (!s_om_qr_canvas || !url || !url[0]) return;
    if (!s_om_qr_px) {
        s_om_qr_px = heap_caps_calloc(1, OM_QR_SIDE * OM_QR_SIDE * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_om_qr_px) s_om_qr_px = calloc(OM_QR_SIDE * OM_QR_SIDE, sizeof(uint16_t));
        if (!s_om_qr_px) return;
    }
    if (strcmp(s_om_drawn_qr_url, url) == 0) return;
    snprintf(s_om_drawn_qr_url, sizeof(s_om_drawn_qr_url), "%s", url);
    for (int i = 0; i < OM_QR_SIDE * OM_QR_SIDE; i++) s_om_qr_px[i] = 0xFFFF;
    uint8_t *qr = malloc(qrcodegen_BUFFER_LEN_MAX);
    uint8_t *tmp = malloc(qrcodegen_BUFFER_LEN_MAX);
    if (!qr || !tmp) { free(qr); free(tmp); return; }
    bool ok = qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, 2, 10, qrcodegen_Mask_AUTO, true);
    free(tmp);
    if (ok) {
        int size = qrcodegen_getSize(qr);
        int scale = size > 0 ? (OM_QR_SIDE - 20) / (size + 4) : 4;
        if (scale < 1) scale = 1;
        int drawn = (size + 8) * scale;
        int ox = (OM_QR_SIDE - drawn) / 2 + 4 * scale;
        int oy = ox;
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                if (!qrcodegen_getModule(qr, x, y)) continue;
                for (int dy = 0; dy < scale; dy++) {
                    int py = oy + y * scale + dy;
                    if (py < 0 || py >= OM_QR_SIDE) continue;
                    for (int dx = 0; dx < scale; dx++) {
                        int px = ox + x * scale + dx;
                        if (px >= 0 && px < OM_QR_SIDE) s_om_qr_px[py * OM_QR_SIDE + px] = 0x0000;
                    }
                }
            }
        }
    }
    free(qr);
    lv_canvas_set_buffer(s_om_qr_canvas, s_om_qr_px, OM_QR_SIDE, OM_QR_SIDE, LV_COLOR_FORMAT_RGB565);
    lv_obj_invalidate(s_om_qr_canvas);
}

static void om_qr_back_cb(lv_event_t *e)
{
    (void)e;
    online_music_qr_cancel();
    if (s_om_qr_mask) lv_obj_set_hidden(s_om_qr_mask, true);
}

static void om_open_qr_cb(lv_event_t *e)
{
    (void)e;
    if (!s_om_qr_mask) return;
    lv_obj_set_hidden(s_om_qr_mask, false);
    lv_obj_move_foreground(s_om_qr_mask);
    s_om_drawn_qr_url[0] = '\0';
    s_om_qr_ok_tick = 0;
    if (s_om_qr_status) lv_label_set_text(s_om_qr_status, "正在生成二维码…");
    online_music_qr_start();
}

static void om_logout_cb(lv_event_t *e)
{
    (void)e;
    online_music_logout();
    nm_toast_show("已退出登录");
    s_nm_data_ver++;
}

static void om_qr_retry_cb(lv_event_t *e)
{
    (void)e;
    s_om_drawn_qr_url[0] = '\0';
    s_om_qr_ok_tick = 0;
    online_music_qr_start();
}

static void om_build_qr_overlay(lv_obj_t *scr)
{
    s_om_qr_mask = lv_obj_create(scr);
    lv_obj_set_clickable(s_om_qr_mask, true);
    lv_obj_set_pos(s_om_qr_mask, 0, 0);
    lv_obj_set_size(s_om_qr_mask, UI_W, UI_H);
    lv_obj_set_style_bg_color(s_om_qr_mask, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_om_qr_mask, LV_OPA_50, 0);
    lv_obj_set_style_border_width(s_om_qr_mask, 0, 0);
    lv_obj_set_style_radius(s_om_qr_mask, 0, 0);
    lv_obj_set_style_pad_all(s_om_qr_mask, 0, 0);
    lv_obj_set_scroll_dir(s_om_qr_mask, LV_DIR_NONE);

    lv_obj_t *dlg = make_light_card(s_om_qr_mask, 190, 42, 420, 400);
    lv_obj_t *dt = lv_label_create(dlg);
    lv_label_set_text(dt, "扫码登录网易云音乐");
    lv_obj_set_pos(dt, 70, 14);
    lv_obj_set_style_text_font(dt, FONT_CN22, 0);
    lv_obj_set_style_text_color(dt, lv_color_hex(COL_SET_TEXT), 0);
    s_om_qr_canvas = lv_canvas_create(dlg);
    lv_obj_set_size(s_om_qr_canvas, OM_QR_SIDE, OM_QR_SIDE);
    lv_obj_set_pos(s_om_qr_canvas, (420 - OM_QR_SIDE) / 2, 52);
    lv_obj_set_style_bg_color(s_om_qr_canvas, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(s_om_qr_canvas, LV_OPA_COVER, 0);
    s_om_qr_status = lv_label_create(dlg);
    lv_label_set_text(s_om_qr_status, "正在生成二维码…");
    lv_obj_set_size(s_om_qr_status, 380, 24);
    lv_obj_set_pos(s_om_qr_status, 20, 282);
    lv_obj_set_style_text_align(s_om_qr_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_om_qr_status, FONT_CN16, 0);
    s_om_qr_hint = lv_label_create(dlg);
    lv_label_set_text(s_om_qr_hint, "打开网易云音乐 App「扫一扫」，确认登录即可");
    lv_obj_set_size(s_om_qr_hint, 380, 22);
    lv_obj_set_pos(s_om_qr_hint, 20, 308);
    lv_obj_set_style_text_align(s_om_qr_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_om_qr_hint, FONT_CN14, 0);
    lv_obj_set_style_text_color(s_om_qr_hint, lv_color_hex(COL_SET_DIM), 0);
    lv_obj_t *retry = make_card_btn(dlg, "刷新二维码", lv_color_hex(NM_RED), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(retry, 150, 38);
    lv_obj_set_pos(retry, 50, 344);
    lv_obj_add_event_cb(retry, om_qr_retry_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *closeb = make_card_btn(dlg, "关闭", lv_color_hex(0x9E9E9E), lv_color_hex(0xFFFFFF));
    lv_obj_set_size(closeb, 150, 38);
    lv_obj_set_pos(closeb, 220, 344);
    lv_obj_add_event_cb(closeb, om_qr_back_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_om_qr_mask, true);
}
/* ============================================================
 *  S1/S2：播放状态同步（按 online_id 关联真实歌曲 / 封面 / 歌词）
 * ============================================================ */
static const om_song_t *nm_find_song(const char *id)
{
    if (!id || !id[0]) return NULL;
    for (int i = 0; i < s_nm_song_cnt && i < OM_MAX_SONGS; i++) {
        if (strcmp(s_nm_songs[i].id, id) == 0) return &s_nm_songs[i];
    }
    int n = s_om_tmp.list_count;
    if (n > OM_MAX_SONGS) n = OM_MAX_SONGS;
    for (int i = 0; i < n; i++) {
        if (strcmp(s_om_tmp.songs[i].id, id) == 0) return &s_om_tmp.songs[i];
    }
    return NULL;
}

static bool nm_cur_liked(void)
{
    const om_song_t *sg = nm_find_song(s_snap.online_id);
    return sg && sg->liked;
}

static void nm_cur_text(char *title, size_t tcap, char *artist, size_t acap)
{
    if (title && tcap) title[0] = '\0';
    if (artist && acap) artist[0] = '\0';
    const om_song_t *sg = nm_find_song(s_snap.online_id);
    if (sg) {
        snprintf(title, tcap, "%.*s", (int)tcap - 1, sg->name);
        snprintf(artist, acap, "%.*s", (int)acap - 1, sg->artist);
        return;
    }
    if (s_snap.is_online && s_snap.current >= 0 && s_snap.current < s_snap.track_count &&
        s_snap.current < AUDIO_MAX_TRACKS) {
        const char *nm = s_snap.names[s_snap.current];
        const char *sep = strstr(nm, " - ");
        if (sep) {
            int al = (int)(sep - nm);
            if (al > (int)acap - 1) al = (int)acap - 1;
            memcpy(artist, nm, (size_t)al);
            artist[al] = '\0';
            snprintf(title, tcap, "%.*s", (int)tcap - 1, sep + 3);
        } else {
            snprintf(title, tcap, "%.*s", (int)tcap - 1, nm);
        }
    }
}

static const char *nm_cur_title(void)
{
    static char t[64];
    static char a[64];
    nm_cur_text(t, sizeof(t), a, sizeof(a));
    return t[0] ? t : "未播放";
}

static const char *nm_cur_artist(void)
{
    static char t[64];
    static char a[64];
    nm_cur_text(t, sizeof(t), a, sizeof(a));
    if (a[0]) return a;
    return s_snap.is_online ? "网易云在线" : "点击选择歌曲";
}

static void nm_cur_badge(char *out, size_t cap)
{
    if (!out || !cap) return;
    out[0] = '\0';
    if (!s_snap.is_online) return;
    if (s_snap.online_cached) snprintf(out, cap, "已缓存 · 本地播放");
    else if (s_om_tmp.net_state == OM_NET_ONLINE) snprintf(out, cap, "流式 128K");
    else snprintf(out, cap, "网络异常 · 在线播放");
}

static void nm_sync_volume_ui(void)
{
    int s_vol = s_snap.volume;
    if (s_vol < 0) s_vol = 0;
    if (s_vol > 100) s_vol = 100;
    if (s_nm_pl_bell_lab)
        lv_obj_set_style_text_color(s_nm_pl_bell_lab,
            lv_color_hex(s_snap.sleep_left_sec > 0 ? NM_RED : 0x5A5A60), 0);
    if (s_nm_pl_vol_lab) {
        lv_label_set_text(s_nm_pl_vol_lab, s_vol == 0 ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
        lv_obj_set_style_text_color(s_nm_pl_vol_lab,
            lv_color_hex(s_vol == 0 ? NM_RED : 0x5A5A60), 0);
    }
    if (s_nm_pl_vol_bar && !lv_obj_has_state(s_nm_pl_vol_bar, LV_STATE_PRESSED)) {
        s_nm_pl_vol_syncing = 1;
        lv_slider_set_value(s_nm_pl_vol_bar, s_vol, LV_ANIM_OFF);
        s_nm_pl_vol_syncing = 0;
    }
    if (s_nm_pl_vol_val) {
        char vb[8];
        snprintf(vb, sizeof(vb), "%d", s_vol);
        set_label_if_changed(s_nm_pl_vol_val, vb);
        lv_obj_set_style_text_color(s_nm_pl_vol_val,
            lv_color_hex(s_vol >= 78 ? 0xFFFFFF : NM_TEXT), 0);
    }
    if (s_nm_pl_vol_picon) {
        lv_label_set_text(s_nm_pl_vol_picon, s_vol == 0 ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
        lv_obj_set_style_text_color(s_nm_pl_vol_picon,
            lv_color_hex(s_vol >= 18 ? 0xFFFFFF : NM_TEXT), 0);
    }
}

static void nm_sync_progress(void)
{
    int pos = s_snap.pos_sec;
    int dur = s_snap.dur_sec;
    if (pos < 0) pos = 0;
    if (dur < 0) dur = 0;
    int pct = dur > 0 ? (pos * 100) / dur : 0;
    if (pct > 100) pct = 100;

    int pw = (800 * pct) / 100;
    if (pct > 0 && pw < 4) pw = 4;
    for (int i = 0; i < s_nm_mini_cnt; i++) {
        nm_mini_ref_t *m = &s_nm_minis[i];
        if (m->prog) lv_obj_set_width(m->prog, pw);
    }
    if (s_nm_pl_time_cur) {
        char tb[16];
        snprintf(tb, sizeof(tb), "%02d:%02d", pos / 60, pos % 60);
        set_label_if_changed(s_nm_pl_time_cur, tb);
    }
    if (s_nm_pl_time_tot) {
        char tb[16];
        snprintf(tb, sizeof(tb), "%02d:%02d", dur / 60, dur % 60);
        set_label_if_changed(s_nm_pl_time_tot, tb);
    }
    if (s_nm_pl_slider && !s_nm_prog_skip_slider &&
        !lv_obj_has_state(s_nm_pl_slider, LV_STATE_PRESSED)) {
        s_nm_pl_syncing = 1;
        lv_slider_set_value(s_nm_pl_slider, pct, LV_ANIM_OFF);
        s_nm_pl_syncing = 0;
    }
}

/* S1：歌词状态机显示（加载中 / 纯音乐 / 失败重试 / 正常滚动） */
static void nm_sync_lyrics(void)
{
    if (!s_nm_pl_ly[0]) return;
    if (s_snap.is_online) {
        const char *oid = s_snap.online_id;
        bool id_changed = (strcmp(s_nm_lrc_id, oid) != 0);
        bool serial_changed = (s_om_tmp.lrc_serial != s_nm_seen_lrc_serial);
        if (id_changed) {
            snprintf(s_nm_lrc_id, sizeof(s_nm_lrc_id), "%s", oid);
            s_nm_seen_lrc_serial = s_om_tmp.lrc_serial;
            s_nm_lrc_state = s_om_tmp.lrc_state;
            lyric_online_reload(&s_snap, oid);
            s_nm_ly_active = -2;
        }
        if (serial_changed) {
            s_nm_seen_lrc_serial = s_om_tmp.lrc_serial;
            s_nm_lrc_state = s_om_tmp.lrc_state;
            if (s_nm_lrc_state == OM_LRC_OK) lyric_online_reload(&s_snap, oid);
            else {
                ui_lyrics_reset();
                s_lyric_status = UI_LYRICS_NONE;
            }
            s_nm_ly_active = -2;
        }
    } else {
        lyric_sync_load(&s_snap);
    }

    const char *placeholder = NULL;
    int active = -2;
    int cnt = 0;
    bool have_lrc = (s_lyric_status == UI_LYRICS_OK && ui_lyrics_count() > 0);
    if (s_snap.is_online && !have_lrc) {
        switch (s_nm_lrc_state) {
        case OM_LRC_LOADING: placeholder = "歌词加载中…"; break;
        case OM_LRC_PURE:    placeholder = "纯音乐，请欣赏"; break;
        case OM_LRC_FAIL:    placeholder = "歌词加载失败，点击重试"; break;
        case OM_LRC_OK:      placeholder = "暂无歌词"; break;
        default:             placeholder = "歌词加载中…"; break;
        }
    } else if (have_lrc) {
        cnt = ui_lyrics_count();
        active = ui_lyrics_index_at(s_snap.pos_ms);
        if (active < 0) active = 0;
        if (active >= cnt) active = cnt - 1;
    } else {
        placeholder = "暂无歌词";
    }

    if (placeholder) {
        for (int j = 0; j < 6; j++) {
            const char *txt = (j == 2) ? placeholder : "";
            set_label_if_changed(s_nm_pl_ly[j], txt);
            lv_obj_set_style_text_color(s_nm_pl_ly[j],
                lv_color_hex((j == 2) ? (s_nm_lrc_state == OM_LRC_FAIL ? NM_RED : NM_MUTED) : NM_MUTED), 0);
            lv_obj_set_style_text_font(s_nm_pl_ly[j], FONT_CN16, 0);
            lv_obj_set_style_text_opa(s_nm_pl_ly[j], LV_OPA_COVER, 0);
        }
        s_nm_ly_active = -2;
        return;
    }
    if (active == s_nm_ly_active) return;
    s_nm_ly_active = active;
    for (int j = 0; j < 6; j++) {
        int li = active + j - 2;
        const char *txt = "";
        if (active >= 0 && li >= 0 && li < cnt) {
            const char *l = ui_lyrics_line(li);
            if (l) txt = l;
        }
        set_label_if_changed(s_nm_pl_ly[j], txt);
        bool cur = (j == 2 && active >= 0);
        bool near = (j == 1 || j == 3) && active >= 0;
        lv_obj_set_style_text_color(s_nm_pl_ly[j], lv_color_hex(cur ? NM_RED : (near ? NM_SUB : NM_MUTED)), 0);
        lv_obj_set_style_text_font(s_nm_pl_ly[j], cur ? FONT_CN22 : FONT_CN16, 0);
        lv_obj_set_style_text_opa(s_nm_pl_ly[j], (cur || near || active < 0) ? LV_OPA_COVER : LV_OPA_80, 0);
    }
}

/* ---- 全屏歌词页 ---- */
static void nm_lyrics_rebuild(void);
static void nm_lyrics_refresh(void);

static void nm_lyrics_back_cb(lv_event_t *e)
{
    (void)e;
    lv_obj_t *back = s_om_play_scr ? s_om_play_scr : s_om_scr;
    lv_screen_load_anim(back, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
}

static void build_netease_lyrics_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_lyric_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);
    nm_build_topbar(scr, "歌词", nm_lyrics_back_cb);

    lv_obj_t *sc = lv_obj_create(scr);
    lv_obj_set_pos(sc, 0, 60);
    lv_obj_set_size(sc, 800, 360);
    lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sc, 0, 0);
    lv_obj_set_style_shadow_width(sc, 0, 0);
    lv_obj_set_style_pad_all(sc, 0, 0);
    lv_obj_set_style_radius(sc, 0, 0);
    lv_obj_set_scroll_dir(sc, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sc, LV_SCROLLBAR_MODE_AUTO);
    s_nm_ly_box = nm_page_content(sc, 360);
    s_nm_ly_sc = sc;
}

static void nm_lyrics_rebuild(void)
{
    if (!s_nm_ly_box) return;
    nm_covers_drop_under(s_nm_ly_box);
    lv_obj_clean(s_nm_ly_box);
    s_nm_ly_row_cnt = 0;
    s_nm_ly_cur = -2;
    int cnt = (s_lyric_status == UI_LYRICS_OK) ? ui_lyrics_count() : 0;
    if (cnt <= 0) {
        const char *txt = "暂无歌词";
        if (s_snap.is_online) {
            if (s_nm_lrc_state == OM_LRC_LOADING) txt = "歌词加载中…";
            else if (s_nm_lrc_state == OM_LRC_PURE) txt = "纯音乐，请欣赏";
            else if (s_nm_lrc_state == OM_LRC_FAIL) txt = "歌词加载失败，请返回重试";
        }
        nm_label(s_nm_ly_box, txt, 40, 140, 720, 30, FONT_CN16, NM_MUTED, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_height(s_nm_ly_box, 360);
        return;
    }
    if (cnt > 120) cnt = 120;
    int y = 20;
    for (int i = 0; i < cnt; i++) {
        const char *l = ui_lyrics_line(i);
        if (!l) l = "";
        lv_obj_t *lab = nm_label(s_nm_ly_box, l, 40, y, 720, 36, FONT_CN16, NM_SUB, LV_TEXT_ALIGN_CENTER);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_MODE_WRAP);
        s_nm_ly_rows[s_nm_ly_row_cnt++] = lab;
        int len = (int)strlen(l);
        y += (len > 36) ? 68 : 44;
    }
    lv_obj_set_height(s_nm_ly_box, y + 40);
}

static void nm_lyrics_refresh(void)
{
    if (!s_om_lyric_scr || !s_nm_ly_box) return;
    /* 曲目切换或歌词异步就绪/失败时重建行，保证全屏歌词始终跟随当前歌曲 */
    const char *cur_id = s_snap.is_online ? s_snap.online_id : "";
    bool rebuild = (strcmp(cur_id, s_nm_ly_build_id) != 0) ||
                   ((uint8_t)s_lyric_status != s_nm_ly_build_st) ||
                   (s_snap.is_online && (uint8_t)s_nm_lrc_state != s_nm_ly_build_lrc);
    if (rebuild) {
        snprintf(s_nm_ly_build_id, sizeof(s_nm_ly_build_id), "%s", cur_id);
        s_nm_ly_build_st = (uint8_t)s_lyric_status;
        s_nm_ly_build_lrc = s_snap.is_online ? (uint8_t)s_nm_lrc_state : 0xFF;
        nm_lyrics_rebuild();
    }
    if (!s_snap.is_online && s_lyric_status != UI_LYRICS_OK) return;
    int active = -1;
    if (s_lyric_status == UI_LYRICS_OK && ui_lyrics_count() > 0) {
        active = ui_lyrics_index_at(s_snap.pos_ms);
        if (active < 0) active = 0;
    }
    if (active >= s_nm_ly_row_cnt) active = s_nm_ly_row_cnt - 1;
    if (active < 0 || active == s_nm_ly_cur) return;
    s_nm_ly_cur = active;
    for (int i = 0; i < s_nm_ly_row_cnt; i++) {
        bool cur = (i == active);
        lv_obj_set_style_text_font(s_nm_ly_rows[i], cur ? FONT_CN22 : FONT_CN16, 0);
        lv_obj_set_style_text_color(s_nm_ly_rows[i], lv_color_hex(cur ? NM_RED : NM_SUB), 0);
    }
    lyrics_scroll_center(s_nm_ly_sc, s_nm_ly_box, s_nm_ly_rows[active]);
}

static void nm_lyrics_open(void)
{
    if (!s_om_lyric_scr) build_netease_lyrics_screen();
    if (!s_om_lyric_scr) return;
    s_nm_ly_build_id[0] = '\0';   /* 强制按当前曲目重建 */
    s_nm_ly_build_st = 0xFF;
    s_nm_ly_build_lrc = 0xFF;
    lv_screen_load_anim(s_om_lyric_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
    nm_lyrics_refresh();
}

static void nm_pl_lyric_cb(lv_event_t *e)
{
    (void)e;
    if (s_snap.is_online && s_nm_lrc_state == OM_LRC_FAIL) {
        online_music_retry_lrc();
        nm_toast_show("正在重试加载歌词…");
        return;
    }
    nm_lyrics_open();
}

static void nm_sync_play_state(const om_snapshot_t *os)
{
    if (!s_nm_built) return;
    bool playing = (s_snap.state == AUDIO_STATE_PLAYING);

    /* 行高亮只在在线曲目 id 或播放/暂停状态变化时才批量刷新样式：
     * 最多 260 行 × 每 150ms 重复 set_style 会拖慢 LVGL 刷新（曾放大了切歌时状态栏滞后） */
    {
        const char *hpid = s_snap.is_online ? s_snap.online_id : "";
        static char s_row_hl_id[OM_ID_LEN] = "";
        static int8_t s_row_hl_playing = -1;
        if (strcmp(s_row_hl_id, hpid) != 0 || (int8_t)playing != s_row_hl_playing) {
            snprintf(s_row_hl_id, sizeof(s_row_hl_id), "%s", hpid);
            s_row_hl_playing = playing ? 1 : 0;
            for (int i = 0; i < s_nm_row_cnt; i++) {
                nm_row_ref_t *r = &s_nm_rows[i];
                if (!r->row) continue;
                int on = s_snap.is_online && hpid[0] && r->id[0] && strcmp(r->id, hpid) == 0;
                lv_obj_set_style_bg_color(r->row, lv_color_hex(on ? NM_RED_LT : NM_BG), 0);
                lv_obj_set_style_bg_opa(r->row, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
                if (r->title)
                    lv_obj_set_style_text_color(r->title, lv_color_hex(on ? NM_RED : NM_TEXT), 0);
                if (r->eq) lv_obj_set_hidden(r->eq, !on);
                if (on && r->bars[0]) {
                    for (int b = 0; b < 3; b++) {
                        int h = playing ? s_nm_eq_h[s_nm_eq_phase & 3][b] : 4;
                        lv_obj_set_height(r->bars[b], h);
                        lv_obj_set_y(r->bars[b], 20 - h);
                    }
                }
            }
        }
    }

    char ct[64], ca[64];
    nm_cur_text(ct, sizeof(ct), ca, sizeof(ca));
    const om_song_t *cur_song = nm_find_song(s_snap.online_id);
    bool has_track = (s_snap.track_count > 0 && s_snap.current >= 0) || cur_song != NULL;
    bool id_changed = (strcmp(s_nm_ui_id, s_snap.online_id) != 0);
    bool liked = nm_cur_liked();
    char ck[32];
    snprintf(ck, sizeof(ck), "s%.16s", s_snap.online_id);

    for (int i = 0; i < s_nm_mini_cnt; i++) {
        nm_mini_ref_t *m = &s_nm_minis[i];
        if (m->title) set_label_if_changed(m->title, has_track ? ct : "未播放");
        if (m->sub) set_label_if_changed(m->sub, has_track ? ca : "点击选择歌曲");
        if (id_changed && m->cover) {
            nm_cover_set_key(m->cover, lv_obj_get_child(m->cover, 0), ck);
        }
        if (m->icon) lv_label_set_text(m->icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        if (m->loop)
            lv_obj_set_style_text_color(m->loop, lv_color_hex(s_snap.repeat_mode ? NM_RED : 0x5A5A60), 0);
        if (m->like) lv_label_set_text(m->like, liked ? "♥" : "♡");
    }

    if (s_om_play_scr) {
        if (id_changed) {
            if (s_nm_pl_title) set_label_if_changed(s_nm_pl_title, has_track ? ct : "未播放");
            char sub[140];
            if (cur_song && cur_song->album[0]) snprintf(sub, sizeof(sub), "%.*s · %.*s", 24, ca, 20, cur_song->album);
            else snprintf(sub, sizeof(sub), "%.*s", 56, has_track ? (ca[0] ? ca : "网易云音乐") : "网易云音乐");
            if (s_nm_pl_artist) set_label_if_changed(s_nm_pl_artist, sub);
            if (s_nm_pl_cover) nm_cover_set_key(s_nm_pl_cover, lv_obj_get_child(s_nm_pl_cover, 0), has_track ? ck : "");
            s_nm_ly_active = -2;
        }
        if (s_nm_pl_badge) {
            char bd[40];
            nm_cur_badge(bd, sizeof(bd));
            set_label_if_changed(s_nm_pl_badge, bd);
            if (s_nm_pl_badge_bg) lv_obj_set_hidden(s_nm_pl_badge_bg, bd[0] == '\0');
            lv_obj_set_hidden(s_nm_pl_badge, bd[0] == '\0');
        }
        if (s_nm_pl_play_icon)
            lv_label_set_text(s_nm_pl_play_icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        if (s_nm_pl_loop_lab)
            lv_obj_set_style_text_color(s_nm_pl_loop_lab,
                lv_color_hex(s_snap.repeat_mode ? NM_RED : 0x5A5A60), 0);
        if (s_nm_pl_like_lab) lv_label_set_text(s_nm_pl_like_lab, liked ? "♥" : "♡");
        nm_sync_volume_ui();
        nm_sync_progress();
        if (lv_screen_active() == s_om_play_scr) nm_sync_lyrics();
        else if (s_om_lyric_scr && lv_screen_active() == s_om_lyric_scr) nm_lyrics_refresh();
    }
    if (id_changed) s_nm_ui_track = s_snap.current;
    snprintf(s_nm_ui_id, sizeof(s_nm_ui_id), "%s", s_snap.online_id);
    (void)os;
}

static void nm_eq_tick_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_snap.is_online || s_snap.state != AUDIO_STATE_PLAYING) return;
    lv_obj_t *act = lv_screen_active();
    if (act != s_om_scr && act != s_om_det_scr &&
        act != s_om_artist_scr && act != s_om_play_scr) return;
    s_nm_eq_phase++;
    for (int i = 0; i < s_nm_row_cnt; i++) {
        nm_row_ref_t *r = &s_nm_rows[i];
        if (!r->eq || r->idx != s_snap.current) continue;
        for (int b = 0; b < 3; b++) {
            if (!r->bars[b]) continue;
            int h = s_nm_eq_h[s_nm_eq_phase & 3][b];
            lv_obj_set_height(r->bars[b], h);
            lv_obj_set_y(r->bars[b], 20 - h);
        }
    }
}

/* ============================================================
 *  迷你条 / 控制回调
 * ============================================================ */
static void nm_step_track(int delta)
{
    int cnt = s_nm_song_cnt;
    if (s_nm_built && s_om_tmp.list_count > cnt) cnt = s_om_tmp.list_count;
    int lcnt = online_music_list_count_for_audio();
    if (lcnt > 0) cnt = lcnt;
    if (cnt <= 0) return;
    int cur = s_snap.current;
    if (cur < 0 || cur >= cnt) cur = 0;
    else {
        cur = (cur + delta) % cnt;
        if (cur < 0) cur += cnt;
    }
    online_music_play_index(cur);
}

static void nm_play_pill_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_nm_song_cnt) {
        nm_toast_show("歌曲列表加载中，请稍候");
        return;
    }
    if (s_snap.is_online && s_snap.current == idx && s_snap.state == AUDIO_STATE_PLAYING) {
        audio_send_cmd(AUDIO_CMD_TOGGLE);
    } else {
        online_music_play_index(idx);
    }
}

static void nm_mini_bar_cb(lv_event_t *e)
{
    (void)e;
    if (!s_om_play_scr) build_netease_play_screen();
    if (!s_om_play_scr) return;
    if (s_snap.track_count <= 0 && s_nm_song_cnt > 0) online_music_play_index(0);
    s_nm_play_back = lv_screen_active();
    lv_screen_load_anim(s_om_play_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
    online_music_page_refresh();
}

static void nm_mini_toggle_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_snap.track_count <= 0 && s_nm_song_cnt > 0) {
        online_music_play_index(0);
        return;
    }
    audio_send_cmd(AUDIO_CMD_TOGGLE);
}

static void nm_mini_prev_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    nm_step_track(-1);
}

static void nm_mini_next_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    nm_step_track(1);
}

static void nm_mini_loop_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    audio_send_cmd(AUDIO_CMD_CYCLE_MODE);
}

static void nm_mini_like_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    online_music_toggle_like_cur();
}

static void nm_mini_list_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (!s_om_det_scr) build_netease_detail_screen();
    if (s_om_det_scr && lv_screen_active() != s_om_det_scr)
        lv_screen_load_anim(s_om_det_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
    online_music_page_refresh();
}

/* ============================================================
 *  歌词播放页
 * ============================================================ */
static void nm_pl_back_cb(lv_event_t *e)
{
    (void)e;
    if (s_om_lyric_scr && lv_screen_active() == s_om_lyric_scr) {
        lv_screen_load_anim(s_om_play_scr ? s_om_play_scr : s_om_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
        return;
    }
    lv_obj_t *back = s_nm_play_back ? s_nm_play_back : s_om_scr;
    lv_screen_load_anim(back, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void nm_pl_slider_cb(lv_event_t *e)
{
    (void)e;
    /* 拖动中仅界面跟随；松开时由 RELEASED 统一处理 */
}

static void nm_pl_slider_release_cb(lv_event_t *e)
{
    (void)e;
    if (s_snap.is_online) {
        nm_toast_show(s_snap.online_cached ? "当前版本暂不支持在线拖动进度"
                                           : "流式播放暂不支持拖动进度，缓存后可续播");
    }
    s_nm_prog_skip_slider = 0;
    nm_sync_progress();
}

static lv_obj_t *nm_pl_ctrl(lv_obj_t *scr, int cx, const char *sym, lv_event_cb_t cb,
                            uint32_t color, const lv_font_t *font)
{
    lv_obj_t *b = nm_cont(scr, cx - 22, 388, 44, 44);
    lv_obj_set_style_radius(b, 22, 0);
    lv_obj_set_clickable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(b, 10);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return nm_label_center(b, sym, font, color);
}

static void nm_pl_vol_hide_cb(lv_timer_t *t)
{
    (void)t;
    if (s_nm_pl_vol_bar) lv_obj_set_hidden(s_nm_pl_vol_bar, true);
    lv_timer_pause(t);
}

static void nm_pl_vol_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (!s_nm_pl_vol_bar) return;
    if (lv_obj_is_hidden(s_nm_pl_vol_bar)) {
        lv_obj_set_hidden(s_nm_pl_vol_bar, false);
        if (s_nm_pl_vol_timer) {
            lv_timer_reset(s_nm_pl_vol_timer);
            lv_timer_resume(s_nm_pl_vol_timer);
        }
    } else {
        lv_obj_set_hidden(s_nm_pl_vol_bar, true);
        if (s_nm_pl_vol_timer) lv_timer_pause(s_nm_pl_vol_timer);
    }
}

static void nm_pl_vol_slider_cb(lv_event_t *e)
{
    (void)e;
    if (s_nm_pl_vol_syncing || !s_nm_pl_vol_bar) return;
    if (!lv_obj_has_state(s_nm_pl_vol_bar, LV_STATE_PRESSED)) return;
    int v = (int)lv_slider_get_value(s_nm_pl_vol_bar);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    audio_send_cmd_arg(AUDIO_CMD_VOL_SET, v);
    if (s_nm_pl_vol_timer) {
        lv_timer_reset(s_nm_pl_vol_timer);
        lv_timer_resume(s_nm_pl_vol_timer);
    }
    if (s_nm_pl_vol_val) {
        char vb[8];
        snprintf(vb, sizeof(vb), "%d", v);
        lv_label_set_text(s_nm_pl_vol_val, vb);
        lv_obj_set_style_text_color(s_nm_pl_vol_val, lv_color_hex(v >= 78 ? 0xFFFFFF : NM_TEXT), 0);
    }
    if (s_nm_pl_vol_picon) {
        lv_label_set_text(s_nm_pl_vol_picon, v == 0 ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX);
        lv_obj_set_style_text_color(s_nm_pl_vol_picon, lv_color_hex(v >= 18 ? 0xFFFFFF : NM_TEXT), 0);
    }
}

static void nm_pl_sleep_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    static const int steps[4] = {0, 15, 30, 60};
    s_nm_sleep_step = (s_nm_sleep_step + 1) % 4;
    int mins = steps[s_nm_sleep_step];
    if (mins == 0) audio_send_cmd(AUDIO_CMD_SLEEP_CANCEL);
    else audio_send_cmd_arg(AUDIO_CMD_SLEEP_SET, mins);
    char tb[48];
    if (mins > 0) snprintf(tb, sizeof(tb), "睡眠定时：%d 分钟", mins);
    else snprintf(tb, sizeof(tb), "睡眠定时已关闭");
    nm_toast_show(tb);
}

static void nm_pl_like_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    online_music_toggle_like_cur();
}

static void build_netease_play_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_play_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);

    nm_build_topbar(scr, "正在播放", nm_pl_back_cb);

    /* 左侧：封面卡片（真实封面，未缓存时渐变占位） */
    lv_obj_t *card = nm_box(scr, 28, 70, 196, 196, NM_BG, 18);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_width(card, 14, 0);
    lv_obj_set_style_shadow_opa(card, 28, 0);
    lv_obj_set_style_shadow_offset_y(card, 6, 0);
    s_nm_pl_cover = nm_cover(scr, 36, 78, 180, "");

    /* 来源徽标：流式 128K / 已缓存 · 本地播放 / 网络异常 */
    s_nm_pl_badge_bg = nm_box(scr, 36, 86, 158, 20, 0x000000, 10);
    lv_obj_set_style_bg_opa(s_nm_pl_badge_bg, LV_OPA_50, 0);
    lv_obj_set_hidden(s_nm_pl_badge_bg, true);
    s_nm_pl_badge = nm_label(scr, "", 36, 88, 158, 16, FONT_CN14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_hidden(s_nm_pl_badge, true);

    s_nm_pl_title = nm_label(scr, "未播放", 4, 278, 244, 32,
                             FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(s_nm_pl_title, LV_LABEL_LONG_MODE_DOTS);
    s_nm_pl_artist = nm_label(scr, "网易云音乐", 4, 312, 244, 20,
                              FONT_CN14, NM_SUB, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(s_nm_pl_artist, LV_LABEL_LONG_MODE_DOTS);

    /* 歌词点击区（打开全屏歌词 / 失败重试） */
    lv_obj_t *lyarea = lv_obj_create(scr);
    lv_obj_set_pos(lyarea, 280, 60);
    lv_obj_set_size(lyarea, 480, 214);
    lv_obj_set_style_bg_opa(lyarea, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(lyarea, 0, 0);
    lv_obj_set_style_shadow_width(lyarea, 0, 0);
    lv_obj_set_style_pad_all(lyarea, 0, 0);
    lv_obj_set_style_radius(lyarea, 0, 0);
    lv_obj_set_scroll_dir(lyarea, LV_DIR_NONE);
    lv_obj_set_clickable(lyarea, true);
    lv_obj_add_event_cb(lyarea, nm_pl_lyric_cb, LV_EVENT_CLICKED, NULL);

    /* 右侧：歌词（当前行红色居中放大） */
    static const int ly_y[6] = { 68, 102, 140, 186, 220, 252 };
    static const int ly_h[6] = { 24, 24, 34, 24, 24, 24 };
    for (int j = 0; j < 6; j++) {
        uint32_t col = (j == 2) ? NM_RED : ((j == 1 || j == 3) ? NM_SUB : NM_MUTED);
        const lv_font_t *f = (j == 2) ? FONT_CN22 : FONT_CN16;
        s_nm_pl_ly[j] = nm_label(scr, "", 280, ly_y[j], 480, ly_h[j], f, col, LV_TEXT_ALIGN_CENTER);
        lv_label_set_long_mode(s_nm_pl_ly[j], LV_LABEL_LONG_MODE_DOTS);
        if (!(j == 2 || j == 1 || j == 3))
            lv_obj_set_style_text_opa(s_nm_pl_ly[j], LV_OPA_80, 0);
    }

    /* 进度条 */
    s_nm_pl_slider = lv_slider_create(scr);
    lv_obj_set_size(s_nm_pl_slider, 704, 8);
    lv_obj_set_pos(s_nm_pl_slider, 48, 340);
    lv_obj_set_style_bg_color(s_nm_pl_slider, lv_color_hex(NM_SOFT2), 0);
    lv_obj_set_style_bg_opa(s_nm_pl_slider, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_nm_pl_slider, 4, 0);
    lv_obj_set_style_bg_color(s_nm_pl_slider, lv_color_hex(NM_RED), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_nm_pl_slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_nm_pl_slider, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_nm_pl_slider, lv_color_hex(NM_RED), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_nm_pl_slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_width(s_nm_pl_slider, 18, LV_PART_KNOB);
    lv_obj_set_style_height(s_nm_pl_slider, 18, LV_PART_KNOB);
    lv_obj_set_style_radius(s_nm_pl_slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_nm_pl_slider, 0, 0);
    lv_obj_set_ext_click_area(s_nm_pl_slider, 14);
    lv_slider_set_range(s_nm_pl_slider, 0, 100);
    lv_slider_set_value(s_nm_pl_slider, 0, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_nm_pl_slider, nm_pl_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_nm_pl_slider, nm_pl_slider_release_cb, LV_EVENT_RELEASED, NULL);

    s_nm_pl_time_cur = nm_label(scr, "00:00", 48, 356, 56, 18, FONT_EN16, NM_SUB, LV_TEXT_ALIGN_LEFT);
    s_nm_pl_time_tot = nm_label(scr, "00:00", 696, 356, 56, 18, FONT_EN16, NM_SUB, LV_TEXT_ALIGN_RIGHT);

    /* 控制排（圆心 y=408）：目录 / 循环 / 上一首 / 大红播放键 / 下一首 / 铃铛 / 喇叭 / 爱心 */
    nm_pl_ctrl(scr, 136, LV_SYMBOL_LIST, nm_mini_list_cb, 0x5A5A60, FONT_ICON);
    s_nm_pl_loop_lab = nm_pl_ctrl(scr, 224, LV_SYMBOL_LOOP, nm_mini_loop_cb, 0x5A5A60, FONT_ICON);
    nm_pl_ctrl(scr, 312, LV_SYMBOL_PREV, nm_mini_prev_cb, NM_TEXT, FONT_ICON);

    lv_obj_t *toggle = nm_box(scr, 368, 376, 64, 64, NM_RED, 32);
    lv_obj_set_clickable(toggle, true);
    lv_obj_set_ext_click_area(toggle, 4);
    lv_obj_set_style_bg_color(toggle, lv_color_hex(NM_RED_LO), LV_STATE_PRESSED);
    lv_obj_add_event_cb(toggle, nm_mini_toggle_cb, LV_EVENT_CLICKED, NULL);
    s_nm_pl_play_icon = nm_label_center(toggle, LV_SYMBOL_PLAY, FONT_ICON, 0xFFFFFF);
    lv_obj_align(s_nm_pl_play_icon, LV_ALIGN_CENTER, 3, 0);

    nm_pl_ctrl(scr, 488, LV_SYMBOL_NEXT, nm_mini_next_cb, NM_TEXT, FONT_ICON);
    s_nm_pl_bell_lab = nm_pl_ctrl(scr, 576, LV_SYMBOL_BELL, nm_pl_sleep_cb, 0x5A5A60, FONT_ICON);
    s_nm_pl_vol_lab = nm_pl_ctrl(scr, 664, LV_SYMBOL_VOLUME_MAX, nm_pl_vol_cb, 0x5A5A60, FONT_ICON);

    lv_obj_t *like_btn = nm_cont(scr, 730, 388, 44, 44);
    lv_obj_set_style_radius(like_btn, 22, 0);
    lv_obj_set_clickable(like_btn, true);
    lv_obj_set_ext_click_area(like_btn, 6);
    lv_obj_set_style_bg_color(like_btn, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(like_btn, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(like_btn, nm_pl_like_cb, LV_EVENT_CLICKED, NULL);
    s_nm_pl_like_lab = nm_label_center(like_btn, "♡", FONT_CN22, NM_RED);

    /* 音量条：竖向胶囊 */
    s_nm_pl_vol_bar = lv_slider_create(scr);
    lv_slider_set_orientation(s_nm_pl_vol_bar, LV_SLIDER_ORIENTATION_VERTICAL);
    lv_obj_set_size(s_nm_pl_vol_bar, 56, 180);
    lv_obj_set_pos(s_nm_pl_vol_bar, 736, 148);
    lv_obj_set_ext_click_area(s_nm_pl_vol_bar, 8);
    lv_obj_set_style_bg_color(s_nm_pl_vol_bar, lv_color_hex(NM_SOFT), 0);
    lv_obj_set_style_bg_opa(s_nm_pl_vol_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_nm_pl_vol_bar, lv_color_hex(0xE4E5E9), 0);
    lv_obj_set_style_border_width(s_nm_pl_vol_bar, 1, 0);
    lv_obj_set_style_radius(s_nm_pl_vol_bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_shadow_color(s_nm_pl_vol_bar, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_width(s_nm_pl_vol_bar, 12, 0);
    lv_obj_set_style_shadow_opa(s_nm_pl_vol_bar, 24, 0);
    lv_obj_set_style_shadow_offset_y(s_nm_pl_vol_bar, 4, 0);
    lv_obj_set_style_pad_all(s_nm_pl_vol_bar, 5, 0);
    lv_obj_set_style_bg_color(s_nm_pl_vol_bar, lv_color_hex(NM_RED), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_nm_pl_vol_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_nm_pl_vol_bar, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_nm_pl_vol_bar, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(s_nm_pl_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(s_nm_pl_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_nm_pl_vol_bar, 0, LV_PART_KNOB);
    lv_obj_set_style_width(s_nm_pl_vol_bar, 8, LV_PART_KNOB);
    lv_obj_set_style_height(s_nm_pl_vol_bar, 8, LV_PART_KNOB);
    lv_obj_set_style_radius(s_nm_pl_vol_bar, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_slider_set_range(s_nm_pl_vol_bar, 0, 100);
    lv_slider_set_value(s_nm_pl_vol_bar, 28, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_nm_pl_vol_bar, nm_pl_vol_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_nm_pl_vol_val = lv_label_create(s_nm_pl_vol_bar);
    lv_label_set_text(s_nm_pl_vol_val, "28");
    lv_obj_set_style_text_font(s_nm_pl_vol_val, FONT_EN16, 0);
    lv_obj_set_style_text_color(s_nm_pl_vol_val, lv_color_hex(NM_TEXT), 0);
    lv_obj_align(s_nm_pl_vol_val, LV_ALIGN_TOP_MID, 0, 10);

    s_nm_pl_vol_picon = lv_label_create(s_nm_pl_vol_bar);
    lv_label_set_text(s_nm_pl_vol_picon, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_font(s_nm_pl_vol_picon, FONT_ICON, 0);
    lv_obj_set_style_text_color(s_nm_pl_vol_picon, lv_color_hex(NM_TEXT), 0);
    lv_obj_align(s_nm_pl_vol_picon, LV_ALIGN_BOTTOM_MID, 0, -10);

    lv_obj_set_hidden(s_nm_pl_vol_bar, true);
    s_nm_pl_vol_timer = lv_timer_create(nm_pl_vol_hide_cb, 3000, NULL);
    if (s_nm_pl_vol_timer) lv_timer_pause(s_nm_pl_vol_timer);

    s_nm_ui_track = -1;
    s_nm_ui_id[0] = '\0';
    s_nm_ly_active = -2;
    nm_sync_play_state(&s_om_tmp);
}

/* ============================================================
 *  歌单详情页
 * ============================================================ */
static void nm_det_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_om_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
    online_music_page_refresh();
}

static void nm_open_detail_cb(lv_event_t *e)
{
    (void)e;
    if (!s_om_det_scr) build_netease_detail_screen();
    if (!s_om_det_scr) return;
    lv_screen_load_anim(s_om_det_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
    online_music_page_refresh();
}

static void nm_open_hot_detail_cb(lv_event_t *e)
{
    (void)e;
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "p3778678");
    online_music_open_hot();
    nm_open_detail_cb(NULL);
}

static void nm_open_pl_idx_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_nm_pl_cnt) return;
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "p%.16s", s_nm_pls[idx].id);
    online_music_open_playlist(s_nm_pls[idx].id, s_nm_pls[idx].name);
    nm_open_detail_cb(NULL);
}

static void nm_det_like_cb(lv_event_t *e)
{
    (void)e;
    s_nm_pl_liked = !s_nm_pl_liked;
    if (s_nm_like_lab) lv_label_set_text(s_nm_like_lab, s_nm_pl_liked ? "♥" : "♡");
}

static void nm_play_all_cb(lv_event_t *e)
{
    (void)e;
    if (s_nm_song_cnt <= 0) {
        nm_toast_show("歌曲列表加载中，请稍候");
        return;
    }
    online_music_play_index(0);
    nm_toast_show("开始播放列表");
}

static void nm_det_dl_cb(lv_event_t *e)
{
    (void)e;
    online_music_cache_current_list();
    nm_toast_show("开始缓存当前列表…");
}

static lv_obj_t *s_nm_det_list = NULL;

static void build_netease_detail_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_det_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);

    nm_build_topbar(scr, "歌单详情", nm_det_back_cb);

    /* 顶栏右侧：收藏红心 */
    lv_obj_t *like_btn = lv_btn_create(scr);
    lv_obj_set_size(like_btn, 44, 44);
    lv_obj_set_pos(like_btn, 740, 6);
    lv_obj_set_style_bg_opa(like_btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(like_btn, 0, 0);
    lv_obj_set_style_shadow_width(like_btn, 0, 0);
    lv_obj_set_style_pad_all(like_btn, 0, 0);
    lv_obj_set_style_radius(like_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(like_btn, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(like_btn, LV_OPA_COVER, LV_STATE_PRESSED);
    s_nm_like_lab = nm_label_center(like_btn, "♡", FONT_CN22, NM_RED);
    lv_obj_set_ext_click_area(like_btn, 4);
    lv_obj_add_event_cb(like_btn, nm_det_like_cb, LV_EVENT_CLICKED, NULL);

    /* 头部浅红渐变底 */
    lv_obj_t *hbg = nm_box(scr, 0, 56, 800, 160, 0xFFF4F5, 0);
    lv_obj_set_style_bg_grad_color(hbg, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_grad_dir(hbg, LV_GRAD_DIR_VER, 0);

    s_nm_det_cover = nm_cover(scr, 16, 76, 120, "");
    s_nm_det_title = nm_label(scr, "加载中…", 152, 76, 560, 32, FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_det_title, LV_LABEL_LONG_MODE_DOTS);
    s_nm_det_sub = nm_label(scr, "歌单曲目", 152, 112, 560, 18, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_det_sub, LV_LABEL_LONG_MODE_DOTS);
    s_nm_det_desc = nm_label(scr, "长按歌曲可缓存 / 喜欢 / 下一首播放", 152, 134, 560, 18,
                             FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);

    lv_obj_t *pall = nm_box(scr, 152, 160, 124, 38, NM_RED, 19);
    lv_obj_set_clickable(pall, true);
    lv_obj_set_ext_click_area(pall, 6);
    lv_obj_add_event_cb(pall, nm_play_all_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *pi = nm_label(pall, LV_SYMBOL_PLAY, 0, 0, 0, 0, FONT_ICON, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_align(pi, LV_ALIGN_LEFT_MID, 18, 0);
    nm_label(pall, "播放全部", 40, 9, 76, 20, FONT_CN14, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);

    lv_obj_t *dl = nm_box(scr, 288, 160, 38, 38, 0xFFFFFF, 19);
    lv_obj_set_style_border_color(dl, lv_color_hex(NM_LINE), 0);
    lv_obj_set_style_border_width(dl, 1, 0);
    lv_obj_set_clickable(dl, true);
    lv_obj_set_ext_click_area(dl, 6);
    lv_obj_add_event_cb(dl, nm_det_dl_cb, LV_EVENT_CLICKED, NULL);
    nm_label_center(dl, LV_SYMBOL_DOWNLOAD, FONT_ICON, NM_TEXT);

    /* 歌曲列表 */
    lv_obj_t *list = lv_obj_create(scr);
    s_nm_det_list = list;
    lv_obj_set_pos(list, 0, 216);
    lv_obj_set_size(list, 800, 208);
    lv_obj_set_style_bg_color(list, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_shadow_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_radius(list, 0, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(list, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(list, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(list, lv_color_hex(NM_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(list, LV_OPA_50, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(list, nm_det_scroll_cb, LV_EVENT_SCROLL, NULL);
    s_nm_det_box = nm_page_content(list, 208);

    nm_build_mini_bar(scr);
}

/* ============================================================
 *  歌手页
 * ============================================================ */
static void nm_art_tab_switch(int idx)
{
    if (idx < 0 || idx > 2) return;
    s_nm_art_cur = idx;
    static const int tcenter[3] = { 60, 148, 236 };
    for (int i = 0; i < 3; i++) {
        if (s_nm_art_page[i]) lv_obj_set_hidden(s_nm_art_page[i], i != idx);
        if (s_nm_art_lab[i])
            lv_obj_set_style_text_color(s_nm_art_lab[i], lv_color_hex(i == idx ? NM_TEXT : NM_SUB), 0);
    }
    if (s_nm_ar_ul) lv_obj_set_x(s_nm_ar_ul, tcenter[idx] - 12);
}

static void nm_art_tab_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    nm_art_tab_switch(idx);
}

static void nm_follow_cb(lv_event_t *e)
{
    (void)e;
    s_nm_followed = !s_nm_followed;
    if (s_nm_follow_lab) {
        lv_label_set_text(s_nm_follow_lab, s_nm_followed ? "已关注" : "关注");
        lv_obj_set_style_text_color(s_nm_follow_lab,
            lv_color_hex(s_nm_followed ? NM_SUB : 0xFFFFFF), 0);
    }
    if (s_nm_follow_btn)
        lv_obj_set_style_bg_color(s_nm_follow_btn, lv_color_hex(s_nm_followed ? NM_SOFT : NM_RED), 0);
}

static void nm_small_follow_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    int idx = (int)(intptr_t)lv_event_get_user_data(e) & 0xff;
    if (idx >= s_om_tmp.simi_count) return;
    char nm2[48], id2[24];
    snprintf(nm2, sizeof(nm2), "%s", s_om_tmp.simi[idx].name);
    snprintf(id2, sizeof(id2), "%s", s_om_tmp.simi[idx].id);
    snprintf(s_nm_artist_cur, sizeof(s_nm_artist_cur), "%s", nm2);
    online_music_open_artist(nm2, id2);
    s_nm_artist_back = s_om_scr;
    online_music_page_refresh();
}

static void nm_artist_back_cb(lv_event_t *e)
{
    (void)e;
    lv_obj_t *back = s_nm_artist_back ? s_nm_artist_back : s_om_scr;
    lv_screen_load_anim(back, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
    online_music_page_refresh();
}

static void nm_open_artist_cb(lv_event_t *e)
{
    const char *name = (const char *)lv_event_get_user_data(e);
    if (!name) return;
    snprintf(s_nm_artist_cur, sizeof(s_nm_artist_cur), "%s", name);
    online_music_open_artist(s_nm_artist_cur, "");
    if (!s_om_artist_scr) build_netease_artist_screen();
    if (!s_om_artist_scr) return;
    s_nm_artist_back = lv_screen_active();
    lv_screen_load_anim(s_om_artist_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
    online_music_page_refresh();
}

static void nm_open_artist_idx_cb(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    const om_artist_t *a = NULL;
    if (code & 0x100) {
        int idx = code & 0xff;
        if (idx < s_om_tmp.simi_count) a = &s_om_tmp.simi[idx];
    } else {
        int idx = code & 0xff;
        if (idx < s_om_tmp.hot_artist_count) a = &s_om_tmp.hot_artists[idx];
    }
    if (!a) return;
    char nm2[48], id2[24];
    snprintf(nm2, sizeof(nm2), "%s", a->name);
    snprintf(id2, sizeof(id2), "%s", a->id);
    snprintf(s_nm_artist_cur, sizeof(s_nm_artist_cur), "%s", nm2);
    online_music_open_artist(nm2, id2);
    if (!s_om_artist_scr) build_netease_artist_screen();
    if (!s_om_artist_scr) return;
    s_nm_artist_back = lv_screen_active();
    lv_screen_load_anim(s_om_artist_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
    online_music_page_refresh();
}

static const char *const s_nm_art_tabs[3] = { "热门歌曲", "专辑", "相似歌手" };

static void build_netease_artist_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_artist_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);

    nm_build_topbar(scr, "歌手", nm_artist_back_cb);

    /* 头部：浅红渐变底 + 96px 圆形头像 + 歌手名 + 关注按钮 */
    lv_obj_t *hbg = nm_box(scr, 0, 56, 800, 154, 0xFFE9EC, 0);
    lv_obj_set_style_bg_grad_color(hbg, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_grad_dir(hbg, LV_GRAD_DIR_VER, 0);

    s_nm_art_ava = nm_cover(scr, 24, 70, 96, "");
    s_nm_artist_name = nm_label(scr, "歌手", 140, 70, 220, 32, FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_artist_name, LV_LABEL_LONG_MODE_DOTS);
    s_nm_artist_meta = nm_label(scr, "正在加载…", 140, 108, 360, 18, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_artist_meta, LV_LABEL_LONG_MODE_DOTS);

    s_nm_follow_btn = nm_box(scr, 360, 74, 88, 34, NM_RED, 17);
    lv_obj_set_clickable(s_nm_follow_btn, true);
    lv_obj_set_ext_click_area(s_nm_follow_btn, 6);
    lv_obj_add_event_cb(s_nm_follow_btn, nm_follow_cb, LV_EVENT_CLICKED, NULL);
    s_nm_follow_lab = nm_label_center(s_nm_follow_btn, "关注", FONT_CN14, 0xFFFFFF);

    /* 分段：热门歌曲 / 专辑 / 相似歌手 */
    static const int ax[3] = { 16, 116, 192 };
    static const int aw[3] = { 88, 64, 88 };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *tab = nm_cont(scr, ax[i], 166, aw[i], 44);
        lv_obj_set_clickable(tab, true);
        lv_obj_set_ext_click_area(tab, 4);
        lv_obj_add_event_cb(tab, nm_art_tab_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        s_nm_art_lab[i] = nm_label_center(tab, s_nm_art_tabs[i], FONT_CN16, NM_SUB);
    }
    s_nm_ar_ul = nm_box(scr, 48, 206, 24, 3, NM_RED, 2);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *p = lv_obj_create(scr);
        lv_obj_set_pos(p, 0, 214);
        lv_obj_set_size(p, 800, 210);
        lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(p, 0, 0);
        lv_obj_set_style_shadow_width(p, 0, 0);
        lv_obj_set_style_pad_all(p, 0, 0);
        lv_obj_set_style_radius(p, 0, 0);
        lv_obj_set_scroll_dir(p, i == 1 ? LV_DIR_VER : LV_DIR_VER);
        lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_width(p, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(p, 2, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(p, lv_color_hex(NM_MUTED), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(p, LV_OPA_50, LV_PART_SCROLLBAR);
        s_nm_art_page[i] = p;
    }

    /* 子页 0：热门歌曲（内容容器动态重建） */
    s_nm_art_box = nm_page_content(s_nm_art_page[0], 200);
    /* 子页 1：专辑（动态） */
    s_nm_art_albums_box = nm_page_content(s_nm_art_page[1], 200);
    /* 子页 2：相似歌手（动态） */
    s_nm_art_simi_box = nm_page_content(s_nm_art_page[2], 200);

    nm_build_mini_bar(scr);
    nm_art_tab_switch(0);
}

/* ============================================================
 *  搜索输入法：自绘软键盘（800×480）
 * ============================================================ */
static void nm_ime_render_cands(void)
{
    int pages = (s_nm_cand_cnt + 5) / 6;
    if (pages < 1) pages = 1;
    if (s_nm_cand_page >= pages) s_nm_cand_page = pages - 1;
    if (s_nm_cand_page < 0) s_nm_cand_page = 0;
    int start = s_nm_cand_page * 6;
    for (int i = 0; i < 6; i++) {
        if (!s_nm_cand[i]) continue;
        int idx = start + i;
        if (idx < s_nm_cand_cnt) {
            char buf[28];
            int n = s_nm_cand_list[idx].len;
            if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
            memcpy(buf, s_nm_cand_list[idx].p, n);
            buf[n] = '\0';
            lv_label_set_text(s_nm_cand_lbl[i], buf);
            const lv_font_t *cf = (n > 15) ? FONT_CN14
                                : (n > 9)  ? FONT_CN16
                                           : FONT_CN22;
            lv_obj_set_style_text_font(s_nm_cand_lbl[i], cf, 0);
            lv_obj_set_hidden(s_nm_cand[i], false);
        } else {
            lv_label_set_text(s_nm_cand_lbl[i], "");
            lv_obj_set_hidden(s_nm_cand[i], true);
        }
    }
    int nav = (pages > 1);
    if (s_nm_page_prev) lv_obj_set_hidden(s_nm_page_prev, !nav);
    if (s_nm_page_next) lv_obj_set_hidden(s_nm_page_next, !nav);
    if (s_nm_page_lbl) {
        if (nav) {
            char pb[24];
            snprintf(pb, sizeof(pb), "%d/%d", s_nm_cand_page + 1, pages);
            lv_label_set_text(s_nm_page_lbl, pb);
            lv_obj_set_hidden(s_nm_page_lbl, false);
        } else {
            lv_label_set_text(s_nm_page_lbl, "");
            lv_obj_set_hidden(s_nm_page_lbl, true);
        }
    }
    if (s_nm_py_lbl) {
        if (s_nm_py[0]) {
            lv_label_set_text(s_nm_py_lbl, s_nm_py);
            lv_obj_set_hidden(s_nm_py_lbl, false);
        } else {
            lv_label_set_text(s_nm_py_lbl, "");
            lv_obj_set_hidden(s_nm_py_lbl, true);
        }
    }
    if (s_nm_ime_hint) {
        if (s_nm_cand_cnt > 0) {
            lv_obj_set_hidden(s_nm_ime_hint, true);
        } else {
            lv_obj_set_hidden(s_nm_ime_hint, false);
            if (s_nm_py[0])
                lv_label_set_text(s_nm_ime_hint, "无匹配拼音，空格可原样输入");
            else
                lv_label_set_text(s_nm_ime_hint,
                    s_nm_ime_cn ? "拼音/全拼/词组/整句输入（如 wenrou、nihaoshijie）"
                                : "英文输入：直接点按字母键输入");
        }
    }
}

static int nm_ime_cand_exists(const char *p, int len)
{
    for (int i = 0; i < s_nm_cand_cnt; i++) {
        if (s_nm_cand_list[i].len == len && memcmp(s_nm_cand_list[i].p, p, len) == 0)
            return 1;
    }
    return 0;
}

static void nm_ime_add_cand(const char *p, int len)
{
    if (!p || len <= 0 || s_nm_cand_cnt >= NM_IME_CAND_MAX) return;
    if (nm_ime_cand_exists(p, len)) return;
    s_nm_cand_list[s_nm_cand_cnt].p = p;
    s_nm_cand_list[s_nm_cand_cnt].len = (uint8_t)len;
    s_nm_cand_cnt++;
}

#define NM_IME_MAX_TOK 16
static int nm_ime_compose_sentence(void)
{
    int N = (int)strlen(s_nm_py);
    if (N < 2 || N >= 36) return 0;
    int best[40], prev[40], ttype[40], tref[40], tlen[40];
    for (int i = 0; i <= N; i++) {
        best[i] = -1000000;
        prev[i] = -1;
        ttype[i] = -1;
        tref[i] = -1;
        tlen[i] = 0;
    }
    best[0] = 0;
    for (int pos = 0; pos < N; pos++) {
        if (best[pos] < 0) continue;
        char c0 = s_nm_py[pos];
        for (int i = 0; i < NM_PY_SYLLABLE_NUM; i++) {
            const char *py = nm_py_syllables[i].py;
            if (py[0] != c0) continue;
            int l = (int)strlen(py);
            if (pos + l <= N && strncmp(s_nm_py + pos, py, l) == 0) {
                int sc = best[pos] + l * 20 - 10;
                if (sc > best[pos + l]) {
                    best[pos + l] = sc;
                    prev[pos + l] = pos;
                    ttype[pos + l] = 0;
                    tref[pos + l] = i;
                    tlen[pos + l] = l;
                }
            }
        }
        for (int i = 0; i < NM_PY_PHRASE_NUM; i++) {
            const char *py = nm_py_phrases[i].py;
            if (py[0] != c0) continue;
            int l = (int)strlen(py);
            if (l <= 1 || pos + l > N) continue;
            if (strncmp(s_nm_py + pos, py, l) == 0) {
                int sc = best[pos] + l * 20 - 10 + l * 5;
                if (sc > best[pos + l]) {
                    best[pos + l] = sc;
                    prev[pos + l] = pos;
                    ttype[pos + l] = 1;
                    tref[pos + l] = i;
                    tlen[pos + l] = l;
                }
            }
        }
    }
    if (best[N] < 0) return 0;

    int tok_pos[NM_IME_MAX_TOK], tok_kind[NM_IME_MAX_TOK];
    int tok_ref[NM_IME_MAX_TOK], tok_len[NM_IME_MAX_TOK];
    int cnt = 0;
    for (int cur = N; cur > 0; ) {
        int p = prev[cur];
        if (p < 0 || cnt >= NM_IME_MAX_TOK) { cnt = 0; break; }
        tok_pos[cnt] = p;
        tok_kind[cnt] = ttype[cur];
        tok_ref[cnt] = tref[cur];
        tok_len[cnt] = tlen[cur];
        cnt++;
        cur = p;
    }
    if (cnt <= 1) return 0;
    for (int i = 0; i < cnt / 2; i++) {
        int j = cnt - 1 - i;
        int t;
        t = tok_pos[i];  tok_pos[i]  = tok_pos[j];  tok_pos[j]  = t;
        t = tok_kind[i]; tok_kind[i] = tok_kind[j]; tok_kind[j] = t;
        t = tok_ref[i];  tok_ref[i]  = tok_ref[j];  tok_ref[j]  = t;
        t = tok_len[i];  tok_len[i]  = tok_len[j];  tok_len[j]  = t;
    }

    const char *opt_p[NM_IME_MAX_TOK][4];
    int opt_l[NM_IME_MAX_TOK][4];
    int opt_n[NM_IME_MAX_TOK];
    memset(opt_n, 0, sizeof(opt_n));
    for (int t = 0; t < cnt; t++) {
        if (tok_kind[t] == 0) {
            const char *cs = nm_py_syllables[tok_ref[t]].chars;
            int cc = (int)strlen(cs) / 3;
            for (int k = 0; k < cc && opt_n[t] < 4; k++) {
                opt_p[t][opt_n[t]] = cs + k * 3;
                opt_l[t][opt_n[t]] = 3;
                opt_n[t]++;
            }
        } else {
            const char *tx = nm_py_phrases[tok_ref[t]].text;
            opt_p[t][0] = tx;
            opt_l[t][0] = (int)strlen(tx);
            opt_n[t] = 1;
            const char *py = nm_py_phrases[tok_ref[t]].py;
            for (int i = 0; i < NM_PY_PHRASE_NUM && opt_n[t] < 4; i++) {
                if (nm_py_phrases[i].py[0] != py[0]) continue;
                if (strcmp(nm_py_phrases[i].py, py) != 0) continue;
                const char *t2 = nm_py_phrases[i].text;
                int l2 = (int)strlen(t2);
                int dup = 1;
                for (int k = 0; k < opt_n[t]; k++) {
                    if (opt_l[t][k] == l2 && memcmp(opt_p[t][k], t2, l2) == 0) { dup = 0; break; }
                }
                if (dup) {
                    opt_p[t][opt_n[t]] = t2;
                    opt_l[t][opt_n[t]] = l2;
                    opt_n[t]++;
                }
            }
        }
        if (opt_n[t] == 0) return 0;
    }

    int choice[NM_IME_MAX_TOK];
    for (int t = 0; t < cnt; t++) choice[t] = 0;
    int generated = 0;
    for (int t = -1; t < cnt && generated < 12 && s_nm_comp_cnt < 14; t++) {
        int maxk = (t < 0) ? 1 : opt_n[t];
        for (int k = 0; k < maxk && generated < 12 && s_nm_comp_cnt < 14; k++) {
            if (t >= 0) choice[t] = k;
            char *buf = s_nm_comp_buf[s_nm_comp_cnt];
            int o = 0;
            for (int i = 0; i < cnt; i++) {
                int ci = (i == t) ? k : choice[i];
                int l = opt_l[i][ci];
                if (o + l < 78) {
                    memcpy(buf + o, opt_p[i][ci], l);
                    o += l;
                }
            }
            buf[o] = '\0';
            int before = s_nm_cand_cnt;
            nm_ime_add_cand(buf, o);
            if (s_nm_cand_cnt > before) s_nm_comp_cnt++;
            generated++;
            if (t >= 0) choice[t] = 0;
        }
    }
    return generated;
}

static void nm_ime_match(void)
{
    s_nm_comp_cnt = 0;
    int n = (int)strlen(s_nm_py);
    if (n <= 0) return;

    int exact_syl = 0, exact_phr = 0, syl_idx = -1;
    char c0 = s_nm_py[0];

    for (int i = 0; i < NM_PY_PHRASE_NUM && s_nm_cand_cnt < NM_IME_CAND_MAX; i++) {
        if (nm_py_phrases[i].py[0] != c0) continue;
        if (strcmp(nm_py_phrases[i].py, s_nm_py) == 0) {
            nm_ime_add_cand(nm_py_phrases[i].text, (int)strlen(nm_py_phrases[i].text));
            exact_phr++;
        }
    }
    for (int i = 0; i < NM_PY_SYLLABLE_NUM; i++) {
        if (nm_py_syllables[i].py[0] != c0) continue;
        if (strcmp(nm_py_syllables[i].py, s_nm_py) == 0) {
            exact_syl = 1;
            syl_idx = i;
            break;
        }
    }
    if (!exact_syl && !exact_phr) {
        (void)nm_ime_compose_sentence();
    }
    int added_phr = 0;
    for (int i = 0; i < NM_PY_PHRASE_NUM && added_phr < 12 && s_nm_cand_cnt < NM_IME_CAND_MAX; i++) {
        const char *py = nm_py_phrases[i].py;
        if (py[0] != c0) continue;
        if ((int)strlen(py) > n && strncmp(py, s_nm_py, n) == 0) {
            nm_ime_add_cand(nm_py_phrases[i].text, (int)strlen(nm_py_phrases[i].text));
            added_phr++;
        }
    }
    if (exact_syl && syl_idx >= 0) {
        const char *cs = nm_py_syllables[syl_idx].chars;
        int cnt = (int)strlen(cs) / 3;
        for (int k = 0; k < cnt && s_nm_cand_cnt < NM_IME_CAND_MAX; k++)
            nm_ime_add_cand(cs + k * 3, 3);
    }
    if (!exact_syl && s_nm_cand_cnt == 0) {
        int added = 0;
        for (int i = 0; i < NM_PY_SYLLABLE_NUM && added < 24 && s_nm_cand_cnt < NM_IME_CAND_MAX; i++) {
            const char *py = nm_py_syllables[i].py;
            if (py[0] != c0) continue;
            if (strncmp(py, s_nm_py, n) == 0) {
                const char *cs = nm_py_syllables[i].chars;
                int cnt = (int)strlen(cs) / 3;
                for (int k = 0; k < cnt && added < 24 && s_nm_cand_cnt < NM_IME_CAND_MAX; k++) {
                    nm_ime_add_cand(cs + k * 3, 3);
                    added++;
                }
            }
        }
    }
}

static void nm_ime_insert_bytes(const char *p, int n)
{
    if (!s_nm_ime_ta || !p || n <= 0) return;
    char buf[32];
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
    memcpy(buf, p, n);
    buf[n] = '\0';
    lv_textarea_add_text(s_nm_ime_ta, buf);
    lv_textarea_set_cursor_pos(s_nm_ime_ta, LV_TEXTAREA_CURSOR_LAST);
}

static void nm_ime_update_mode_ui(void)
{
    for (int i = 0; i < 26; i++) {
        lv_obj_t *btn = s_nm_key_letter[i];
        if (!btn) continue;
        lv_obj_t *lab = lv_obj_get_child(btn, 0);
        if (!lab) continue;
        int upper = (!s_nm_ime_cn && s_nm_ime_caps);
        char s[2];
        s[0] = (char)((upper ? 'A' : 'a') + i);
        s[1] = '\0';
        lv_label_set_text(lab, s);
    }
    if (s_nm_key_lang_lbl) {
        lv_label_set_text(s_nm_key_lang_lbl, "中/英");
        lv_obj_set_style_text_color(s_nm_key_lang_lbl,
            lv_color_hex(s_nm_ime_cn ? NM_RED : 0x5A5A60), 0);
    }
    if (s_nm_key_func_lbl) {
        if (s_nm_ime_cn) {
            lv_label_set_text(s_nm_key_func_lbl, "清空");
            lv_obj_set_style_text_color(s_nm_key_func_lbl, lv_color_hex(NM_TEXT), 0);
        } else {
            lv_label_set_text(s_nm_key_func_lbl, "大写");
            lv_obj_set_style_text_color(s_nm_key_func_lbl,
                lv_color_hex(s_nm_ime_caps ? NM_RED : NM_TEXT), 0);
        }
    }
    nm_ime_render_cands();
}

static void nm_ime_clear_py(void)
{
    s_nm_py[0] = '\0';
    s_nm_cand_cnt = 0;
    s_nm_cand_page = 0;
    nm_ime_render_cands();
}

static void nm_ime_commit_comp(void)
{
    if (!s_nm_py[0]) return;
    if (s_nm_cand_cnt > 0)
        nm_ime_insert_bytes(s_nm_cand_list[0].p, s_nm_cand_list[0].len);
    else
        nm_ime_insert_bytes(s_nm_py, (int)strlen(s_nm_py));
    nm_ime_clear_py();
}

static void nm_ime_letter(int idx)
{
    if (idx < 0 || idx >= 26) return;
    if (s_nm_ime_cn) {
        int n = (int)strlen(s_nm_py);
        if (n < (int)sizeof(s_nm_py) - 1) {
            s_nm_py[n] = (char)('a' + idx);
            s_nm_py[n + 1] = '\0';
        }
        s_nm_cand_cnt = 0;
        s_nm_cand_page = 0;
        nm_ime_match();
        nm_ime_render_cands();
    } else {
        char s[2];
        s[0] = (char)((s_nm_ime_caps ? 'A' : 'a') + idx);
        s[1] = '\0';
        nm_ime_insert_bytes(s, 1);
    }
}

static void nm_ime_backspace(void)
{
    if (s_nm_ime_cn && s_nm_py[0]) {
        size_t n = strlen(s_nm_py);
        if (n > 0) s_nm_py[n - 1] = '\0';
        s_nm_cand_cnt = 0;
        s_nm_cand_page = 0;
        if (s_nm_py[0]) nm_ime_match();
        nm_ime_render_cands();
    } else if (s_nm_ime_ta) {
        lv_textarea_delete_char(s_nm_ime_ta);
        lv_textarea_set_cursor_pos(s_nm_ime_ta, LV_TEXTAREA_CURSOR_LAST);
    }
}

static void nm_ime_space(void)
{
    if (s_nm_ime_cn && s_nm_py[0]) {
        nm_ime_commit_comp();
        return;
    }
    nm_ime_insert_bytes(" ", 1);
}

static void nm_ime_close(void)
{
    s_nm_py[0] = '\0';
    s_nm_cand_cnt = 0;
    s_nm_cand_page = 0;
    if (s_nm_ime_ta) lv_obj_remove_state(s_nm_ime_ta, LV_STATE_FOCUSED);
    if (s_nm_ime_scr) lv_obj_set_hidden(s_nm_ime_scr, true);
}

static void nm_ime_open(void)
{
    if (!s_nm_ime_scr) return;
    s_nm_ime_cn = 1;
    s_nm_ime_caps = 0;
    s_nm_py[0] = '\0';
    s_nm_cand_cnt = 0;
    s_nm_cand_page = 0;
    if (s_nm_ime_ta) {
        lv_textarea_set_text(s_nm_ime_ta, s_nm_search_kw);
        lv_textarea_set_cursor_pos(s_nm_ime_ta, LV_TEXTAREA_CURSOR_LAST);
        lv_obj_add_state(s_nm_ime_ta, LV_STATE_FOCUSED);
    }
    lv_obj_set_hidden(s_nm_ime_scr, false);
    lv_obj_move_foreground(s_nm_ime_scr);
    nm_ime_update_mode_ui();
}

static void nm_do_search(const char *kw)
{
    if (!kw) return;
    while (*kw == ' ') kw++;
    if (!kw[0]) return;
    snprintf(s_nm_search_kw, sizeof(s_nm_search_kw), "%s", kw);
    if (s_nm_search_lbl) {
        lv_label_set_text(s_nm_search_lbl, s_nm_search_kw);
        lv_obj_set_style_text_color(s_nm_search_lbl, lv_color_hex(NM_TEXT), 0);
    }
    nm_tab_switch(2);
    if (s_nm_page[2]) lv_obj_scroll_to_y(s_nm_page[2], 0, LV_ANIM_ON);
    char msg[96];
    snprintf(msg, sizeof(msg), "正在搜索「%.32s」…", s_nm_search_kw);
    nm_toast_show(msg);
    s_nm_search_pending = true;   /* W14：搜索完成后自动跳到独立搜索结果页 */
    s_nm_search_started = false;
    s_nm_search_base_ver = s_om_tmp.list_version;
    online_music_search(s_nm_search_kw);
}

static void nm_ime_submit(void)
{
    if (!s_nm_ime_ta) return;
    if (s_nm_ime_cn && s_nm_py[0]) nm_ime_commit_comp();
    const char *raw = lv_textarea_get_text(s_nm_ime_ta);
    char q[48];
    int qi = 0;
    while (raw && *raw == ' ') raw++;
    while (raw && *raw && qi < (int)sizeof(q) - 1) q[qi++] = *raw++;
    while (qi > 0 && q[qi - 1] == ' ') qi--;
    q[qi] = '\0';
    if (!q[0]) {
        nm_toast_show("请输入搜索内容");
        return;
    }
    nm_ime_close();
    nm_do_search(q);
}

static void nm_ime_cancel_cb(lv_event_t *e)
{
    (void)e;
    nm_ime_close();
}

static void nm_ime_cand_cb(lv_event_t *e)
{
    int slot = (int)(intptr_t)lv_event_get_user_data(e);
    int idx = s_nm_cand_page * 6 + slot;
    if (idx >= 0 && idx < s_nm_cand_cnt)
        nm_ime_insert_bytes(s_nm_cand_list[idx].p, s_nm_cand_list[idx].len);
    nm_ime_clear_py();
}

static void nm_ime_page_cb(lv_event_t *e)
{
    int dir = (int)(intptr_t)lv_event_get_user_data(e);
    s_nm_cand_page += dir;
    nm_ime_render_cands();
}

static void nm_ime_letter_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    nm_ime_letter(idx);
}

static void nm_ime_special_cb(lv_event_t *e)
{
    int code = (int)(intptr_t)lv_event_get_user_data(e);
    switch (code) {
    case NM_KEY_BACKSPACE:
        nm_ime_backspace();
        break;
    case NM_KEY_SPACE:
        nm_ime_space();
        break;
    case NM_KEY_SEARCH:
        nm_ime_submit();
        break;
    case NM_KEY_LANG:
        s_nm_ime_cn = !s_nm_ime_cn;
        s_nm_ime_caps = 0;
        s_nm_py[0] = '\0';
        s_nm_cand_cnt = 0;
        s_nm_cand_page = 0;
        nm_ime_update_mode_ui();
        break;
    case NM_KEY_FUNC:
        if (s_nm_ime_cn) {
            s_nm_py[0] = '\0';
            s_nm_cand_cnt = 0;
            s_nm_cand_page = 0;
            if (s_nm_ime_ta) lv_textarea_set_text(s_nm_ime_ta, "");
            nm_ime_render_cands();
        } else {
            s_nm_ime_caps = !s_nm_ime_caps;
            nm_ime_update_mode_ui();
        }
        break;
    default:
        break;
    }
}

static void nm_ime_chip_cb(lv_event_t *e)
{
    const char *kw = (const char *)lv_event_get_user_data(e);
    if (!s_nm_ime_ta) return;
    s_nm_py[0] = '\0';
    s_nm_cand_cnt = 0;
    s_nm_cand_page = 0;
    lv_textarea_set_text(s_nm_ime_ta, kw ? kw : "");
    nm_ime_submit();
}

static lv_obj_t *nm_ime_key(lv_obj_t *parent, int x, int y, int w, int h,
                            const char *txt, lv_event_cb_t cb, void *ud, int special)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_bg_color(b, lv_color_hex(special == 2 ? NM_RED : (special == 1 ? 0xE4E6EA : 0xFFFFFF)), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(special == 2 ? NM_RED_LO : 0xD9DCE2), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_outline_width(b, 0, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *lab = lv_label_create(b);
    lv_label_set_text(lab, txt);
    bool icon = txt && ((unsigned char)txt[0] == 0xEF);
    lv_obj_set_style_text_font(lab, icon ? FONT_ICON : FONT_CN16, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(special == 2 ? 0xFFFFFF : NM_TEXT), 0);
    lv_obj_center(lab);
    return b;
}

static void nm_ime_build(lv_obj_t *parent)
{
    lv_obj_t *ov = nm_box(parent, 0, 0, UI_W, UI_H, NM_BG, 0);
    lv_obj_set_clickable(ov, true);
    lv_obj_set_scroll_dir(ov, LV_DIR_NONE);
    lv_obj_set_hidden(ov, true);
    s_nm_ime_scr = ov;

    /* 顶部：搜索输入框 + 取消 */
    lv_obj_t *ta = lv_textarea_create(ov);
    lv_obj_set_pos(ta, 16, 10);
    lv_obj_set_size(ta, 676, 44);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_placeholder_text(ta, "搜索歌曲、歌手、歌单");
    lv_textarea_set_max_length(ta, 32);
    lv_obj_set_style_bg_color(ta, lv_color_hex(NM_SOFT), 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ta, 22, 0);
    lv_obj_set_style_border_color(ta, lv_color_hex(NM_RED), 0);
    lv_obj_set_style_border_width(ta, 1, 0);
    lv_obj_set_style_pad_left(ta, 20, 0);
    lv_obj_set_style_pad_right(ta, 16, 0);
    lv_obj_set_style_pad_top(ta, 10, 0);
    lv_obj_set_style_pad_bottom(ta, 10, 0);
    lv_obj_set_style_text_font(ta, FONT_CN16, 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(NM_TEXT), 0);
    lv_obj_set_style_text_color(ta, lv_color_hex(NM_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(ta, lv_color_hex(NM_RED), LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_set_style_width(ta, 2, LV_PART_CURSOR);
    lv_obj_set_clickable(ta, false);
    s_nm_ime_ta = ta;

    lv_obj_t *cancel = lv_btn_create(ov);
    lv_obj_set_pos(cancel, 702, 10);
    lv_obj_set_size(cancel, 84, 44);
    lv_obj_set_style_bg_opa(cancel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(cancel, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(cancel, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_border_width(cancel, 0, 0);
    lv_obj_set_style_shadow_width(cancel, 0, 0);
    lv_obj_set_style_radius(cancel, 22, 0);
    lv_obj_set_style_pad_all(cancel, 0, 0);
    lv_obj_add_event_cb(cancel, nm_ime_cancel_cb, LV_EVENT_CLICKED, NULL);
    nm_label_center(cancel, "取消", FONT_CN16, NM_TEXT);

    /* 常用搜索 */
    nm_label(ov, "常用搜索", 20, 72, 200, 22, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    static const char *const ckw[4] = { "周杰伦", "林俊杰", "陈奕迅", "邓紫棋" };
    static const int ckwx[4] = { 20, 116, 212, 308 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *chip = nm_box(ov, ckwx[i], 100, 86, 40, NM_SOFT, 20);
        lv_obj_set_clickable(chip, true);
        lv_obj_set_style_bg_color(chip, lv_color_hex(NM_SOFT2), LV_STATE_PRESSED);
        lv_obj_set_ext_click_area(chip, 4);
        lv_obj_add_event_cb(chip, nm_ime_chip_cb, LV_EVENT_CLICKED, (void *)ckw[i]);
        nm_label_center(chip, ckw[i], FONT_CN14, 0x5A5A60);
    }
    nm_label(ov, "中文：全拼输入，支持全部 GB2312 单字、一万词组与整句组合（如 nihaoshijie → 你好世界）",
             20, 158, 760, 22, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    nm_label(ov, "英文：点「中/英」切换后直接输入；右下角「搜索」提交",
             20, 184, 760, 22, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);

    /* 键盘区 */
    lv_obj_t *kb = nm_box(ov, 0, 236, UI_W, 244, 0xF2F3F5, 0);
    lv_obj_set_clickable(kb, true);

    nm_box(kb, 0, 0, UI_W, 46, NM_BG, 0);
    nm_box(kb, 0, 45, UI_W, 1, 0xE4E6EA, 0);

    s_nm_py_lbl = lv_label_create(kb);
    lv_obj_set_pos(s_nm_py_lbl, 8, 9);
    lv_obj_set_size(s_nm_py_lbl, 106, 28);
    lv_label_set_long_mode(s_nm_py_lbl, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_nm_py_lbl, "");
    lv_obj_set_style_text_font(s_nm_py_lbl, FONT_EN16, 0);
    lv_obj_set_style_text_color(s_nm_py_lbl, lv_color_hex(NM_RED), 0);
    lv_obj_set_hidden(s_nm_py_lbl, true);

    s_nm_ime_hint = lv_label_create(kb);
    lv_obj_set_pos(s_nm_ime_hint, 118, 8);
    lv_obj_set_size(s_nm_ime_hint, 580, 30);
    lv_label_set_long_mode(s_nm_ime_hint, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_nm_ime_hint, "拼音/全拼/词组/整句输入（如 wenrou、zhoujielun）");
    lv_obj_set_style_text_font(s_nm_ime_hint, FONT_CN14, 0);
    lv_obj_set_style_text_color(s_nm_ime_hint, lv_color_hex(NM_SUB), 0);
    lv_obj_set_style_text_align(s_nm_ime_hint, LV_TEXT_ALIGN_CENTER, 0);

    for (int i = 0; i < 6; i++) {
        lv_obj_t *cb = nm_cont(kb, 118 + i * 92, 5, 88, 36);
        lv_obj_set_style_radius(cb, 8, 0);
        lv_obj_set_clickable(cb, true);
        lv_obj_set_style_bg_color(cb, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(cb, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(cb, nm_ime_cand_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *cl = lv_label_create(cb);
        lv_label_set_text(cl, "");
        lv_obj_set_style_text_font(cl, FONT_CN22, 0);
        lv_obj_set_style_text_color(cl, lv_color_hex(NM_TEXT), 0);
        lv_obj_set_size(cl, 84, 30);
        lv_label_set_long_mode(cl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(cl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(cl);
        s_nm_cand[i] = cb;
        s_nm_cand_lbl[i] = cl;
        lv_obj_set_hidden(cb, true);
    }

    lv_obj_t *prev = nm_cont(kb, 672, 5, 34, 36);
    lv_obj_set_style_radius(prev, 8, 0);
    lv_obj_set_clickable(prev, true);
    lv_obj_set_style_bg_color(prev, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(prev, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(prev, nm_ime_page_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
    nm_label_center(prev, LV_SYMBOL_LEFT, FONT_ICON, NM_SUB);
    lv_obj_set_hidden(prev, true);
    s_nm_page_prev = prev;

    s_nm_page_lbl = lv_label_create(kb);
    lv_obj_set_pos(s_nm_page_lbl, 708, 11);
    lv_obj_set_size(s_nm_page_lbl, 46, 24);
    lv_label_set_text(s_nm_page_lbl, "");
    lv_obj_set_style_text_font(s_nm_page_lbl, FONT_EN16, 0);
    lv_obj_set_style_text_color(s_nm_page_lbl, lv_color_hex(NM_SUB), 0);
    lv_obj_set_style_text_align(s_nm_page_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_hidden(s_nm_page_lbl, true);

    lv_obj_t *next = nm_cont(kb, 758, 5, 34, 36);
    lv_obj_set_style_radius(next, 8, 0);
    lv_obj_set_clickable(next, true);
    lv_obj_set_style_bg_color(next, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(next, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(next, nm_ime_page_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
    nm_label_center(next, LV_SYMBOL_RIGHT, FONT_ICON, NM_SUB);
    lv_obj_set_hidden(next, true);
    s_nm_page_next = next;

    /* 键盘四行 */
    const char *r1 = "qwertyuiop";
    for (int i = 0; i < 10; i++) {
        int idx = r1[i] - 'a';
        lv_obj_t *b = nm_ime_key(kb, 8 + i * 68, 52, 62, 42, (char[]){ r1[i], 0 },
                                 nm_ime_letter_cb, (void *)(intptr_t)idx, 0);
        s_nm_key_letter[idx] = b;
    }
    nm_ime_key(kb, 688, 52, 104, 42, LV_SYMBOL_BACKSPACE, nm_ime_special_cb,
               (void *)(intptr_t)NM_KEY_BACKSPACE, 1);

    const char *r2 = "asdfghjkl";
    for (int i = 0; i < 9; i++) {
        int idx = r2[i] - 'a';
        lv_obj_t *b = nm_ime_key(kb, 97 + i * 68, 100, 62, 42, (char[]){ r2[i], 0 },
                                 nm_ime_letter_cb, (void *)(intptr_t)idx, 0);
        s_nm_key_letter[idx] = b;
    }

    s_nm_key_lang = nm_ime_key(kb, 112, 148, 100, 42, "中/英", nm_ime_special_cb,
                               (void *)(intptr_t)NM_KEY_LANG, 1);
    s_nm_key_lang_lbl = lv_obj_get_child(s_nm_key_lang, 0);

    const char *r3 = "zxcvbnm";
    for (int i = 0; i < 7; i++) {
        int idx = r3[i] - 'a';
        lv_obj_t *b = nm_ime_key(kb, 218 + i * 68, 148, 62, 42, (char[]){ r3[i], 0 },
                                 nm_ime_letter_cb, (void *)(intptr_t)idx, 0);
        s_nm_key_letter[idx] = b;
    }

    s_nm_key_func = nm_ime_key(kb, 78, 196, 100, 42, "清空", nm_ime_special_cb,
                               (void *)(intptr_t)NM_KEY_FUNC, 1);
    s_nm_key_func_lbl = lv_obj_get_child(s_nm_key_func, 0);
    nm_ime_key(kb, 184, 196, 400, 42, "空格", nm_ime_special_cb,
               (void *)(intptr_t)NM_KEY_SPACE, 0);
    nm_ime_key(kb, 590, 196, 132, 42, "搜索", nm_ime_special_cb,
               (void *)(intptr_t)NM_KEY_SEARCH, 2);

    nm_ime_update_mode_ui();
}

/* ============================================================
 *  S2：长按操作面板（播放 / 缓存 / 喜欢）+ S3：网络诊断面板
 * ============================================================ */
static void nm_sheet_close(void)
{
    if (s_nm_sheet) lv_obj_set_hidden(s_nm_sheet, true);
    s_nm_sheet_idx = -1;
}

static void nm_sheet_mask_cb(lv_event_t *e)
{
    (void)e;
    nm_sheet_close();
}

static void nm_sheet_card_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void nm_sheet_play_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_nm_sheet_idx >= 0) online_music_play_index(s_nm_sheet_idx);
    nm_sheet_close();
}

static void nm_sheet_cache_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_nm_sheet_idx >= 0) {
        online_music_cache_index(s_nm_sheet_idx);
        nm_toast_show("已加入缓存任务");
    }
    nm_sheet_close();
}

static void nm_sheet_like_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_nm_sheet_idx >= 0) online_music_toggle_like(s_nm_sheet_idx);
    nm_sheet_close();
}

static lv_obj_t *s_nm_sheet_title = NULL;

static void nm_sheet_open(int idx)
{
    if (idx < 0 || idx >= s_nm_song_cnt) return;
    if (!s_nm_sheet) {
        lv_obj_t *top = lv_layer_top();
        if (!top) return;
        s_nm_sheet = nm_box(top, 0, 0, UI_W, UI_H, 0x000000, 0);
        lv_obj_set_style_bg_opa(s_nm_sheet, LV_OPA_40, 0);
        lv_obj_set_clickable(s_nm_sheet, true);
        lv_obj_add_event_cb(s_nm_sheet, nm_sheet_mask_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *card = nm_box(s_nm_sheet, 40, 292, 720, 168, 0xFFFFFF, 18);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, nm_sheet_card_cb, LV_EVENT_CLICKED, NULL);
        s_nm_sheet_title = nm_label(card, "", 24, 14, 672, 26, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(s_nm_sheet_title, LV_LABEL_LONG_MODE_DOTS);
        static const char *const txts[3] = { "播放", "下载缓存", "喜欢 / 取消喜欢" };
        lv_event_cb_t cbs[3] = { nm_sheet_play_cb, nm_sheet_cache_cb, nm_sheet_like_cb };
        for (int i = 0; i < 3; i++) {
            lv_obj_t *b = nm_box(card, 24 + i * 232, 66, 208, 74, NM_SOFT, 14);
            lv_obj_set_clickable(b, true);
            lv_obj_set_style_bg_color(b, lv_color_hex(0xE6E7EB), LV_STATE_PRESSED);
            lv_obj_add_event_cb(b, cbs[i], LV_EVENT_CLICKED, NULL);
            lv_obj_t *ic = nm_box(b, 92, 12, 24, 24, i == 0 ? NM_RED : (i == 1 ? 0x2E9E5B : NM_RED ), 12);
            (void)ic;
            nm_label(b, txts[i], 0, 42, 208, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_CENTER);
        }
    }
    s_nm_sheet_idx = idx;
    if (s_nm_sheet_title) lv_label_set_text(s_nm_sheet_title, s_nm_songs[idx].name);
    lv_obj_set_hidden(s_nm_sheet, false);
    lv_obj_move_foreground(s_nm_sheet);
}

static void nm_net_mask_cb(lv_event_t *e)
{
    (void)e;
    if (s_nm_net_panel) lv_obj_set_hidden(s_nm_net_panel, true);
}

static void nm_net_card_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void nm_net_panel_refresh(void)
{
    if (!s_nm_net_panel_txt || !s_nm_net_panel || lv_obj_is_hidden(s_nm_net_panel)) return;
    static wifi_mgr_snapshot_t w;
    wifi_mgr_get_snapshot(&w);
    char base[128] = "";
    online_music_get_base(base, sizeof(base));
    const char *wifi_txt = "未开启";
    if (w.on) {
        if (w.state == WIFI_MGR_STATE_CONNECTED) wifi_txt = "已连接";
        else if (w.state == WIFI_MGR_STATE_CONNECTING) wifi_txt = "连接中";
        else if (w.state == WIFI_MGR_STATE_FAILED) wifi_txt = "连接失败";
        else wifi_txt = "未配置";
    }
    char ns[64];
    switch (s_om_tmp.net_state) {
    case OM_NET_ONLINE: snprintf(ns, sizeof(ns), "在线（延迟 %d ms）", s_om_tmp.net_latency_ms); break;
    case OM_NET_NO_UPSTREAM: snprintf(ns, sizeof(ns), "网关正常，网易云上游异常"); break;
    case OM_NET_NO_GATEWAY: snprintf(ns, sizeof(ns), "WiFi 已连接，服务器不可达"); break;
    case OM_NET_OFFLINE: snprintf(ns, sizeof(ns), "WiFi 未连接"); break;
    default: snprintf(ns, sizeof(ns), "检测中…"); break;
    }
    char acct[72];
    if (s_om_tmp.logged_in) snprintf(acct, sizeof(acct), "已登录（%.24s）", s_om_tmp.nickname);
    else snprintf(acct, sizeof(acct), "未登录（在账号页扫码登录）");
    char txt[768];
    snprintf(txt, sizeof(txt),
             "WiFi：%.16s（%.24s）\n信号：%d dBm\n\n网关：%.64s\n网络：%.48s\n\n账号：%.64s\n\n最近提示：%.56s",
             wifi_txt, (w.on && w.state == WIFI_MGR_STATE_CONNECTED) ? w.ssid : "-", w.rssi,
             base, ns, acct, s_om_tmp.msg[0] ? s_om_tmp.msg : "无");
    lv_label_set_text(s_nm_net_panel_txt, txt);
}

static void nm_net_panel_close_cb(lv_event_t *e)
{
    (void)e;
    if (s_nm_net_panel) lv_obj_set_hidden(s_nm_net_panel, true);
}

static void nm_net_panel_probe_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    online_music_probe_net();
    nm_toast_show("正在重新检测网络…");
    nm_net_panel_refresh();
}

static void nm_net_panel_open(void)
{
    if (!s_nm_net_panel) {
        lv_obj_t *top = lv_layer_top();
        if (!top) return;
        s_nm_net_panel = nm_box(top, 0, 0, UI_W, UI_H, 0x000000, 0);
        lv_obj_set_style_bg_opa(s_nm_net_panel, LV_OPA_40, 0);
        lv_obj_set_clickable(s_nm_net_panel, true);
        lv_obj_add_event_cb(s_nm_net_panel, nm_net_mask_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *card = nm_box(s_nm_net_panel, 48, 58, 704, 364, 0xFFFFFF, 18);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, nm_net_card_cb, LV_EVENT_CLICKED, NULL);
        nm_label(card, "网络诊断", 24, 16, 300, 28, FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        s_nm_net_panel_txt = nm_label(card, "检测中…", 24, 58, 656, 212, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(s_nm_net_panel_txt, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_t *pb = nm_box(card, 24, 296, 300, 44, NM_SOFT, 22);
        lv_obj_set_clickable(pb, true);
        lv_obj_add_event_cb(pb, nm_net_panel_probe_cb, LV_EVENT_CLICKED, NULL);
        nm_label_center(pb, "重新检测", FONT_CN14, NM_TEXT);
        lv_obj_t *cb = nm_box(card, 340, 296, 340, 44, NM_RED, 22);
        lv_obj_set_clickable(cb, true);
        lv_obj_add_event_cb(cb, nm_net_panel_close_cb, LV_EVENT_CLICKED, NULL);
        nm_label_center(cb, "关闭", FONT_CN14, 0xFFFFFF);
    }
    lv_obj_set_hidden(s_nm_net_panel, false);
    lv_obj_move_foreground(s_nm_net_panel);
    nm_net_panel_refresh();
}

static void nm_net_chip_cb(lv_event_t *e)
{
    (void)e;
    nm_net_panel_open();
}

static void nm_net_update_chip(const om_snapshot_t *os)
{
    if (!s_nm_net_lbl) return;
    const char *txt = "检测中";
    uint32_t col = 0x8A8A8E;
    switch (os->net_state) {
    case OM_NET_ONLINE: txt = "在线"; col = 0x2E9E5B; break;
    case OM_NET_NO_UPSTREAM: txt = "服务异常"; col = 0xE08A00; break;
    case OM_NET_NO_GATEWAY: txt = "服务器未连接"; col = 0xE08A00; break;
    case OM_NET_OFFLINE: txt = "未连接网络"; col = NM_RED; break;
    default: txt = "检测中"; col = 0x8A8A8E; break;
    }
    set_label_if_changed(s_nm_net_lbl, txt);
    lv_obj_set_style_text_color(s_nm_net_lbl, lv_color_hex(col), 0);
    if (s_nm_net_dot) lv_obj_set_style_bg_color(s_nm_net_dot, lv_color_hex(col), 0);
    if (s_nm_net_panel && !lv_obj_is_hidden(s_nm_net_panel)) nm_net_panel_refresh();
}

/* ============================================================
 *  搜索页回调
 * ============================================================ */
static void nm_search_bar_cb(lv_event_t *e)
{
    (void)e;
    nm_ime_open();
}

static void nm_search_kw_cb(lv_event_t *e)
{
    const char *kw = (const char *)lv_event_get_user_data(e);
    if (kw && kw[0]) nm_do_search(kw);
}

static void nm_hist_kw_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < s_om_tmp.history_count) {
        char kw[40];
        snprintf(kw, sizeof(kw), "%s", s_om_tmp.history[idx]);
        nm_do_search(kw);
    }
}

static void nm_hot_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < s_om_tmp.hot_count) {
        char kw[64];
        snprintf(kw, sizeof(kw), "%s", s_om_tmp.hot[idx].name);
        nm_do_search(kw);
    }
}

static void nm_hist_clear_cb(lv_event_t *e)
{
    (void)e;
    online_music_clear_search_history();
    nm_toast_show("已清除搜索历史");
}

static void nm_chip_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_nm_pl_filter = idx;
    nm_tab_switch(1);
    for (int i = 0; i < 2; i++) {
        if (!s_nm_chip[i]) continue;
        lv_obj_set_style_bg_color(s_nm_chip[i],
            lv_color_hex(i == idx ? NM_RED_PALE : NM_SOFT), 0);
        lv_obj_t *l = lv_obj_get_child(s_nm_chip[i], 0);
        if (l) lv_obj_set_style_text_color(l, lv_color_hex(i == idx ? NM_RED : NM_SUB), 0);
    }
    if (s_nm_pl_empty) lv_obj_set_hidden(s_nm_pl_empty, true);
    if (idx == 0) online_music_show_playlists();
    else online_music_show_top_playlists();
}

static void nm_open_cached_detail_cb(lv_event_t *e)
{
    (void)e;
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "c");
    online_music_show_cached();
    nm_open_detail_cb(NULL);
}

static void nm_open_history_cb(lv_event_t *e)
{
    (void)e;
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "h");
    online_music_open_history();
    nm_open_detail_cb(NULL);
}

static void nm_open_liked_cb(lv_event_t *e)
{
    (void)e;
    if (!s_om_tmp.logged_in) {
        nm_toast_show("请先扫码登录后查看我喜欢的音乐");
        return;
    }
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "l");
    online_music_open_liked();
    nm_open_detail_cb(NULL);
}

static void nm_daily_hero_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (!s_om_tmp.logged_in) {
        nm_toast_show("登录后查看每日推荐，已打开热歌榜");
        nm_open_hot_detail_cb(NULL);
        return;
    }
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "d");
    online_music_open_daily();
    nm_open_detail_cb(NULL);
}

/* ============================================================
 *  主页：推荐 / 歌单 / 搜索 / 账号 四页
 * ============================================================ */
static void nm_build_recommend(lv_obj_t *pg)
{
    lv_obj_t *c = nm_page_content(pg, 712);

    /* 每日推荐主视觉卡 */
    lv_obj_t *hero = nm_box(c, 16, 8, 768, 108, NM_RED_HI, 16);
    lv_obj_set_style_bg_grad_color(hero, lv_color_hex(NM_RED_LO), 0);
    lv_obj_set_style_bg_grad_dir(hero, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_shadow_color(hero, lv_color_hex(NM_RED), 0);
    lv_obj_set_style_shadow_width(hero, 10, 0);
    lv_obj_set_style_shadow_opa(hero, 24, 0);
    lv_obj_set_style_shadow_offset_y(hero, 6, 0);
    lv_obj_set_clickable(hero, true);
    lv_obj_add_event_cb(hero, nm_daily_hero_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cal = nm_box(hero, 16, 18, 58, 72, 0xFFFFFF, 10);
    time_t now = time(NULL);
    struct tm *tmv = localtime(&now);
    int mon = tmv ? tmv->tm_mon + 1 : 12;
    int day = tmv ? tmv->tm_mday : 30;
    char dbuf[16];
    snprintf(dbuf, sizeof(dbuf), "%d月", mon);
    nm_label(cal, dbuf, 0, 6, 58, 16, FONT_CN14, NM_RED, LV_TEXT_ALIGN_CENTER);
    snprintf(dbuf, sizeof(dbuf), "%d", day);
    nm_label(cal, dbuf, 0, 20, 58, 42, FONT_EN40, NM_TEXT, LV_TEXT_ALIGN_CENTER);

    nm_label(hero, "每日推荐", 92, 22, 420, 26, FONT_CN16, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *hsub = nm_label(hero, "根据你的口味每天更新 · 点击查看", 92, 54, 420, 18,
                              FONT_CN14, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_opa(hsub, LV_OPA_80, 0);

    lv_obj_t *hplay = nm_box(hero, 716, 16, 36, 36, 0xFFFFFF, 18);
    lv_obj_set_style_bg_opa(hplay, LV_OPA_90, 0);
    lv_obj_set_clickable(hplay, true);
    lv_obj_add_event_cb(hplay, nm_daily_hero_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *hpi = nm_label_center(hplay, LV_SYMBOL_PLAY, FONT_ICON, NM_RED);
    lv_obj_align(hpi, LV_ALIGN_CENTER, 2, 0);

    /* 为你推荐（横向滚动，真实 /personalized 数据） */
    nm_label(c, "为你推荐", 16, 128, 200, 26, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *more = nm_label(c, "更多", 720, 132, 64, 18, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_RIGHT);
    lv_obj_set_clickable(more, true);
    lv_obj_set_ext_click_area(more, 8);
    lv_obj_add_event_cb(more, nm_chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);

    lv_obj_t *hscroll = lv_obj_create(c);
    lv_obj_set_pos(hscroll, 0, 156);
    lv_obj_set_size(hscroll, 800, 168);
    lv_obj_set_style_bg_opa(hscroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hscroll, 0, 0);
    lv_obj_set_style_shadow_width(hscroll, 0, 0);
    lv_obj_set_style_pad_all(hscroll, 0, 0);
    lv_obj_set_style_radius(hscroll, 0, 0);
    lv_obj_set_scroll_dir(hscroll, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(hscroll, LV_SCROLLBAR_MODE_OFF);
    s_nm_rec_hc = nm_cont(hscroll, 0, 0, 400, 168);

    /* 热门歌手（动态） */
    nm_label(c, "热门歌手", 16, 338, 200, 26, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    s_nm_artist_hc = nm_cont(c, 0, 366, 800, 96);

    /* 最近常听（本地播放记录） */
    nm_label(c, "最近常听", 16, 470, 200, 26, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    s_nm_recent_box = nm_cont(c, 0, 498, 800, 200);
}

/* ---------------- 页签 1：歌单 ---------------- */
static void nm_build_playlists(lv_obj_t *pg)
{
    lv_obj_t *c = nm_page_content(pg, 760);
    s_nm_pl_content = c;

    static const char *const qt[2] = { "最近播放", "本地/缓存" };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *card = nm_box(c, 16 + i * 108, 8, 100, 72, NM_SOFT, 14);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, i == 0 ? nm_open_history_cb : nm_open_cached_detail_cb,
                            LV_EVENT_CLICKED, NULL);
        lv_obj_t *ic = nm_box(card, 34, 8, 32, 32, 0xFFFFFF, 16);
        if (i == 0) {
            lv_obj_t *ring = nm_cont(ic, 7, 7, 18, 18);
            lv_obj_set_style_border_color(ring, lv_color_hex(0x5A5A60), 0);
            lv_obj_set_style_border_width(ring, 2, 0);
            lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
            nm_box(ic, 15, 9, 2, 7, 0x5A5A60, 1);
            nm_box(ic, 16, 15, 4, 2, 0x5A5A60, 1);
        } else {
            nm_label_center(ic, LV_SYMBOL_DOWNLOAD, FONT_ICON, 0x5A5A60);
        }
        nm_label(card, qt[i], 0, 44, 100, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_CENTER);
    }

    /* 我喜欢的音乐 */
    lv_obj_t *liked = nm_box(c, 236, 8, 548, 72, NM_RED_HI, 16);
    lv_obj_set_style_bg_grad_color(liked, lv_color_hex(NM_RED_LO), 0);
    lv_obj_set_style_bg_grad_dir(liked, LV_GRAD_DIR_VER, 0);
    lv_obj_set_clickable(liked, true);
    lv_obj_add_event_cb(liked, nm_open_liked_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lic = nm_box(liked, 14, 18, 36, 36, 0xFFFFFF, 18);
    lv_obj_set_style_bg_opa(lic, LV_OPA_20, 0);
    nm_label_center(lic, "♥", FONT_CN22, 0xFFFFFF);
    nm_label(liked, "我喜欢的音乐", 60, 12, 360, 24, FONT_CN16, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *lsub = nm_label(liked, "喜欢的歌曲都会出现在这里", 60, 38, 360, 18,
                              FONT_CN14, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_opa(lsub, LV_OPA_80, 0);
    lv_obj_t *lplay = nm_box(liked, 498, 18, 36, 36, 0xFFFFFF, 18);
    lv_obj_set_clickable(lplay, true);
    lv_obj_add_event_cb(lplay, nm_open_liked_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lpi = nm_label_center(lplay, LV_SYMBOL_PLAY, FONT_ICON, NM_RED);
    lv_obj_align(lpi, LV_ALIGN_CENTER, 2, 0);

    /* 我的歌单 / 热门歌单 筛选 chip */
    nm_label(c, "歌单", 16, 92, 200, 24, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    static const char *const ft[2] = { "我的", "热门" };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *chip = nm_box(c, 724 - (1 - i) * 68, 84, 60, 40,
                                i == 0 ? NM_RED_PALE : NM_SOFT, 20);
        lv_obj_set_clickable(chip, true);
        lv_obj_set_ext_click_area(chip, 4);
        lv_obj_add_event_cb(chip, nm_chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        nm_label_center(chip, ft[i], FONT_CN14, i == 0 ? NM_RED : NM_SUB);
        s_nm_chip[i] = chip;
    }

    s_nm_pl_grid = nm_cont(c, 0, 0, 800, 588);

    /* 兜底空态（重建时通常用网格内文字提示） */
    s_nm_pl_empty = nm_cont(c, 0, 124, 800, 300);
    nm_label(s_nm_pl_empty, "暂无歌单", 200, 132, 400, 24, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_hidden(s_nm_pl_empty, true);
}

/* ---------------- 页签 2：搜索 ---------------- */
static void nm_build_search(lv_obj_t *pg)
{
    lv_obj_t *c = nm_page_content(pg, 900);
    s_nm_search_content = c;

    lv_obj_t *bar = nm_box(c, 16, 8, 768, 44, NM_SOFT, 22);
    lv_obj_set_clickable(bar, true);
    lv_obj_set_style_bg_color(bar, lv_color_hex(NM_SOFT2), LV_STATE_PRESSED);
    lv_obj_add_event_cb(bar, nm_search_bar_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ring = nm_cont(bar, 16, 13, 16, 16);
    lv_obj_set_style_border_color(ring, lv_color_hex(NM_SUB), 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *hd = nm_box(bar, 29, 27, 8, 2, NM_SUB, 1);
    lv_obj_set_style_transform_pivot_x(hd, 4, 0);
    lv_obj_set_style_transform_pivot_y(hd, 1, 0);
    lv_obj_set_style_transform_rotation(hd, 450, 0);
    s_nm_search_lbl = nm_label(bar, "搜索歌曲、歌手（支持拼音）", 46, 12, 500, 20,
                               FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_search_lbl, LV_LABEL_LONG_MODE_DOTS);

    nm_label(c, "历史搜索", 16, 70, 200, 20, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    s_nm_hist_clear = nm_label(c, "清除", 720, 72, 64, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_RIGHT);
    lv_obj_set_clickable(s_nm_hist_clear, true);
    lv_obj_set_ext_click_area(s_nm_hist_clear, 8);
    lv_obj_add_event_cb(s_nm_hist_clear, nm_hist_clear_cb, LV_EVENT_CLICKED, NULL);

    s_nm_hist_box = nm_cont(c, 0, 92, 800, 44);

    /* 热搜榜（真实 /search/hot/detail） */
    nm_label(c, "热搜榜", 16, 148, 200, 24, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    nm_label(c, "实时热度", 620, 154, 164, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_RIGHT);
    s_nm_hot_box = nm_cont(c, 0, 180, 800, 240);

    nm_label(c, "相关单曲", 16, 432, 200, 24, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    s_nm_search_res_box = nm_cont(c, 0, 462, 800, 200);
}

/* ---------------- 页签 3：账号 ---------------- */
static void nm_tile_mypl_cb(lv_event_t *e)
{
    (void)e;
    nm_tab_switch(1);
    s_nm_pl_filter = 0;
    online_music_show_playlists();
}

static lv_obj_t *s_nm_logout_lbl = NULL;
static uint32_t s_nm_logout_arm = 0;

static void nm_logout_btn_cb(lv_event_t *e)
{
    (void)e;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_nm_logout_arm && now - s_nm_logout_arm < 3500) {
        s_nm_logout_arm = 0;
        if (s_nm_logout_lbl) lv_label_set_text(s_nm_logout_lbl, "退出登录");
        online_music_logout();
        nm_toast_show("已退出登录");
        return;
    }
    s_nm_logout_arm = now;
    if (s_nm_logout_lbl) lv_label_set_text(s_nm_logout_lbl, "再点一次确认退出");
    nm_toast_show("再次点击确认退出登录（3 秒内有效）");
}

static void nm_build_account(lv_obj_t *pg)
{
    lv_obj_t *c = nm_page_content(pg, 330);

    lv_obj_t *card = nm_box(c, 16, 6, 768, 112, NM_SOFT, 16);
    s_nm_acct_avatar = nm_cover(card, 20, 24, 64, "");
    s_nm_acct_name = nm_label(card, "未登录", 100, 18, 400, 32, FONT_CN22, NM_TEXT, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(s_nm_acct_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *pill = nm_box(card, 100, 56, 160, 24, NM_RED_PALE, 12);
    s_nm_acct_pill_lbl = nm_label_center(pill, "未登录 · 扫码登录", FONT_CN14, NM_RED);
    s_nm_acct_uid = nm_label(card, "点击「切换账号」扫码登录", 100, 88, 420, 16,
                             FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);

    static const char *const slbl[3] = { "歌单", "关注", "粉丝" };
    for (int i = 0; i < 3; i++) {
        int sx = 540 + i * 72;
        s_nm_acct_stat[i] = nm_label(card, "—", sx, 30, 64, 24, FONT_CN16, NM_TEXT, LV_TEXT_ALIGN_CENTER);
        nm_label(card, slbl[i], sx, 58, 64, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_CENTER);
    }

    static const char *const menu[4] = { "我的歌单", "最近播放", "我喜欢的音乐", "离线缓存" };
    for (int i = 0; i < 4; i++) {
        int col = i % 2;
        int row = i / 2;
        lv_obj_t *tile = nm_box(c, 16 + col * 392, 130 + row * 54, 376, 48, NM_SOFT, 12);
        lv_obj_set_clickable(tile, true);
        lv_obj_set_style_bg_color(tile, lv_color_hex(0xFFFFFF), LV_STATE_PRESSED);
        lv_event_cb_t cb = (i == 0) ? nm_tile_mypl_cb : (i == 1) ? nm_open_history_cb :
                           (i == 2) ? nm_open_liked_cb : nm_open_cached_detail_cb;
        lv_obj_add_event_cb(tile, cb, LV_EVENT_CLICKED, NULL);
        nm_label(tile, menu[i], 20, 13, 260, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *ar = nm_label(tile, LV_SYMBOL_RIGHT, 0, 0, 0, 0, FONT_ICON, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        lv_obj_align(ar, LV_ALIGN_RIGHT_MID, -16, 0);
    }

    lv_obj_t *btn1 = nm_box(c, 16, 244, 376, 48, NM_SOFT, 24);
    lv_obj_set_clickable(btn1, true);
    lv_obj_set_style_bg_color(btn1, lv_color_hex(0xE8E9EC), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn1, om_open_qr_cb, LV_EVENT_CLICKED, NULL);
    nm_label_center(btn1, "切换账号 / 扫码登录", FONT_CN14, NM_TEXT);
    lv_obj_t *btn2 = nm_box(c, 408, 244, 376, 48, NM_RED_PALE, 24);
    lv_obj_set_clickable(btn2, true);
    lv_obj_set_style_bg_color(btn2, lv_color_hex(0xFFDCE2), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn2, nm_logout_btn_cb, LV_EVENT_CLICKED, NULL);
    s_nm_logout_lbl = nm_label_center(btn2, "退出登录", FONT_CN14, NM_RED);

    nm_label(c, "账号数据来自网易云音乐；令牌与登录凭证仅保存在本机", 16, 302, 768, 16,
             FONT_CN14, NM_SUB, LV_TEXT_ALIGN_CENTER);
}

/* ============================================================
 *  主页构建
 * ============================================================ */
static void build_netease_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);

    nm_build_topbar(scr, "网易云音乐", nm_back_home_cb);

    /* S3：网络状态胶囊（右上角，点开诊断面板） */
    lv_obj_t *chip = nm_box(scr, 660, 12, 128, 32, NM_SOFT, 16);
    lv_obj_set_clickable(chip, true);
    lv_obj_set_ext_click_area(chip, 6);
    lv_obj_add_event_cb(chip, nm_net_chip_cb, LV_EVENT_CLICKED, NULL);
    s_nm_net_dot = nm_box(chip, 10, 12, 8, 8, NM_MUTED, 4);
    s_nm_net_lbl = nm_label(chip, "检测中", 24, 7, 94, 18, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);

    /* 胶囊分段控件 */
    lv_obj_t *segbar = nm_box(scr, 216, 57, 368, 44, NM_SOFT, 22);
    static const char *const tab_names[4] = { "推荐", "歌单", "搜索", "账号" };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *seg = nm_box(segbar, 4 + i * 90, 4, 90, 36, NM_RED, 18);
        lv_obj_set_clickable(seg, true);
        lv_obj_add_event_cb(seg, nm_tab_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *lab = nm_label_center(seg, tab_names[i], FONT_CN14, 0xFFFFFF);
        s_nm_tab_seg[i] = seg;
        s_nm_tab_lbl[i] = lab;
    }

    /* 四页内容容器（可视区 104..424，高 320，可纵向滚动） */
    for (int i = 0; i < 4; i++) {
        lv_obj_t *pg = lv_obj_create(scr);
        lv_obj_set_pos(pg, 0, 104);
        lv_obj_set_size(pg, 800, 320);
        lv_obj_set_style_bg_opa(pg, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(pg, 0, 0);
        lv_obj_set_style_shadow_width(pg, 0, 0);
        lv_obj_set_style_pad_all(pg, 0, 0);
        lv_obj_set_style_radius(pg, 0, 0);
        lv_obj_set_scroll_dir(pg, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(pg, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_width(pg, 4, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(pg, 2, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(pg, lv_color_hex(NM_MUTED), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(pg, LV_OPA_50, LV_PART_SCROLLBAR);
        s_nm_page[i] = pg;
    }
    nm_build_recommend(s_nm_page[0]);
    nm_build_playlists(s_nm_page[1]);
    nm_build_search(s_nm_page[2]);
    nm_build_account(s_nm_page[3]);

    /* 骨架屏 */
    s_nm_skel = nm_box(scr, 0, 104, 800, 320, NM_BG, 0);
    nm_box(s_nm_skel, 16, 8, 768, 108, NM_SOFT2, 16);
    for (int i = 0; i < 4; i++) {
        nm_box(s_nm_skel, 16 + i * 136, 140, 112, 112, NM_SOFT2, 12);
        nm_box(s_nm_skel, 16 + i * 136, 260, 84, 12, NM_SOFT2, 6);
        nm_box(s_nm_skel, 16 + i * 136, 280, 56, 10, NM_SOFT2, 5);
    }
    lv_obj_set_hidden(s_nm_skel, true);

    nm_build_mini_bar(scr);
    om_build_qr_overlay(scr);
    nm_ime_build(scr);
    nm_tab_switch(0);
}

/* ============================================================
 *  S1~S4：动态区域重建
 * ============================================================ */
static void nm_open_rec_pl_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= s_om_tmp.rec_pl_count) return;
    snprintf(s_nm_detail_key, sizeof(s_nm_detail_key), "p%.16s", s_om_tmp.rec_playlists[idx].id);
    online_music_open_playlist(s_om_tmp.rec_playlists[idx].id, s_om_tmp.rec_playlists[idx].name);
    nm_open_detail_cb(NULL);
}

static void nm_rebuild_rec_cards(void)
{
    if (!s_nm_rec_hc) return;
    nm_covers_drop_under(s_nm_rec_hc);
    lv_obj_clean(s_nm_rec_hc);
    int n = s_om_tmp.rec_pl_count;
    if (n > 7) n = 7;
    if (n <= 0) {
        lv_obj_set_width(s_nm_rec_hc, 400);
        nm_label(s_nm_rec_hc, s_nm_busy_last ? "正在加载推荐…" : "暂无推荐歌单，点击右上角「更多」查看",
                 16, 20, 520, 24, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
        return;
    }
    lv_obj_set_width(s_nm_rec_hc, 16 + n * 124);
    for (int i = 0; i < n; i++) {
        lv_obj_t *item = nm_cont(s_nm_rec_hc, 16 + i * 124, 0, 112, 164);
        lv_obj_set_clickable(item, true);
        lv_obj_add_event_cb(item, nm_open_rec_pl_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        char ck[32];
        snprintf(ck, sizeof(ck), "p%.16s", s_om_tmp.rec_playlists[i].id);
        nm_cover(item, 0, 0, 112, ck);
        lv_obj_t *badge = nm_box(item, 52, 86, 56, 20, 0x000000, 10);
        lv_obj_set_style_bg_opa(badge, LV_OPA_50, 0);
        char bb[16];
        snprintf(bb, sizeof(bb), "%d首", s_om_tmp.rec_playlists[i].count);
        nm_label_center(badge, bb, FONT_CN14, 0xFFFFFF);
        lv_obj_t *t = nm_label(item, s_om_tmp.rec_playlists[i].name, 0, 118, 112, 20, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
        nm_label(item, "为你推荐", 0, 140, 112, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    }
}

static void nm_rebuild_hot_artists(void)
{
    if (!s_nm_artist_hc) return;
    nm_covers_drop_under(s_nm_artist_hc);
    lv_obj_clean(s_nm_artist_hc);
    int n = s_om_tmp.hot_artist_count;
    if (n > 4) n = 4;
    if (n <= 0) {
        nm_label(s_nm_artist_hc, s_nm_busy_last ? "正在加载热门歌手…" : "暂无热门歌手",
                 16, 26, 520, 24, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
        return;
    }
    for (int i = 0; i < n; i++) {
        int ax = 16 + i * 190;
        lv_obj_t *item = nm_cont(s_nm_artist_hc, ax, 0, 80, 92);
        lv_obj_set_clickable(item, true);
        lv_obj_add_event_cb(item, nm_open_artist_idx_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        char ck[32];
        snprintf(ck, sizeof(ck), "a%.16s", s_om_tmp.hot_artists[i].id);
        nm_cover(item, 8, 0, 64, ck);
        nm_label(item, s_om_tmp.hot_artists[i].name, 0, 68, 80, 20, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_CENTER);
    }
}

static void nm_rebuild_recents(void)
{
    if (!s_nm_recent_box) return;
    nm_rows_clear_group(NM_ROW_GRP_RECENT);
    nm_covers_drop_under(s_nm_recent_box);
    lv_obj_clean(s_nm_recent_box);
    int n = s_om_tmp.recent_count;
    if (n > 3) n = 3;
    if (n <= 0) {
        nm_label(s_nm_recent_box, "暂无播放记录，去搜索一首喜欢的歌吧", 16, 10, 600, 24, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
        return;
    }
    for (int i = 0; i < n; i++) {
        nm_song_row(s_nm_recent_box, 16, i * 64, 768, NM_ROW_GRP_RECENT, i, &s_om_tmp.recent[i], 0, 0);
    }
}

static void nm_rebuild_playlists(void)
{
    if (!s_nm_pl_grid) return;
    nm_covers_drop_under(s_nm_pl_grid);
    lv_obj_clean(s_nm_pl_grid);
    int n = s_nm_pl_cnt;
    if (n > OM_MAX_PLAYLISTS) n = OM_MAX_PLAYLISTS;
    int rows = (n + 3) / 4;
    int gh = 128 + (rows > 0 ? rows * 224 : 140) + 16;
    if (gh < 420) gh = 420;
    lv_obj_set_height(s_nm_pl_grid, gh);
    if (s_nm_pl_content) lv_obj_set_height(s_nm_pl_content, gh > 588 ? gh : 588);
    if (n <= 0) {
        nm_label(s_nm_pl_grid,
                 s_nm_busy_last ? "正在加载歌单…" : "暂无歌单（登录后可查看我的歌单，或点上方「热门」）",
                 16, 140, 720, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        return;
    }
    for (int i = 0; i < n; i++) {
        int col = i % 4;
        int row = i / 4;
        int cx = 16 + col * 196;
        int cy = 128 + row * 224;
        lv_obj_t *item = nm_cont(s_nm_pl_grid, cx, cy, 180, 224);
        lv_obj_set_clickable(item, true);
        lv_obj_add_event_cb(item, nm_open_pl_idx_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        char ck[32];
        snprintf(ck, sizeof(ck), "p%.16s", s_nm_pls[i].id);
        nm_cover(item, 5, 0, 170, ck);
        lv_obj_t *badge = nm_box(item, 115, 142, 52, 20, 0x000000, 10);
        lv_obj_set_style_bg_opa(badge, LV_OPA_50, 0);
        char bb[16];
        snprintf(bb, sizeof(bb), "%d首", s_nm_pls[i].count);
        nm_label_center(badge, bb, FONT_CN14, 0xFFFFFF);
        lv_obj_t *t = nm_label(item, s_nm_pls[i].name, 5, 176, 170, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
        char sb[24];
        snprintf(sb, sizeof(sb), "%d 首歌曲", s_nm_pls[i].count);
        nm_label(item, sb, 5, 198, 170, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
    }
}

/* ============================================================
 *  W14：独立搜索结果页
 *  搜索完成后自动整页覆盖搜索页（搜索结果不再被热搜榜/历史记录压在下方，无需下滑）
 * ============================================================ */
static void nm_rebuild_search_screen(const om_snapshot_t *os)
{
    if (!s_nm_sres_box) return;
    nm_rows_clear_group(NM_ROW_GRP_SRES);
    nm_covers_drop_under(s_nm_sres_box);
    lv_obj_clean(s_nm_sres_box);
    int n = s_nm_song_cnt;
    if (n > OM_MAX_SONGS) n = OM_MAX_SONGS;
    if (n <= 0) {
        const char *m = os->msg[0] ? os->msg : "未找到相关歌曲";
        nm_label(s_nm_sres_box, m, 24, 30, 752, 26, FONT_CN16, NM_SUB, LV_TEXT_ALIGN_CENTER);
        lv_obj_set_height(s_nm_sres_box, 140);
        return;
    }
    int y = 10;
    char tb[112];
    snprintf(tb, sizeof(tb), "%s · 共 %d 首 · 点击播放", os->list_title, n);
    lv_obj_t *hl = nm_label(s_nm_sres_box, tb, 24, y, 752, 22, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(hl, LV_LABEL_LONG_MODE_DOTS);
    y += 30;
    for (int i = 0; i < n; i++) {
        nm_song_row(s_nm_sres_box, 16, y + i * 64, 768, NM_ROW_GRP_SRES, i, &s_nm_songs[i], 0, 0);
    }
    int h = y + n * 64 + 16;
    if (h < 368) h = 368;
    lv_obj_set_height(s_nm_sres_box, h);
}

static void nm_sres_back_cb(lv_event_t *e)
{
    (void)e;
    lv_screen_load_anim(s_om_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 200, 0, false);
    online_music_page_refresh();
}

static void build_netease_search_res_screen(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    s_om_sres_scr = scr;
    lv_obj_set_size(scr, UI_W, UI_H);
    lv_obj_set_style_bg_color(scr, lv_color_hex(NM_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    lv_obj_set_style_border_width(scr, 0, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_NONE);
    lv_obj_set_clickable(scr, true);
    nm_build_topbar(scr, "搜索结果", nm_sres_back_cb);

    lv_obj_t *sc = lv_obj_create(scr);
    s_nm_sres_sc = sc;
    lv_obj_set_pos(sc, 0, 56);
    lv_obj_set_size(sc, 800, 368);
    lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sc, 0, 0);
    lv_obj_set_style_shadow_width(sc, 0, 0);
    lv_obj_set_style_pad_all(sc, 0, 0);
    lv_obj_set_style_radius(sc, 0, 0);
    lv_obj_set_scroll_dir(sc, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(sc, LV_SCROLLBAR_MODE_AUTO);
    s_nm_sres_box = nm_page_content(sc, 368);
    nm_build_mini_bar(scr);
}

static void nm_open_search_result_screen(void)
{
    if (!s_om_sres_scr) build_netease_search_res_screen();
    if (!s_om_sres_scr) return;
    if (s_nm_sres_sc) lv_obj_scroll_to_y(s_nm_sres_sc, 0, LV_ANIM_OFF);
    lv_screen_load_anim(s_om_sres_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 200, 0, false);
    /* 不在本帧同步刷新：此刻 lv_screen_active() 还是旧搜索页，刷新会白重建旧页列表（之前重建 30 行两次）。
     * 只把数据版本加一，动画切入后下一帧由 nm_refresh_visible_lists 只建结果页一次。 */
    s_nm_data_ver++;
}

static void nm_det_more_cb(lv_event_t *e)
{
    (void)e;
    if (s_om_tmp.busy || !s_om_tmp.list_has_more) return;
    online_music_load_more();
}

static void nm_rebuild_detail_list(const om_snapshot_t *os)
{
    if (!s_nm_det_box) return;
    nm_rows_clear_group(NM_ROW_GRP_DETAIL);
    nm_covers_drop_under(s_nm_det_box);
    lv_obj_clean(s_nm_det_box);
    int n = s_nm_song_cnt;
    int h = 208;
    bool loading = os->busy && (os->busy_kind == OM_TASK_DETAIL || os->busy_kind == OM_TASK_DAILY);
    if (loading && n == 0) {
        nm_label(s_nm_det_box, "正在加载曲目…", 16, 8, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        h = 60;
    } else if (n <= 0) {
        nm_label(s_nm_det_box, os->msg[0] ? os->msg : "暂无歌曲", 16, 8, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        h = 60;
    } else {
        for (int i = 0; i < n; i++) {
            nm_song_row(s_nm_det_box, 16, 8 + i * 64, 768, NM_ROW_GRP_DETAIL, i, &s_nm_songs[i], 0, 0);
        }
        h = 8 + n * 64 + 8;
        /* W14 分页：还有下一页时在列表底部放「加载更多」行（上滑到底也会自动触发） */
        if (os->list_has_more) {
            lv_obj_t *more = nm_cont(s_nm_det_box, 16, 8 + n * 64 + 4, 768, 46);
            lv_obj_set_clickable(more, true);
            lv_obj_add_event_cb(more, nm_det_more_cb, LV_EVENT_CLICKED, NULL);
            char mb[96];
            if (loading) {
                snprintf(mb, sizeof(mb), "正在加载更多…（已加载 %d / %d 首）", n, os->list_total);
            } else {
                snprintf(mb, sizeof(mb), "已加载 %d / %d 首 · 上滑到底或点击加载更多", n, os->list_total);
            }
            nm_label_center(more, mb, FONT_CN14, NM_RED);
            h += 54;
        }
        h += 40;   /* 底部留白，避免最后一行被迷你播放条遮住 */
    }
    lv_obj_set_height(s_nm_det_box, h);
}

static void nm_rebuild_artist_songs(const om_snapshot_t *os)
{
    if (!s_nm_art_box) return;
    nm_rows_clear_group(NM_ROW_GRP_ARTIST);
    nm_covers_drop_under(s_nm_art_box);
    lv_obj_clean(s_nm_art_box);
    int n = s_nm_song_cnt;
    if (n > 10) n = 10;
    int h = 200;
    if (os->busy && os->busy_kind == OM_TASK_ARTIST && n == 0) {
        nm_label(s_nm_art_box, "正在加载歌手歌曲…", 16, 8, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        h = 60;
    } else if (n <= 0) {
        nm_label(s_nm_art_box, os->msg[0] ? os->msg : "暂无歌曲", 16, 8, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        h = 60;
    } else {
        for (int i = 0; i < n; i++) {
            nm_song_row(s_nm_art_box, 16, 4 + i * 64, 768, NM_ROW_GRP_ARTIST, i, &s_nm_songs[i], 1, i + 1);
        }
        h = 4 + n * 64 + 8;
    }
    lv_obj_set_height(s_nm_art_box, h);
}

static void nm_rebuild_artist_extra(void)
{
    if (s_nm_art_albums_box) {
        nm_covers_drop_under(s_nm_art_albums_box);
        lv_obj_clean(s_nm_art_albums_box);
        int n = s_om_tmp.album_count;
        if (n > OM_ALBUM_MAX) n = OM_ALBUM_MAX;
        if (n <= 0) {
            nm_label(s_nm_art_albums_box, "暂无专辑信息", 16, 12, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
            lv_obj_set_height(s_nm_art_albums_box, 60);
        } else {
            lv_obj_set_height(s_nm_art_albums_box, 8 + n * 204);
            for (int i = 0; i < n; i++) {
                lv_obj_t *item = nm_cont(s_nm_art_albums_box, 16 + i * 190, 8, 148, 196);
                lv_obj_set_clickable(item, true);
                lv_obj_add_event_cb(item, nm_demo_feature_cb, LV_EVENT_CLICKED, (void *)"专辑");
                nm_cover(item, 0, 0, 148, "");
                lv_obj_t *t = nm_label(item, s_om_tmp.albums[i].name, 0, 154, 148, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
                lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
                nm_label(item, s_om_tmp.albums[i].sub, 0, 176, 148, 16, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
            }
        }
    }
    if (s_nm_art_simi_box) {
        nm_covers_drop_under(s_nm_art_simi_box);
        lv_obj_clean(s_nm_art_simi_box);
        int n = s_om_tmp.simi_count;
        if (n > OM_ARTIST_MAX) n = OM_ARTIST_MAX;
        if (n <= 0) {
            nm_label(s_nm_art_simi_box, "暂无相似歌手", 16, 12, 700, 24, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
            lv_obj_set_height(s_nm_art_simi_box, 60);
        } else {
            lv_obj_set_height(s_nm_art_simi_box, 4 + n * 56 + 12);
            for (int i = 0; i < n; i++) {
                lv_obj_t *row = nm_cont(s_nm_art_simi_box, 16, 4 + i * 56, 768, 52);
                lv_obj_set_clickable(row, true);
                lv_obj_add_event_cb(row, nm_open_artist_idx_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(0x100 | i));
                char ck[32];
                snprintf(ck, sizeof(ck), "a%.16s", s_om_tmp.simi[i].id);
                nm_cover(row, 0, 2, 48, ck);
                nm_label(row, s_om_tmp.simi[i].name, 64, 4, 400, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
                nm_label(row, s_om_tmp.simi[i].sub, 64, 26, 400, 20, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_LEFT);
                lv_obj_t *fl = nm_box(row, 684, 10, 68, 32, 0xFFFFFF, 16);
                lv_obj_set_style_border_color(fl, lv_color_hex(NM_RED), 0);
                lv_obj_set_style_border_width(fl, 1, 0);
                lv_obj_set_clickable(fl, true);
                lv_obj_set_ext_click_area(fl, 4);
                lv_obj_add_event_cb(fl, nm_small_follow_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
                nm_label_center(fl, "主页", FONT_CN14, NM_RED);
            }
        }
    }
}

static void nm_rebuild_hist_chips(void)
{
    if (!s_nm_hist_box) return;
    lv_obj_clean(s_nm_hist_box);
    int n = s_om_tmp.history_count;
    if (n > 4) n = 4;
    if (n > 0) {
        int x = 16;
        for (int i = 0; i < n; i++) {
            const char *kw = s_om_tmp.history[i];
            int bytes = (int)strlen(kw);
            int chars = bytes / 3;
            if (chars < 2) chars = bytes;
            int w = 34 + chars * 14;
            if (w < 72) w = 72;
            if (w > 184) w = 184;
            if (x + w > 790) break;
            lv_obj_t *chip = nm_box(s_nm_hist_box, x, 0, w, 40, NM_SOFT, 20);
            lv_obj_set_clickable(chip, true);
            lv_obj_set_ext_click_area(chip, 4);
            lv_obj_add_event_cb(chip, nm_hist_kw_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            lv_obj_t *l = nm_label_center(chip, kw, FONT_CN14, 0x5A5A60);
            lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
            x += w + 8;
        }
    } else {
        static const char *const kw[4] = { "周杰伦", "林俊杰", "陈奕迅", "邓紫棋" };
        static const int kwx[4] = { 16, 106, 196, 286 };
        for (int i = 0; i < 4; i++) {
            lv_obj_t *chip = nm_box(s_nm_hist_box, kwx[i], 0, 82, 40, NM_SOFT, 20);
            lv_obj_set_clickable(chip, true);
            lv_obj_set_ext_click_area(chip, 4);
            lv_obj_add_event_cb(chip, nm_search_kw_cb, LV_EVENT_CLICKED, (void *)kw[i]);
            nm_label_center(chip, kw[i], FONT_CN14, 0x5A5A60);
        }
    }
}

static void nm_rebuild_hot_search(void)
{
    if (!s_nm_hot_box) return;
    lv_obj_clean(s_nm_hot_box);
    int n = s_om_tmp.hot_count;
    if (n <= 0) {
        nm_label(s_nm_hot_box, s_nm_busy_last ? "正在加载热搜榜…" : "热搜榜加载失败，检查网络后重试",
                 16, 12, 700, 22, FONT_CN14, NM_MUTED, LV_TEXT_ALIGN_LEFT);
        return;
    }
    if (n > 5) n = 5;
    for (int i = 0; i < n; i++) {
        const om_hot_t *h = &s_om_tmp.hot[i];
        int y = i * 48;
        lv_obj_t *row = nm_cont(s_nm_hot_box, 16, y, 768, 44);
        lv_obj_set_clickable(row, true);
        lv_obj_set_style_bg_color(row, lv_color_hex(NM_SOFT), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_radius(row, 10, 0);
        lv_obj_add_event_cb(row, nm_hot_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        char nb[8];
        snprintf(nb, sizeof(nb), "%02d", i + 1);
        nm_label(row, nb, 8, 13, 28, 20, FONT_EN16, i < 3 ? NM_RED : NM_MUTED, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *t = nm_label(row, h->name, 44, 11, 540, 22, FONT_CN14, NM_TEXT, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
        char sc[24];
        if (h->score >= 10000) snprintf(sc, sizeof(sc), "%.1f万", h->score / 10000.0);
        else snprintf(sc, sizeof(sc), "%d", h->score);
        nm_label(row, sc, 608, 13, 104, 18, FONT_CN14, NM_SUB, LV_TEXT_ALIGN_RIGHT);
        if (h->tag) {
            lv_obj_t *tag = nm_box(row, 728, 13, 24, 18, h->tag == 1 ? NM_RED : 0xE08A00, 6);
            nm_label_center(tag, h->tag == 1 ? "热" : "新", FONT_CN14, 0xFFFFFF);
        }
    }
}

/* W14 P1：按可见视图分组、按需重建列表
 * 旧实现只要数据版本变化就把 11 类列表全部 lv_obj_clean 重建（含不可见页签/页面，
 * 最多 90+ 行 × 8 控件），既慢又会丢失滚动位置。现在只重建「当前可见 + 数据已过期」的组；
 * 其余组保留旧版本，等切换到对应页签/页面后的下一次刷新再按需重建。 */
enum {
    NM_LG_REC_CARDS = 0,
    NM_LG_HOT_ARTISTS,
    NM_LG_RECENTS,
    NM_LG_PLAYLISTS,
    NM_LG_HIST_CHIPS,
    NM_LG_HOT_SEARCH,
    NM_LG_DETAIL,
    NM_LG_ART_SONGS,
    NM_LG_ART_ALBUMS,
    NM_LG_ART_SIMI,
    NM_LG_SRES,
    NM_LG_CNT
};
static uint32_t s_nm_lg_built[NM_LG_CNT] = {
    [0 ... NM_LG_CNT - 1] = 0xFFFFFFFFu,
};
static uint32_t s_nm_det_built_list_ver = 0xFFFFFFFFu;
static int      s_nm_det_built_cnt = -1;

static void nm_refresh_visible_lists(const om_snapshot_t *os)
{
    lv_obj_t *act = lv_screen_active();
    uint32_t ver = s_nm_data_ver;
#define NM_LG_NEED(g) (s_nm_lg_built[g] != ver)
#define NM_LG_MARK(g) do { s_nm_lg_built[g] = ver; } while (0)
    if (act == s_om_scr) {
        if (s_nm_tab == 0) {
            if (NM_LG_NEED(NM_LG_REC_CARDS)) { NM_LG_MARK(NM_LG_REC_CARDS); nm_rebuild_rec_cards(); }
            if (NM_LG_NEED(NM_LG_HOT_ARTISTS)) { NM_LG_MARK(NM_LG_HOT_ARTISTS); nm_rebuild_hot_artists(); }
            if (NM_LG_NEED(NM_LG_RECENTS)) { NM_LG_MARK(NM_LG_RECENTS); nm_rebuild_recents(); }
        } else if (s_nm_tab == 1) {
            if (NM_LG_NEED(NM_LG_PLAYLISTS)) { NM_LG_MARK(NM_LG_PLAYLISTS); nm_rebuild_playlists(); }
        } else if (s_nm_tab == 2) {
            if (NM_LG_NEED(NM_LG_HIST_CHIPS)) { NM_LG_MARK(NM_LG_HIST_CHIPS); nm_rebuild_hist_chips(); }
            if (NM_LG_NEED(NM_LG_HOT_SEARCH)) { NM_LG_MARK(NM_LG_HOT_SEARCH); nm_rebuild_hot_search(); }
            /* 搜索结果只展示在独立结果页（s_om_sres_scr）；搜索页签内不再重建结果列表，避免重复建 30 行 */
        }
    } else if (act == s_om_det_scr) {
        if (NM_LG_NEED(NM_LG_DETAIL)) {
            NM_LG_MARK(NM_LG_DETAIL);
            /* 关键优化：点歌写最近播放 / 喜欢 / 缓存标记等「仅元数据」变化（meta_version 变、
             * list_version 与已加载数量都不变）时，不重建整个详情列表。
             * 分页后列表最多 200 行（约 2000 个 LVGL 对象），整表重建要数秒并阻塞 LVGL 任务，
             * 曾导致音乐已播但底部迷你条歌名要过几秒才刷新。
             * 需要重建的情形：切换列表(list_version 变)、分页追加(list_count 变)、空列表占位。 */
            int dn = s_nm_song_cnt;
            bool need = (dn <= 0) ||
                        (s_nm_det_built_list_ver != os->list_version) ||
                        (s_nm_det_built_cnt != dn);
            if (need) {
                /* 仅元数据变化/追加下一页时保留滚动位置；切换歌单则回到顶部 */
                bool keep_scroll = (s_nm_det_built_list_ver == os->list_version) && s_nm_det_list != NULL;
                int32_t sy = keep_scroll ? lv_obj_get_scroll_y(s_nm_det_list) : 0;
                nm_rebuild_detail_list(os);
                if (keep_scroll && sy > 0) lv_obj_scroll_to_y(s_nm_det_list, sy, LV_ANIM_OFF);
                s_nm_det_built_list_ver = os->list_version;
                s_nm_det_built_cnt = dn;
            }
        }
    } else if (act == s_om_artist_scr) {
        if (s_nm_art_cur == 0) {
            if (NM_LG_NEED(NM_LG_ART_SONGS)) { NM_LG_MARK(NM_LG_ART_SONGS); nm_rebuild_artist_songs(os); }
        } else if (NM_LG_NEED(s_nm_art_cur == 1 ? NM_LG_ART_ALBUMS : NM_LG_ART_SIMI)) {
            NM_LG_MARK(s_nm_art_cur == 1 ? NM_LG_ART_ALBUMS : NM_LG_ART_SIMI);
            nm_rebuild_artist_extra();
        }
    } else if (act == s_om_sres_scr) {
        if (NM_LG_NEED(NM_LG_SRES)) { NM_LG_MARK(NM_LG_SRES); nm_rebuild_search_screen(os); }
    }
#undef NM_LG_NEED
#undef NM_LG_MARK
}

static void nm_update_account(const om_snapshot_t *os)
{
    if (s_nm_acct_name)
        set_label_if_changed(s_nm_acct_name, (os->logged_in && os->nickname[0]) ? os->nickname : "未登录");
    if (s_nm_acct_pill_lbl) {
        char pb[40];
        if (os->logged_in) snprintf(pb, sizeof(pb), "%s · 已登录", os->vip_type > 0 ? "黑胶VIP" : "普通用户");
        else snprintf(pb, sizeof(pb), "未登录 · 扫码登录");
        set_label_if_changed(s_nm_acct_pill_lbl, pb);
    }
    if (s_nm_acct_uid) {
        char ub[64];
        if (os->logged_in) snprintf(ub, sizeof(ub), "UID %.16s", os->uid[0] ? os->uid : "-");
        else snprintf(ub, sizeof(ub), "点击「切换账号」扫码登录");
        set_label_if_changed(s_nm_acct_uid, ub);
    }
    if (s_nm_acct_stat[0]) {
        int vals[3] = { os->user_pl_count, os->follows, os->followeds };
        for (int i = 0; i < 3; i++) {
            char b[16];
            if (os->logged_in) snprintf(b, sizeof(b), "%d", vals[i]);
            else snprintf(b, sizeof(b), "—");
            set_label_if_changed(s_nm_acct_stat[i], b);
        }
    }
    if (s_nm_acct_avatar) {
        char k[24] = "";
        if (os->logged_in && os->uid[0]) snprintf(k, sizeof(k), "u%.16s", os->uid);
        if (strcmp(k, s_nm_acct_avatar_key) != 0) {
            snprintf(s_nm_acct_avatar_key, sizeof(s_nm_acct_avatar_key), "%s", k);
            nm_cover_set_key(s_nm_acct_avatar, lv_obj_get_child(s_nm_acct_avatar, 0), k);
        }
    }
}

static void nm_detail_cover_sync(void)
{
    if (!s_nm_det_cover) return;
    if (strcmp(s_nm_det_cover_key, s_nm_detail_key) != 0) {
        snprintf(s_nm_det_cover_key, sizeof(s_nm_det_cover_key), "%s", s_nm_detail_key);
        nm_cover_set_key(s_nm_det_cover, lv_obj_get_child(s_nm_det_cover, 0), s_nm_detail_key);
    }
}

static void nm_artist_head_sync(const om_snapshot_t *os)
{
    if (s_nm_artist_name) {
        const char *nm = os->artist_name[0] ? os->artist_name : (s_nm_artist_cur[0] ? s_nm_artist_cur : "歌手");
        set_label_if_changed(s_nm_artist_name, nm);
    }
    if (s_nm_artist_meta)
        set_label_if_changed(s_nm_artist_meta, os->artist_meta[0] ? os->artist_meta : "正在加载歌手信息…");
    if (s_nm_art_ava) {
        char k[32] = "";
        if (os->artist_id[0]) snprintf(k, sizeof(k), "a%.16s", os->artist_id);
        if (strcmp(k, s_nm_art_ava_key) != 0) {
            snprintf(s_nm_art_ava_key, sizeof(s_nm_art_ava_key), "%s", k);
            nm_cover_set_key(s_nm_art_ava, lv_obj_get_child(s_nm_art_ava, 0), k);
        }
    }
}

/* ============================================================
 *  打开入口 / 周期刷新
 * ============================================================ */
static lv_timer_t *s_nm_eq_timer = NULL;
static uint32_t s_nm_seen_msg_serial = 0xFFFFFFFFu;

static void nm_ensure_built(void)
{
    if (s_nm_built) return;
    s_nm_built = true;
    build_netease_screen();
    build_netease_detail_screen();
    build_netease_artist_screen();
    build_netease_play_screen();
    build_netease_lyrics_screen();
    if (!s_nm_eq_timer) s_nm_eq_timer = lv_timer_create(nm_eq_tick_cb, 180, NULL);
}

static void om_back_cb(lv_event_t *e)
{
    (void)e;
    if (s_om_qr_mask && !lv_obj_is_hidden(s_om_qr_mask)) {
        online_music_qr_cancel();
        lv_obj_set_hidden(s_om_qr_mask, true);
        return;
    }
    if (s_nm_net_panel && !lv_obj_is_hidden(s_nm_net_panel)) {
        lv_obj_set_hidden(s_nm_net_panel, true);
        return;
    }
    if (s_nm_ime_scr && !lv_obj_is_hidden(s_nm_ime_scr)) {
        nm_ime_close();
        return;
    }
    lv_screen_load_anim(s_home_scr, LV_SCR_LOAD_ANIM_MOVE_RIGHT, 220, 0, false);
}

static void om_open_cb(lv_event_t *e)
{
    (void)e;
    if (!s_nm_built) nm_ensure_built();
    if (!s_om_scr) return;
    online_music_get_snapshot(&s_om_tmp);
    s_nm_seen_msg_serial = s_om_tmp.msg_serial;
    s_nm_seen_ver = 0xFFFFFFFFu;
    s_nm_seen_meta = 0xFFFFFFFFu;
    s_nm_seen_cover = 0xFFFFFFFFu;
    s_nm_seen_net = 0xFFFFFFFFu;
    s_nm_data_ver++;
    nm_tab_switch(0);
    nm_sync_play_state(&s_om_tmp);
    nm_show_skeleton();
    online_music_check_account();
    online_music_load_home();
    online_music_show_playlists();
    lv_screen_load_anim(s_om_scr, LV_SCR_LOAD_ANIM_MOVE_LEFT, 220, 0, false);
    online_music_page_refresh();
}

static void online_music_page_refresh(void)
{
    if (!s_om_scr) return;
    bool snap_new = false;
    {
        uint32_t sv = online_music_snapshot_version();
        if (sv != s_nm_seen_snap_ver) {
            s_nm_seen_snap_ver = sv;
            online_music_get_snapshot(&s_om_tmp);
            snap_new = true;
        }
    }
    const om_snapshot_t *os = &s_om_tmp;

    bool reload = false;
    if (snap_new) {
    bool ver_changed = (os->list_version != s_nm_seen_ver);
    if (ver_changed) {
        s_nm_seen_ver = os->list_version;
        if (os->list_kind == OM_LIST_SONGS) {
            int n = os->list_count;
            if (n > OM_MAX_SONGS) n = OM_MAX_SONGS;
            if (n < 0) n = 0;
            memcpy(s_nm_songs, os->songs, (size_t)n * sizeof(om_song_t));
            s_nm_song_cnt = n;
            snprintf(s_nm_song_title, sizeof(s_nm_song_title), "%.*s", (int)sizeof(s_nm_song_title) - 1, os->list_title);
            reload = true;
        } else if (os->list_kind == OM_LIST_PLAYLISTS) {
            int n = os->list_count;
            if (n > OM_MAX_PLAYLISTS) n = OM_MAX_PLAYLISTS;
            if (n < 0) n = 0;
            memcpy(s_nm_pls, os->playlists, (size_t)n * sizeof(om_playlist_t));
            s_nm_pl_cnt = n;
            s_nm_song_cnt = 0;
            s_nm_song_title[0] = '\0';
            reload = true;
        } else if (os->list_kind == OM_LIST_EMPTY) {
            if (os->list_title[0] && strcmp(os->list_title, "热门歌单") != 0) {
                s_nm_song_cnt = 0;
                snprintf(s_nm_song_title, sizeof(s_nm_song_title), "%.*s", (int)sizeof(s_nm_song_title) - 1, os->list_title);
            }
            reload = true;
        }
    }
    bool meta_changed = (os->meta_version != s_nm_seen_meta);
    if (meta_changed) {
        s_nm_seen_meta = os->meta_version;
        if (os->list_kind == OM_LIST_SONGS) {
            int n = os->list_count;
            if (n > OM_MAX_SONGS) n = OM_MAX_SONGS;
            if (n < 0) n = 0;
            memcpy(s_nm_songs, os->songs, (size_t)n * sizeof(om_song_t));
            s_nm_song_cnt = n;
        }
        reload = true;
    }
    if (os->cover_serial != s_nm_seen_cover) {
        s_nm_seen_cover = os->cover_serial;
    }
    if (os->net_serial != s_nm_seen_net) {
        s_nm_seen_net = os->net_serial;
        nm_net_update_chip(os);
    }
    if ((int)os->busy != s_nm_busy_last) {
        s_nm_busy_last = (int)os->busy;
        /* P1：已有内容时 busy 切换（每次请求开始/结束）不再触发列表重建，只在列表为空
         * 需要显示「加载中」占位时才重建 */
        bool any_empty = (s_nm_song_cnt == 0 && s_nm_pl_cnt == 0) ||
                         os->rec_pl_count == 0 || os->hot_artist_count == 0 || os->hot_count == 0;
        if (any_empty) reload = true;
    }
    if (reload) s_nm_data_ver++;
    } /* snap_new */

    /* W14：搜索完成判定（每 150ms 轮询都要检查，不能只看单帧的 ver_changed）
     * 旧写法要求「同一帧内 list_version 变化且 busy 已清」；若轮询恰好落在
     * list_version++ 之后、set_busy(false) 之前的间歇（中间要做 SD 写历史/队列），
     * 该帧因 busy 仍为 true 不跳转，下一帧 ver_changed 已是 false，就再也不会跳转。
     * 现改为状态机：先见到 busy=true（搜索已开始）→ 再见到 busy=false、
     * 列表版本已变、标题为「搜索：<本次关键词>」→ 打开独立搜索结果页。 */
    if (s_nm_search_pending) {
        if (os->busy) {
            s_nm_search_started = true;
        } else if (s_nm_search_started && os->list_version != s_nm_search_base_ver &&
                   os->list_kind == OM_LIST_SONGS) {
            char want_title[64];
            snprintf(want_title, sizeof(want_title), "搜索：%.38s", s_nm_search_kw);
            if (strcmp(os->list_title, want_title) == 0) {
                s_nm_search_pending = false;
                s_nm_search_started = false;
                nm_open_search_result_screen();
            }
        }
    }
    nm_refresh_visible_lists(os);

    /* W14 封面逐帧推进：优先处理刚下载完成的一张（解码并绑定），再预算内轮询其余待办引用 */
    {
        char ck_done[24];
        if (online_music_take_cover_done(ck_done, sizeof(ck_done))) {
            nm_cover_on_downloaded(ck_done);
        }
        if (s_nm_cov_cnt > 0) nm_cover_apply_all();
    }

    /* 账号卡片 */
    nm_update_account(os);

    /* 详情页标题 / 副标题 / 封面 */
    nm_detail_cover_sync();
    if (s_nm_det_title) {
        set_label_if_changed(s_nm_det_title, os->list_title[0] ? os->list_title : "歌单详情");
    }
    if (s_nm_det_sub) {
        char b[128];
        if (os->busy && os->busy_kind == OM_TASK_DETAIL) snprintf(b, sizeof(b), "正在加载曲目…");
        else if (os->busy && os->busy_kind == OM_TASK_CACHE_ALL)
            snprintf(b, sizeof(b), "缓存中 %d%%（%d 首）", os->progress_pct > 0 ? os->progress_pct : 0, os->list_count);
        else if (os->list_sub[0]) snprintf(b, sizeof(b), "%.*s", 96, os->list_sub);
        else snprintf(b, sizeof(b), "网易云音乐 · %d 首 · 点击即播", s_nm_song_cnt);
        set_label_if_changed(s_nm_det_sub, b);
    }
    if (s_nm_like_lab) lv_label_set_text(s_nm_like_lab, s_nm_pl_liked ? "♥" : "♡");

    /* 歌手页头部 */
    nm_artist_head_sync(os);

    /* 退出登录二次确认超时复位 */
    if (s_nm_logout_arm) {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (now - s_nm_logout_arm > 3500) {
            s_nm_logout_arm = 0;
            if (s_nm_logout_lbl) lv_label_set_text(s_nm_logout_lbl, "退出登录");
        }
    }

    /* 播放状态同步 */
    nm_sync_play_state(os);

    /* 消息提示 */
    if (os->msg_serial != s_nm_seen_msg_serial) {
        s_nm_seen_msg_serial = os->msg_serial;
        if (os->msg[0]) nm_toast_show(os->msg);
    }

    /* 二维码弹窗刷新 */
    if (s_om_qr_mask && !lv_obj_is_hidden(s_om_qr_mask)) {
        char url[256] = {0};
        online_music_get_qr_url(url, sizeof(url));
        if (os->qr_state == OM_QR_WAIT_SCAN || os->qr_state == OM_QR_SCANNED ||
            os->qr_state == OM_QR_SUCCESS || os->qr_state == OM_QR_EXPIRED) {
            if (url[0]) om_refresh_qr_canvas(url);
        }
        if (s_om_qr_status) {
            const char *st = os->qr_status[0] ? os->qr_status : "请稍候…";
            set_label_if_changed(s_om_qr_status, st);
            uint32_t col = (os->qr_state == OM_QR_SUCCESS) ? COL_SET_OK :
                           (os->qr_state == OM_QR_EXPIRED || os->qr_state == OM_QR_FAIL) ? COL_SET_WARN : COL_SET_TEXT;
            lv_obj_set_style_text_color(s_om_qr_status, lv_color_hex(col), 0);
        }
        if (os->qr_state == OM_QR_SUCCESS) {
            if (s_om_qr_ok_tick == 0) s_om_qr_ok_tick = (uint32_t)(esp_timer_get_time() / 1000);
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (now_ms - s_om_qr_ok_tick > 2500) {
                s_om_qr_ok_tick = 0;
                lv_obj_set_hidden(s_om_qr_mask, true);
                online_music_check_account();
                online_music_load_home();
                online_music_show_playlists();
                s_nm_data_ver++;
                nm_toast_show("登录成功");
            }
        } else {
            s_om_qr_ok_tick = 0;
        }
    }
}

void ui_init(void)
{
    /* main 任务调用 LVGL API 必须持锁，与 LVGL 渲染任务串行化 */
    bsp_display_lock(-1);

    /* 字体/图片全部来自 assets 分区，创建任何控件前先挂载并加载 */
    esp_err_t assets_ret = ui_fonts_init();
    if (assets_ret != ESP_OK) {
        printf("[UI] assets init failed: %s\r\n", esp_err_to_name(assets_ret));
    }

    printf("[UI] fonts done, stack_hwm=%u\r\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    build_loading_screen();
    printf("[UI] loading done, stack_hwm=%u\r\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    build_home_screen();
    printf("[UI] home done, stack_hwm=%u\r\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    build_ebook_screen();
    build_reader_screen();
    build_player_screen();
    build_list_screen();
    printf("[UI] all screens done, stack_hwm=%u\r\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));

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
