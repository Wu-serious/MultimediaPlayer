# W07 蓝牙耳机出声 + 音量调节 + 断连暂停/恢复 测试结果

- 测试日期：2026-12-25
- 分支：`feat/w07`
- 测试耳机：`iKF-Air Clip²`（MAC `0d:be:1a:3c:2b:ea`，AAC，MTU 666）
- 正式验收固件：`aad6ad5`（T1/T2/T3 执行时固件，`player.bin` 4,007,920 B，4 MB `ota_0` 槽余 186,384 B / 4%）
- 最终交付固件：`76ab553`（在正式验收后合入断流冻结、切歌加速、蓝牙拥塞保流与设备名修复；`player.bin` 4,010,176 B = 0x3d30c0，4 MB `ota_0` 槽余 184,128 B / 4%）

## 一、测试范围与结论

| 项目 | 步骤 | 结果 |
|---|---|---|
| 扬声器正常播放（未连蓝牙） | 直接播放曲目 1 | 通过：正常解码播放，无 `gmf decode error` |
| 蓝牙扫描与连接 | `BT PAGE` → `SCAN` → 点列表中 `iKF-Air Clip²` | 通过：`[BT] CONN connected`、A2DP Connected |
| 耳机出声（切路由） | 连接成功后回播放页播放 | 通过：耳机出声、扬声器静音（PA 关闭），状态栏显示 `BT` 输出 |
| 蓝牙音量调节 | 播放页按 `VOL +` / `VOL -` 调到 0 再调回 | 通过：耳机实际音量随之变化，0 时无声；日志 `CT: Set volume to ... ret=ESP_OK` |
| 断连保护（不黑屏/不自动外放） | 播放中点 `DISCONNECT`（或关耳机） | 通过：屏幕不黑屏重启，2 秒内自动暂停并保存进度（`pos=21s`），扬声器不外放 |
| 断连后扬声器恢复 | 断开后点播放（PLAY/TOGGLE），再按 `VOL +/-` | 通过：从断点 `21s` 重新起播，扬声器正常出声，音量调节正常 |
| 对端停流立即冻结 | 播放中关耳机（先 A2DP suspend、后 ACL 断开） | 通过：收到 `STREAM state=2/3` 即冻结进度、置暂停并切回扬声器路由，不自动外放 |
| 切歌与蓝牙拥塞保护 | 14MB MP3 首播、连续切下一首、快进/快退 | 通过：起播由 5047 ms 降至 163 ms，进度从 0s 起跳；瞬时队列拥塞不再销毁音频流，无 `gmf play failed` |
| 蓝牙设备名称 | 扫描列表、等待多轮上报与远端查名 | 通过：空名残包不再覆盖已有名称；无名设备主动查询远端名称，列表无 `unknown` |

用户实测反馈：基础功能「测试完成，没有问题」；后续回归「测试完成，基本没有问题」；主动查名后确认「这次没有发现unknown了」。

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
- 备注 ①（已在 `cc6ffb9` 修复并回归）：第 7 次关耳机时，耳机先发送 A2DP 流挂起（`state=2` stream suspend，574.3s），约 16.1s 后 ACL 物理链路才真正断开（`hcif disc complete` rsn 0x13，590.4s）。正式验收时在流挂起到 ACL 断开之间管线已停（未外放），但软件状态仍为 `PLAYING` 导致 `pos` 空走约 15s。后续已新增 `AUDIO_PRIV_BT_STREAM_STOPPED`：收到 `STREAM_STATE_STOPPED/RELEASED` 即同步停蓝牙管线、保存进度、冻结 `pos`、置暂停并切回扬声器路由（不自动外放）；`serial_20261225_194906_w07_stream_freeze_v2.txt` 与 `serial_20261225_195935_w07_fast_switch.txt` 均见 `STREAM state=2/3` 后立即 `BT disconnect pause`，断点冻结无空走。
- 备注 ②（LOOP 切换）：测试前用户在播放页连续按了 4 次 `LOOP` 键（串口收到 4 次 `cmd=13`，即 `AUDIO_CMD_CYCLE_MODE`），实测确认 `LOOP: ONE`（单曲循环）与 `LOOP: ALL`（连续播放）切换功能正常。

### W07 T1 正式验收记录（通过）

- 原始串口日志：`tests/w07/serial_20261225_184450_t1_loop_ready.txt`（962 行，含 404 条周期 `STAT`）。
- 时间窗口：2026-12-25 `18:44:50` 上电启动采集，至 `19:19:35` 结束采集，墙钟跨度约 **34 分 45 秒**。
- 设备与路由：iKF-Air Clip²（`0d:be:1a:3c:2b:ea`）A2DP + AVRCP CT 连接成功，AAC 44.1kHz 编码经 `io_bt` 独立任务推流，`route -> BT`（扬声器 PA 关闭）。耳机端全程出声，用户实测确认「T1测完」。
- 连播与循环：本轮前补充了音乐自动连播与循环模式按键（`LOOP`：连续播放 `LOOP: ALL` / 单曲循环 `LOOP: ONE` 切换）。T1 在默认连续播放模式下运行，6 次自然 `EOF` 均触发 `AUTO NEXT MUSIC`，自动连播顺序：`id=1 → 7 → 8 → 9 → 10 → 11 → 12`，切歌开销约 1.15~3.19s，全部 `ret=0` 正常起播。
  - 累计有效曲目播放进度（各曲最大 `pos` 之和）约 **2000s（33.3 分钟）**，大于 30 分钟门槛。
  - 时间闭环核对：最后一条 IDF 内部 tick 日志位于第 7 首 `id=12` 起播音量同步处（`1766681 ms` = 29.44 min），随后该曲播至 `pos=321s`（5.35 min），合计 `29.44 + 5.35 = 34.79 min`，与墙钟跨度一致。
- 稳定性与资源：全程仅 1 次上电（`rst:0x1 (POWERON)`），无 `SW_CPU_RESET` / `Guru Meditation` / 看门狗复位，无 `gmf decode error`，所有 `STAT` 均 `state=1`（播放中）、`err_cnt=0`；无蓝牙断连；`min_heap` 稳定在 `9,881,848 ~ 10,686,168 B`（最低约 9.42 MiB，余量充足）。

## 四、正式验收后的回归修复与复测（最终固件 `76ab553`）

W07 T1～T3 正式验收后，针对实测暴露的边界问题继续修复并完成回归；最终交付固件为 `76ab553`，正式验收记录仍保留在测试固件 `aad6ad5`。

| 修复项 | 提交 | 根因与改法 | 回归证据与结果 |
|---|---|---|---|
| 对端停流立即冻结 | `cc6ffb9` | 关耳机先发 A2DP suspend 后才 ACL 断开，期间软件进度空走；新增 `AUDIO_PRIV_BT_STREAM_STOPPED`，收到 `STREAM_STATE_STOPPED/RELEASED` 即停蓝牙管线、保存进度、冻结 `pos`、置暂停并切回扬声器路由（不自动外放） | `serial_20261225_194906_w07_stream_freeze_v2.txt`、`serial_20261225_195935_w07_fast_switch.txt`：`STREAM state=2/3` 后立即 `BT disconnect pause` 且断点冻结；用户确认 1 秒内暂停、无黑屏 |
| 首播切歌延时与跳秒 | `cc6ffb9` | 首播同步全文件建帧索引（14MB MP3 实测 4888ms）拖住出声且进度空走；移除起播同步建索引，改为 `mp3_fast_duration_sec`（读头 64KB，优先 Xing/Info 帧数，否则按首帧码率估算）毫秒级算时长，索引仅在 seek/断点定位时按需建并每 256 帧让出 CPU | `serial_20261225_195935_w07_fast_switch.txt`：`id=11` 起播 `total=163ms`（`idx=0ms`），`id=9/10/12` 首播 232/328/562ms，进度从 0s 起跳 |
| 蓝牙拥塞自毁流 | `cc6ffb9` | `bt_audio_a2dp_src.c` 欠帧补发无上限，瞬间 `ESP_FAIL`（`overflow: 28`）即主动 `SUSPEND` 并销毁 stream，后续报 `gmf play failed`；限制单次追赶补帧上限，瞬时失败只丢当前包保流，不再一次失败销毁整条流 | 上述日志连续切歌无 `gmf play failed`、无因拥塞触发 `SUSPEND`；用户确认切到《小曾姑娘》及连续切下一首正常 |
| 蓝牙设备名变 `(unknown)` | `cc6ffb9` / `54b41f9` | 同一 MAC 的异步扫描残包 `name=`（空名、`rssi=0 cod=0`）覆盖已有名称；`device_collect` 改为非空名才更新、非 0 信号才更新并过滤全 0 MAC；补 `BDNAME` 解析与 `ESP_BT_GAP_READ_REMOTE_NAME_EVT` 转发，对无名经典设备调 `esp_bt_gap_read_remote_name()` 主动查名；仍无名兜底显示 `Unknown-<MAC尾号>` | `serial_20261225_201408_w07_name_fix.txt`、`serial_20261225_202833_w07_name_query.txt`：`iKF-Air Clip²` 名称保持稳定；用户确认「这次没有发现unknown了」 |

- 回归期间无黑屏、无看门狗/重启、无 `gmf decode error`；已归档排障条目 `docs/troubleshooting.md` #29～#36（W07 问题全覆盖，含 #36 对端停流冻结）。
- 最终 `main` 与 `origin/main` 同步至 `76ab553`，工作区验证日志已归档。
