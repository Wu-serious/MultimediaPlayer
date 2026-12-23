# W03 T1 结果：SD 卡读取 10 个 WAV 逐个播放 —— 通过

- 日期：2026-12-23
- 固件：`firmware/player`（`feat/w03` 分支）
- 素材：SD 卡（32GB SDHC，FAT32）根目录 10 个 WAV，`01_C4_262Hz.wav`~`10_E5_659Hz.wav`，各 264,644 B（44.1kHz / 16bit / 单声道 / 3s）
- 原始日志：`tests/w03/w03_t1_20261223.txt`（第一段快速切歌 + 第二段逐首等满 3 秒）
- 串口：COM7，VS Code Monitor

## 验收对照

| 检查项 | 实测结果 | 证据 |
|---|---|---|
| SD 卡挂载 | `mounted at /sdcard`，4 线 40MHz，29638MB SDHC | 两段日志开头，重新挂载也成功 |
| 根目录扫描与编号 | `scan done: 10 wav file(s)`，id=1~10 按文件名排序，size 均 264644 | `[SD] id=N name=... size=264644` 10 行 |
| 10 首逐个播放 | id=1~10 均出现 `PLAY ... data=264600`（= 文件大小 - 44B 文件头） | 第一段与第二段 |
| 每首自然播完 | id=1~10 各出现 `EOF id=N played=264600/264600`，共 10 条（id=10 重播补 1 条，共 11 条 EOF） | 第二段 |
| 听感 | 10 行对应音高由低到高（C4→E5）逐首上升，无杂音 | 用户确认 |
| codec 打开/复用 | `codec opened: rate=44100 bits=16 out_ch=2 vol=55` 仅出现 1 次，其余 9 首复用 | 第一段 |
| 音高与单声道复制 | mono 数据复制到 L/R 输出正常，采样率 44.1k 正确 | 听感 + codec opened |
| 暂停/恢复 | 播放中按 PLAY/PAUSE：`pause id=6` / `resume id=6`；`pause id=10`→`resume id=10` 后仍能 `EOF`；暂停时确实静音 | 两段日志 + 用户确认 |
| 音量调节 | 初始 vol=55；`VOL-` ×2 → 45 → 35；`VOL+` → 45；再 `VOL-` → 35 | `vol=` 日志，步进 10 |
| RESCAN | `cmd=6` → `unmounted` → 重新挂载 → `rescan done: mount_ok=1 tracks=10` | 第一段尾部 |
| 停止态重播 | 播放结束后按 PLAY：重播当前曲目 id=10 并正常 `EOF` | 第二段尾部 `total=37` |

## 备注 / 观察

1. **点击顺序**：首次操作为误触 id=2（`cmd=5 arg=1 total=1`），随后正常点 id=1；第二段中第 4、5 首顺序对调（先点 id=5 再点 id=4）。两首各自 PLAY+EOF 均正常，不影响结论。
2. **快速切歌不产生 EOF**：第一段每首 3 秒内就被下一首打断，切歌路径直接关文件换曲，不打印 EOF，属预期行为；第二段等满 3 秒后 10 首均有 EOF。
3. **已知无害警告**：RESCAN 重新挂载时出现 `W gpio: conflict found for GPIO[23]`（SD D3 引脚被 GPIO 驱动重复配置的冲突提示）。重挂载成功、扫描 10 首正常，功能不受影响；记为 W03 已知警告，暂不处理。
4. `[AUDIO] STAT`（5 秒周期）在 3 秒短曲中不会出现，属预期；长曲播放时才会打印。
5. 全程无 panic / Guru Meditation / 重启 / 看门狗。
