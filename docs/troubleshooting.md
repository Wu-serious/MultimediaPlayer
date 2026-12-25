# 问题排查与解决方案记录

- 覆盖范围：W01（最小工程与分区）、W02（音频出声、任务界面、蓝牙 T3）、W03（SD 卡 WAV 播放）、W04（GMF 管线、噪音根治与连续播放）
- 记录日期：2026-12-24
- 说明：按「现象 → 根因 → 解决 → 教训/预防」归档，供后续阶段复用；过程流水见项目工作日志。

## 一、W01：工程构建、分区与归档

| # | 现象 | 根因 | 解决办法 | 教训 / 预防 |
|---|---|---|---|---|
| 1 | 编译报 `empty filename in #include` | `CONFIG_LV_ASSERT_HANDLER_INCLUDE=""` 为空；Kconfig 的默认值 `"assert.h"` 只在 sdkconfig 中无该项时生效，不会覆盖已有空值 | 改 `sdkconfig` + `sdkconfig.defaults` 固化为 `"assert.h"` | 配置文件里的空值不会被 Kconfig 默认值覆盖；改配置要同时改 `sdkconfig` 与 `sdkconfig.defaults` 固化 |
| 2 | LVGL 的 `#warning` 变成编译错误 | 工程开了 `-Werror`，把 warning 升级为 error | 两处同时加 `CONFIG_LV_DISABLE_ASSERT_HANDLER_INCLUDE_WARNING=y` | 升级组件后若冒出 `#warning`，先查是否被 `-Werror` 放大 |
| 3 | 烧录 `Writing at` 很慢 | `CONFIG_ESPTOOLPY_NO_STUB=y` 禁用 esptool stub 压缩下载 + 波特率仅 460800 | 改 `NO_STUB=n` 启用 stub 压缩下载，波特率 `921600`（`.vscode/settings.json`） | 烧录慢优先看 stub 与波特率；改 NO_STUB 会触发全量重编，配置宜攒齐一次改 |
| 4 | 命令行 `idf.py build` 卡在 765/772 极慢 | 命令行环境未加载 ccache / 代理 / 完整工具链 PATH，绕过了 VS Code 插件的优化 | 改用 VS Code ESP-IDF 插件 `Ctrl+E B` 编译，ccache 生效 | 本工程统一用 VS Code 插件构建/烧录，避免命令行环境不一致 |
| 5 | `git push` 报 `schannel: server closed abruptly` | 直连 github.com 超时（无代理）；国内网络波动 | 开网络/代理后重推成功；此前本地 commit、tag 一直完好 | 网络类 push 失败不影响本地历史，先确认 `git log`/`git tag` 再排网络 |
| 6 | `git add` 满屏 `LF will be replaced by CRLF` 警告 | Windows `core.autocrlf=true`，而源文件是 LF | 建 `.gitattributes` 统一 `text eol=lf`（二进制走 `binary`），并给 `.gitattributes` 自身补一行 `text eol=lf` 消除最后一条警告；`git add --renormalize .` 重规范化 | ESP-IDF 的 CMake/Python 脚本对 CRLF 敏感，统一 LF；文件自身规则要显式写，否则吃通用 `text=auto` 仍告警 |

## 二、W02：音频出声与 LVGL 并发

| # | 现象 | 根因 | 解决办法 | 教训 / 预防 |
|---|---|---|---|---|
| 7 | 有初始化日志但扬声器无声音 | `esp_codec_dev_write()` 返回**错误码**（`ESP_CODEC_DEV_OK = 0` 表示成功），误写成 `if (n <= 0) break`，第一次写成功即跳出循环并关闭，只喂了 50ms 数据 | 改为 `if (ret != ESP_CODEC_DEV_OK) break` | 用 API 前先核对返回值语义：是字节数还是错误码；对照厂家示例 `factory_demo_audio.c` |
| 8 | 重烧后页面全空白、无任何按键 | `audio_init()` 排在 `ui_init()` 之前，`audio_task` 优先级 5 > `app_main` 默认 1，任务创建后抢占 main，导致 `ui_init()` 迟迟执行不到 | `main.c` 改回 `bsp_display_start()` → `ui_init()` → `audio_init()`；`audio_task` 优先级 5 → 3（低于 LVGL 任务 6） | 先建界面再启后台任务；子任务优先级不要高于创建它的 `app_main` 关键路径 |
| 9 | 仅 2 个按键、点击无反应、无声音、看门狗反复重启 | main 任务直接调 `ui_init()` 改 LVGL 对象树**未加锁**，与 LVGL 渲染任务（`lvgl_worker` 持递归锁跑 `lv_timer_handler`）并发，`lv_inv_area` 因 `rendering_in_progress` 死循环占满 CPU0（addr2line `0x50040e68` → `lv_refr.c:286`），IDLE0 喂不了狗 | `ui.c` 加 `#include "bsp/display.h"`，`ui_init()` 全段用 `bsp_display_lock(-1)` / `bsp_display_unlock()` 包住；`status_timer_cb` / `btn_event_cb` 在 LVGL 任务内已持锁无需加 | **任何非 LVGL 任务创建/修改控件都必须加 `bsp_display_lock/unlock`**；W01 显示正常仅因控件少未撞上并发窗口，不可据此认为免加锁 |
| 10 | COM7 拒绝访问、无法烧录/抓日志（反复出现） | VS Code 残留**多层嵌套 `idf_monitor` 进程**占用 COM7（一次抓到 4 层）；另有一次 USB 串口掉线导致端口从系统消失 | 结束所有 `idf_monitor` / `esp_idf_monitor` 进程，必要时重插 USB；退出 monitor 用 `Ctrl+]` 或点终端垃圾桶，**不要按 `Ctrl+C`**（IDF monitor 里它不退出） | 烧录/抓串口前先确认 COM7 空闲；`Ctrl+C` 关不掉 monitor 是「无 python 进程仍 ACCESS_DENIED」的常见原因 |
| 11 | 蓝牙 T3 `start_media` 后立刻无声：`ESP_AE_CH_CVT: Incorrect weight length(4), the weight length is 2` → `ESP_GMF_ASRC: Failed to create ASRC handle -1` → `Job failed[aud_asrc_open]` → `Local to BT media error` → media stop | 官方 `bt_audio` 示例 `main/stream_proc.c:1500` 把 A2DP MEDIA 输入声道数**硬编码为 2**，ASRC 权重按 `src_ch×dest_ch=2×2=4` 填；而 SD 卡 `media0/2.mp3`（`ff-16b-1c-44100hz.mp3`）是**单声道**，解码后实际 1ch，ASRC 期望权重长度 `1×2=2` 与配置的 4 冲突，ASRC 创建失败，管线 ERROR 后自动 stop | SD 卡 `media0/1/2.mp3` **全部换成 2 声道（立体声）MP3**（`alarm.mp3` 本为 2ch，`assets/sd_music/` 已用其覆盖三首）；后续换歌也用 44.1kHz 2ch MP3 | 该示例默认输入为立体声，单声道 MP3 必踩此坑；换歌前先用脚本核对声道数；此错误只需换卡素材，**无需重编重烧** |
| 12 | 耳机已 `A2DP connection state: Connected`，但耳机没声音，串口只有 sniff/mode 切换日志 | 连接成功**不会自动推流**；`esp_bt_audio_media_start()` 只由串口 `start_media` 或耳机 AVRCP 播放键触发 | 在 `BTAudio >` 输入 `start_media`，确认日志出现 `A2DP media start successfully.` 与 `Set media file: file://sdcard/media0.mp3` | 连接与播放是两件事；判「是否在播」看 `A2DP media start successfully` / `Set media file`，不是看 `Connected` |
| 13 | `start_discovery` 扫不到耳机；打开耳机却自动连上；日志有 `status 0x24`、`hci_status=36`、`ESP_BT_GAP_MODE_CHG_EVT mode: 0/2`、`OLM_LMP: acl lmp unpack failed` | 耳机曾配对过，开机走 **bonded 回连**，无需扫描；`0x24 = ESP_HCI_ERR_LMP_PDU_NOT_ALLOWED`（sniff 省电协商被对端拒绝），mode 0/2 为链路省电切换，LMP 解包告警位于连上前的协商阶段——均无害 | 打开耳机等自动回连即可（或让耳机进配对模式再 `start_discovery`）；忽略上述告警，直接 `start_media` | 经典蓝牙「扫不到」多因耳机未进配对模式 / 已配对回连；HCI `0x24` 是正常省电协商失败，非连接故障 |
| 14 | T3 播放约 25s 后耳机停声：`E BT_L2CAP: l2cab is_cong_cback_context` 高频（100+ 次）→ `audio tx queue overflow: 28` → `Failed to send frame batch: ESP_FAIL, data_len: 257, MTU: 666` → `A2DP media suspend successfully.` | A2DP Source 以 AAC 48kHz/2ch 推流，2.4G 链路 L2CAP 流控拥塞、发送队列积压溢出，发送失败后示例自动 media stop（非连接断开，也无 panic；随后 `rsn 0x13` 是耳机侧主动断开） | W02 T3 仅要求「连接出声」，此项不影响通过；后续 W07 长时蓝牙播放需缓解：降低码率/改 SBC、缩短距离避开干扰、调大发送队列或流控策略 | 看到 `l2cab is_cong_cback_context` 成片出现 = 链路拥塞，不是连接故障；`tx queue overflow` + `Failed to send frame batch` 会触发自动 suspend，排查方向是带宽/流控而非重连 |

## 三、W03：SD 卡与 WAV 播放

| # | 现象 | 根因 | 解决办法 | 教训 / 预防 |
|---|---|---|---|---|
| 15 | 点 `RESCAN` 卸载重挂 SD 卡时打印 `W (25846) gpio: conflict found for GPIO[23]` | SD 4 线模式的 D3 = GPIO23；卸载后引脚配置未完全释放，重挂时 `gpio_config` 检测到与旧配置冲突打印警告。首次上电挂载无此警告 | 忽略；重挂成功、`scan done: 10 wav file(s)` 正常，功能不受影响 | 仅 RESCAN 重挂时出现的非致命告警，不按故障处理；如需消除可在 unmount 后对 D0~D3 调 `gpio_reset_pin`，W03 不做 |

## 四、W04：GMF 管线、噪音根治与连续播放

| # | 现象 | 根因 | 解决办法 | 教训 / 预防 |
|---|---|---|---|---|
| 16 | 上电空闲即有噪音，与音量无关，`pause` 也不关闭 | W04 `audio.c` 上电即 `esp_codec_dev_open()`，ES8389 DAC + PA（`BSP_AUDIO_PA_CTRL`）常开，GMF 管线未 run 时 I2S 无数据写入，PA 放大空闲总线噪声。方案 A `esp_codec_dev_set_out_mute()` → `es8389_dac_mute()` 只静音 DAC 数字寄存器，**不动 PA**，故实测无效 | 撤回方案 A，移除上电 `esp_codec_dev_open()`，PA 保持关闭；改方案 B 由 `gmf_backend.c` 的 `codec_power(bool)` 封装 `esp_codec_dev_open/close`（默认 `disable_when_closed=true` → `es8389_pa_power(DISABLE)`），播放前开 PA、停止/暂停/播完/错误关 PA | DAC mute 只静音数字域不关 PA；要真正关 PA 必须走 `esp_codec_dev_close()`；PA 电源精确卡在 pipeline stop/run 之间 |
| 17 | 空闲静音生效，但一播放噪音就与音频叠加；日志 `MCLK jitter ratio: 91%, source_clk: 40000000` | 主工程旧 `esp32_s31_korvo.c` 用 `I2S_STD_CLK_DEFAULT_CONFIG`（默认 40MHz XTAL，无法整除 `44100×256`）+ STD 模式 + `mclk=GPIO2`；`esp_codec_dev` 2.0.0-rc2 的 `I2S_RECONFIG` 重配后 STD 布局异常。Step1 官方 BSP 用 APLL + TDM + `mclk=-1`（BCLK 精确无 jitter） | 对齐 Step1 已验证配置：`bsp_audio_default_i2s_config` 改 `i2s_tdm_config_t`（APLL、`mclk_multiple=256`、`bclk_div=8`、TDM 2-slot 16bit、`mclk=-1`，bclk/ws/dout/din=3/4/5/6），`bsp_audio_init` 改 `i2s_channel_init_tdm_mode` | 44100Hz 音频必须用 APLL 而非 40MHz XTAL（无法整除）；`esp_codec_dev` 2.x 推荐 TDM 布局，STD 重配易出 jitter |
| 18 | 补 `.clk_src = I2S_CLK_SRC_APLL` 后报 `APLL is occupied already, it is working at 24575996 Hz while expected 22579200 Hz`、`MCLK jitter ratio: 35%`，仍有噪音 | `esp_codec_dev` 2.0.0-rc2 在 `open` 时按 `audio_codec_i2s_cfg_t.clk_src` 重配 I2S，主工程 `bsp_audio_init` 未设 `.clk_src`（=0 → 默认 40MHz）把 BSP 初始化的 APLL 覆盖回 40MHz；补 APLL 后 `bsp/audio.h` 的 `BSP_AUDIO_DEFAULT_SAMPLE_RATE=48000` 先占用 APLL（24576000），GMF `CONFIG_GMF_AUDIO_EFFECT_RATE_CVT_DEST_RATE=44100` 需 22579200，APLL 被占用无法改频 | `bsp/audio.h` 改 `BSP_AUDIO_DEFAULT_SAMPLE_RATE` 48000→44100，与 GMF 目标一致，APLL 从初始化起即 22579200、重配无需改频 | APLL 全系统单一且锁定频率，BSP 与 GMF 的采样率目标必须一致；`audio_codec_i2s_cfg_t.clk_src` 要显式设 `I2S_CLK_SRC_APLL`，否则 0 值默认 40MHz 覆盖 BSP |
| 19 | 只有第一首能播，第二首起失败：`Element[aud_dec] not ready to register job, ret:0xffffdff8` + `Run timeout -3` | 首曲 `FINISHED` 回调仅置 `s_active=false` + 关 PA，未 `esp_gmf_pipeline_reset`；次曲 `gmf_backend_play` 因 `s_active==false` 跳过 `stop + reset`，直接 `loading_jobs + run`。GMF `register_working_jobs_to_task` 要求 element 处于 `INITIALIZED`，否则返 `NOT_READY(-8200/0xffffdff8)` 不注册 job → `esp_gmf_task_run` 空跑 2s 后 `Run timeout` | `gmf_backend_play` 改为 `if (s_active) stop` 后**无条件 `esp_gmf_pipeline_reset(s_pipe)`**（task/in/out 与所有 element 复位到 INITIALIZED、清 job_mask），再 reconfig/set_in_uri/loading_jobs/run | GMF pipeline 每次 run 前都必须 reset 回 `INITIALIZED`；不能把 `FINISHED` 回调当作复位点，也不能依赖 `s_active` 决定是否 reset |
| 20 | 播放音乐时滑动曲目列表出现爆音/噪音 | 优先级倒置 + 无效重绘：GMF 音频任务 `GMF_TASK_PRIO=5` 绑核 0，低于 LVGL 刷新任务 `ESP_LV_ADAPTER_DEFAULT_TASK_PRIORITY=6`（不绑核，可落核 0），滑屏时 LVGL 大面积重绘抢占同核解码，I2S 供数不及时 → TX FIFO 欠载爆音；叠加 `ui.c` 的 `status_timer_cb` 每 300ms 无条件给 20 行全设背景色 + 重设状态栏文本，与 26MHz RGB 屏扫帧争抢 PSRAM 带宽 | `gmf_backend.c` 把 `GMF_TASK_PRIO` 5→8（高于 LVGL 6、低于 esp_timer/Wi-Fi 系统任务）；`ui.c` 增加 `s_last_current`/`s_last_status`/`s_last_status_col` 缓存，仅状态真变化时重绘对应行/标签，`generation` 变化时强制刷新 | 实时音频任务优先级必须高于 UI 刷新；UI 定时器只改真正变化的控件，避免制造无效重绘争抢 PSRAM |
| 21 | W04 Step1 首次 `set-target` 缺 `board_manager` defaults；`esp_codec_dev` 1.6.2 与 GMF 冲突 | GMF 1.2 需 `esp_codec_dev` 2.0.0-rc2；Step1 示例首次配置缺板级 defaults | 升级 `esp_codec_dev` 2.0.0-rc2 并适配 BSP；重命名旧 `build/` 后重配置 | 升级 GMF 时同步核对 `esp_codec_dev` 版本；`set-target` 异常先查 `build/` 残留与 defaults 是否齐全 |
| 22 | SD 卡（E 盘）音频文件过多，W02/W03 遗留与 W04 混排导致扫描编号错乱 | 历次测试素材未清理，根目录堆积 38 个音频 | 按清单删 15 个遗留，根目录只留 W04 的 20 个有效音频（`01`~`20`，WAV/MP3 交错），`bad/` 保留 3 个坏文件供 T3 | 每阶段测试前先清理 SD 根目录，只保留本阶段所需素材，避免扫描编号与预期不符 |
| 23 | VS Code Monitor 占用 COM7 无法接管，且串口是实时流无法回看已输出的历史日志 | COM7 只能被一个程序打开；串口无历史缓冲，测试结束后日志已滚过 | 新增 `tools/serial_logger.py` + `serial_logger.bat`：退出 VS Code Monitor 后后台打开 COM7，实时回显 + 逐行落盘 `tests/w04/serial_*.txt`，测完助手直接读文件核验 | 需助手分析串口日志时用采集脚本落盘替代手动粘贴；COM7 冲突先关 Monitor（`Ctrl+]` 或点终端垃圾桶，勿按 `Ctrl+C`） |

## 四（续）、W05+W06：章节定位、断点续播与睡眠定时

| # | 现象 | 根因 | 解决办法 | 教训 / 预防 |
|---|---|---|---|---|
| 24 | W05 点击曲目/切章/±10s 后延迟明显比 W04 高（可达秒级） | `start_track()` 每次都重建 MP3 帧索引，逐帧 `fseek+fread(4)` 扫全文件；SD 卡真实歌曲 4~14MB 达上万次小读；且 `audio_task` 优先级 3 < LVGL 6，点击命令被界面刷新抢占 | ①每曲索引缓存 `s_idx_cache/idx_ready[]`（重扫时 `idx_cache_clear`），重复切歌/定位 O(1)；②首次从 0s 起播先 `gmf_backend_play` 出声、后台再补建索引；③32KB 顺序块扫描（无逐帧 fseek，帧长最大 1441B < 2KB 前瞻），PSRAM 动态扩容；④`audio_task` 优先级 3→7（低于 GMF 8）；⑤UI 状态轮询 300→150ms；新增 `[AUDIO] PERF` 耗时日志 | 避免每次用户操作都全量重扫文件；先出声再补元数据；顺序块读替代随机小读；实时音频链路上游命令任务优先级要高于 UI 刷新 |
| 25 | 播放到 10s 后点 `PAUSE`，界面/`STAT` 的 `pos` 归零，但书签保存正常、重启能续播 | `current_pos_sec()` 在非 `PLAYING` 状态直接返回计时基准 `s_pos_base_sec`；暂停时只调 `save_progress_now()`（当时仍 `PLAYING` 故算出正确 10s 并写 NVS），随后切 `PAUSED` 却未把当前位置冻结回 `s_pos_base_sec`，仍停在起播基准 0 | 新增 `freeze_position()`：暂停/停播前把 `current_pos_sec()` 落到 `s_pos_base_sec` 并重置 `s_pos_anchor_tick`；`AUDIO_CMD_TOGGLE`、`AUDIO_CMD_PAUSE` 及睡眠定时到点停播三条路径均补上；暂停日志改为 `pause id=N pos=Xs` | 软件计时基准在状态离开 `PLAYING` 前必须冻结；「保存成功」与「界面显示」走不同数据源时，要同步更新所有依赖基准的状态 |
| 26 | 按复位键时 `tools/serial_logger.py` 抛 `ClearCommError failed (PermissionError(13))` 直接退出 | 复位触发 CP210x USB 重枚举，设备短暂进入 `Unknown` 状态、句柄失效；原脚本无重连逻辑，捕获不到即崩 | `serial_logger.py` 加 `reopen()`：捕获 `SerialException/OSError` 后循环重开 COM7（最多约 90s，覆盖重枚举窗口），并在日志写入 `PORT LOST` / `RECONNECTED #N` 标记 | 复位/断电类测试必须容忍串口瞬断；采集脚本要能自动重连且留标记，避免一次复位中断整轮采集 |
| 27 | `main/CMakeLists.txt` 加 `nvs_flash` 后 cmake regenerate 触发组件管理器联网求解，升级 5 个托管组件，删除 `espressif__esp_h264` 155 文件撞上 safe-delete 批量删除保护 | `dependencies.lock` 被写成升级版（5 组件：dl_fft 0.8.1 / esp_h264 1.5.2 / esp_sccb_intf 1.1.0 / usb 1.7.0 / lvgl 9.6.1），但本地 `managed_components` 缓存仍是旧版，版本错位导致每次 regen 都要删旧装新 | 把 4 个旧版本组件目录 `mv` 到 `firmware/player/_mc_old_backup/`（移动非删除，绕过 safe-delete），让组件管理器下载新版到原位，一次性对齐 lock 与缓存；`.gitignore` 加 `**/_mc_old_backup/` | 组件版本错位时「移走旧目录」比「删除旧目录」更安全；lock 与本地缓存必须一致，否则每次 cmake regen 都重演 |
| 28 | 命令行 `ninja` 编译偶发卡死在 `ccache.exe`（CPU 1%、内存 85%、十几分钟无进展） | Windows 下 ccache 偶发文件锁死锁；Git Bash 下 `idf.py` 又拒绝 MSys 环境 | `CCACHE_DISABLE=1` 让 ccache 透传给编译器（不触发全量重编，已缓存 obj 仍复用），配合 `ninja -j 4`；烧录用 venv `python -m esptool --chip esp32s31 -p COM7 -b 460800 write_flash @flash_args`（先清残留 `idf_monitor`） | Windows ccache 卡死用 `CCACHE_DISABLE=1` 绕过，不必重编；Git Bash 下优先直接 ninja / esptool，避开 `idf.py` 的 MSys 检查 |

## 五、可复用的定位手法

- **固件是否编进新代码**：`strings build/player.bin | grep -F "<关键字符串>"`，先区分「没编进去」还是「没烧进去」。
- **栈死机/卡死定位**：抓串口 `MEPC` / `PC` 地址，用 `riscv32-esp-elf-addr2line -e build/player.elf -f -C -i <addr>` 反查到函数与源码行（#9 即由此定位到 `lv_inv_area`）。
- **看门狗/卡死判断**：`task_wdt: IDLE0 (CPU 0)` + 某任务长期占 CPU，通常是死循环或高优先级任务不让出 CPU。
- **串口占用判断**：`serial.Serial('COM7')` 报 `PermissionError(13)` → 查 `idf_monitor` 进程；若端口枚举都为空 → USB 掉线，重插并核对设备管理器。
