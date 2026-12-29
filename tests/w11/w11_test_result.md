# W11 联网与资源清单 / 最小 OTA — 验收结果

- 验收日期：2026-12-29
- 板卡：ESP32-S31-Korvo-1（800×480 RGB LCD + GT1151 触摸 + ES8389 codec + SDMMC TF 卡）
- 网络环境：开发板 WiFi `汐殇的nova 11`（设备 IP `192.168.43.94`，与 PC 同一热点）；PC 测试服务器 `https://192.168.43.130:8443/manifest.json`（`tests/w11/manifest_server.py`，证书由 `gen_cert.sh` 生成，CA 通过 SD `/config/ca.pem` 提供给设备）
- SD 卡配置：`/config/wifi.txt`、`/config/online.txt`（`https://192.168.43.130:8443/manifest.json`）、`/config/ca.pem`
- 固件：
  - A 版（T1 实测）：`0.6.0-w11`，`player.bin` MD5 `78ed55d16bb16b2ef4ea00653ee430cc`
  - A 版（修复 CA 读取后的 T2/T3 实测）：`0.6.0-w11`，`player.bin` MD5 `e7ccbf0e1fb9333d07ea2a1b5e5a0daf`
  - B 版（OTA 目标固件）：`0.6.1-w11`，`tests/w11/serve/firmware_b.bin`，大小 3542432 字节，MD5 `4a8e612e8ed60597414b48ed9d2ae1f9`，SHA-256 `fd367b577e04eeb6b3b4f15aacfa888a8ecb3f6741f4c9f20f6fe57ebddf6a81`

## T1 基本功能：通过

要求：重连测试 5 次结果可追踪。

| 项 | 实测 | 证据 |
|---|---|---|
| 开机自动连接 | SD `wifi.txt` 读取成功，`[WIFI] connect` → `[WIFI] connected ssid=汐殇的nova 11 ip=192.168.43.94`，随后 SNTP 同步 `2026-12-29 15:06:19` | `serial_20261229_150611_t1.txt` |
| 手动开关 WiFi 重连 5 次 | 5 次 `[WIFI] switch OFF` → `[WIFI] off` → `[WIFI] disconnected reason=8` → `switch ON` → `connect ... ret=ESP_OK` → `connected ... ip=192.168.43.94`，5/5 成功，IP 均恢复为 `192.168.43.94`（RSSI -44/-40/-20/-20/-19） | 同上 |
| 额外断线自动重连 | 一次网络中断：`disconnected reason=1` → 退避重试 `1s / 2s / 4s / 8s / 8s`（attempt 1~5，期间 reason=201 重试）→ 最终 `connected ... ip=192.168.43.94`（约 37s 后恢复） | 同上 |
| 稳定性 | 0 `panic`、0 `Guru`、0 `task_wdt`、0 `WDT`、0 `assert`；T1 日志 803 行 | 同上 |

说明：5 次开关重连 + 1 次断线自动重连均追踪到明确的 `disconnected reason`、`retry in`、`attempt`、`connected` 记录；重连后设备 IP 保持不变。

## T2 状态与重复操作：通过

要求：资源清单格式错误可提示。

合法清单（`valid.json`，4 项 = 3 个媒体项 + 1 个固件项 v0.6.1-w11）首次/刷新成功显示：
- 页面状态：`资源清单获取成功：共 4 项 · 版本 1`
- 列表显示：测试歌曲、测试电子书、测试图片、播放器固件（含 id / 类型 / KB）
- 底部显示：`发现新固件 v0.6.1-w11（... KB），当前 v0.6.0-w11`
- 串口：`[RES] ca.pem loaded 1158 bytes`、`[RES] manifest ok items=4 ver=1`

11 个错误用例逐个在服务器端 `set_case.py` 切换，设备点击“刷新清单”后页面提示与串口记录均一致（用户逐项确认“显示正确”）：

| 用例 | 串口状态码与信息 | 页面提示 | 结果 |
|---|---|---|---|
| `invalid_json` | `st=7: 资源清单格式错误（JSON 解析失败）` | 资源清单格式错误（JSON 解析失败） | 通过 |
| `missing_field` | `st=8: 资源清单格式错误（第 1 项缺少 id/type/name/url）` | 资源清单格式错误（第 1 项缺少 id/type/name/url） | 通过 |
| `bad_type` | `st=8: 资源清单格式错误（第 1 项类型非法：video）` | 资源清单格式错误（第 1 项类型非法：video） | 通过 |
| `http_url` | `st=8: 资源清单格式错误（第 1 项 url 不是 https）` | 资源清单格式错误（第 1 项 url 不是 https） | 通过 |
| `empty_items` | `st=9: 资源清单为空（items 没有内容）` | 资源清单为空（items 没有内容） | 通过 |
| `duplicate_id` | `st=8: 资源清单格式错误（id 重复：music_001）` | 资源清单格式错误（id 重复：music_001） | 通过 |
| `too_many` | `st=10: 资源清单项数过多（33 > 32）` | 资源清单项数过多（33 > 32） | 通过 |
| `fw_no_version` | `st=8: 资源清单格式错误（固件项缺少 version）` | 资源清单格式错误（固件项缺少 version） | 通过 |
| `bad_size` | `st=8: 资源清单格式错误（第 1 项 size 非法）` | 资源清单格式错误（第 1 项 size 非法） | 通过 |
| `missing_version` | `st=7: 资源清单格式错误（缺少 version/items 字段）` | 资源清单格式错误（缺少 version/items 字段） | 通过 |
| `oversize` | `st=11: 资源清单过大（超过 64 KB）` | 资源清单过大（超过 64 KB） | 通过 |

刷新失败后已有合法列表保持不清空，切回 `valid` 再刷新恢复 `manifest ok items=4 ver=1`。

测试过程中发现并修复：
1. **SD `ca.pem` 未生效**：首版 `resource_manifest_load_ca()` 用 `fseek/ftell` 取文件大小，在 FATFS 上返回异常导致返回 NULL，回退到内置 `esp_crt_bundle` 后校验失败。改为 `fread` 直接读入 8192 字节缓冲并加 `[RES] ca.pem loaded N bytes` 日志，烧录后生效。
2. **PC 端残留旧 HTTPS 服务器进程**：多个旧进程仍在使用重新生成证书前的旧服务器证书，与新 `ca.pem` 不匹配，握手报 `mbedtls_ssl_handshake returned -0x2700`。结束全部旧进程并用当前证书重启后，OpenSSL 校验 `Verify return code: 0 (ok)`，设备 TLS 握手与资源获取正常。

证据：`serial_20261229_154814_t2.txt`（T2 完整日志，包含修复过程中的 `st=6` 失败记录、随后合法清单与 11 个错误用例）；`serial_20261229_153917_t2diag.txt`（CA 修复前诊断日志）；`server.log`（PC 测试服务器请求记录）。

## T3 异常与恢复：通过

要求：两版固件 OTA 一次后显示新版本。

步骤：设备运行 A 版 `0.6.0-w11`，资源清单 `valid.json` 发现 `0.6.1-w11` → 点击“立即升级” → 下载 `firmware_b.bin` → 写入备用分区 → 校验 → 重启 → 进入在线资源页确认版本。

| 项 | 实测 | 证据 |
|---|---|---|
| 升级任务启动 | `[OTA] begin target=0.6.1-w11 cur=0.6.0-w11 url=https://192.168.43.130:8443/firmware_b.bin` | `serial_20261229_155755_t3.txt` |
| 写入分区 | `[OTA] writing partition ota_1 @0x420000`（备用槽，当前运行 ota_0） | 同上 |
| 下载完整性 | 服务器 `GET /firmware_b.bin -> 200 3542432 bytes`；设备 `[OTA] sha256 ok`（与清单 sha256 一致） | 同上、`server.log` |
| 升级成功并重启 | `[OTA] success version=0.6.1-w11 size=3542432, restarting...`；随后 `rst:0xc (SW_CPU_RESET)` | 同上 |
| 新固件启动 | `boot: Loaded app from partition at offset 0x420000`；`app_init: App version: 0.6.1-w11` | 同上 |
| 重启后功能 | WiFi 自动连接 `192.168.43.94`、SNTP 同步 `2026-12-29 15:59:14`、`[RES] manifest ok items=4 ver=1` | 同上 |
| 稳定性 | 0 `panic`、0 `Guru`、0 `task_wdt`、0 `WDT`、0 `assert`、0 `FAIL`；T3 日志 318 行 | 同上 |

补充：OTA 完成后设备的 otadata 已切换到 `ota_1`（`0x420000`）；后续若通过串口只烧录 `ota_0`（`0x20000`），设备仍会从 `ota_1` 启动，需要同时处理 otadata 或启动分区。

## 证据文件清单

- `serial_20261229_150611_t1.txt`：T1 WiFi 开关重连 5 次 + 断线自动重连日志
- `serial_20261229_154814_t2.txt`：T2 合法清单 + 11 个错误清单用例日志
- `serial_20261229_153917_t2diag.txt`：T2 排查阶段（CA 读取失败）诊断日志
- `serial_20261229_155755_t3.txt`：T3 OTA 全流程与重启后版本日志
- `serial_20261229_boot_a.txt`：A 版固件烧录后启动日志
- `server.log`：本地 HTTPS 测试服务器请求记录（manifest / firmware_b.bin）
- `serve/firmware_b.bin`：B 版固件（`0.6.1-w11`，3542432 字节）
- `w11_test_result.md`：本报告
