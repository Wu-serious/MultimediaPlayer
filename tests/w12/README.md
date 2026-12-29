# W12 完整下载与离线入库 验收测试素材

验收项：
- T1 基本功能：音频/TXT/图片各 3 个校验一致。
- T2 状态与重复操作：关闭 WiFi 重启仍可使用。
- T3 异常与恢复：重复下载按资源 ID 处理不产生错误重复条目。

## 文件说明

- `gen_w12_media.py`：生成 `serve/media/` 下 9 个测试文件（3 个合法双声道 44.1kHz MP3、3 个 UTF-8 TXT、3 张 JPEG）。
- `gen_w12_manifests.py`：按实际文件 size/sha256 生成 `serve/cases/valid.json`（9 项：`w12_music_01~03`、`w12_book_01~03`、`w12_photo_01~03`，含真实 URL/size/sha256）与 `bad_sha.json`（首项故意错哈希），并把 `serve/active.txt` 设为 `valid.json`（`{HOST}` 由服务器按请求 Host 替换）。
- `setup_w12_test.sh`：一键重新生成素材与清单。
- `serve/media/`：9 个下载源文件。
- `serve/cases/`：`valid.json`、`bad_sha.json`。
- 复用 `tests/w11/manifest_server.py`（W12 增加了 `--root` 参数）与 `tests/w11/certs/` 自签证书；SD 卡沿用 W11 的 `/config/online.txt`（`https://192.168.43.130:8443/manifest.json`）与 `/config/ca.pem`。
- `serial_boot_w12.txt`：0.6.0-w12 启动日志。
- 关键验收日志：
  - `serial_20261229_163422_t1.txt`：T1 前 8 项下载（3 音频 + 2 TXT + 3 图片），含逐项 size/SHA-256 校验。
  - `serial_20261229_165034_t1b.txt`：补下载 `w12_book_02`（脚本观测 9/9 完成）、音频标题修复后播放、测试图片浏览。
  - `serial_20261229_182444_t1n.txt`：T2 关闭 WiFi 后重启、离线播放/阅读/看图；以及相册自动暂停/恢复 WiFi 验证。
  - `serial_20261229_184647_t3b.txt`：T3 重复点击跳过、重启后再点跳过（索引 9 条无新增）。
- 其余 `serial_*_t1c~t1m`、`serial_*_t3.txt` 为排查过程日志，已在 `.gitignore` 中忽略不入库。
- `w12_test_result.md`：W12 T1~T3 验收结果与问题修复摘要。

## 启动测试服务器

```bash
cd tests/w12
"C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe" ../w11/manifest_server.py \
  --port 8443 --root serve \
  --cert ../w11/certs/server.crt --key ../w11/certs/server.key
```

当前测试 IP：PC `192.168.43.130`，设备 `192.168.43.94`；若 IP 变化先运行 `tests/w11/setup_w11_test.sh <新IP>` 更新证书/CA/online.txt。

## T1 音频/TXT/图片各 3 个校验一致

1. 设备联网后进入 `设置 → 在线资源`，刷新清单，应显示 9 项。
2. 依次点击 9 个资源行，行状态 `点击下载 → 下载中 N% → 已下载`，底部显示下载完成路径。
3. 串口应出现 9 条 `[DL] done ... sha256=ok`（含 9 条 `[DL] sha256 ok`），无 `[DL] FAIL`。
4. 验证入库：音乐列表出现 3 首“测试音频一/二/三”且可播放（标题不乱码）；电子书目录出现 3 本“测试书籍一/二/三”且可阅读；相册目录出现 3 张“测试图片一/二/三”且可显示。

## T2 关闭 WiFi 重启仍可使用

1. `设置 → WiFi` 关闭 WiFi 开关，确认无 WiFi 图标。
2. 断电/复位重启设备；重启后 WiFi 仍保持关闭（不联网）。
3. 音乐 3 首可播放、电子书 3 本可阅读、相册 3 张可显示；无 SD 读取错误、无重启/看门狗。
4. 说明：进入相册时会临时暂停 WiFi（若开着），退出相册回桌面自动恢复连接；音乐/电子书不受 WiFi 开关影响。

## T3 重复下载按资源 ID 处理

1. 打开 WiFi 连接；进入 `设置 → 在线资源` 刷新清单（9 项应显示已下载）。
2. 对已下载项重复点击（如 **测试音频一** 连点 2~3 次，**测试书籍一/图片一** 各点一次）：每行保持“已下载”，底部显示“重复资源已跳过”，串口出现 `[DL] skip duplicate id=...`，不应出现新的 `[DL] done`。
3. 重启设备后再点同一资源一次，确认仍为跳过。
4. 验证无重复：`/config/downloads.txt` 仍 9 行、每个 ID 仅 1 行；音乐/电子书/相册中各测试资源均只有 1 份。
5. 可选异常：用 `bad_sha.json` 替换有效清单后点击未下载项应显示 `下载失败：SHA-256 校验失败`（W12 可选、W13 扩展异常/取消/空间不足）。
