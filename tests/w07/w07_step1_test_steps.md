# W07 第一步：蓝牙栈接入 + UI 扫描/连接测试步骤

## 目标

把已验证的 A2DP 链路接入统一播放器 `firmware/player`，并在简单测试 UI 上实现「扫描设备 → 选择连接 → 断开」。本阶段不推流音频（W07 T1 30 分钟播放属下一步）。

## 固件与环境

- 分支：`feat/w07`
- 蓝牙栈：本地组件 `common_components/esp_bt_audio`（esp_bt_audio 1.2.0 源码，去掉 `idf_component.yml` 避免组件管理器联网求解）
- 角色：Classic A2DP Source，设备名 `S31-Player`
- 耳机：**ikf 蓝牙耳机**（MAC `0d:be:1a:3c:2b:ea`，AAC 48kHz 2ch，W02 T3 已验证）
- 关键 Kconfig：`CONFIG_BT_ENABLED=y`、`CONFIG_BT_BLUEDROID_ENABLED=y`、`CONFIG_BT_CLASSIC_ENABLED=y`、`CONFIG_BT_A2DP_ENABLE=y`、`CONFIG_ESP_BT_AUDIO_GMF_IO_SUPPORT=n`
- 顶层 CMakeLists 加 `add_compile_options(-Wno-stringop-truncation)`（规避 IDF 6.1 bluedroid 误报，与 bt_audio 官方例程一致）
- 启动确认：`[BT] init OK (A2DP Source, dev=S31-Player)`

## UI 布局

播放器页右上角 `BT PAGE` 按钮进入蓝牙测试页：

```
Bluetooth Test - A2DP Source
BT IDLE - tap SCAN to discover iKF earbuds   ← 状态行
[ 设备列表：NN  name  MAC  RSSI ]            ← 点任意行连接
[ SCAN ] [ STOP ] [ DISCONNECT ] [ BACK ]
```

## 操作步骤

1. 在播放器页点右上角 `BT PAGE` 进入蓝牙测试页。
2. 让 ikf 耳机进入可被发现状态（开机/长按多功能键至指示灯快闪；若已回连过板子，先关耳机再重新进入配对模式）。
3. 点 `SCAN`，等待列表出现设备（预期看到 ikf 耳机名称与 MAC `0d:be:1a:3c:2b:ea`）。
4. 点列表中 ikf 耳机那一行，观察状态行变为 `CONNECTED`，串口出现 `[BT] CONN connected addr=0d:be:1a:3c:2b:ea`。
5. 点 `DISCONNECT`，状态回到 `BT IDLE`，串口出现 `[BT] CONN disconnected`。
6. 点 `BACK` 返回播放器页，确认本地播放不受影响。

## 预期关键日志

| 阶段 | 日志 |
|---|---|
| 启动 | `[BT] init OK (A2DP Source, dev=S31-Player)` |
| 扫描开始 | `[BT] SCAN start` / `[BT] DISCOVERY started` |
| 发现设备 | `[BT] FOUND name=<name> addr=0d:be:1a:3c:2b:ea rssi=<x> cod=0x...` |
| 连接 | `[BT] CONNECT idx=N name=<name> addr=0d:be:1a:3c:2b:ea` → `[BT] CONN connected addr=0d:be:1a:3c:2b:ea` |
| 断开 | `[BT] DISCONNECT addr=...` → `[BT] CONN disconnected` |
| 异常 | 无 `ERROR` / `panic` / `Guru Meditation` |

## 本阶段边界

- 只验证扫描与连接链路，**不含 PCM→蓝牙音频推流**（W07 后续步骤）。
- 连接后 `A2DP media start` 不会触发，属预期。
- 固件体积 0x3d0240（约 3.81MB），4MB app 分区仅余 5%（约 196KB）；后续接入音频推流需关注 Flash 余量，必要时优化裁剪（如关闭 HFP/LE/PBAC 或压缩 LVGL 示例）。
