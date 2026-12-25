# W07 蓝牙耳机出声 + 音量调节 + 断连暂停/恢复 测试结果

- 测试日期：2026-12-25
- 分支：`feat/w07`
- 测试耳机：`iKF-Air Clip²`（MAC `0d:be:1a:3c:2b:ea`，AAC，MTU 666）
- 固件：`firmware/player/build/player.bin`（4,007,920 B，4 MB `ota_0` 槽余 186,384 B / 4%）

## 一、测试范围与结论

| 项目 | 步骤 | 结果 |
|---|---|---|
| 扬声器正常播放（未连蓝牙） | 直接播放曲目 1 | 通过：正常解码播放，无 `gmf decode error` |
| 蓝牙扫描与连接 | `BT PAGE` → `SCAN` → 点列表中 `iKF-Air Clip²` | 通过：`[BT] CONN connected`、A2DP Connected |
| 耳机出声（切路由） | 连接成功后回播放页播放 | 通过：耳机出声、扬声器静音（PA 关闭），状态栏显示 `BT` 输出 |
| 蓝牙音量调节 | 播放页按 `VOL +` / `VOL -` 调到 0 再调回 | 通过：耳机实际音量随之变化，0 时无声；日志 `CT: Set volume to ... ret=ESP_OK` |
| 断连保护（不黑屏/不自动外放） | 播放中点 `DISCONNECT`（或关耳机） | 通过：屏幕不黑屏重启，2 秒内自动暂停并保存进度（`pos=21s`），扬声器不外放 |
| 断连后扬声器恢复 | 断开后点播放（PLAY/TOGGLE），再按 `VOL +/-` | 通过：从断点 `21s` 重新起播，扬声器正常出声，音量调节正常 |

用户实测反馈：「测试完成，没有问题」。

## 二、关键串口证据

原始日志：`tests/w07/serial_20261225_182629_bt_fix2.txt`（共 535 行，全程仅 1 次上电 `rst:0x1 (POWERON)`，无 `SW_CPU_RESET` / `Guru Meditation` / 看门狗复位）。

- AVRCP CT 初始化与连接：
  ```
  I (1693) BT_AUD_AVRC_CT: CT init success
  W (1693) BT_BTC: A2DP Enable with AVRC
  I (48419) BT_AUD_AVRC_CT: CT conn_state evt: state 1, [0d:be:1a:3c:2b:ea]
  ```
- 蓝牙绝对音量控制（全部 `ret=ESP_OK`）：
  ```
  I (54641) BT_AUD_AVRC_CT: CT: Set volume to 50 (app range 0-100)
  [AUDIO] set BT vol=50 ret=ESP_OK
  ... (40~100 多次调节均 ESP_OK)
  ```
- 断连暂停与扬声器恢复：
  ```
  [BT] DISCONNECT addr=0d:be:1a:3c:2b:ea
  [AUDIO] BT disconnect pause id=1 pos=21s
  [AUDIO] route -> SPEAKER
  [AUDIO] BT disconnected handled, route=speaker
  [BT] CONN disconnected addr=0d:be:1a:3c:2b:ea tech=1
  [AUDIO] restart after stop id=1 pos=21s
  ```

注：两处 `ESP_ERR_INVALID_STATE` 为无害瞬态——①CT 连接建立（48.4s）之前的起播初始音量同步（自动重试已在 CT 连上后成功）；②断连瞬间协议栈停流时最后一帧尾包发送被拒（管线已停，不再写 stream）。

## 三、与 W07 正式验收（Excel 用例）的对应关系

| 用例 | 验收标准 | 当前状态 |
|---|---|---|
| W07 T1 | 指定 ikf 耳机连续播放 30 分钟 | **已通过**（2026-12-25，实播 34.8 分钟） |
| W07 T2 | 连接/断开重复 10 次状态正确 | **已通过**（2026-12-25，iKF 10 连 10 断完整配对） |
| W07 T3 | 断连后 2 秒内暂停且不自动外放 | **已通过**（2026-12-25，10 次均在约 0.03~0.13s 内暂停且不外放） |

### W07 T2 / T3 正式验收记录（通过）

- 原始串口日志：`tests/w07/serial_20261225_192052_t2_t3_10cycle.txt`（3504 行，采集窗口 19:20:52 ~ 19:31 后）。
- 固件提交：与 T1 相同（`aad6ad5` 对应源码，未重新烧录，设备未按复位键）。
- 测试结构：第 1~5 次用蓝牙页 `DISCONNECT` 按钮断开；第 6~10 次直接关闭耳机电源（物理断连）再重连。
- 计数核对（按 MAC `0d:be:1a:3c:2b:ea` 精确过滤，剔除误扫/误点其他设备 `WUQING` 的干扰记录）：
  - `CONN connected` = **10 次**；`CONN disconnected` = **10 次**；音频层 `BT disconnect pause` = **10 次**，一一对应。
  - 每次连接成功均完成 A2DP/AVRCP 建流（codec AAC）并 `route -> BT`；每次断开均切回 `route -> SPEAKER` 并进入暂停，状态栏与播放状态正确恢复。
- 10 次断开的暂停耗时与不外放核对（用相邻带毫秒 tick 日志夹逼）：

| 轮次 | 断开方式 | 保存的暂停进度 | 断开/停流处理耗时（ms） | 断开后至下次重连的 STAT 表现 |
|---|---|---|---|---|
| 1 | 按钮断开 | `pos=5s` (id=3) | ~74 ms | 断开即 `state=2 pos=5s`；约 5s 后用户手动按 PLAY 才恢复播放 |
| 2 | 按钮断开 | `pos=21s` (id=1) | ~69 ms | 断开即 `state=2`，不外放 |
| 3 | 按钮断开 | `pos=13s` (id=5) | ~35 ms | 断开后 `route -> SPEAKER`，约 1.9s 后用户手动点歌才起播 |
| 4 | 按钮断开 | `pos=12s` (id=4) | ~69 ms | 断开即暂停，不外放 |
| 5 | 按钮断开 | `pos=12s` (id=6) | ~124 ms | 断开即暂停，不外放 |
| 6 | 关耳机物理断连 | `pos=7s` (id=6) | ~96 ms | 重连前全部 `state=2`，`pos` 漂移 0s |
| 7 | 关耳机物理断连 | `pos=20s` (id=1) | ACL 断开后 ~17 ms | 重连前全部 `state=2`，`pos` 漂移 0s（见备注 ①） |
| 8 | 关耳机物理断连 | `pos=32s` (id=1) | ~97 ms | 重连前全部 `state=2`，`pos` 漂移 0s |
| 9 | 关耳机物理断连 | `pos=48s` (id=1) | ~99 ms | 重连前全部 `state=2`，`pos` 漂移 0s |
| 10 | 关耳机物理断连 | `pos=24s` (id=1) | ~102 ms | 重连前全部 `state=2`，`pos` 漂移 0s |

- 全程仅最初上电一次启动记录，本轮 10 分钟内无新增复位（`rst:` 0 次）、无黑屏、无 `Guru Meditation`、无看门狗、无 `gmf decode error`，所有 `STAT` 均 `err_cnt=0`。
- 备注 ①（非阻断边界观察）：第 7 次关耳机时，耳机先发送 A2DP 流挂起（`state=2` stream suspend，574.3s），约 16.1s 后 ACL 物理链路才真正断开（`hcif disc complete` rsn 0x13，590.4s）。在流挂起到 ACL 断开之间，保护逻辑已关闭蓝牙 GMF 管线（扬声器未外放），但软件状态仍为 `PLAYING` 导致 `pos` 空走了约 15s；ACL 断开瞬间 17ms 内即执行 `BT disconnect pause` 冻结进度。不影响 T3「断连后 2 秒内暂停」判定，后续可在 `STREAM_STATE_STOPPED`（非切歌主动 stop）时同步 `freeze_position()` 优化。
- 备注 ②（LOOP 切换）：测试前用户在播放页连续按了 4 次 `LOOP` 键（串口收到 4 次 `cmd=13`，即 `AUDIO_CMD_CYCLE_MODE`），实测确认 `LOOP: ONE`（单曲循环）与 `LOOP: ALL`（连续播放）切换功能正常。

### W07 T1 正式验收记录（通过）

- 原始串口日志：`tests/w07/serial_20261225_184450_t1_loop_ready.txt`（962 行，含 404 条周期 `STAT`）。
- 时间窗口：2026-12-25 `18:44:50` 上电启动采集，至 `19:19:35` 结束采集，墙钟跨度约 **34 分 45 秒**。
- 设备与路由：iKF-Air Clip²（`0d:be:1a:3c:2b:ea`）A2DP + AVRCP CT 连接成功，AAC 44.1kHz 编码经 `io_bt` 独立任务推流，`route -> BT`（扬声器 PA 关闭）。耳机端全程出声，用户实测确认「T1测完」。
- 连播与循环：本轮前补充了音乐自动连播与循环模式按键（`LOOP`：连续播放 `LOOP: ALL` / 单曲循环 `LOOP: ONE` 切换）。T1 在默认连续播放模式下运行，6 次自然 `EOF` 均触发 `AUTO NEXT MUSIC`，自动连播顺序：`id=1 → 7 → 8 → 9 → 10 → 11 → 12`，切歌开销约 1.15~3.19s，全部 `ret=0` 正常起播。
  - 累计有效曲目播放进度（各曲最大 `pos` 之和）约 **2000s（33.3 分钟）**，大于 30 分钟门槛。
  - 时间闭环核对：最后一条 IDF 内部 tick 日志位于第 7 首 `id=12` 起播音量同步处（`1766681 ms` = 29.44 min），随后该曲播至 `pos=321s`（5.35 min），合计 `29.44 + 5.35 = 34.79 min`，与墙钟跨度一致。
- 稳定性与资源：全程仅 1 次上电（`rst:0x1 (POWERON)`），无 `SW_CPU_RESET` / `Guru Meditation` / 看门狗复位，无 `gmf decode error`，所有 `STAT` 均 `state=1`（播放中）、`err_cnt=0`；无蓝牙断连；`min_heap` 稳定在 `9,881,848 ~ 10,686,168 B`（最低约 9.42 MiB，余量充足）。
