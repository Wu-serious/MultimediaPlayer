# W10 相册与基础体验整合 — 验收结果

- 验收日期：2026-12-28
- 板卡：ESP32-S31-Korvo-1（800×480 RGB LCD + GT1151 触摸 + ES8389 codec + SDMMC TF 卡）
- 耳机：iKF-Air Clip²（MAC 0d:be:1a:3c:2b:ea，A2DP Sink + AVRCP）
- 素材：SD 卡 `photos/` 下 20 张测试 JPEG（`tests/w10/photos/`，由 `gen_w10_photos.py` 生成）
- 固件：
  - T1/T2/T3 实测固件：`player.bin` MD5 `1d0aefd395d8e82e99fd1c9bfbc365e2`
  - 验收后修复“首次进目录点后面照片仍打开第 1 张”后的最终固件 MD5：`adfaf26579a40497896d5efbfbb65e91`（仅删除 `build_album_screen()` 中无条件 `s_album_idx = 0`，用户已回归验证首次点选正确）

## T1 基本功能：通过

要求：20 张 JPEG 可浏览；耳机播放 60 分钟、连接断开 10 次。

| 项 | 实测 | 证据 |
|---|---|---|
| 20 张 JPEG 可浏览 | 4~20 号解码成功无 FAIL（常规 5~95ms，15 号 1649ms、16 号 1330ms、17 号 24MP 2850ms），1~3 号复用已有 PSRAM 槽直接显示 | `serial_20261228_203900_t1.txt` |
| 耳机连接断开 10 次 | iKF-Air Clip² 连接 18 次、断开 20 次，`CONN FAILED` 0 次，用户侧 CONNECT/DISCONNECT 操作 22/14 次 | 同上 |
| 耳机播放 60 分钟 | 首段播放 53.58 min（暂停 7.5 min 主要为断连测试期间）+ 补播 9.75 min = **63.33 min** | `serial_20261228_203900_t1.txt`、`serial_20261228_214300_t1_extra.txt` |
| 稳定性 | 0 `task_wdt`、0 `panic`、0 `Guru`、0 `assert`、0 重启；`[AUDIO] STAT` 全部 `err_cnt=0` | 两份日志 |

说明：断连期间蓝牙协议栈打印 `BT_L2CAP / OLM_LMP / BT_AUD_OPS` 等告警，属断链时协议栈噪声，无崩溃/看门狗。

## T2 状态与重复操作：通过

要求：图片切换 50 次；耳机断连 2 秒内暂停；记录按键音量联动。

| 项 | 实测 | 证据 |
|---|---|---|
| 图片切换 50 次 | 用户实测 50 次；串口记录 49 条 `[ALBUM] decode ok`（覆盖 1~20 全部下标，部分命中 PSRAM 槽不重复解码），FAIL 0，无花屏/错图/崩溃 | `serial_20261228_215936_t2.txt` |
| 耳机断连 2 秒内暂停 | 4 次断开：`[BT] DISCONNECT`→`[AUDIO] BT disconnect pause` 分别 130ms / 60ms / 60ms；第 4 次物理断开由停流保护先暂停，ACL `CONN disconnected` 在其后 60ms。全部 ≤0.18s，远低于 2s，且无扬声器自动外放 | `t2_events_20261228_215936.txt`（毫秒时间戳） |
| 按键音量联动 | UI 音量调节 `vol_set` 多次；蓝牙连接时 `CT: Set volume`→`[AUDIO] set BT vol=NN ret=ESP_OK` 成功 12 次（25→39/42/44/47、67/71/73、44/32/27）；3 次 `ESP_ERR_INVALID_STATE` 发生在未连接/断连瞬间（无害瞬态） | `serial_20261228_215936_t2.txt` |
| 稳定性 | 0 `task_wdt`、0 `panic`、0 `Guru`、0 `assert`、0 重启；41 条 STAT 全部 `err_cnt=0` | 同上 |

## T3 异常与恢复：通过

要求：已删文件再次选择显示明确错误。

测试方法：设备无 U 盘/文件管理入口，且 SD 卡运行时无法从 PC 删除文件，因此进入相册目录/浏览页并加载照片后拔出 SD 卡，模拟文件缺失；异常文件从 `photos_extra/` 拷入 `photos/` 附带验证（24 张=20 正常+4 异常，超长文件名被扫描跳过）。

| 场景 | 串口记录 | 页面提示 | 证据 |
|---|---|---|---|
| 坏图 `坏图_损坏的文件.jpg` | `decode 21/24 FAIL st=2` | 图片已损坏，无法显示 | `serial_20261228_222220_t3.txt` |
| 渐进式 `渐进式_不支持.jpg` | `decode 22/24 FAIL st=2` | 图片已损坏，无法显示 | 同上 |
| 空文件 `空文件_0字节.jpg` | `decode 23/24 FAIL st=2` | 图片已损坏，无法显示 | 同上 |
| 超大 `过大_超过8MB限制.jpg` | `decode 24/24 FAIL st=3` | 图片过大，无法显示 | 同上 |
| 已加载页再次选中（拔卡） | `3/24 missing`、`4/24 missing`、`5/24 missing` | 图片已删除 | 同上 |
| 未加载页选中（拔卡） | `decode 2/24、4/24、5/24、6/24 FAIL st=1` | 图片已删除 | 同上 |
| 稳定性 | 0 `task_wdt`、0 `panic`、0 `Guru`、0 `assert`；E 行仅为拔卡后的 `sdmmc_read_blocks failed (0x107)` 与坏图触发的 `JPEG_DEC` 报错 | — | 同上 |

## 本轮归档的问题与优化摘要

1. **启动期内部 RAM 占用导致 WiFi 失败（#53）**：相册文件表/页表改 PSRAM 懒分配，相册两页控件首次进入懒创建。
2. **相册懒建页时钟停在 `--:--`（#56）**：`add_clock_label/dark` 创建后用 `clock_label_set_now()` 填初值。
3. **PSRAM XIP 致 CPU1 取指慢 20 倍（#57）**：关闭 `SPIRAM_XIP_FROM_PSRAM / FETCH_INSTRUCTIONS / RODATA / FLASH_LOAD_TO_PSRAM`，代码回 flash。
4. **esp_new_jpeg 任意比例缩放 6~7s 慢路径 + 1/8 下限报错（#58）**：只用 1/2、1/4、1/8 硬件缩放或原尺寸解码 + 最近邻软件缩放；候选尺寸 `mul8_ceil`；`scale_nn` 改 16.16 定点。
5. **解码阻塞 UI（#59）**：解码挪到独立任务 `album_dec`（钉 CPU1），30ms 定时器应用结果/预取，结果带 gen 代号丢弃过期任务。
6. **显示刷新抢 PSRAM 拖慢软解 10 倍（#60）**：BSP 显示配置由 `TRIPLE_PARTIAL`+50 行内部绘制缓冲改为单帧缓冲 `TEAR_AVOID_MODE_NONE` + 全高 PSRAM 绘制缓冲 + PPA 加速（对齐参考项目）；任务看门狗超时 5s→10s。
7. **接入 S31 硬件 JPEG 解码（#61）**：参考 `ESP32S31-StreamMusicPlayer/components/services/media_meta/mm_image.cc`，整张 RGB565 输出 ≤5MB 时 `esp_driver_jpeg` 硬解再缩到 ≤800×480；超 5MB/失败回落软件；槽缓冲 64 字节对齐；RGB 顺序 BGR。
8. **相册目录页（#62 前置）**：桌面相册图标→目录页（标题、时钟、返回、5 行可视滚动列表：缩略图+序号+标题+副标题+箭头）；选行进浏览页定位；浏览页返回回目录页。
9. **目录真实缩略图（#63）**：`photo_cache_make_thumb()` 硬解优先/软解兜底生成 48×48 缩略图，后台任务逐张生成、PSRAM 缓存（约 144KB）、路径变化失效重解；未就绪显示占位。
10. **首次进目录点后面照片仍打开第 1 张（#64）**：`build_album_screen()` 末尾无条件 `s_album_idx = 0` 清掉了刚选下标；删除该行后修复并实机回归。

## 说明

- 大文件 `photos_extra/过大_超过8MB限制.jpg`（8MB，用于 T3 过大文件验证）由 `gen_w10_photos.py` 生成，不入库以控制仓库体积；需要复测时重新运行脚本即可生成。
- 调试过程产生的中间串口日志（诊断/对照测试）仅保留本地，不入库；入库的是最终验证与 T1~T3 证据日志。
- `docs/troubleshooting.md` 为本地排障归档，按约定不提交。
