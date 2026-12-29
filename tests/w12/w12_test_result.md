# W12 完整下载与离线入库 — 验收结果

- 验收日期：2026-12-29
- 板卡：ESP32-S31-Korvo-1（800×480 RGB LCD + GT1151 触摸 + ES8389 codec + SDMMC TF 卡）
- 网络环境：设备 `汐殇的nova 11`（IP `192.168.43.94`）；PC 本地 HTTPS 服务器 `https://192.168.43.130:8443/manifest.json`（`tests/w11/manifest_server.py --root tests/w12/serve`）
- 存储：联想 thinkplus 32GB microSD（FAT32）；沿用 `/config/online.txt`、`/config/ca.pem`（W11 测试证书/CA，同一 PC IP）
- 测试素材：`tests/w12/serve/media/` 9 个文件（3 个 44.1kHz 双声道 MP3、3 个 UTF-8 TXT、3 个 JPEG）；`valid.json` 含真实 size/sha256
- 固件：`0.6.0-w12`，`build/player.bin` MD5 `7c1217923bd4a008814a9586ebeaacab`（含资源下载入库/离线使用/相册 WiFi 暂停/CPU0+1/4 解码/WiFi 开关稳定修复）

## T1 基本功能：通过

要求：音频/TXT/图片各 3 个校验一致。

| 资源 | 下载结果（串口证据） |
|---|---|
| `w12_music_01` 测试音频一（36018 B） | `[DL] done ... path=/sdcard/music/测试音频一.mp3 size=36018 sha256=ok` |
| `w12_music_02` 测试音频二（36018 B） | `[DL] done ... path=/sdcard/music/测试音频二.mp3 size=36018 sha256=ok` |
| `w12_music_03` 测试音频三（36018 B） | `[DL] done ... path=/sdcard/music/测试音频三.mp3 size=36018 sha256=ok` |
| `w12_book_01` 测试书籍一（139 B） | `[DL] done ... path=/sdcard/books/测试书籍一.txt size=139 sha256=ok` |
| `w12_book_02` 测试书籍二（108 B） | `[DL] done ... path=/sdcard/books/测试书籍二.txt size=108 sha256=ok` |
| `w12_book_03` 测试书籍三（136 B） | `[DL] done ... path=/sdcard/books/测试书籍三.txt size=136 sha256=ok` |
| `w12_photo_01` 测试图片一（16940 B） | `[DL] done ... path=/sdcard/photos/测试图片一.jpg size=16940 sha256=ok` |
| `w12_photo_02` 测试图片二（28335 B） | `[DL] done ... path=/sdcard/photos/测试图片二.jpg size=28335 sha256=ok` |
| `w12_photo_03` 测试图片三（24953 B） | `[DL] done ... path=/sdcard/photos/测试图片三.jpg size=24953 sha256=ok` |

- 9/9 资源均完成临时文件写入 → 大小校验 → SHA-256 校验 → 重命名正式目录 → 索引更新；`[DL] FAIL` 0 条。
- 可用性验证：测试音频一/二/三均成功 `[AUDIO] PLAY`（修复 ID3 乱码后 `[UI] meta title=[]`，播放器回退显示文件名）；测试书籍一/二/三均 `[BOOK] paged`；测试图片一/三/二均 `[ALBUM] decode ok`（16ms / 95ms / 166ms）。
- 证据：`serial_20261229_163422_t1.txt`（前 8 项，随后发现漏点 `w12_book_02`）、`serial_20261229_165034_t1b.txt`（补下载 `w12_book_02` 并验证 9 项/播放/阅读/看图）。

## T2 状态与重复操作：通过

要求：关闭 WiFi 重启仍可使用。

- 在 `设置 → WiFi` 关闭 WiFi 开关后断电/复位重启；重启日志出现 `rst:0x1 (POWERON)`，重启后仅读取 SD `wifi.txt` 凭证，无 `[WIFI] connect` / `connected`，WiFi 保持关闭。
- 重启后离线使用：
  - 音乐：`[AUDIO] PLAY id=6/7/8 file=测试音频一/三/二.mp3` 播放成功；
  - 电子书：`[BOOK] paged 测试书籍一/二/三.txt` 全部成功；
  - 相册：`[ALBUM] decode 22/27、23/27、24/27 ok`（测试图片一/三/二）及错误文件安全失败；
  - 无 panic/Guru/assert，无看门狗。
- 相册进入时自动暂停 WiFi（`[WIFI] off` → `suspended for offline load`），退出相册回桌面自动恢复；音乐/电子书不需要暂停 WiFi，离线/在线均可正常使用。
- 证据：`serial_20261229_182444_t1n.txt`。

## T3 异常与恢复：通过

要求：重复下载按资源 ID 处理不产生错误重复条目。

- WiFi 打开并连接成功（`[WIFI] switch ON → connect → connected 192.168.43.94`），未再出现 `ESP_ERR_NO_MEM` 或重启。
- 刷新清单 `manifest ok items=9 ver=1`，`[DL] index loaded entries=9`。
- 对已下载资源重复点击（测试音频一连续 7 次，测试音频二/三、测试书籍一/二、测试图片一/二/三多次）：全部输出 `[DL] skip duplicate id=... path=/sdcard/...`，期间 0 条新的 `[DL] done`，无新文件重复写入。
- 重启（`rst:0x1 POWERON`）后 WiFi 自动连接，再次点击测试音频一/书籍一/二/图片二，仍全部 `skip duplicate`；索引仍为 9 条。
- 稳定性：T3 日志 0 `task_wdt`、0 `panic`、0 `assert`、0 `wifi:m f null` 刷屏。
- 证据：`serial_20261229_184647_t3b.txt`。

## 本轮问题与修复摘要

1. **下载音频歌名乱码**：测试源 MP3 的 ID3v2 TIT2 是 GBK 字节被误包成 UTF-16，显示 `Õ¾³¤ËØ²Ä(sc.chinaz.com)`。`mp3_meta.c` 增加双重乱码识别（连续 Latin-1 扩展字符标题丢弃），播放器回退显示文件名“测试音频一/二/三”。
2. **相册软件 JPEG 解码异常慢（56s~102s + 看门狗）**：排查出 1/8 软件缩放路径异常慢，且 WiFi 驱动偶发 `wifi:m f null` 告警风暴（652 条）占满 CPU0/WiFi 任务；最终方案：解码任务改钉 CPU0、软件缩放最深限 1/4、渐进式 JPEG 解码前直接判不支持、**进入相册暂停 WiFi（完整 deinit）、退出相册自动恢复连接**。修复后大图稳定：15 号约 1.7~2.9s、16 号约 2.3~2.5s、17 号约 4.4~4.8s，无看门狗。
3. **关闭 WiFi 重启后解码仍慢**：`wifi_mgr` 改为按需初始化（关闭时不调用 `esp_wifi_init`），关闭开关时完整 `esp_wifi_stop + esp_wifi_deinit + 销毁 netif`，再次打开重新干净初始化；离线重启解码恢复快速。
4. **运行时打开 WiFi 失败/重启**：`esp_wifi_init` 在内部 RAM 碎片化时 `ESP_ERR_NO_MEM`，原代码重试时重复创建 netif 触发 `assert`；修复 netif 只创建一次、离开相册清理控件释放内部 RAM、运行时降低 `dynamic_rx_buf_num=16`、`mgmt_sbuf_num=6`；并增加暂停期间禁止自动重连（避免 `ESP_ERR_WIFI_NOT_INIT` 刷屏）。
5. **`static_rx_buf_num=1` 非法**：驱动要求 ≥2，曾报 `static rx buf number 1 is out of range`；已恢复合法值 2。

## 证据文件清单

- `serial_boot_w12.txt`：0.6.0-w12 启动日志
- `serial_20261229_163422_t1.txt`：T1 前 8 项下载（含 size/SHA 校验）
- `serial_20261229_165034_t1b.txt`：T1 补下载 `w12_book_02`、9 项齐全、音频标题修复后播放/阅读/看图
- `serial_20261229_182444_t1n.txt`：T2 关闭 WiFi 重启离线使用 + 相册暂停/恢复 WiFi
- `serial_20261229_184647_t3b.txt`：T3 重复点击跳过、重启后再点仍跳过
- `w12_test_result.md`：本报告
