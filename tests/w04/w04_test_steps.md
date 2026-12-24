# W04 验收实测步骤（MP3 解码与播放状态机）

- 日期：2026-12-24
- 固件：`firmware/player`（分支 `feat/w04`，GMF 后端 `audio_engine + gmf_backend`）
- 素材：`assets/sd_music/w04/`（20 个有效文件 = 10 WAV + 10 MP3 交错命名）+ `w04/bad/`（3 个坏文件）
- 日志标记：`[SD]` 扫描、`[AUDIO] PLAY/EOF/STAT/vol/pause/resume/wav error`、`[AUDIO] GMF pipeline ERROR`、`[AUDIO] GMF backend ready`

## 准备

1. 把 `assets/sd_music/w04/` 目录下的 **20 个文件**（01~20）拷到 SD 卡**根目录**（不要拷 `bad/` 子目录）。
2. VS Code 打开 `firmware/player/`，`Ctrl+E D` 烧录 + Monitor（`IDF_TARGET=esp32s31`、`COM7`）。
3. 确认开机日志（PA 电源由 gmf_backend 随管线开关，上电不 open codec、无底噪）：
   ```
   [SD] scan done: 20 audio file(s)
   [SD] rescan done: mount_ok=1 tracks=20 message=ok
   [AUDIO] GMF backend ready: io_file -> aud_dec -> 3x cvt -> io_codec_dev
   ```
   点播时首帧 PCM 前出现 `[AUDIO] codec open: PA on vol=55`，播完出现 `[AUDIO] codec close: PA off`；I2S 为 `TDM TX: 44100Hz ... mclk=256x bdiv=8`，**无 `MCLK jitter` / `APLL occupied` 告警**。屏幕列表显示 20 项（可上下滚动）。

## T1 基本功能：20 个有效文件可播放

1. 从第 1 行到第 20 行逐个点击（奇数 WAV、偶数 MP3），每首等约 3~4 秒（MP3 的 alarm 约 2.9 秒、ff 约 5 秒）。
2. 预期每首都出现：
   ```
   [AUDIO] cmd=5 arg=N total=...
   [AUDIO] PLAY id=N file=...
   [AUDIO] EOF id=N
   ```
   且伴随 `ESP_GMF_FILE: Open ...`、`ESP_GMF_EVENT_STATE_FINISHED`；听到对应声音（WAV 为 C4~E5 音阶，MP3 为 alarm / 441Hz 音频）。
3. 通过标准：20 个文件均有 `PLAY` + `EOF`，无 `ERROR`、无 panic/重启、无旧歌残留。
4. 记录：`[AUDIO] STAT ... min_heap=... err_cnt=...` 的最小空闲堆与错误计数。

## T2 状态与重复操作：切歌 50 次无崩溃或旧歌曲重现

1. 快速连续点击列表行（每次点不同行，WAV 与 MP3 交替），累计 **≥50 次** `AUDIO_CMD_PLAY_INDEX`（`cmd=5`）。
2. 期间穿插：按 `PLAY/PAUSE` 暂停→确认静音→恢复继续；按 `VOL -` / `VOL +` 调音量。
3. 预期：每次 `PLAY` 后声音与所点曲目一致，不出现上一首残留/错播；无 `gmf decode error`、无 panic/wdt/重启；`err_cnt` 保持 0。
4. 通过标准：50 次切歌全部正常，无旧歌重现、无崩溃。
5. 记录：这段时间内 `[AUDIO] STAT` 的最小 `min_heap` 与 `err_cnt`。

## T3 异常与恢复：坏文件可跳过且继续操作

1. 把 `w04/bad/` 下 3 个坏文件拷到 SD 卡**根目录**（此时根目录共 23 个文件）：
   - `21_truncated.wav`（1000B，头声明 data=264600）
   - `22_badheader.wav`（31B，非 RIFF）
   - `23_bad.mp3`（31B，非 ID3/非帧同步）
2. 按 `RESCAN`（或复位），列表应显示 23 项。
3. 依次点击第 21、22、23 项，预期每项出现：
   ```
   [AUDIO] wav error: id=21 file=21_truncated.wav reason=truncated data
   [AUDIO] wav error: id=22 file=22_badheader.wav reason=not RIFF/WAVE
   [AUDIO] wav error: id=23 file=23_bad.mp3 reason=not mp3 frame
   ```
   屏幕状态栏红字 `ERROR: ...`，**不重启/不白屏**。
4. 紧接着点击第 1 首（或任意正常曲目），确认仍能正常 `PLAY` + `EOF` 出声，无需 RESCAN。
5. 通过标准：3 个坏文件均报错但不崩溃，其后正常曲目可继续播放。

## 证据归档

- 原始日志：`tests/w04/w04_t1_20261224.txt`、`w04_t2_20261224.txt`、`w04_t3_20261224.txt`
- 结果对照：`tests/w04/t1_result.md`、`t2_result.md`、`t3_result.md`
- 全部通过后再回填 Excel W04 行、提交 `feat/w04`、合入 `main` 并发布 `v0.2.0`。
