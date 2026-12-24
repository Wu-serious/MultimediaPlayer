# W04 T2 结果对照：切歌 50 次无崩溃或旧歌曲重现

- 日期：2026-12-24
- 原始日志：`tests/w04/w04_t2_20261224.txt`（由 `tools/serial_logger.py` 自动采集，tag=t2）
- 固件：`firmware/player`（`feat/w04`，commit `b5bb0e5` + `16b84e0`，GMF 后端 `audio_engine + gmf_backend`）
- 结论：**通过**

## 判据与实测

| 判据 | 预期 | 实测 |
|---|---|---|
| 切歌次数 | ≥50 次 `AUDIO_CMD_PLAY_INDEX`（`cmd=5`） | ✅ 59 次 `cmd=5`，覆盖 59 次 `PLAY id=N` |
| 一一对应 | 每次点播播放所点曲目 | ✅ 逐条核验 59/59 `cmd=5 arg=N` 紧随 `PLAY id=N+1`，0 错配、0 交错 |
| 旧歌残留 | 无上一首残留/错播 | ✅ 每首 `ESP_GMF_FILE: Open` 的 uri 与所点一致，无旧歌重现 |
| 暂停/音量穿插 | PLAY/PAUSE、VOL± 正常 | ✅ 3 次 `pause`（cmd=0）、7 次音量调节（55→65→75→65→55→45→35→25），暂停静音、切歌恢复 |
| 解码错误 | 无 `gmf decode error` / `GMF pipeline ERROR` | ✅ 0 |
| 崩溃/重启 | 无 panic / wdt / Run timeout / not ready | ✅ 0 |
| 错误计数 | `err_cnt=0` | ✅ 24 条 STAT 全程 `err_cnt=0` |
| 最小空闲堆 | 记录 min_heap | ✅ 11809880 B（约 11.26 MiB，全程稳定无泄漏） |

## 说明

- 快速连续切歌会打断当前曲目，故仅 2 首自然 `EOF`——快速切歌直接换文件、不打 EOF 属预期（与 W03 T2 一致）。
- PA 电源门控正常：每次开播前 `codec open: PA on`、切歌/停流后 `codec close: PA off`，空闲静音。
- 本轮同时复验了滑动噪音修复后的固件：连续交互中无 I2S 欠载爆音、无 `MCLK jitter`/`APLL occupied` 告警。
- T3（坏文件容错）本轮未执行，需将 `w04/bad/` 下 3 个坏文件拷入 SD 根目录后单独测试。
