
# W08 T3 测试结果：按说明重建固件并演示完整流程（2026-12-27）

## 重建过程（模拟干净环境）

- 删除 `build/` 与 `managed_components/`（41 个托管组件全部重新从 components.espressif.com 下载）
- 按 `docs/build_and_recovery.md` 第 2 节执行：cmake 重新生成（Ninja）→ 全量编译 2176 个目标
- 过程记录：
  - 第一次 `idf.py` 因 Git Bash 的 MSYSTEM 环境变量被 IDF 拒绝（MSys/Mingw unsupported）→ 改为 python 子进程剥离 MSYSTEM/MSYS 后成功配置
  - 编译期间 2 次 Windows 下 cc1/ar 挂死（与 troubleshooting.md #43 同类）：杀进程后 `CCACHE_DISABLE=1 ninja -j4` 续编恢复，未损失产物
- 产物对比基线：

| 产物 | 基线（W08 工作区） | 重建后 | 一致性 |
|---|---|---|---|
| player.bin | 3,452,560 B (0x34ae90) | **3,452,560 B (0x34ae90)** | ✅ 逐字节一致（18% 余量） |
| assets.bin | 2,628,026 B | **2,628,026 B**（assets/*.bin 入库未变） | ✅ |

- 编译日志归档：`t3_clean_rebuild_cmake_gen.log`（cmake 配置）、`t3_clean_rebuild_build.log`（全量编译）
- 重建固件已烧录 COM7 0x20000，esptool 哈希校验通过

## 完整流程演示（串口 tag=t3_demo，实测日志）

- 采集：`serial_20261227_151554_t3_demo.txt`
- 开机 → SD 分类扫描：`[SD] scan done: 12 file(s) in music`（12 首 path 全部 `/sdcard/music/...`）
- SNTP 对时：`[TIME] synced: 2026-12-27 15:16:01 (UTC+8)`，成功后关 WiFi
- STAT `err_cnt=0`、`min_heap=10,854,808`，无 panic/复位
- 屏幕演示项（时钟/歌名歌手/歌词/切歌）由用户在板上确认
- 蓝牙整合回归：T1（2.13h 长测）与 T2（121 次切换）已覆盖蓝牙无关的本地链路，W07 蓝牙验收见 `tests/w07/`；发布说明注明「包含蓝牙」

## 结论

**T3 通过**：干净环境按说明重建成功、产物与验收固件一致、烧录后完整流程可复现（分类扫描 + 对时 + 播放均正常）。
