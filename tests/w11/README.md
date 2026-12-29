# W11 联网与资源清单 / 最小 OTA 验收测试素材

验收项：
- T1 基本功能：WiFi 重连测试 5 次结果可追踪。
- T2 状态与重复操作：资源清单格式错误可提示。
- T3 异常与恢复：两版固件 OTA 一次后显示新版本。

## 文件说明

- `gen_cert.sh`：生成自签 CA `certs/ca.crt` + 带 IP SAN 的服务器证书 `certs/server.crt/server.key`。
  - 用法：`bash gen_cert.sh <PC局域网IP>`。
  - 把 `certs/ca.crt` 拷到 SD 卡 `/config/ca.pem`（固件优先用 SD 上的 CA 校验 HTTPS）。
- `manifest_server.py`：本地 HTTPS 测试服务器（默认 8443，标准库，无额外依赖）。
  - 启动：`python manifest_server.py --port 8443`，所有请求打印 `[HTTPS] GET ...` 到控制台。
- `gen_w11_manifests.py`：生成 `serve/cases/*.json` 测试清单（`{HOST}` 由服务器按请求 Host 替换）。
  - 用法：`python gen_w11_manifests.py --ip <PC局域网IP> --port 8443 --fw-version 0.6.1-w11`。
  - 若 `serve/firmware_b.bin` 存在，`valid.json` 的 firmware 项自动填入真实 `size` 和 `sha256`。
- `set_case.py`：切换 `/manifest.json` 返回的用例（默认 `valid`）。
  - 用法：`python set_case.py invalid_json`（名称见 `serve/cases/`）。
- `serve/cases/`：清单用例：
  - `valid.json`：3 个媒体项 + 1 个固件项（合法）。
  - `invalid_json.json`：JSON 语法错误 → “资源清单格式错误（JSON 解析失败）”
  - `missing_field.json`：缺 name → “资源清单格式错误（第 1 项缺少 id/type/name/url）”
  - `bad_type.json`：type=video → “资源清单格式错误（第 1 项类型非法：video）”
  - `http_url.json`：url 为 http → “资源清单格式错误（第 1 项 url 不是 https）”
  - `empty_items.json`：items=[] → “资源清单为空（items 没有内容）”
  - `duplicate_id.json`：id 重复 → “资源清单格式错误（id 重复：music_001）”
  - `too_many.json`：33 项 → “资源清单项数过多（33 > 32）”
  - `fw_no_version.json`：固件项缺 version → “资源清单格式错误（固件项缺少 version）”
  - `bad_size.json`：size=0 → “资源清单格式错误（第 1 项 size 非法）”
  - `missing_version.json`：缺 version/items 字段 → “资源清单格式错误（缺少 version/items 字段）”
  - `oversize.json`：>64KB → “资源清单过大（超过 64 KB）”
- `serve/firmware_b.bin`：待 OTA 的新版固件（版本 `0.6.1-w11`，由 B 版构建产出并拷入）。
- `setup_w11_test.sh`：一键重生成证书/清单/`sd_config/`（PC 局域网 IP 变化后运行 `bash setup_w11_test.sh <PC_IP> 8443`）。
- `sd_config/`：已按当前 PC IP 生成好的 SD 配置：把 `online.txt`、`ca.pem` 拷到 SD 卡 `/config/` 下即可。
- `serial_*.txt`：各验收项串口证据（采集后归档）。
- `w11_test_result.md`：W11 T1~T3 验收结果。

## SD 卡准备（PC 侧）

1. 获取 PC 局域网 IP（`ipconfig`，与开发板同一路由器/热点）。
2. 生成证书：`bash gen_cert.sh <PC_IP>`；把 `certs/ca.crt` 拷到 SD 卡 `/config/ca.pem`。
3. 生成清单：`python gen_w11_manifests.py --ip <PC_IP> --port 8443 --fw-version 0.6.1-w11`。
4. SD 卡 `/config/online.txt` 第一行写：`https://<PC_IP>:8443/manifest.json`（UTF-8，无多余行）。
5. 启动服务器：`python manifest_server.py --port 8443`；Windows 防火墙需允许专用网络入站 8443（首次运行弹出时勾选专用网络，或管理员添加规则）。
6. 开发板 WiFi 连接同一路由器（设置→WiFi），确认右上角显示 WiFi 图标且时间同步（SNTP 校验证书需要正确时间）。

## T1：WiFi 重连测试 5 次

1. 串口采集日志（115200）。
2. 进入 设置→WiFi，连接路由器，看到“已连接”及 IP。
3. 依次制造断线并等待自动重连，共 5 次，每次记录串口日志中的断开原因与重连结果：
   - 方式 A：关闭路由器 WiFi（或手机热点）约 5 秒后重新打开 → 自动重连。
   - 方式 B：在 WiFi 页点“断开”后再点“重连”（手动断开后重连，触发重新连接）。
   - 每次重连成功应看到 `[WIFI] connected ssid=... ip=...`（具体日志以固件输出为准），并伴随 SNTP 同步 `[TIME] synced`（若时间已同步则不一定重复）。
4. 结果可追踪：记录 5 次断开的 reason 码、重连耗时（日志时间戳差值）、最终 IP；UI 状态显示“已连接”。

## T2：资源清单格式错误提示

1. 设置→在线资源，首次进入自动刷新，合法清单应显示“资源清单获取成功：共 4 项 · 版本 1”及 4 行资源（3 媒体 + 1 固件）。
2. 依次切换错误用例（每次执行 `python set_case.py <case>` 后在设备上点“刷新清单”）：
   `invalid_json`、`missing_field`、`bad_type`、`http_url`、`empty_items`、`duplicate_id`、`too_many`、`fw_no_version`、`bad_size`、`missing_version`、`oversize`。
3. 每个用例页面状态行显示对应中文错误提示且不崩溃/不保留旧列表内容（失败不清空已有列表；首次失败列表为空并显示“暂无资源”）；串口打印 `[RES] manifest ERR st=...`。
4. 切回 `valid` 刷新恢复成功；测试重复刷新/快速连点不崩溃（busy 期间点击不重复创建任务）。

## T3：两版固件 OTA

1. A 版固件：`0.6.0-w11`（设置→在线资源底部显示“当前固件版本：v0.6.0-w11”）。
2. B 版固件：`0.6.1-w11`（构建后把 `build/player.bin` 拷贝为 `serve/firmware_b.bin`，重新运行 `gen_w11_manifests.py` 更新 size/sha256）。
3. 设备联网、时间同步后进入在线资源页刷新清单（valid）：底部显示“发现新固件 v0.6.1-w11（... KB），当前 v0.6.0-w11”，出现“立即升级”按钮。
4. 点击“立即升级”，观察进度百分比（`[OTA] begin`、`writing partition ota_1`、`progress`、`sha256 ok`、`success ... restarting...`），设备重启后进入在线资源页应显示“当前固件版本：v0.6.1-w11”，且 `[OTA]` 启动日志/`esp_app_desc` 版本为 0.6.1-w11。
5. 可选异常：断网点击升级应提示“WiFi 未连接，无法升级”；篡改 sha256 应提示“固件 SHA-256 校验失败”。
