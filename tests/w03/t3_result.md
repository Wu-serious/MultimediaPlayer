# W03 T3 结果：截断 WAV 报错不影响其它播放 —— 通过

- 日期：2026-12-23
- 固件：`firmware/player`（`feat/w03` 分支）
- 卡内容：根目录 10 首正常 WAV + `11_truncated.wav`（1000 B，头声明 data=264600）+ `12_badheader.wav`（31 B，非 RIFF），共 12 项
- 原始日志：`tests/w03/w03_t3_20261223.txt`；屏幕照片：`IMG_20261223_232525.jpg`（23:25 拍摄）

## 验收对照

| 检查项 | 实测 | 结果 |
|---|---|---|
| 12 项全部被扫描列出 | `[SD] id=11 name=11_truncated.wav size=1000`、`id=12 name=12_badheader.wav size=31`、`scan done: 12 wav file(s)` | ✅ |
| 点第 11 项（截断 WAV） | `[AUDIO] cmd=5 arg=10 total=1` → `[AUDIO] wav error: id=11 file=11_truncated.wav reason=truncated data` | ✅ |
| 屏幕错误提示 | 状态栏红字 `ERROR: truncated data`，第 11 项保持橙色高亮，列表正常显示 03~12（可滚动），未重启/未白屏 | ✅ |
| 之后正常曲目仍可播 | 点 id=7：`PLAY id=7 ... data=264600` → `EOF id=7 played=264600/264600` | ✅ |
| 无 panic / 重启 / 死机 | 全程 0 | ✅ |

结论：截断文件被 `wav_parse()` 正确识别并报 `truncated data`，界面红字提示且不崩溃，错误后其它曲目照常播放。通过。

## 备注

1. `11_truncated.wav` 校验依据：文件头 `data` 声明 264600 B，实际文件仅 1000 B，`data_offset + data_size > file_size` → `truncated data`。
2. 可选项 `12_badheader.wav` 本轮仅被扫描进列表（第 12 项），未点击；`wav_parse()` 对非 RIFF 文件会报 `not RIFF/WAVE`（待点击即验，可选）。
3. 点错误项后播放状态回到空闲，再点曲目直接正常播放，无需 RESCAN。
