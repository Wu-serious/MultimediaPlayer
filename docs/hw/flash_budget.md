# Flash 分区预算与固件体积（W01 · T3）

- 记录日期：2026-12-22
- 目标芯片：ESP32-S31（ESP32-S31-Korvo-1 开发板），16 MB Flash（0x1000000），16 MB PSRAM（实测 128 Mbit，见启动日志）
- 构建：ESP-IDF v6.1（preview 目标），LVGL 9.5.0，最小移植框架（Hello LVGL）

## 1. 分区表（`firmware/player/partitions.csv`）

| 名称 | 类型 | 子类型 | 起始偏移 | 大小 | 用途 |
|---|---|---|---|---|---|
| （bootloader） | — | — | 0x2000 | 约 24 KB | 二级引导，启动时读取 0x8000 分区表 |
| （分区表） | — | — | 0x8000 | 3 KB（0x1000 预留） | 分区表 |
| nvs | data | nvs | 0x9000 | 24 KB（0x6000） | 配网信息、播放进度等键值设置 |
| otadata | data | ota | 0xF000 | 8 KB（0x2000） | 记录当前从 ota_0 还是 ota_1 启动（OTA 槽选择） |
| phy_init | data | phy | 0x11000 | 4 KB | 射频校准数据 |
| ota_0 | app | ota_0 | 0x20000 | 4 MB | 应用槽 A（当前运行固件） |
| ota_1 | app | ota_1 | 0x420000 | 4 MB | 应用槽 B（OTA 空中升级写入备用槽） |
| models | data | spiffs | 0x820000 | 3.875 MB（0x3E0000，原 1 MB / 5 MB） | 语音模型预留区（W15 字库压缩+合并 sc12→sc14 后扩至 3.875 MB） |
| assets | data | spiffs | 0xC00000 | 4 MB（0x400000，原 6.875 MB） | 字库（中/日/韩，RLE 压缩 sc14/16/22）、图片等 UI 资源 |

- 总计：16 MB（0x1000000），无空洞。
- **双应用槽 + otadata** 是 W01 的硬性要求，用于后续 OTA 升级与失败回滚（新固件写入另一槽，启动失败可回切）。
- 烧录偏移（`build/flash_args`）：
  ```
  0x2000   bootloader/bootloader.bin
  0x8000   partition_table/partition-table.bin
  0xf000   ota_data_initial.bin
  0x20000  player.bin
  ```

## 2. 当前固件体积（2026-12-22 23:04 构建）

| 指标 | 数值 |
|---|---|
| `player.bin` 实际大小 | 1,100,624 B ≈ **1.05 MB** |
| ELF text | 851,586 B |
| ELF data | 248,926 B |
| ELF bss（运行时占用 RAM，不占 Flash） | 827,660 B |
| 应用槽大小 | 4 MB = 4,194,304 B |

### 应用槽余量

```
单槽占用率 = 1,100,624 / 4,194,304 ≈ 26.2%
剩余空间   = 3,093,680 B ≈ 2.95 MB
```

参考官方出厂固件（`Firmware/s31_korvo_factory_v021.bin`）曾在单槽 `factory` 中放约 6 MB 资源量级，本工程把资源/模型拆到独立分区，应用槽只放代码，4 MB 足够覆盖后续功能增长。

## 3. 后续增长预估与预算红线

| 阶段 | 预计新增到应用槽的内容 | 预计增量 | 累计占用 | 是否超 4 MB |
|---|---|---|---|---|
| W01（当前） | 最小框架 + LVGL | 1.05 MB | 1.05 MB | 否 |
| W02 | 音频解码、播放状态机、最小 UI | +0.6~1.0 MB | 1.7~2.1 MB | 否 |
| W03~W04 | 播放器界面、歌单、图片/字体（小资源可放 assets） | +0.5 MB | 2.2~2.6 MB | 否 |
| W05~ | 蓝牙、联网、OTA 组件 | +0.5~0.8 MB | 2.7~3.4 MB | 接近上限，需关注 |
| 阈值 | 单槽上限的 85% ≈ 3.48 MB | — | — | 超过需裁剪组件或提升到 8 MB 双槽方案（不可行，总量不够） |

- **红线**：`player.bin` 超过 **3.48 MB**（单槽 85%）时先做组件裁剪（去未用字体/字库、关调试日志、`-Os`）。
- **resources 类资源不放进应用槽**：图片、字库、语音模型一律放 `assets` / `models`，避免挤占 OTA 槽。
- 语音模型预算目前未占用；W14 为容纳中/日/韩字库（约 5.5 MB），`models` 一度由 5 MB 缩至 1 MB、`assets` 扩至 6.875 MB（起点 0x920000）。
- 2027-01-01（W15）：字库启用 RLE 压缩（`CONFIG_LV_USE_FONT_COMPRESSED=y`，`gen_nm_fonts.py` 去 `--no-compress`）+ 合并 sc12→sc14（去掉 sc12.bin、27 处 `FONT_CN12` 改指 `FONT_CN14`），assets.bin 由 5.71 MB 降至 3.858 MB（余 145.6 KB）。分区重划为 `models` 3.875 MB（0x820000）+ `assets` 4 MB（0xC00000），既容纳 W15 唤醒词模型（int16 ~826 KB），也够 W16 命令词模型 `mn7_cn`（2.66 MB）。启动日志见 `tests/w15/serial_20270101_192842_w15_compressed_font.txt`（0 panic）。

## 4. 验证记录

- 分区表由 `gen_esp32part.py` 校验通过；`build/partition_table/partition-table.bin` 为 3072 B、7 个条目。
- 2026-12-22 23:07 烧录（`idf.py flash` 整包，偏移见上）后复位启动，串口日志确认：
  - 分区表：7 项，`ota_0` @ `0x00020000` / 4 MB、`ota_1` @ `0x00420000` / 4 MB、`models` @ `0x00820000` / 5 MB、`assets` @ `0x00D20000` / 2.875 MB，与预算表一致。
  - `Loaded app from partition at offset 0x20000` → 从 `ota_0` 启动成功。
  - PSRAM：`Found 16MB PSRAM device`，`Speed: 250MHz`，`.rodata`/`.text` XIP on PSRAM。
  - 应用启动正常：LCD 800x480 RGB565（fb_count=3）、GT1151 触摸初始化通过、LVGL adapter/bridge 启动、`Returned from app_main()`，无 panic / 重启。
  - 原始日志存档：`tests/w01/boot_ota_0_20261222.txt`。
- 体积数据来源：`riscv32-esp-elf-size build/player.elf`，`build/player.bin` 文件大小（1,100,624 B）。
