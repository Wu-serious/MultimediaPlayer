# W13 下载异常与存储管理 — 验收结果

- 验收日期：2026-12-30
- 板卡：ESP32-S31-Korvo-1（800×480 RGB LCD + GT1151 触摸 + ES8389 codec + SDMMC TF 卡）
- 网络环境：手机热点 `汐殇的nova 11`（设备 IP `192.168.43.94`）；PC 本地 HTTPS 服务器 `https://192.168.43.130:8443/manifest.json`（`tests/w11/manifest_server.py --root tests/w13/serve`）
- 存储：联想 thinkplus 32GB microSD（FAT32，剩余约 28.9GB）；`/config/wifi.txt`、`/config/online.txt`、`/config/ca.pem`
- 固件：正式版 **`0.6.0`**（`PROJECT_VER "0.6.0"`），`build/player.bin` 3,566,784 B（0x3668c0），MD5 `caf4868625f3f29dfe31728fdc1d1601`，启动日志 `App version: 0.6.0`、PMF `pmf:0`
- 提交：`feat/w13` 代码提交 `c3a5cd0`（合入 `main` 后打标签 `v0.6.0`）

## T1 基本功能（断网 3 次临时文件不入库）：通过

方法：使用 `/fault/abort/<file>?bytes=18009` 让服务端在发送 18009 B（50%）后主动断开 TCP/TLS 连接，模拟断网；连续测试 3 次。

| 次数 | 串口证据（`serial_20261230_132549_t1.txt`） | 结果 |
|---|---|---|
| 1 | `[DL] start id=w13_abort_01 ... name=断网测试曲一 size=36018` → `RUNNING` → `FAILED` → `[DL] FAIL id=w13_abort_01: 下载中断：ESP_FAIL` | 无入库、无 done |
| 2 | 同上，50% 处 `FAILED`（`下载中断：ESP_FAIL`） | 无入库、无 done |
| 3 | 同上，50% 处 `FAILED`（`下载中断：ESP_FAIL`） | 无入库、无 done |

- 拔卡插 PC 核验（对应日志 `t1_probe`）：`/sdcard/music/` 下无「断网测试曲一.mp3」，无 `download.tmp` 或 `.bak` 残留；`/config/downloads.txt` 保持 9 条未增加。
- 全程 0 panic / 0 WDT / 0 重启。

## T2 状态与重复操作（空间不足明确提示且旧文件保持）：通过

方法：用户无 <4GB 小容量卡，经确认采用方案 1「测试限制文件」：在 SD `/config/dl_test_limit.txt` 写入 `1024`（可用空间上限压测为 1024 KB），对已存在的同名同 ID 旧文件（`测试音频一.mp3`，索引 `w12_music_01`）下发新版本（size 3 GB）下载，触发覆盖前的空间预检。

- 串口证据（`serial_20261230_133102_t2.txt`）：
  - `[DL] start id=w12_music_01 type=音乐 name=测试音频一（新版） size=3221225472`
  - `[DL] space check fail: need=3145792 avail=1059 (free=30277872, test limit)`（需求 3,145,792 KB > 压测可用 1,059 KB；括号内同时记录真实剩余 30,277,872 KB，证明预检确实被测试限制文件触发）
  - `[DL] state -> FAILED id=w12_music_01`；`[DL] FAIL ... SD 卡剩余空间不足（需 3145792 KB，剩余 1059 KB）`
- 界面：在线资源底部明确提示「SD 卡剩余空间不足（需 3145792 KB，剩余 1059 KB）」，用户现场确认「需要 3145792，剩余 1059」。
- 旧文件保护核验：PC 插卡确认原 `测试音频一.mp3` 内容/大小原封不动（未被截断/覆盖），`downloads.txt` 仍为 9 条，无 `download.tmp` / `.bak` 残留。测试后已从 SD 删除 `dl_test_limit.txt` 恢复真实空间检测。

## T3 异常与恢复（取消后重试 3 次均能完成）：通过

测试过程中一并解决了三项影响稳定性的隐藏问题（见下节）：慢速限速下 15s idle 误杀、PMF SA Query 超时断连（`reason=209`）、耳机不在线时蓝牙自动回连无限寻呼；并验证了 NVS 缓存清单地址 + 无卡不报错回退 `example.com` + SD 热插自动重挂刷新。

**最终验收**在正式版 `0.6.0` 固件上进行（`serial_t3_final_v060.txt`，`tests/w13/serve/cases/t3retry.json` 提供 A/B/C 三个 2,097,220 B 的 TXT 测试项，限速 128 KB/s，蓝牙开关保持开启）：

| 资源 | 第 1 次（取消） | 第 2 次（重试，不取消） |
|---|---|---|
| `w13_retry_a` 重试验收测试A | `[DL] state -> CANCELLED id=w13_retry_a` / `已取消下载` | `[DL] state -> DONE id=w13_retry_a`；`done ... path=/sdcard/books/重试验收测试A.txt size=2097220 sha256=ok` |
| `w13_retry_b` 重试验收测试B | `[DL] state -> CANCELLED id=w13_retry_b` / `已取消下载` | `[DL] state -> DONE id=w13_retry_b`；`done ... path=/sdcard/books/重试验收测试B.txt size=2097220 sha256=ok` |
| `w13_retry_c` 重试验收测试C | `[DL] state -> CANCELLED id=w13_retry_c` / `已取消下载` | `[DL] state -> DONE id=w13_retry_c`；`done ... path=/sdcard/books/重试验收测试C.txt size=2097220 sha256=ok` |

- 3 次取消均在 1~3s 内生效、进入独立 `CANCELLED` 状态，界面显示「已取消·点击重试」，临时文件未入库。
- 3 次重试全部完整下载至 2,097,220 B、PSA SHA-256 校验 `sha256=ok`、写入 `downloads.txt` 并落入 `/sdcard/books/`。
- 在此前一轮 `serial_20261230_143713_t3g2.txt` 中，`PMF验证测试书` 取消多次后重试 1 次完整下完（`sha256=ok`），并在电子书页成功打开：`[BOOK] paged PMF验证测试书.txt: 2097220 bytes -> 2453 pages`、`[BOOK] opened PMF验证测试书.txt in 828 ms`、书签正常保存。
- 全程 0 `reason=209`、0 非人为 `ESP_FAIL` 断连、0 panic / WDT / 重启。

## 顺带验证：不插卡与热插卡

- 不插卡 RESET：清单地址不再回退 `example.com`（日志 `url from NVS cache: https://192.168.43.130:8443/manifest.json`），界面给出明确错误提示而非误导性 404。
- 未复位直接插回 SD：板子自动重挂 SD 成功并自动刷新在线资源，列表正常显示。

## 本轮问题与修复摘要

1. **取消与超时体验**：新增 `DL_STATE_CANCELLED` 与在线资源页红色「取消」按钮；单次 socket 读超时 3s（保证取消快），累计 45s 无数据才判超时（解决慢速/限速场景误报超时）；`esp_http_client_open` 连接失败重试 2 次（间隔 1s）。移除无效的「断流原地重读 continue」。
2. **断网与空间安全**：预检空间（同 ID 覆盖计入旧文件大小）+ 每写入 1 MB 复查，支持 `dl_test_limit.txt` 压测；旧文件替换采用 `.bak` 保护失败回滚；索引 `downloads.txt` 通过 tmp+rename 原子替换；首次下载前清理遗留 `download.tmp` / `downloads.tmp`。
3. **PMF 断连（#74）**：IDF v6 中 `pmf_cfg.capable` 已废弃（恒为 1），手机热点 PMF 在射频冲突下 SA Query 丢包导致 `reason=209` 断连。改用 `esp_wifi_disable_pmf_config()`（`disable_wpa3_compatible_mode=true`，在 `set_config` 后、`esp_wifi_start` 前调用）+ `WIFI_STORAGE_RAM`，实测关联 `pmf:0`。
4. **无卡 / 热插卡清单地址（#75）**：清单地址持久化到 NVS `online_cfg/manifest_url`，读不到 SD `online.txt` 时回退 NVS 缓存而非 `example.com`；UI 定期尝试 SD 重挂并在挂载成功后自动刷新清单；CA 与联网检查抽取至公共模块 `net_common.c`。
5. **蓝牙自动回连退避（#76）**：耳机不在线时原先无限寻呼抢占 2.4G 射频。改为最多 3 轮（每轮 3 次）+ 轮间退避 10s/30s 后暂停；仅在真正连接过的链路掉线时才做 3s 掉线回连；手动开关/手动连接重置计数。
