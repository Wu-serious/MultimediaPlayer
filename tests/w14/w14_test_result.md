# W14 网易云在线音乐（在线音源适配）— 验收结果

- 验收日期：2026-12-31 ~ 2027-01-01
- 板卡：ESP32-S31-Korvo-1（800×480 RGB LCD + GT1151 触摸 + ES8389 codec + SDMMC TF 卡 + 蓝牙 A2DP）
- 网络环境：手机热点 `汐殇的nova 11`（设备 IP `192.168.43.94`，PC `192.168.43.130`）；PC 自建 HTTPS 网关 `tests/w14/server/gateway.js`（0.0.0.0:8444，复用 `tests/w11/certs`，内层 `NeteaseCloudMusicApi` 127.0.0.1:13001）
- 存储：联想 thinkplus 32GB microSD（FAT32）；缓存目录 `/sdcard/online/{cover,lrc,cache}`
- 固件：正式版 **`0.7.0`**（`PROJECT_VER "0.7.0"`），`build/player.bin` 3,993,552 B（0x3cefd0），MD5 `58e3474cd1cc288f94d0ec05b3b6a495`，启动日志 `App version: 0.7.0`、0 panic（`serial_20270101_180631_w14_release_v070.txt`）
- 分支与提交：`feat/w14` 分批提交后合入 `main`，发布 tag `v0.7.0`
- 证据日志（`tests/w14/`）：
  - `serial_20270101_161648_w14_main_flow.txt` — 主流程（开机自动校验登录、首页推荐/歌单/热搜、歌单分页、搜索、连续切歌、流式播放、歌词/封面缓存、网关开关与登录态保护、相册回归）
  - `serial_20270101_174541_w14_bt.txt` — 蓝牙连接续播 / 断链暂停不重启 / 断链后再播 / 直链过期刷新续播 / 蓝牙自动重连避让
  - `serial_20270101_135712_w14_sres.txt` — 独立搜索结果页与搜索跳转（含耗时诊断）
  - `serial_20270101_130422_w14_cjk.txt` — 中日韩字库与中点符号加载
  - `serial_20270101_151703_w14_album_cache.txt` — 相册缩略图/预览缓存与 LCD 稳定性回归
  - `serial_20261231_114027_w14_ui_boot.txt` — 网易云 UI 首版移植启动

## 实现概要

1. **网关 `tests/w14/server/gateway.js`（Node/Express 自建 API 中间件）**
   - 鉴权：`Authorization: Bearer <token>`，token 本地 `token.txt` 生成/读取、不入库不打印；账号凭证由固件经 `X-Netease-Cookie` 透传内层 `/login/qr/check` 后回填，日志不落 cookie。
   - 接口：`/__health`（探测上游 + 延迟）、`/img?u=&s=`（仅白名单 `*.music.126.net`，`imageView&thumbnail=NyN&type=jpeg` 强制 JPEG，1.5MB 上限，160 张 LRU）、`/song/url/mp3`（含 `expire_once` 测试注入 + `/stale_stream/<id>.mp3` 过期直链模拟）、`/login/qr/check` 803 回填 cookie；其余 `/cloudsearch`、`/playlist/track/all`、`/song/detail`、`/lyric`、`/likelist`、`/personalized`、`/artists` 等原样透传给内层 API。
   - **响应瘦身（白名单裁剪）**：歌单只留 `id/name/coverImgUrl/trackCount/playCount/creator.nickname`，歌曲只留 `id/name/ar[].name/al.{name,picUrl}/dt`；实测 `/top/playlist` 51.5KB→4.1KB（-92%）、`/playlist/detail` 477KB→255B、`/user/playlist` 107KB→12.8KB，网关日志 `[W14] slim <path> inB -> outB`。
   - **长连接复用**：内层 `http.Agent({keepAlive:true})` + `srv.keepAliveTimeout = 60s`；固件侧复用同一 `esp_http_client`（`Connection: keep-alive`，空闲 25s 自动关闭、断链重连重试一次），单请求耗时由 350~650ms 降到 17~20ms（日志 `(reuse)`）。
2. **固件在线服务层 `main/net/online_music.{h,c}`**
   - 配置：`main/net/om_local_cfg.h`（不入库，`.gitignore` 规则 `**/om_local_cfg.h`）提供默认网关 base/token，支持 NVS 覆盖；启动校验 `/user/account`；扫码登录（`main/qr/qrcodegen.c` 生成二维码）与 cookie 存 NVS。
   - 数据：首页推荐 `/personalized` + `/top/artists` + 热搜 `/search/hot/detail`、我的歌单 `/user/playlist`、喜欢列表 `/likelist`（最多 200）+ `/song/detail`、歌单 `/playlist/track/all`、搜索 `/cloudsearch`、歌曲直链 `/song/url/mp3`、歌词 `/lyric`（`.lrc`/`.tlrc` 缓存于 `/sdcard/online/lrc`）、封面经网关 `/img` 缓存到 `/sdcard/online/cover/<key>.jpg`、最近播放与搜索历史持久化；快照 `om_snapshot_t` 通过版本号 `s_snap_ver` 通知 UI。
   - 播放：流式优先（HTTP URL 经 GMF `io_om_spk/io_om_bt` 管线，128KB 缓冲），随机访问/失败时下载缓存兜底（`/sdcard/online/cache`，单曲/整单缓存、已缓存列表离线可播）；直链过期或流断开自动 `refresh url` 并从当前毫秒进度续播（`OM_MSG_STREAM_ERR`/`OM_MSG_RESUME`）；任务栈内大数组与缓冲均放 PSRAM（`EXT_RAM_BSS_ATTR`）。
   - 分页：歌单/喜欢按 30 首一页 `offset` 追加（上限 200 首），底部「已加载 x / y 首」行 + 滑到底自动加载；追加不改 `list_version`，只 `bump_meta()` 保留滚动位置。
   - 登录态保护：`verify_account_cookie()` 仅当网易云明确返回 `301/-460` 才判凭证失效并清 NVS；网关不可达（-1）或返回错误 JSON（-2）保留登录态，健康探测恢复后自动补校验（日志 `gateway recovered, re-check account cookie`）。
3. **UI `main/ui/ui.c`、`ui_fonts.{h,c}`、`ui_lyrics.{h,c}`**
   - 按模拟器 `ui_test2.c` 全量移植网易云界面（顶栏 + 胶囊页签、推荐/歌单/搜索/账号、歌单详情、歌手页、播放页、全屏歌词页、迷你播放条），新增桌面「网易云音乐」图标（`main/ui/icon_netease.h`，第一行第五列）与自绘拼音输入法（`main/ui/nm_pinyin_dict.h`）。
   - 封面：网关 JPEG 落 SD + `ui_fonts` PSRAM LRU（36 张，失败负缓存）；行构建只查内存 LRU（`ui_cover_peek`），刷新帧按预算异步解码上屏，下载完成队列（`online_music_take_cover_done`）逐张补画。
   - 列表：`nm_refresh_visible_lists` 仅重建当前可见页签/页面且数据过期的组；仅元数据变化（点歌/喜欢/缓存标记）不重建详情列表；行高亮缓存 `online_id`，切歌时底部迷你条立即刷新（≤150ms）。
   - 搜索：搜索完成后自动整页切到独立「搜索结果」页（状态机判定，避免单帧竞态）；新增独立页面 `s_om_sres_scr` 带迷你条。
   - 歌词：在线/本地全屏歌词跟随进度自动居中滚动；歌词状态机（加载中/纯音乐/失败重试）；翻译歌词功能经用户确认后整项取消（`ui_lyrics` 不再解析 `.tlrc`）。
4. **多语言字库与分区（`tools/gen_nm_fonts.py` → `firmware/player/assets/sc{12,14,16,22}.bin`）**
   - 四套字号统一扩展为：GB2312 汉字 + 日文平/片假名及 JIS 一级汉字 + 韩文 KS X 1001 2350 音节 + 名称常用中点（`・` U+30FB、`•`、`‧`、`∙`、`⋅`、`·`）；`sc12` 832KB / `sc14` 1056KB / `sc16` 1.31MB / `sc22` 2.35MB。
   - `partitions.csv`：`models` 5MB→1MB（0x820000,0x100000），`assets` 移到 0x920000 扩为 6.875MB（0x6e0000）；同步 `docs/hw/flash_budget.md`；本次整包烧录分区表 + 固件 + assets（0x920000）。
5. **相册与显示稳定性（`main/ui/photo_cache.c`、BSP）**
   - 缩略图落盘缓存 `/sdcard/photo_thumbs/t<hash>.thm`（校验源 size+mtime+path），超大原图（12MP/24MP 硬解超 5MB 上限）全屏预览缓存 `p<hash>.pvw`（0.6~0.77MB）；中小图走硬件 JPEG 解码，超大原图软解 1/4 后落预览。
   - PPA / 2D-DMA 优化经实测无收益（PPA SRM 缩放 58~185ms 慢于软件 20~40ms，且引入 PSRAM 争用导致 RGB 面板显示错位），按用户决定**延期**：LVGL PPA draw unit 关闭、`PC_USE_PPA_SCALE 0` 保留代码、pclk 26MHz、无 bounce buffer。
6. **音频 / 蓝牙链路修复（`audio.c`、`gmf_backend.c`、`common_components/esp_bt_audio/*`、`bt_ctrl.c`）**
   - 音频/GMF 任务钉 core1 高优先级、WiFi/lwIP 钉 core0；`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0`、`CONFIG_MBEDTLS_DEFAULT_MEM_ALLOC=y` 解决内部 RAM 耗尽（BT `fixed_queue_new` assert / TLS 分配失败）。
   - 流式播放期间跳过 `/__health` 与封面下载、封面改用独立 keep-alive 长连接；codec 输出环 64KB、HTTP 缓冲 128KB；流式位置按已消费字节×总时长折算（206 续播用起播任务携带的 `total_bytes` 兜底）。
   - 蓝牙：连上时在线曲目不再走本地文件路径而是刷新直链续播；断链时 `io_bt` 停止管线前进入丢弃并按帧节奏 pace、`esp_gmf_io_bt_clear_stream` 解绑 stream；`release_write` 等待钳 200ms（避免 `portMAX_DELAY` 卡死）；`stop_bt_sync` 停当前激活的蓝牙管道（兼容在线 `s_hbt_pipe`）；`a2dp_src_stop_send` 不再强杀发送任务（防锁泄漏）、classic stream 增加在途写计数 + 延迟销毁；在线流式播放时蓝牙自动重连寻呼避让（防止抢 2.4G 射频导致断供卡顿）。

## T1 基本功能（联网搜索/歌单可播放在线歌曲）：通过

- 登录与首页：开机 `cookie loaded from NVS` → `/user/account` 200 → `已登录：爱学习的杰尼龟`；推荐 `/personalized`、`/top/artists`、热搜 `/search/hot/detail`、`/user/playlist`（瘦身后 25,652 B）全部正常返回（`serial_20270101_161648_w14_main_flow.txt`）。
- 歌单与分页：进入 30 首歌单，`/playlist/track/all?limit=30&offset=0/30/60` 连续分页追加，`/likelist` 返回 200 条，喜欢列表可滑到底加载；`/song/detail` 65,448 B→6,695 B。
- 搜索：`/cloudsearch?keywords=周杰伦`、`陈奕迅` 返回结果并自动进入独立「搜索结果」页（`serial_20270101_135712_w14_sres.txt`：切换动画无卡顿，`[ui] slow tick` 极少）。
- 流式播放：连续点播《吹梦到西洲》（1376873330）、《我怀念的》（2117485125）、《着魔》（191134）、《想去海边》（1413863166）、《武家坡2021》（1891431677）等，日志 `url ok ... fmt=mp3 size=...` → `PLAY stream ... resume_ms=0` → `正在流式播放：...` → `STAT state=1 pos=...` 正常推进；封面经 `/img` 下载并在列表逐张补齐；歌词 `/lyric` 下载并滚动高亮，全屏歌词可选（`serial_20270101_161648_w14_main_flow.txt`）。
- 多语言字库：进歌单详情后日文（`星と僕らと`）、韩文（BIGBANG）歌名及 `・` 中点符号正常显示无方框（`serial_20270101_130422_w14_cjk.txt` 4 套字库加载成功）。
- 相册回归：缩略图缓存 20 张全部 `thumb hit`（2~65ms/张），超大原图 `preview hit 15_手机原图_12MP.jpg 640x480 283ms`、`17_24MP_超采样测试.jpg 720x480 291ms`（首次软解 2.4~4.8s）；`LCD underrun` 0 次（`serial_20270101_151703_w14_album_cache.txt`）。

## T2 状态与重复操作（连续切歌/暂停恢复/断网重连/重复不重复缓存）：通过

- 连续切歌/暂停恢复：歌单与搜索结果连续点歌、上一首/下一首、暂停/继续，日志 `PLAY stream` 每次正确切换、`STAT state=1/2` 与 `pos` 对应；从播放页/全屏歌词/本地音乐切换回来状态一致。
- 断网重连：
  - 关闭网关后校验失败保留登录态（提示「登录状态已保留」，NVS cookie 不清零）；网关恢复后 `gateway recovered, re-check account cookie` 自动恢复已登录（`serial_20270101_161648_w14_main_flow.txt` 行 317/1859）。
  - 播放中直链过期/断流：`stream error -> refresh url retry=1 pos_ms=...` → `直链失效或网络波动，已刷新直链并续播` 自动从原位续播（`serial_20270101_174541_w14_bt.txt` 644/650、724/728、945/951、1204/1212、1534/1543）。
- 重复不重复缓存/下载：封面 `cover_file_exists` 命中即跳过、歌词 `.lrc` 已存在不再请求、缓存歌曲列表按 id 去重；同一曲目再次滚动列表不产生重复封面下载日志。

## T3 异常与恢复（接口/取流失败提示、直链过期续播、断网后缓存离线播放）：通过

- 接口失败提示：网关关闭场景 `/user/account conn lost` 并提示「账号校验请求失败（网络或接口不可达），登录状态已保留」；搜索/直链失败均通过 `set_msg` 在界面与串口明确提示（不打印 token/cookie）。
- 取流失败兜底：`stream fail after retries -> download cache fallback` / `流式连接失败，正在下载缓存后播放…`；无法连接音源时提示 `下载缓存失败：连接不上音源地址` 并以「在线播放失败：网络异常或接口/音源不可用（可播放已缓存歌曲）」收尾，0 崩溃（`serial_20261231_170339_w14_fix1.txt`）。
- 直链过期续播：见 T2 日志，多次成功刷新并续播至歌曲结束。
- 断网后缓存歌曲离线播放：缓存目录 `/sdcard/online/cache` + 「已缓存歌曲」列表走本地文件播放路径；联网播放中随机访问/非 MP3/流失败自动转缓存并入库，断网时从已缓存列表进入可离线播放。
- 蓝牙异常与恢复（W14 过程中一并闭环）：在线/本地播放中连耳机无缝续播（进度条/歌词同步，Range 206 总字节兜底）；关耳机暂停不重启、路由回扬声器且进度保留；断链后再点任意歌曲可立即播放（修复 `io_bt` 原型实例错位、`stop_bt_sync` 停错管道、`release_write` 永久阻塞）；耳机未开机时后台自动重连在在线流式播放期间挂起，避免寻呼抢射频造成 0.3~1.8s 断供卡顿（`serial_20270101_174541_w14_bt.txt`）。

## 遗留与说明

- PPA / 2D-DMA 显示加速：按用户决定延期；`photo_cache.c` 中 PPA SRM 缩放代码保留但由 `PC_USE_PPA_SCALE 0` 关闭；LVGL PPA draw unit 关闭，`sdkconfig.defaults` 与 BSP pclk 26MHz 恢复为开启 PPA 前状态。
- 翻译歌词：经用户确认「不明显、取消」，已整体移除 UI 展示与 `.tlrc` 读取；`online_music` 的 `.tlrc` 缓存下载保留。
- 本地测试配置 `main/net/om_local_cfg.h` 与 `tests/w14/server/token.txt` 均不入库。
- 全程 0 panic / 0 WDT / 0 回归性崩溃；`LCD underrun` 在回退 PPA 后复测为 0 次。
