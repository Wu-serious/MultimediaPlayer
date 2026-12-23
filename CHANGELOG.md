# 变更记录

本文件记录 MultimediaPlayer 工程按版本的历史变更，格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/)。

## [v0.1.0] - 2026-12-23

### Added
- 建立 Git 仓库与目录骨架：`docs/`、`tests/`、`tools/`、`releases/`，以及 `README.md`、`.gitignore`、`CHANGELOG.md`。
- 固件主工程 `firmware/player` 最小移植框架：ESP-IDF v6.1（esp32s31 preview 目标）+ LVGL 9.5.0，点亮 800×480 RGB LCD 显示 "Hello LVGL"。
- 双 OTA 分区表（16 MB Flash）：nvs / otadata / phy_init / ota_0(4MB) / ota_1(4MB) / models(5MB) / assets(2.875MB)，预留 OTA 升级与语音模型、UI 资源空间。
- 工程配置固化：`sdkconfig.defaults` 与 `sdkconfig` 关闭 esptool stub（压缩下载）、开启 ccache、LVGL 断言告警抑制等。
- W01 测试证据：`docs/hw/flash_budget.md`（分区预算）、`tests/w01/` 下启动日志与 T1/T2/T3 结果记录。

### Verified
- **W01 T1**：两轮 Full Clean → Build → Flash 清洁构建均正常启动，无 panic / 复位。
- **W01 T2**：GT1151 五点触摸各 10 次共 50 次，坐标映射正确，无翻转 / 偏移。
- **W01 T3**：Flash 16 MB / PSRAM 16 MB 识别正常；`player.bin` 约 1.05 MB，占 ota_0 槽 26.2%，从 0x20000 启动成功。

[v0.1.0]: https://github.com/Wu-serious/MultimediaPlayer/releases/tag/v0.1.0
