/* W14：网易云在线音源服务模块（自建 API 中间件 + 设备端 HTTPS 客户端）
 *
 * 设计要点：
 * - 不直连音乐商业平台服务器，统一经 PC 自建 API 中间件（NeteaseCloudMusicApi 网关）。
 * - API base / token 优先级：NVS 覆盖 > SD /config/online_music.txt > 编译默认（Kconfig/占位）。
 * - 扫码登录：login/qr/key -> login/qr/create -> 轮询 login/qr/check（801/802/803/800），
 *   803 返回的 cookie 裁剪为 MUSIC_U + __csrf 存 NVS。
 * - 严禁在日志/UI 打印 token 或完整 cookie。
 * - 歌曲列表/歌单列表在独立工作线程 om_work_task 内串行拉取，UI 只发非阻塞请求并轮询快照。
 * - S1：歌曲元数据（专辑/封面 URL/缓存/喜欢）、封面经网关 /img 代理下载到 SD 并缓存、
 *       歌词状态机（加载中/就绪/纯音乐/失败）与翻译；全部按歌曲 id 关联。
 * - S3：真实网络状态（WiFi / 网关 / 上游 / 延迟）由定时 /__health 探测与接口结果共同维护。
 * - S4：真实热搜、搜索历史、每日推荐、为你推荐、热门歌手、我的歌单、我喜欢的音乐、歌手页、账号资料。 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_TRACK_NAME_MAX_EXPORT 48

#define OM_MAX_SONGS       200   /* W14 分页加载：喜欢/歌单可累积到 200 首（原 30） */
#define OM_MAX_PLAYLISTS   16
#define OM_REC_PL_MAX      8
#define OM_HOT_MAX         10
#define OM_HIST_MAX        8
#define OM_ARTIST_MAX      4
#define OM_ALBUM_MAX       4
#define OM_RECENT_MAX      12
#define OM_ID_LEN          20
#define OM_TITLE_LEN       64
#define OM_ARTIST_LEN      64
#define OM_ALBUM_LEN       40
#define OM_URL_LEN         160   /* 封面/头像原始 URL */
#define OM_PATH_LEN        160

typedef struct {
    char id[OM_ID_LEN];
    char name[OM_TITLE_LEN];
    char artist[OM_ARTIST_LEN];
    char album[OM_ALBUM_LEN];
    char cover[OM_URL_LEN];    /* 网易云图片 CDN 原始 URL，空串=无 */
    int  dur_ms;
    uint8_t cached;            /* 音频已在本地缓存 */
    uint8_t liked;             /* 已加入「我喜欢的音乐」 */
} om_song_t;

typedef struct {
    char id[20];
    char name[96];
    int  count;
    char cover[OM_URL_LEN];
} om_playlist_t;

typedef struct {
    char id[24];
    char name[64];
    int  score;
    uint8_t tag;               /* 1=热 2=新 0=无 */
} om_hot_t;

typedef struct {
    char id[24];
    char name[48];
    char cover[OM_URL_LEN];
    char sub[40];              /* 粉丝数/歌曲数等副文本 */
} om_artist_t;

typedef struct {
    char name[48];
    char cover[OM_URL_LEN];
    char sub[32];              /* 年份 · 歌曲数 */
} om_album_t;

/* 列表展示模式 */
typedef enum {
    OM_LIST_EMPTY = 0,
    OM_LIST_SONGS,        /* songs[] 有效（搜索/歌单曲目/缓存/喜欢/历史/歌手热歌） */
    OM_LIST_PLAYLISTS,    /* playlists[] 有效（热门歌单 / 我的歌单） */
} om_list_kind_t;

typedef enum {
    OM_QR_NONE = 0,
    OM_QR_WAIT_SCAN,      /* 801 */
    OM_QR_SCANNED,        /* 802 */
    OM_QR_SUCCESS,        /* 803 */
    OM_QR_EXPIRED,        /* 800 */
    OM_QR_FAIL,           /* 网络/接口错误 */
} om_qr_state_t;

/* 真实网络状态（S3） */
typedef enum {
    OM_NET_UNKNOWN = 0,
    OM_NET_OFFLINE,       /* WiFi 关闭或未连接 */
    OM_NET_NO_GATEWAY,    /* WiFi 已连接，API 网关不可达 */
    OM_NET_NO_UPSTREAM,   /* 网关可达，但网关访问网易云上游失败 */
    OM_NET_ONLINE,        /* WiFi + 网关 + 上游 全部正常 */
} om_net_state_t;

/* 当前播放曲目歌词状态（S1） */
typedef enum {
    OM_LRC_NONE = 0,      /* 尚未拉取 */
    OM_LRC_LOADING,       /* 拉取中 */
    OM_LRC_OK,            /* 已缓存可用 */
    OM_LRC_PURE,          /* 纯音乐/无歌词（官方标注） */
    OM_LRC_FAIL,          /* 拉取失败，可重试 */
} om_lrc_state_t;

/* 后台任务类型（S3：UI 骨架/加载文案用） */
typedef enum {
    OM_TASK_NONE = 0,
    OM_TASK_ACCOUNT,
    OM_TASK_SEARCH,
    OM_TASK_PLAYLISTS,
    OM_TASK_DETAIL,
    OM_TASK_DAILY,
    OM_TASK_ARTIST,
    OM_TASK_URL,
    OM_TASK_DOWNLOAD,
    OM_TASK_CACHE_ALL,
    OM_TASK_LIKE,
} om_task_kind_t;

typedef struct {
    bool            busy;           /* 有在线请求任务在执行 */
    uint8_t         busy_kind;      /* om_task_kind_t */
    int             progress_pct;   /* 下载进度 0..100，-1=未知/不适用 */

    bool            has_cookie;     /* NVS 中存有 MUSIC_U */
    bool            logged_in;      /* 已验证账号有效 */
    char            nickname[32];

    om_qr_state_t   qr_state;
    char            qr_status[64];

    om_list_kind_t  list_kind;
    int             list_count;      /* 已加载曲目数（分页加载时逐页增加） */
    int             list_total;      /* 列表总曲目数（喜欢总数 / 歌单 trackCount） */
    uint8_t         list_has_more;   /* 仍有下一页可加载 */
    om_song_t       songs[OM_MAX_SONGS];
    om_playlist_t   playlists[OM_MAX_PLAYLISTS];
    char            list_title[48];     /* 当前列表标题（歌单名/搜索词/缓存/喜欢…） */
    char            list_sub[96];       /* 副标题（创建者/播放量/歌曲数说明） */
    char            list_cover[OM_URL_LEN]; /* 歌单封面 URL，空串用歌曲封面 */
    uint32_t        list_version;       /* 列表变化时递增，UI 据此重建 */

    char            msg[112];           /* 底部状态/错误提示（中文，不含 token/cookie） */
    uint32_t        msg_serial;         /* 每次 msg 更新递增 */

    char            playing_id[OM_ID_LEN]; /* 当前在线请求/播放的歌曲 ID（""=无） */
    bool            playing_cached;        /* 当前播放的是否为缓存文件 */
    char            stage[48];             /* 当前阶段描述（流式播放/缓存下载 42% 等） */
    uint32_t        stage_serial;
    uint8_t         lrc_state;             /* 当前播放曲目歌词状态 om_lrc_state_t */
    uint32_t        lrc_serial;            /* 歌词状态变化时递增 */
    uint32_t        cover_serial;          /* 封面文件新增/更新时递增（UI 据此补画封面） */
    uint32_t        meta_version;          /* 喜欢/缓存标记/资料变化时递增 */

    /* S3 网络状态 */
    uint8_t         net_state;             /* om_net_state_t */
    bool            net_wifi;
    int             net_latency_ms;        /* 最近一次 /__health 往返耗时 */
    uint32_t        net_serial;

    /* S4 首页与内容 */
    om_hot_t        hot[OM_HOT_MAX];
    int             hot_count;
    char            history[OM_HIST_MAX][40]; /* 搜索历史（最新在前） */
    int             history_count;
    om_playlist_t   rec_playlists[OM_REC_PL_MAX]; /* 为你推荐 */
    int             rec_pl_count;
    om_artist_t     hot_artists[OM_ARTIST_MAX];   /* 热门歌手 */
    int             hot_artist_count;
    om_song_t       recent[OM_RECENT_MAX];        /* 最近播放（本地持久化） */
    int             recent_count;

    /* S4 账号 */
    char            uid[24];
    char            avatar_url[OM_URL_LEN];
    int             vip_type;
    int             follows;
    int             followeds;
    int             user_pl_count;
    int             liked_count;

    /* S4 歌手页 */
    char            artist_id[24];
    char            artist_name[48];
    char            artist_cover[OM_URL_LEN];
    char            artist_meta[64];
    om_album_t      albums[OM_ALBUM_MAX];
    int             album_count;
    om_artist_t     simi[OM_ARTIST_MAX];
    int             simi_count;
} om_snapshot_t;

void online_music_init(void);
/* W14 P1：快照版本号（写快照时递增）。UI 先比版本，未变化无需整块 memcpy 25KB */
uint32_t online_music_snapshot_version(void);
void online_music_get_snapshot(om_snapshot_t *out);
void online_music_get_qr_url(char *buf, size_t cap);

/* 配置：获取当前生效 base/token（token 只供内部使用，UI 不得展示完整 token） */
void online_music_get_base(char *buf, size_t cap);
void online_music_set_base(const char *base);

/* 账号与登录 */
void online_music_qr_start(void);
void online_music_qr_cancel(void);
void online_music_logout(void);
void online_music_check_account(void);

/* 列表请求（后台执行，完成更新 list_version） */
void online_music_search(const char *keywords);
void online_music_show_playlists(void);      /* 已登录→我的歌单；未登录→热门歌单 */
void online_music_show_top_playlists(void);  /* 强制加载热门歌单 */
void online_music_open_playlist(const char *pl_id, const char *title);
void online_music_open_hot(void);            /* 内置热歌榜曲目 */
void online_music_show_cached(void);         /* 本地已缓存歌曲 */
void online_music_open_daily(void);          /* 每日推荐（需登录） */
void online_music_open_liked(void);          /* 我喜欢的音乐（需登录） */
void online_music_open_history(void);        /* 最近播放（本地历史） */
void online_music_load_home(void);           /* 推荐页数据：热搜/为你推荐/热门歌手 */
void online_music_open_artist(const char *name, const char *id); /* 歌手页 */
void online_music_load_more(void);           /* W14 分页：为当前列表（歌单/喜欢）追加下一批 30 首 */
/** W14：刷新直链并从当前进度续播当前在线曲目（蓝牙路由切换/管线重建后无缝续听） */
void online_music_resume_stream(void);
/** W14：取一个刚下载落地完成的封面 key（om_cov 任务写入，UI 每帧取；无则返回 false） */
bool online_music_take_cover_done(char *key, size_t cap);

/* S4 搜索历史 / 喜欢 / 缓存整个列表 */
void online_music_add_search_history(const char *kw);
void online_music_clear_search_history(void);
void online_music_toggle_like_cur(void);     /* 喜欢/取消喜欢当前播放歌曲 */
void online_music_cache_current_list(void);  /* 下载缓存当前歌曲列表 */
void online_music_cache_index(int idx);      /* 下载缓存当前列表第 idx 首 */
void online_music_toggle_like(int idx);      /* 喜欢/取消喜欢当前列表第 idx 首（-1=当前播放） */
void online_music_retry_lrc(void);           /* 重新拉取当前曲目歌词 */

/* S3 立即触发网络探测 */
void online_music_probe_net(void);

/* 播放与缓存控制（非阻塞，交给 om_work_task 串行执行） */
void online_music_play_index(int idx);
void online_music_stop_play_session(void);
void online_music_cache_play_index(int idx);

/* 供 audio_task 事件回调（非阻塞，投递到 om_work_task 队列） */
void online_music_notify_stream_finished(void);
void online_music_notify_stream_error(void);
void online_music_notify_stream_pos_ms(int pos_ms);

bool online_music_is_session_active(void);
int  online_music_get_play_pos(void);

/* ---- 供 audio_task 内部读取（audio_task 处理在线起播命令时调用） ---- */
typedef struct {
    int  idx;                               /* 当前列表下标 */
    char name[AUDIO_TRACK_NAME_MAX_EXPORT]; /* 显示名（歌手 - 歌名，不超过 47 字节） */
    char target[640];                       /* 本地缓存路径 或 http(s) 直链 */
    int  dur_ms;
    int  start_pos_ms;
    uint32_t start_byte;
    uint32_t total_bytes;    /* W14：曲目总字节数（HTTP 206 续播响应没有 Content-Length 时供进度折算） */
} om_play_job_t;

int  online_music_copy_play_list(char names[][64], int max_n);
bool online_music_take_play_job(om_play_job_t *out);
int  online_music_list_count_for_audio(void);
void online_music_set_cur_pos_ms(int pos_ms, bool is_playing);
void online_music_set_job_cb(void (*cb)(void));
void online_music_get_lrc_hint(int song_idx, char *path_out, size_t cap);
void online_music_get_lrc_hint_by_id(const char *song_id, char *path_out, size_t cap); /* P0：按歌曲 id 取歌词路径，播放期间切列表不串歌 */

/* 封面缓存路径约定：/sdcard/online/cover/<key>.jpg
 *   key 形如 "s<歌曲id>" / "p<歌单id>" / "a<歌手id>" / "u<用户uid>"
 * UI 直接用 ui_cover_get(key) 读取解码；后端负责下载。 */
void online_music_cover_path(const char *key, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
