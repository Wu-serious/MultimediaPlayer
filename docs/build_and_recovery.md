# 构建与恢复说明（firmware/player）

本说明覆盖：从零重建固件、烧录、SD 卡素材准备、常见构建失败恢复。
适用环境：Windows + ESP-IDF **v6.1**（`C:\esp\v6.1\esp-idf`）+ VS Code ESP-IDF 插件 2.3.0。

## 1. 环境要求

| 项 | 值 |
|---|---|
| 目标芯片 | esp32s31（**preview 目标**，IDF ≥ v6.1） |
| IDF_PATH | `C:\esp\v6.1\esp-idf` |
| Python（构建用） | `C:\Espressif\tools\python\v6.1\venv\Scripts\python.exe` |
| 串口 | COM7（CP210x，115200） |
| 屏幕/LCD | 4.3" 800×480 RGB + GT1151 触摸（BSP `esp32_s31_korvo`，已入库 `common_components/`） |

- VS Code 插件会自动补 `--preview`；工程 `.vscode/settings.json` 已配 `idf.customExtraVars.IDF_TARGET=esp32s31`、`idf.port=COM7`。
- `managed_components/` 与 `dependencies.lock`：lock 入库锁定组件版本；`managed_components/` 不入库，首次构建时组件管理器自动从 `components.espressif.com` 下载。

## 2. 从零重建

### 2.1 生成 UI assets（字库/唱片图，产物已入库可跳过）

`firmware/player/assets/` 下的 5 个 `.bin`（en16/sc16/sc22/icon20/vinyl_disc）已提交入库，**正常构建无需重新生成**。若修改了字符集需重新生成：

```
D:/Python/python.exe D:/desktop/Graduation/tools/lv_font_conv/gen_assets_fonts.py
```

脚本输出直接写到 `firmware/player/assets/`（字符集 = GB2312 全集 + LRC 字符 + 符号；依赖 node_modules 与 Noto/Montserrat/FontAwesome 字体源，路径见脚本头部）。

### 2.2 编译（命令行）

工程路径必须**全 ASCII**（中文路径会在 kconfig 阶段因 UTF-8→GBK 误解码报 `FileNotFoundError`）：

```
set IDF_PATH=C:\esp\v6.1\esp-idf
cd /d D:\desktop\Graduation\MultimediaPlayer\firmware\player
idf.py build
```

或增量（已配置过一次后）：

```
set IDF_PATH=C:/esp/v6.1/esp-idf
ninja -C build -j 8
```

VS Code 快捷键：`Ctrl+E B` 构建 / `F` 烧录 / `M` 监视 / `D` 构建+烧录+监视 / `P` 选端口。

### 2.3 编译产物

- `build/player.bin` ≈ 3.45 MB（`ota_0` 4 MB 槽余 18%）
- assets 分区镜像由构建自动打包：`build/mmap_build/assets/assets/assets.bin` ≈ 2.63 MB（分区 0x2e0000 = 2.875 MB）

## 3. 烧录与恢复

### 3.1 整包烧录（首次 / 变更分区表后）

```
esptool --chip esp32s31 -p COM7 -b 460800 write_flash ^
  0x0     build/bootloader/bootloader.bin ^
  0x8000  build/partition_table/partition-table.bin ^
  0x20000 build/player.bin ^
  0xd20000 build/mmap_build/assets/assets/assets.bin
```

或 `idf.py -p COM7 flash`（FLASH_IN_PROJECT 已附带 assets 分区）。

### 3.2 只更新应用 / 只更新资源

```
esptool --chip esp32s31 -p COM7 -b 460800 write_flash 0x20000 build/player.bin
esptool --chip esp32s31 -p COM7 -b 460800 write_flash 0xd20000 build/mmap_build/assets/assets/assets.bin
```

### 3.3 恢复出厂（擦除用户区）

```
esptool --chip esp32s31 -p COM7 erase_flash     ← 擦后须整包重烧（含 assets）
```

## 4. SD 卡素材

```
/sdcard/
├── music/    MP3 + 同名 .lrc（UTF-8），根目录平铺，文件名 ≤47 字节
├── config/   wifi.txt（第 1 行 SSID，第 2 行密码，UTF-8 无 BOM）
├── books/    TXT（W09）
└── photos/   JPEG（W10）
```

子目录不存在或为空时固件自动回退根目录扫描（兼容旧卡）。

## 5. 常见构建失败与恢复

| 现象 | 原因 | 处理 |
|---|---|---|
| `cannot move location counter backwards (…→…)` 链接报错 | IDF v6.1 esp_wifi 的 `.rodata_wlog_*` 进入 `.flash.rodata_noload`，与模板 `_rodata_reserved_end` 位置冲突 | 本地已修补 `C:/esp/v6.1/esp-idf/components/esp_system/ld/ld.flash.sections`（原文件备份 `ld.flash.sections.orig_bak`）；随后**删除 `build/esp-idf/esp_system/ld/sections.ld`** 强制重新生成再编 |
| kconfig 阶段 `FileNotFoundError: 瀹樻柟…` | 工程路径含中文 | 工程移到全 ASCII 路径 |
| Windows 下编译器/`ar.exe`/ccache 卡死（0xC0000005） | 偶发，多见于全量重编 | 结束卡住进程，删半成品 `build/esp-idf/<comp>/lib<comp>.a`，`CCACHE_DISABLE=1 ninja -C build -j 8` 续编 |
| `Failed to resolve component 'esp32_s31_korvo'` | `EXTRA_COMPONENT_DIRS` 未生效 | 确认用仓库内 `firmware/player/CMakeLists.txt`（已设 `common_components/`） |
| 组件下载中断、`.component_hash` 缺失 | 网络中断 | 删 `managed_components/` 与 `dependencies.lock` 中对应条目后重新 `idf.py build`（或整目录删除重新解析） |
| sdkconfig 改动后全量重编极慢 | 正常行为 | 保持 `-j 8`；勿用 `idf.py fullclean` 除非必要 |

## 6. 固件版本与验收对照

| 标签 | 内容 | player.bin | 备注 |
|---|---|---|---|
| v0.1.0 | W01 最小工程 | — | 分区/HelloWorld |
| v0.2.0 | W04 MP3 管线 | — | 20 文件播放/切歌/坏文件 |
| v0.3.0 | W05/W06 章节与进度 | — | NVS 续播/睡眠定时 |
| v0.4.0（本说明对应） | W08 冻结：含 W07 蓝牙 + W08 歌词/时钟/字库/分类目录 | 0x34ae90 | 发布说明：**包含蓝牙**（W07 验收固件 `aad6ad5`、最终固件 `76ab553`） |
