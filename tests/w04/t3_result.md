# W04 T3 结果对照：坏文件可跳过且继续操作

- 日期：2026-12-24
- 原始日志：`tests/w04/w04_t3_20261224.txt`（由 `tools/serial_logger.py` 自动采集，tag=t3）
- 固件：`firmware/player`（`feat/w04`，commit `b5bb0e5` + `16b84e0`，GMF 后端 `audio_engine + gmf_backend`）
- 结论：**通过**

## 判据与实测

| 判据 | 预期 | 实测 |
|---|---|---|
| 扫描文件数 | 23 项（20 有效 + 3 坏文件） | ✅ `[SD] scan done: 23 audio file(s)`，id=21/22/23 均识别 |
| 坏文件 21 | `21_truncated.wav` 报错不崩溃 | ✅ `wav error: id=21 reason=truncated data` |
| 坏文件 22 | `22_badheader.wav` 报错不崩溃 | ✅ `wav error: id=22 reason=file too small`（见备注） |
| 坏文件 23 | `23_bad.mp3` 报错不崩溃 | ✅ `wav error: id=23 reason=not mp3 frame` |
| 崩溃/白屏 | 无 panic / wdt / 重启 | ✅ 0；状态进入 `state=3`（ERROR）后仍可继续交互 |
| 后续恢复 | 点正常曲目即可继续播放，无需 RESCAN | ✅ 紧接着点 id=20/17/8/6 均正常 `PLAY`，id=6、id=8 自然 `EOF`，穿插音量/pause 正常 |
| 错误计数 | `err_cnt=0`（预检拦截，不计入 GMF 解码错误） | ✅ 14 条 STAT 全程 `err_cnt=0` |
| 最小空闲堆 | 记录 min_heap | ✅ 11807440 B（约 11.26 MiB，稳定无泄漏） |

## 备注

- 实际点播为乱序（22 → 21 → 23），3 个坏文件均被 `precheck_file()` 在启动 GMF 管线前拦截，故无 `GMF pipeline ERROR`、无 `codec open`（PA 未打开），符合设计。
- `22_badheader.wav`（31 B）在 `wav_parse()` 中先命中最小长度校验，报 `file too small` 而非 `not RIFF/WAVE`——比测试步骤文档的预期更早、更精确定位问题，属合理偏差。
- 3 个坏文件报错后无需 RESCAN，直接点正常曲目即可恢复播放，且音量调节、pause/resume 均正常。

## W04 收口

T1 / T2 / T3 全部通过，W04 三项验收闭环，可合入 `main` 并发布 `v0.2.0`。
