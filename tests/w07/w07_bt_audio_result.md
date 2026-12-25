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

本轮验证了 W07 实施第 1~4 步的**功能正确性**，以下**时长/次数型正式验收**尚未满额执行：

| 用例 | 验收标准 | 当前覆盖情况 |
|---|---|---|
| W07 T1 | 指定 ikf 耳机连续播放 30 分钟 | 已验证能持续耳机出声，但本轮时长约 20s 量级，未做满 30 分钟 |
| W07 T2 | 连接/断开重复 10 次状态正确 | 本轮手动连接断开数次均正常，未做满 10 次计数 |
| W07 T3 | 断连后 2 秒内暂停且不自动外放 | 已验证现象符合（2 秒内暂停、不外放、无重启），可在 T1/T2 轮次中一并计时记录 |

以上正式用例在 Excel 中仍保留「待确认」，待安排整段时间补齐后再回填为「通过」并刷新用例通过率。
