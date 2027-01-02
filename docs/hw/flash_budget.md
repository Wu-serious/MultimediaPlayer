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
| ota_0 | app | ota_0 | 0x20000 | 4.25 MB（0x440000） | 应用槽 A（当前运行固件） |
| ota_1 | app | ota_1 | 0x460000 | 4.25 MB（0x440000） | 应用槽 B（OTA 空中升级写入备用槽） |
| model | data | spiffs | 0x8A0000 | 3.375 MB（0x360000） | 语音模型区（esp-sr 要求标签单数 `model`，mmap 读 `srmodels.bin`） |
| assets | data | spiffs | 0xC00000 | 4 MB（0x400000） | 字库（中/日/韩，RLE 压缩 sc14/16/22）、图片等 UI 资源（偏移自字库压缩后保持不变） |

- 总计：16 MB（0x1000000），无空洞。
- **双应用槽 + otadata** 用于 OTA 升级与失败回滚。
- 烧录偏移（`build/flash_args`，分区表调整后整包烧录必须带 `model` 与 `assets`）：
  ```
  0x2000    bootloader/bootloader.bin
  0x8000    partition_table/partition-table.bin
  0xf000    ota_data_initial.bin
  0x8a0000  srmodels/srmodels.bin
  0xc00000  mmap_build/assets/assets/assets.bin
  0x20000   player.bin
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
- 2027-01-01（W15 基线）：字库启用 RLE 压缩 + 合并 sc12→sc14，assets.bin 降至 3.858 MB（余 145.6 KB），分区 `models` 3.875 MB + `assets` 4 MB（提交 `e61fe20`）。
- 2027-01-02（W15 第 1 步）：esp-sr 2.6.2 接入后，`你好小智` + AFE 预编译库使固件净增约 306 KB。即便切 `-Os` 后 `player.bin` 仍达 **4,300,464 B（0x419eb0，4.10 MiB）**，超出原 4 MiB 槽 103.7 KiB（原因：esp-sr 预编译库本身为 `-O2` 机器码，不受工程 `-Os` 影响）。
  - 因此一次调整分区：`ota_0`/`ota_1` 各 **4.25 MiB（0x440000）**，`model`（改名自 `models`，移到 `0x8A0000`）**3.375 MiB（0x360000）**，`assets` 保持 `0xC00000` 4 MiB 不变。
  - 模型方案确认：`MODEL_IN_FLASH` + 唤醒词「你好小智」`wn10_nihaoxiaozhi`（`_p2` 845,200 B，打包后 `srmodels.bin` 845,371 B）。`model` 分区 3.375 MiB 可同时容纳后续 W16 的 `mn7_cn`（目录共 2,671,387 B，合计约 3.35 MiB + 包索引头，在 3.375 MiB 内；若开 W16 需实测一次打包大小，推荐 ≥3.4 MiB 时复核）。
  - `-Os` 下 GCC 新增 `format-truncation` 告警，根 `CMakeLists.txt` 加 `-Wno-error=format-truncation`（保留警告输出、不当错误）。
  - 编译余量：`0x440000 - 0x419eb0 = 0x26150`（152.8 KiB 空闲）。注意：W16 接入 MultiNet 后固件还会增大（`libmultinet.a` 约 1.2 MB 库体，链入预估再增 150~250 KB），届时 4.25 MiB 槽很可能不够，需再评估（当前未执行 W16）。
  - 自检：`voice_probe_init()` 验证 `esp_srmodel_init("model")` 加载模型、`esp_wn_handle_from_name` 获取接口、临时创建并销毁 AFE（`MR` 格式，仅探测）：`MODEL_PROBE PASS`，`feed_chunk=512 samples (32ms)`，AFE 创建期间 `int_free=112.7KB / psram_free=11.3MB`，销毁后恢复。日志见 `tests/w15/serial_20270102_124637_w15_step1_model_probe.txt`（0 panic）。

- 2027-01-02（W15 裁剪，只保留 W21 前所需能力）：`player.bin` 由 4,300,464 B（0x419eb0，槽余 152.8 KiB）降至 **4,037,184 B（槽余 409.4 KiB）**，共省约 **257 KiB**。
  - LVGL：关闭未用控件与特性（chart/calendar/table/tabview/spinbox/roller/dropdown/keyboard/arc/led/checkbox/msgbox/list/spinner/switch/scale/win/menu/tileview/animimg/imagebutton/span/observer/theme_simple、内置 Montserrat14、demos/examples），`liblvgl` 281.3→224.7 KB。保留实际使用：obj/label/image/gif/textarea/slider/bar/line/canvas/button。
  - 蓝牙：关闭 HFP（client/AG/WBS）、AVRCP cover art，BT trace 降为 ERROR，`libbt` 418.4→340.0 KB；`BT_A2DP_SEP_NUM_MAX` 必须保持 2（AAC+SBC 两个 SEP，降 1 会导致 A2DP 初始化堆越界崩溃）。
  - 网络：关闭 IPv6、DHCPS、mDNS 查询、WiFi SoftAP/企业级/WPA3兼容，`liblwip` 97.9→67.9 KB、`libnet80211` 208.6→175.9 KB、`libwpa_supplicant` 74.8→51.8 KB。
  - 音频：关闭非 ES8389 codec 驱动（ES8389 保留）、关闭未用 GMF ALC（21.2→16.8 KB）。
  - 未处理：PNG/libpng 57 KB（esp_lv_decoder 源码写死调用 libpng，无 Kconfig 开关，待后续如需再本地覆盖组件裁剪）；`x509_crt_bundle` 67.8 KB 与 `nm_py_phrases` 80 KB 因 W18/W14 仍需保留。
  - 回归：实机启动 0 panic/assert，`MODEL_PROBE PASS`，字库/界面/蓝牙初始化/WiFi 连接正常，日志见 `tests/w15/serial_20270102_134929_w15_trim.txt`。

- 2027-01-02（W15 第二轮裁剪）：`player.bin` 4,037,184 → **3,873,392 B（槽余 569.4 KiB，约 13%）**，再省约 160 KiB（累计较裁剪前省 417 KiB / 4,300,464→3,873,392）。
  - 日志默认级别 INFO→WARN（`CONFIG_LOG_DEFAULT_LEVEL_WARN`，INFO 级 ESP_LOG 字符串与调用编译期剔除；项目自有 printf 日志仍保留）；断言改 `CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT`（保留检查、去掉文件行号字符串）；LVGL 关闭未用 `LV_USE_FLEX`/`LV_USE_GRID`。
  - 实机验证：0 panic/assert，`MODEL_PROBE PASS`，内部 RAM 空闲约 150 KB（较前次 +22 KB），日志 `tests/w15/serial_20270102_142830_w15_trim2.txt`。
  - 二次评估后**保留未动**：`x509_crt_bundle`（在线音乐流式播放直连网易 CDN 的 HTTPS 依赖 `crt_bundle_attach`，`gmf_backend.c` 未加载 ca.pem，去掉会破坏流式播放）；`esp_lv_decoder` 的 libpng 57 KB（其源码无条件调用 libpng，无 Kconfig，需本地覆盖该组件才能裁掉）。

## 4. 验证记录

- 分区表由 `gen_esp32part.py` 校验通过；`build/partition_table/partition-table.bin` 为 3072 B、7 个条目。
- 2026-12-22 23:07 烧录（`idf.py flash` 整包，偏移见上）后复位启动，串口日志确认：
  - 分区表：7 项，`ota_0` @ `0x00020000` / 4 MB、`ota_1` @ `0x00420000` / 4 MB、`models` @ `0x00820000` / 5 MB、`assets` @ `0x00D20000` / 2.875 MB，与预算表一致。
  - `Loaded app from partition at offset 0x20000` → 从 `ota_0` 启动成功。
  - PSRAM：`Found 16MB PSRAM device`，`Speed: 250MHz`，`.rodata`/`.text` XIP on PSRAM。
  - 应用启动正常：LCD 800x480 RGB565（fb_count=3）、GT1151 触摸初始化通过、LVGL adapter/bridge 启动、`Returned from app_main()`，无 panic / 重启。
  - 原始日志存档：`tests/w01/boot_ota_0_20261222.txt`。
- 体积数据来源：`riscv32-esp-elf-size build/player.elf`，`build/player.bin` 文件大小（1,100,624 B）。
