# W04 第 2 步结果：主工程接入 GMF 管线（audio_engine + gmf_backend）

- 日期：2026-12-24
- 分支：`feat/w04`（承接第 1 步 `d87689e`）
- 结论：**编译通过**（`player.bin` 2,944,880 B / 0x2cef70，占 4MB OTA 槽约 72%，剩余 30%）。待用户烧录实测 T1/T2/T3。

## 架构分层（工程化落地）

```
ui/ui.c  ──audio_send_cmd / audio_play_index──▶  audio_engine (audio.c)
                                                   │ 命令队列 + 状态机 + 快照 + SD 扫描
                                                   │ 预检 + 事件队列
                                                   ▼
                                              gmf_backend.c
                                                   │ GMF 管线：
                                                   │ io_file -> aud_dec -> ch/bit/rate_cvt -> io_codec_dev
                                                   ▼
                                    BSP esp_codec_dev_handle_t (ES8389) + sd_store (/sdcard)
```

- 对外 API（`audio.h`）、命令枚举、快照结构、UI 全部与 W03 保持一致，UI 仅改标题/无文件提示文案。
- `sd_store_scan_media()` 扫描根目录 `.wav` + `.mp3`（按名排序、ID=下标+1），上限由 16 提高到 **32**（`AUDIO_MAX_TRACKS`/`SD_STORE_MAX_FILES`），支持 20+ 文件。
- `audio.c` 播放前对 WAV 复用 `wav_parse`（精确定位 `truncated data` / `not RIFF/WAVE`），对 MP3 检查 ID3 或 MPEG 帧同步（`not mp3 frame`）。
- GMF 事件回调（FINISHED/ERROR/STOPPED）经 `s_evt_q` 投递到 audio_task，更新快照并打印 `[AUDIO] EOF` / `[AUDIO] wav error ... reason=gmf decode error`。
- 切歌用 `stop → reset → set_in_uri → reconfig_by_sound_info → loading_jobs → run` 复用常驻 pool/task/pipeline，避免旧歌残留与堆碎片（对应 T2）。
- 每 5 秒打印 `[AUDIO] STAT ... min_heap=... err_cnt=...`（`esp_get_minimum_free_heap_size()` 与 GMF 错误/欠载计数，对应规划第 4 步）。

## 关键决策：不引入 esp_board_manager

主工程沿用自研 `esp32_s31_korvo` BSP 提供 SD 挂载与 codec handle，GMF 管线只需一个 `esp_codec_dev_handle_t` 和 `/sdcard` 挂载点，因此不引入 `esp_board_manager`（其条件依赖默认关闭），避免推翻 W01–W03 的显示/触摸/SD 基础。

## esp_codec_dev 1.6.2 → 2.0.0-rc2 适配（GMF 1.2 硬约束）

`gmf_io`/`gmf_loader` 要求 `esp_codec_dev ~2.0.0-beta1`，与主 BSP 原 `^1.5.9` 无交集，故升级并适配 `common_components/esp32_s31_korvo/`：

| 位置 | 旧（1.6.2） | 新（2.0.0-rc2） |
|---|---|---|
| `idf_component.yml` | `esp_codec_dev: ^1.5.9` | `~2.0.0-beta1` |
| `bsp_audio_codec_init` 参数 | 含 `esp_codec_dec_work_mode_t codec_mode` | 删除该参数，由 `dev_type` 决定 DAC/ADC |
| `es8389_codec_cfg_t` | 扁平字段 `codec_mode/pa_pin/master_mode/use_mclk/hw_gain/no_dac_ref` | `sys_cfg{is_master,no_mclk}` / `dac_cfg{ref_enable}` / `pa_cfg{pa_pin,pa_active_low,hw_gain}` / `adc_cfg{digital_mic,label}` |
| `audio_codec_i2c_cfg_t` | `.port` + `.addr` + `.bus_handle` | 删 `.port`，`.addr` + `.bus_handle` + `.clock_speed_hz=10000` |
| I2S/其他 API | `audio_codec_new_i2s_data` / `esp_codec_dev_new/open/write/set_out_vol` | 完全兼容 |

依据：2.0.0-rc2 自带 `test_apps/codec_dev_test/main/boards/esp32s31/test_board_es8389.c`（同板 ES8389 配置）。

## 依赖与可复现性

- `main/idf_component.yml` 固定 `gmf_core/io/audio/loader ~1.2`、`esp_audio_codec ~2.7`、`esp_asrc ~1.2`。
- `managed_components/` 由组件管理器按锁下载（不入库，符合仓库 .gitignore）；`dependencies.lock` 入库锁定版本。
- `sdkconfig.defaults` 补入 GMF Kconfig（FILE_READER / CODEC_DEV_TX / DECODER MP3+WAV），保证换机/清空 sdkconfig 后仍可复现构建。
- 备份：`D:\desktop\Graduation\.workbuddy\backup\w04_bsp_20261224\`（BSP 与依赖改动前原件）。

## 待用户实测

按 `tests/w04/w04_test_steps.md`：拷 `assets/sd_music/w04/` 20 个有效文件到 SD 根目录，烧录 `firmware/player`，完成 T1（20 文件可播）、T2（50 次切歌）、T3（3 坏文件跳过），回贴日志后归档证据、回填 Excel、提交并合入 main、发布 v0.2.0。
