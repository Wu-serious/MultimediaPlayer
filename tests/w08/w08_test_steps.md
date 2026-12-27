# W08 验收实测步骤（课设验收与发布：长稳、切换与重建恢复）

- 日期：2026-12-27
- 固件：`firmware/player`（W08 工作区，`player.bin` 3,452,560 B = 0x34ae90，4 MB `ota_0` 槽余 742,000 B / 18%；assets 分区 `assets.bin` 2,628,026 B @0xd20000）
- 素材：SD 卡分类子目录 `music/`（12 组同名 MP3+LRC）+ `config/wifi.txt`（WiFi SNTP 对时）+ 空目录 `books/`、`photos/`
- 前置：W07 T1~T3 已通过（验收固件 `aad6ad5`、最终固件 `76ab553`），蓝牙集成随本固件一并回归
- 日志标记：`[SD]` 扫描、`[AUDIO] PLAY/EOF/STAT/LOOP`、`[TIME]` 对时、`[UI] meta/lyric`、`esf_buf`/`m f`（WiFi 内存异常）

## 准备

1. SD 卡目录结构（资源管理器确认）：
   ```
   /music/    12 组同名 MP3+LRC（24 个文件）
   /config/   wifi.txt（第 1 行 SSID「汐殇的nova 11」，第 2 行密码）
   /books/    空（W09 使用）
   /photos/   空（W10 使用）
   ```
2. 烧录 `player.bin` 到 0x20000（整包含 assets 分区 0xd20000 首次须烧）：
   ```
   esptool --chip esp32s31 -p COM7 -b 460800 write_flash 0x20000 player.bin 0xd20000 assets.bin
   ```
3. 开机日志预期：
   ```
   [SD] mounted at /sdcard
   [SD] id=1 name=SeVen.13-Limitless（无限）.mp3 path=/sdcard/music/... size=...
   ...
   [SD] scan done: 12 file(s) in music        ← 分类分支生效（非 fallback）
   [TIME] connecting WiFi SSID=汐殇的nova 11 ...
   [TIME] synced: <日期 时间> (UTC+8)          ← 对时成功后关 WiFi
   [TIME] WiFi stopped
   ```
   屏幕预期：左上角 `HH:MM`、右上角歌名/歌手、列表 12 项、播放时滚动歌词。
4. 串口采集：**关闭 VS Code Monitor**，运行：
   ```
   tools\serial_logger.bat --outdir tests/w08 --tag t1
   ```
   （T2/T3 换 `--tag t2` / `--tag t3`；采完 Ctrl+C 停止）

## T1 基本功能：本地播放 2 小时无崩溃

1. 复位上电，确认「准备」中全部开机日志与屏幕预期。
2. 确认 `LOOP` 图标为连续播放（LOOP ALL），点第 1 首开始播放；此后**不触碰板子**，让 12 首循环连播 ≥2 小时。
3. 期间每小时观察一次：
   - 串口 `[AUDIO] STAT` 行：`state=1`、`err_cnt=0`、`min_heap` 无持续下降趋势（无泄漏）
   - 屏幕：左上角时钟走时、歌词滚动、无黑屏/花屏
4. 通过标准：累计播放 ≥2 小时，全程无崩溃/重启/panic/看门狗，无 `gmf decode error`，`err_cnt` 保持 0，`min_heap` 稳定。
5. 记录：起止时间戳（串口行前缀）、STAT 最小 `min_heap`、EOF 连播次数。

## T2 状态与重复操作：歌曲和模式切换 50 次无资源耗尽

1. 接 T1（或复位重新开始），保持串口采集（`--tag t2`）。
2. 交替执行共 **≥50 次**：
   - 点列表任意行点播（`cmd=5`）
   - 播放页 `PREV` / `NEXT`（`cmd=6/7` 即上一首/下一首）
   - 按一次 `LOOP`（连续 ⇄ 单曲切换一次记 1 次模式切换）
   - 穿插 `PLAY/PAUSE`、`VOL ±`、拖进度条 seek 若干
3. 预期：每次点播/切换均出声正确（点谁播谁，无旧歌残留）；LOOP 图标状态与实际一致；`cmd=13` 循环切换日志与屏幕一致。
4. 通过标准：50 次操作全部正常，无崩溃、无 `err_cnt` 增长、无内存持续下降（对比 T1 记录的 `min_heap`），模式切换后行为正确（单曲循环重复播同一首 / 连续播自动下一首）。
5. 记录：切换次数明细（`cmd=5` 计数、`cmd=13` 计数）、STAT 最小 `min_heap`、`err_cnt`。

## T3 异常与恢复：按说明重建固件并演示完整流程

1. 按 `docs/build_and_recovery.md`「从零重建」一节执行：
   - 干净检出（或 `git stash` 后 `git clean -xfd firmware/player/build firmware/player/managed_components`）
   - 生成分区 assets（字库脚本可选，`assets/*.bin` 已入库可直接构建；若重新生成按脚本头注释运行）
   - 全量编译并确认无警告错误，产物大小与本文件开头一致（±KB 级）
2. 按「烧录与恢复」一节整包烧录（bootloader + 分区表 + app + assets，或仅 app+assets 视演示需要）。
3. 复位后演示完整流程（屏幕录制或拍照留证）：
   - 开机 → SD 扫描 12 首 → 左上角对时成功显示 `HH:MM`
   - 点播任一首 → 右上角歌名/歌手、滚动歌词同步
   - 切下一首 → 歌名/歌词跟随切换
   - 蓝牙页扫描连接 `iKF-Air Clip²` → 播放切到耳机 → 断开回扬声器（W07 集成回归）
4. 通过标准：重建过程与说明一致、无缺失依赖；烧录后完整流程演示全部正常，无崩溃。

## 证据归档

- 原始日志：`tests/w08/serial_<ts>_t1.txt`、`serial_<ts>_t2.txt`、`serial_<ts>_t3.txt`
- 结果对照：`tests/w08/w08_result.md`（按 W07 `w07_bt_audio_result.md` 格式）
- 回填：`项目文档/题目与进度表.xlsx`「测试用例」表 W08 T1~T3 行 +「题目与进度」M~Q 列
- 发布：分支 `feat/w08` 合入 `main`，打标签 `v0.4.0`；发布说明注明「包含蓝牙」（W07 已验收，集成回归见 T3）
