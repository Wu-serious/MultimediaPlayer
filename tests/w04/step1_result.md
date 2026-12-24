# W04 第 1 步实测结果：GMF SD 卡 MP3 播放管线验证

- 日期：2026-12-24
- 工程：`examples/pipeline_play_sdcard_music/`（独立示例，不进 `firmware/player`）
- 固件：`play_sdcard_music.bin` 1,476,800 B（提交 `d87689e`，分支 `feat/w04`）
- 素材：`assets/sd_music/test.mp3`（36018 B，2ch 立体声，放 SD 卡根目录 `/sdcard/test.mp3`）
- 原始日志：`tests/w04/step1_pipeline_sdcard_20261224.txt`
- 结论：**通过**——GMF 管线成功从 SD 卡读取、解码 MP3 并输出到 ES8389，用户确认有声音，全程无 panic/重启。

## 验收对照

| 检查项 | 日志证据 / 现象 | 结果 |
|---|---|---|
| SD 卡挂载 | `DEV_FS_FAT: Filesystem mounted, base path: /sdcard`、`SDABC / SDHC / 40.00 MHz / 29638MB / 4 线` | ✅ |
| ES8389 输出就绪 | `DEV_AUDIO_CODEC: Create esp_codec_dev success, chip:es8389`、`ADEV_CODEC: ch_num=2, bits=16`、`I2S_HW: TDM TX: 44100Hz` | ✅ |
| 管线组装 | `io_file → aud_dec → aud_ch_cvt → aud_bit_cvt → aud_rate_cvt → io_codec_dev`，`[3.1] Set audio url to play: /sdcard/test.mp3` | ✅ |
| MP3 解码出声 | `ESP_GMF_FILE: File size: 36018 byte` → `aud_dec_proc` 等 4 个 job 完成 → `ESP_GMF_CODEC_DEV: CLose, pos = 525436/0`（累计输出 PCM 525436 B）；用户确认喇叭出声 | ✅ |
| 正常结束 | `ESP_GMF_FILE: No more data, ret: 0`、`CLose ... pos = 36018/36018`、`ESP_GMF_EVENT_STATE_FINISHED`、`[6] Destroy all the resources`、`main_task: Returned from app_main()` | ✅ |
| 无错误/欠载事件 | 全程无 `ESP_GMF_EVENT_STATE_ERROR`、无 underrun / `tx queue overflow` 类日志 | ✅ |
| 无 panic/重启 | 全程无 panic、wdt、重启 | ✅ |

## 堆与缓冲数据

| 指标 | 数值 | 说明 |
|---|---|---|
| 启动内部空闲堆（`app_main` Line:88 `Inter`） | 437,883 B（约 427.8 KB） | `ESP_GMF_MEM_SHOW` 采样点 1 |
| 结束内部空闲堆（`app_main` Line:154 `Inter`） | 436,879 B（约 426.6 KB） | `ESP_GMF_MEM_SHOW` 采样点 2 |
| 前后差值 | 1,004 B | 资源释放干净，无明显泄漏 |
| 总堆（含 PSRAM） | 17,212,515 B → 17,211,511 B | PSRAM 充足 |

说明：
- 本示例仅在 `app_main` 首尾各打印一次 `ESP_GMF_MEM_SHOW`，**未做播放期间的最小空闲堆周期采样**，因此"运行中最小空闲堆"尚不能直接给出数值；正式主工程（第 2 步）会按规划第 4 步补充 `esp_get_minimum_free_heap_size()` 与欠载计数。
- 解码器输出缓冲有一次自动扩容告警 `W ESP_GMF_ASMP_DEC: Not enough memory for out, need:4608, old: 1024, new: 4608`（1024→4608 B），属初始化阶段一次性扩容，无害。
- 另有 `W ADEV_CODEC: Channel mask / MCLK multiple is not set, default to ...`（默认 0x3 / 256）与 teardown 时 `W GMF_SETUP_AUD_CODEC: Unregistering default decoder`，均为正常提示。

## 结论与下一步

GMF 管线在 S31 板上读 SD 卡 MP3 出声的最小链路已验证通过，板级适配（SD 卡挂载、ES8389、FILE_READER、MP3 解码、输出格式转换）全部工作正常，具备接入主工程的条件。

下一步（第 2 步）：在 `firmware/player` 中抽出稳定的 `audio_engine` 接口，将现有 WAV 实现包成 `simple_backend` 回归 W03 三用例，再新增 `gmf_backend`（MP3 + WAV）接入 GMF 管线，UI 命令切到该接口。
