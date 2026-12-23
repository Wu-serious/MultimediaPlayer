# W03 SD 卡文件与 WAV 播放 —— 实测步骤与证据采集

- 适用固件：`firmware/player`（分支 `feat/w03`）
- 界面：顶部标题 + 状态栏 + 10 行曲目菜单（可上下滑动）+ 底部 `PLAY/PAUSE`、`VOL -`、`VOL +`、`RESCAN`
- 技术链路：SDMMC 4 线挂载 `/sdcard`（FAT32，不自动格式化）→ 扫描根目录 `.wav` 并过滤 → 按文件名排序分配 ID → `wav_parse()` 校验头 → 512 帧/块读 PCM（单声道复制到 L/R）→ ES8389 输出

## 一、素材准备

工程内 `assets/sd_music/`：

| 文件 | 用途 |
|---|---|
| `01_C4_262Hz.wav` … `10_E5_659Hz.wav` | 10 个规范 WAV（44.1kHz / 16bit / 单声道 / 3 秒，C4~E5 十个音，各 264,644 B） |
| `bad/11_truncated.wav` | **T3 用**：保留完整头（声明 data=264600）但文件仅 1000 B |
| `bad/12_badheader.wav` | 可选：非 WAV 内容（31 B），预期 `not RIFF/WAVE` |

- **T1 用卡**：格式化 FAT32，根目录只放 10 个 `01_…`~`10_…` 的 WAV 后插板。
- **T3 用卡**：在 T1 基础上把 `bad/11_truncated.wav` 也拷到根目录（列表中显示为第 11 项）。

## 二、逐项实测

### W03 T1 基本功能：10 个 WAV 逐个可播放

1. 插好含 10 个 WAV 的卡，上电或复位，打开串口监视器。
2. 启动日志应出现：
   ```
   [SD] mounted at /sdcard
   [SD] id=1 name=01_C4_262Hz.wav size=264644
   ...
   [SD] id=10 name=10_E5_659Hz.wav size=264644
   [SD] scan done: 10 wav file(s)
   [SD] rescan done: mount_ok=1 tracks=10 message=ok
   ```
   屏幕显示 10 行曲目，状态栏 `STOPPED   Vol: 55%`。
3. 从上到下依次点击 10 行曲目，每行应听到对应音高（依次升高，约 3 秒）并自动停止；当前行高亮为橙色。
4. 每行串口应出现：
   ```
   [AUDIO] PLAY id=N file=xx.wav rate=44100 ch=1 bits=16 data=264600
   [AUDIO] EOF id=N played=264600/264600
   ```
   第 1 首会多一行 `[AUDIO] codec opened: rate=44100 bits=16 out_ch=2 vol=55`（后 9 首同采样率复用 codec，不重复打开）。
5. 通过标准：10 首均有 `PLAY` + `EOF` 日志且耳机/喇叭均出声，无 panic / 重启。
6. 留存：串口日志（含 10 个 `PLAY`/`EOF`）存到 `tests/w03/w03_t1_20261223.txt`，可截图菜单。

### W03 T2 状态与重复操作：无卡启动 3 次可进入菜单

1. **拔掉 SD 卡**，上电启动 3 次（每次可复位或重新上电；也可点 `RESCAN` 触发重扫）。
2. 每次启动应出现：
   ```
   [SD] mount failed: ESP_ERR_...(0x...)
   [SD] rescan done: mount_ok=0 tracks=0 message=no sd card
   ```
   屏幕正常进入菜单界面：状态栏 `NO SD CARD`，列表区提示 `No SD card - insert FAT32 card, then tap RESCAN`，底部 4 个按钮可点击、不卡死、不重启。
3. 可选：无卡时点一次 `RESCAN`，串口出现 `[AUDIO] cmd=6 arg=0 ...` + 再次 `[SD] mount failed`，界面仍停留在菜单。
4. 通过标准：3 次启动均能进入菜单并显示无卡提示，无 panic / 重启 / 死机。
5. 留存：3 次启动关键日志存到 `tests/w03/w03_t2_20261223.txt`。

### W03 T3 异常与恢复：截断 WAV 提示失败而非死机

1. 把 `assets/sd_music/bad/11_truncated.wav` 拷到 SD 卡根目录，插入并上电，列表应显示 11 项。
2. 点击第 11 项 `11_truncated.wav`，预期：
   ```
   [AUDIO] cmd=5 arg=10 total=...
   [AUDIO] wav error: id=11 file=11_truncated.wav reason=truncated data
   ```
   状态栏变红显示 `ERROR: truncated data`，其余 10 首仍可点击播放，系统无重启/死机。
3. 可选：再放 `12_badheader.wav` 点击，预期 `reason=not RIFF/WAVE`，同样只报错不崩溃。
4. 通过标准：截断文件被识别并提示失败，之后正常曲目可继续播放，全程无 panic / 重启。
5. 留存：错误日志存到 `tests/w03/w03_t3_20261223.txt`，可截取红色 `ERROR:` 界面。

## 三、串口日志抓取提示

- 烧录完成后在 VS Code 打开 Monitor（`Ctrl+E M`）；退出用 `Ctrl+]` 或点终端垃圾桶，不要按 `Ctrl+C`。
- 如遇 COM7 无法打开，先确认没有残留的多层 `idf_monitor` 进程占用。
