# W03 T2 结果：无卡启动 3 次可进入菜单 —— 通过

- 日期：2026-12-23
- 固件：`firmware/player`（`feat/w03` 分支）
- 场景：拔掉 SD 卡冷启动 3 次（无卡期间穿插 RESCAN / 音量 / PLAY 操作，随后插卡 RESCAN 恢复播放）
- 原始日志：`tests/w03/w03_t2_20261223.txt`（3 段）

## 验收对照

| 检查项 | 第 1 次 | 第 2 次 | 第 3 次 | 结果 |
|---|---|---|---|---|
| 上电无卡挂载失败 | `send_op_cond (1) returned 0x107` → `mount failed: ESP_ERR_TIMEOUT (0x107)` | 同左（t=923ms） | 同左（t=923ms） | ✅ |
| 状态上报 | `[SD] rescan done: mount_ok=0 tracks=0 message=no sd card` | 同左 | 同左 | ✅ |
| 界面不卡死、不重启 | 无卡期间按钮均有响应日志 | 同左 | 同左 | ✅ |
| 无卡时 RESCAN | 连续 2 次 `cmd=6` 均再次 `mount failed`，界面保持在菜单 | 1 次失败后插卡再试成功 | 1 次后插卡成功 | ✅ |
| 无卡时音量键 | — | `vol`: 55→65→75→65（`VOL+ ×2`、`VOL- ×1`）正常 | — | ✅ |
| 无卡时 PLAY | — | `cmd=0` → `[AUDIO] no track to play`，不崩溃 | — | ✅ |
| 插卡后 RESCAN 恢复 | `cmd=6` → `mounted at /sdcard`、10 首、`mount_ok=1 tracks=10` | 同左 | 同左 | ✅ |
| 恢复后播放 | 多首 PLAY 正常，`EOF id=2 played=264600/264600` | 5/4/3/2/1 播放，`EOF id=1` | 1~8 播放，`EOF id=1`、`EOF id=8` | ✅ |
| panic / wdt / 重启 | 0 | 0 | 0 | ✅ |

结论：3 次无卡上电均能进入菜单并稳定提示无卡，无卡期间所有按钮（RESCAN/音量/PLAY）可响应不崩溃；插入卡后点 RESCAN 立即恢复，10 首正常播放。通过。

## 观察与备注

1. **无卡失败原因**：`send_op_cond (1) returned 0x107` → `ESP_ERR_TIMEOUT`，是 SD 卡不在位时 CMD 无应答超时，正常表现；界面状态 `mount_ok=0 tracks=0 message=no sd card`。
2. **无卡 PLAY 保护**：无卡/无曲目时点 PLAY 仅打印 `[AUDIO] no track to play`，无崩溃，状态不变。
3. **音量状态保留**：第 2 次无卡期间音量调到 65，插卡后 codec 打开为 `vol=65`，说明音量在无卡/扫描期间保持，不因挂载失败丢失。
4. **重挂警告**：每次 RESCAN 重挂仍出现 `W gpio: conflict found for GPIO[23]`（同 `docs/troubleshooting.md` #15，无害）。
5. **界面显示（用户拍照确认，2026-12-23 23:16）**：屏幕正常显示标题 `Media Player - SD WAV`、状态栏 `NO SD CARD`、列表区 `No SD card - insert FAT32 card, then tap RESCAN`、底部 4 个按钮 `PLAY/PAUSE`、`VOL -`、`VOL +`、`RESCAN`（浅色底深字，按钮蓝底白字），与设计一致，无花屏/空白/卡死。
