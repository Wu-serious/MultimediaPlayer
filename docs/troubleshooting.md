# 问题排查与解决方案记录

- 覆盖范围：W01（最小工程与分区）、W02（音频出声、任务界面、蓝牙 T3）、W03（SD 卡 WAV 播放）
- 记录日期：2026-12-23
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

## 四、可复用的定位手法

- **固件是否编进新代码**：`strings build/player.bin | grep -F "<关键字符串>"`，先区分「没编进去」还是「没烧进去」。
- **栈死机/卡死定位**：抓串口 `MEPC` / `PC` 地址，用 `riscv32-esp-elf-addr2line -e build/player.elf -f -C -i <addr>` 反查到函数与源码行（#9 即由此定位到 `lv_inv_area`）。
- **看门狗/卡死判断**：`task_wdt: IDLE0 (CPU 0)` + 某任务长期占 CPU，通常是死循环或高优先级任务不让出 CPU。
- **串口占用判断**：`serial.Serial('COM7')` 报 `PermissionError(13)` → 查 `idf_monitor` 进程；若端口枚举都为空 → USB 掉线，重插并核对设备管理器。
