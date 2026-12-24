# W04 第 1 步：GMF SD 卡播放管线验证（`examples/pipeline_play_sdcard_music`）

- 日期：2026-12-24
- 工程：`examples/pipeline_play_sdcard_music/`（独立示例，不进 `firmware/player`）
- 用途：先验证官方 GMF 管线在 S31 板上能解码 SD 卡 MP3 并出声，记录最小空闲堆与欠载，作为 W04 主工程接入 GMF 的可行性依据
- 固件提交：`feat/w04`（本步提交见下）
- 固件：`play_sdcard_music.bin` 1,476,800 B（0x1688c0，占 3MB app 槽约 53%，剩余 47%）

## 工程来源与适配

- 源码源自 esp-gmf 官方 `gmf_examples/basic_examples/pipeline_play_sdcard_music/main/play_sdcard_music.c`，板级适配沿用本仓 `pipeline_play_embed_music`（`components/gen_bmgr_codes` + `esp_board_manager`）。
- 关键改动（相对 embed 示例）：
  - `main/play_sdcard_music.c`：输入 IO 由 `io_embed_flash` 改为 `io_file`，播放 URL 为 `/sdcard/test.mp3`；启动时先 `esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_FS_SDCARD)` 挂载 SD 卡，结束再 deinit。
  - `sdkconfig.defaults`：`CONFIG_GMF_IO_INIT_FILE_READER=y`、`CONFIG_GMF_IO_INIT_FLASH_READER=n`、`CONFIG_GMF_AUDIO_CODEC_DECODER_TYPE_MP3=y`（并保留 `esp_gmf_audio_dec_reconfig_by_sound_info` 按 URI 识别格式）。
  - `CMakeLists.txt`：`project(play_sdcard_music)`；`components/gen_bmgr_codes/CMakeLists.txt` 的 board path 注释同步更新。
- 管线元素：`io_file → aud_dec → aud_ch_cvt → aud_bit_cvt → aud_rate_cvt → io_codec_dev`（输出 44100Hz / 16bit / 2ch 到 ES8389）。

## 烧录与实测步骤

1. 准备素材：把 `assets/sd_music/test.mp3`（36018 B，2ch 立体声 alarm.mp3，避开 W02 单声道 ASRC 坑）拷到 SD 卡根目录，命名为 `test.mp3`。
2. 用 VS Code 打开 `examples/pipeline_play_sdcard_music/`（`Ctrl+E D` 或 `Ctrl+E F` 烧录；`IDF_TARGET=esp32s31`、`COM7`）。
   - 注意：本示例为单 app 分区（`partitions.csv`：factory 3M），整包烧录即可，无 OTA 槽。
3. 打开 Monitor（`Ctrl+E M`），预期启动日志：
   ```
   [Board Manager] ...
   I (...) PLAY_SDCARD_MUSIC: [ 1 ] Mount sdcard
   I (...) PLAY_SDCARD_MUSIC: [ 2 ] Register all the elements ...
   I (...) PLAY_SDCARD_MUSIC: [ 3 ] Create audio pipeline
   I (...) PLAY_SDCARD_MUSIC: [ 3.1 ] Set audio url to play: /sdcard/test.mp3
   I (...) PLAY_SDCARD_MUSIC: [ 4 ] Start audio_pipeline
   I (...) PLAY_SDCARD_MUSIC: CB: RECV Pipeline EVT: ... sub: ESP_GMF_EVENT_STATE_FINISHED ...
   I (...) PLAY_SDCARD_MUSIC: [ 5 ] Wait stop event and stop all the pipeline
   I (...) PLAY_SDCARD_MUSIC: [ 6 ] Destroy all the resources
   ```
   同时 `ESP_GMF_MEM_SHOW` 打印开始与结束时的堆占用；耳机/喇叭能听到 alarm 音。
4. 记录：启动时最小空闲堆、`ESP_GMF_MEM_SHOW` 前后差值、是否出现 `ESP_GMF_EVENT_STATE_ERROR` 或 underrun 日志、是否全程无 panic/重启。
5. 把串口日志贴回，由助手归档到 `tests/w04/`，再判断是否进入第 2 步（主工程抽 `audio_engine` 接口并接入 `gmf_backend`）。

## 已验证项（编译阶段）

| 项 | 结果 |
|---|---|
| `idf.py --preview reconfigure` | EXIT=0，板级设备 + ES8389 + FILE_READER + MP3 解码器全部生效 |
| `ninja -j 1` 链接 | EXIT=0，`play_sdcard_music.bin` 1,476,800 B |
| `board_manager` 依赖图 | `esp_codec_dev` / `esp_lcd_touch` include 路径齐全（全新 build 后修复） |
| 固件关键字符串 | `PLAY_SDCARD_MUSIC`、`io_file`、`/sdcard/test.mp3`、`esp_gmf_io_file_init` 均已编入 |

## 实测结果（2026-12-24）

- **通过**：用户拷 `test.mp3` 烧录后实测有声音，日志见 `tests/w04/step1_pipeline_sdcard_20261224.txt`，对照表见 `tests/w04/step1_result.md`。
- 关键点：SD 卡挂载成功、`chip:es8389` 输出创建成功、`File size: 36018 byte` → 4 个 element job 完成 → `ESP_GMF_CODEC_DEV: CLose, pos = 525436/0` → `ESP_GMF_EVENT_STATE_FINISHED` → 资源释放并 `Returned from app_main()`；无 ERROR / underrun / panic / 重启。
- 堆：`ESP_GMF_MEM_SHOW` 内部空闲堆 437,883 → 436,879 B（差值 1,004 B，释放干净）；本示例未做运行中最小堆周期采样，留待第 2 步主工程补 `esp_get_minimum_free_heap_size()` 与欠载计数。

## 备注：本机编译环境注意事项

- 命令行 `idf.py build` 默认并行度高，Windows 上 cc1/ninja 偶发挂起（CPU 归零、长时间无 .o 产出）。处理办法：结束残留 `cc1`/`riscv32-esp-elf-gcc`/`ninja` 进程后，直接进 `build/` 用 `ninja -j 2`（收尾阶段 `-j 1`）增量续编，ccache 命中可加速。
- 首次 `set-target` 若 sdkconfig 未含板级配置，`board_manager` 的条件依赖（`esp_codec_dev`/`esp_lcd_touch`）不会注入，导致 `dev_lcd_touch.c` / `dev_audio_codec.c` 报缺头文件。解决：确保 `board_manager.defaults` 生效后，重命名旧 `build/` 做全新 `reconfigure` 刷新依赖图。
