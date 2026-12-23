# W02 T3 蓝牙耳机独立验证结果

- 记录日期：2026-12-23
- 工程：`examples/bt_audio`（独立官方示例 `espressif/esp_bt_audio=1.2.0:bt_audio`，**与 `firmware/player` 主工程分离，不计入整机完成**）
- 角色：经典蓝牙 **A2DP Source**（板子作音源，向耳机推流）
- 板级：`esp32_s31_korvo_1`，ESP-IDF v6.1，16MB Flash，PSRAM 200MHz，`CONFIG_EXAMPLE_BT_UI_ENABLE=n`
- 固件：`examples/bt_audio/build/bt_audio.bin`（2026-12-23 20:00:37 编译）
- 关键日志：`tests/w02/t3_bluetooth_20261223.txt`
- 验证方式：串口日志 + 耳机实际出声（不做板载 UI 显示）

## 结果：通过（连接 + 出声）

| 检查项 | 实测 | 结论 |
|---|---|---|
| 耳机连接 | 打开已配对耳机自动回连：`A2DP connection state: Connected`，MAC `0d:be:1a:3c:2b:ea`，handle 65，`audio_mtu: 666` | ✅ |
| 编码协商 | AAC（`codec type: 2`），48000Hz / 2ch，`0.94 frames/20ms`，max batch 1 | ✅ |
| 媒体启动 | 串口 `start_media` → `A2DP media start successfully.` → `A2DP audio state: Started (source)` | ✅ |
| 播源读取 | SD 卡 `/sdcard/media0/1/2.mp3`（各 36018 B，**2ch 立体声**），`Set media file: file://sdcard/media0.mp3 (index 0)`，`File size: 36018 byte` | ✅ |
| 循环播放 | 约 24 秒内完成 `media0 → media1 → media2 → media0 …` 多轮循环（`Local to BT media play` 连续切换） | ✅ |
| 实际出声 | 用户确认耳机能听到播放音乐 | ✅ |
| 稳定性 | 全程无 panic / task_wdt / 重启 | ✅ |

## 配置摘要

| 项 | 值 |
|---|---|
| 蓝牙角色 | `CONFIG_GMF_EXAMPLE_A2DP_SOURCE=y`，Classic BT |
| 关闭项 | `CONFIG_EXAMPLE_BT_UI_ENABLE=n`、`CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE=n`、`CONFIG_GMF_EXAMPLE_HFP_NONE=y` |
| 播放列表 | `file://sdcard/media0.mp3` → `media1.mp3` → `media2.mp3`（循环） |
| SD 卡 | SDHC 29638MB，FAT32，自动挂载到 `/sdcard`（`DEV_FS_FAT: Filesystem mounted, base path: /sdcard`） |
| 素材要求 | **必须 2 声道（立体声）MP3**；单声道会触发 ASRC 权重长度冲突（见 `docs/troubleshooting.md` #11） |

## 已知观察（不影响 T3 通过）

1. **L2CAP 拥塞**：约 37.7s 起 `E BT_L2CAP: l2cab is_cong_cback_context` 高频出现（100+ 次，间隔 20~70ms）。
2. **发送队列溢出致 suspend**：46.2s 触发 `btc_a2dp_source_enqueue_audio_frame audio tx queue overflow: 28` → `Failed to send frame batch: ESP_FAIL, data_len: 257, MTU: 666` → `A2DP media suspend successfully.` → pipeline `STOPPED → RELEASED`。属链路带宽/流控问题，非连接故障。
3. **耳机侧断开**：71.9s `hcif disc complete: rsn 0x13`（Remote User Terminated Connection，耳机端主动断开），之后 `Disconnected`。
4. **无害告警**：`hci cmd send: sniff ... status 0x24`（0x24 = LMP PDU Not Allowed，sniff 省电协商被对端拒绝）、`ESP_BT_GAP_MODE_CHG_EVT mode 0/2`、`OLM_LMP: acl lmp unpack failed` 均为正常协商/省电行为，不是故障。

> 后续 W07 若要长时间蓝牙播放，需针对 L2CAP 拥塞做优化（例如降低码率/编码选 SBC、缩短距离或减少 2.4G 干扰、调整发送缓冲）。

## 结论

W02 T3 验收项「记录耳机是否连接出声及配置，不将独立例程记为整机完成」已满足：耳机成功连接并出声，配置与关键日志已归档；本独立例程**不计入整机完成**。至此 W02 三项（T1/T2/T3）全部通过。
