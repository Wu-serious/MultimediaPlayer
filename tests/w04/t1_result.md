# W04 T1 结果对照：20 个有效文件可播放

- 日期：2026-12-24
- 原始日志：`tests/w04/w04_t1_20261224.txt`
- 固件：`firmware/player`（`feat/w04`，GMF 后端 `audio_engine + gmf_backend`，BSP `TDM/APLL/44100`）
- 结论：**通过**

## 判据与实测

| 判据 | 预期 | 实测 |
|---|---|---|
| 扫描文件数 | `[SD] scan done: 20 audio file(s)` | ✅ 20，WAV/MP3 交错，id=1~20 |
| 20 首 PLAY | 每首 `[AUDIO] PLAY id=N` | ✅ 20/20 |
| 自然 EOF | 每首 `[AUDIO] EOF id=N` | ✅ 19 首自然 EOF；id=14 被快速切歌打断（`pos=32768/36018` → 切 id=16），属预期 |
| 解码错误 | 无 `gmf decode error` / `ERROR` | ✅ 0 |
| 崩溃/重启 | 无 panic / wdt / Run timeout | ✅ 0 |
| 旧歌残留 | 无 | ✅ 每首 uri 与所点一致 |
| 错误计数 | `err_cnt=0` | ✅ 全程 0 |
| 最小空闲堆 | 记录 min_heap | ✅ 11810000 B（约 11.27 MiB，全程稳定无泄漏） |

## 播放顺序（乱序点播，覆盖 WAV+MP3）

`1 → 3 → 2 → 4 → 5 → 6 → 7 → 8 → 9 → 10 → 11 → 12 → 13 → 15 → 14(切) → 16 → 17 → 18 → 19 → 20`

期间穿插音量调节（`vol=55→45→35→25→35`），均正常生效且不影响播放。

## 备注

- 日志中 `W ESP_GMF_ASMP_DEC: Not enough memory for out, need:4608, old: 1024, new: 4608` 为 MP3 解码器输出缓冲自动扩容，无害（紧随其后正常解码 EOF）。
- `W ADEV_CODEC: Channel mask / MCLK multiple is not set, default to 0x3/256` 为默认参数提示，无害。
- 本轮同时验证了 PA 电源门控：每首 `codec open: PA on` → 播完 `codec close: PA off`，空闲静音、无叠加噪音。
