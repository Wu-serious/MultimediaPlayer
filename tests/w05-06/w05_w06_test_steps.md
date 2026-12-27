# W05 + W06 合并验收实测步骤（听书章节/定位 + 进度保存/睡眠定时）

- 日期：2026-12-24
- 固件：`firmware/player`（分支 `feat/w05`，基于 `main faacac4`；W05+W06 合并实现）
- 素材：`assets/sd_music/w05/` 5 个章节 MP3（`bk01_ch01.mp3` ~ `bk01_ch05.mp3`）；SD 卡原有 7 首真实歌曲保留（作为 SINGLE 单曲）
- 日志标记：
  - `[AUDIO] PLAY id=.. file=.. sec=../.. ch=../.. book=..`
  - `[AUDIO] SEEK id=.. target=..ds byte=.. dur=..ds` / `[AUDIO] SEEK_CMD from=..ds delta=..ds target=..ds`
  - `[AUDIO] CHAPTER step dir=.. id=.. -> id=..` / `[AUDIO] chapter boundary: book=.. ch=../.. dir=.. (no jump)`
  - `[AUDIO] EOF id=..` / `[AUDIO] AUTO NEXT CHAPTER (book=.. ch=../..)` / `[AUDIO] BOOK END: last chapter id=.., no invalid access`
  - `[AUDIO] RESUME bookmark: id=.. file=.. pos=..s vol=..` / `[AUDIO] stale bookmark cleared: file=..`
  - `[AUDIO] SLEEP SET 2 min (120s)` / `[AUDIO] SLEEP TIMER fired, stop playback` / `[AUDIO] SLEEP CANCEL`
  - `[AUDIO] STAT state=.. track=.. vol=.. min_heap=.. err_cnt=.. pos=..ds dur=..ds ch=../.. sleep=..ds`

## 准备

1. 把 `assets/sd_music/w05/` 下 5 个 MP3 拷到 SD 卡**根目录**（与原有 7 首歌曲同目录）：
   - `bk01_ch01.mp3` 231,569 B ≈ 22.2s
   - `bk01_ch02.mp3` 463,138 B ≈ 44.4s
   - `bk01_ch03.mp3` 694,707 B ≈ 66.6s
   - `bk01_ch04.mp3` 231,569 B ≈ 22.2s
   - `bk01_ch05.mp3` 463,138 B ≈ 44.4s
   （同书 5 章按文件名连成一本书 `bk01`；其余 7 首无 `_chNN` 后缀自动归为 `SINGLE`）
2. 把卡插回板子，复位（或点 `RESCAN`）。预期日志：
   ```
   [SD] scan done: 12 audio file(s)
   [SD] rescan done: mount_ok=1 tracks=12 message=ok
   ```
   列表 12 项（按文件名排序，`bk01_ch01..05` 连续位于第 2~6 项）。

## 新界面说明（测试 UI，ASCII 版）

- 信息行（状态栏下）：`pos 00:12 / 00:44   ch 2/5   bk01   SLEEP 115s`
  - `pos/dur`：当前秒 / 总秒（未索引时为 `--:--`）
  - `ch x/y`：书内章序 / 章节总数；单曲显示 `ch 1/1`
  - `book`：书名（单曲为 `SINGLE`）
  - `SLEEP Ns`：睡眠定时剩余秒（未设为空）
- 第一排按钮：`PREV CH`、`NEXT CH`、`-10s`、`+10s`
- 第二排按钮：`PLAY/PAUSE`、`VOL -`、`VOL +`、`RESCAN`、`SLEEP 2m`
  - `SLEEP 2m`：未设定时按一下 = 设定 2 分钟定时；定时生效中再按一下 = 取消

## W05 T1 章节切换：10 次跨章切换正确（含首尾钳制）

1. 点 `bk01_ch01`（列表第 2 项）开始播放。
2. 连点 `NEXT CH` **10 次**。
   - 预期：`CHAPTER step dir=1 id=2->3->4->5->6`，到第 6 项（ch05）后再点保持不越界：
     `chapter boundary: book=bk01 ch=5/5 dir=1 (no jump)`；不出现访问第 7 项或 invalid index 日志。
3. 连点 `PREV CH` **10 次**。
   - 预期：逐章回到 `ch01` 后保持：
     `chapter boundary: book=bk01 ch=1/5 dir=-1 (no jump)`；不越界到 SINGLE 曲目。
4. 通过标准：10 次切换（含边界）全部正确，每次 `PLAY ... ch=x/5 book=bk01`，无 ERROR、无 panic/重启。
5. 记录：`STAT ch=x/5` 与 `err_cnt`。

## W05 T2 章内定位：前后定位 20 次，误差 ≤5 秒

1. 点 `bk01_ch03`（约 66.6s，便于定位）播放。
2. 交替按 `+10s` / `-10s`，累计 **20 次**（建议：+ 10 次后再 - 10 次）。
3. 每次预期出现：
   ```
   [AUDIO] SEEK_CMD from=<cur>s delta=<±10>s target=<t>s
   [AUDIO] SEEK id=.. target=<t>ds byte=<offset> dur=66s
   [AUDIO] PLAY id=.. sec=<t>/66 ch=3/5 book=bk01
   ```
4. 误差检查：按后看 `STAT pos=Ns` 或 `PLAY sec=` 与 target 一致，实际听感大约跳到目标位置；
   帧索引误差约 1 帧（≈26ms），远小于 5s。`-10s` 到 0 时钳制为 0；`+10s` 接近末尾时钳制到 `dur-1`。
5. 通过标准：20 次定位均成功（有 SEEK + PLAY 日志）、不崩溃、不出现 `seek ignored`（MP3 场景）。
6. 附加：`SINGLE` 曲目（如 `ai_wo_hai_shi_ta.mp3`）按 `+10s` 应记录
   `[AUDIO] SEEK_CMD ...`（MP3 同样支持）；WAV 若在卡上则打印 `seek ignored: WAV or no index (MP3 only)` 后继续播放。

## W05 T3 边界：末章播完不访问无效文件

1. 点 `bk01_ch05`（末章，约 44.4s）播放，**等待自然播完**（不要点切章）。
2. 预期日志：
   ```
   [AUDIO] EOF id=6
   [AUDIO] BOOK END: last chapter id=6, no invalid access
   [AUDIO] STAT state=0 track=6 ...
   ```
   不出现以下任一：访问 id=7 的 PLAY、`invalid index`、`AUTO NEXT CHAPTER`、ERROR。
3. 附加（自动连播）：点 `bk01_ch01` 等其自然播完（约 22.2s），应看到
   ```
   [AUDIO] EOF id=2
   [AUDIO] AUTO NEXT CHAPTER (book=bk01 ch=1/5)
   [AUDIO] PLAY id=3 ... ch=2/5 book=bk01
   ```
4. 通过标准：末章结束停在 STOPPED，无越界访问；非末章自然播完自动连下一章。

## W06 T1 进度保存与续播：正常退出重启 10 次，误差 ≤5 秒

1. 点 `bk01_ch03` 播放 ≥ 10 秒。
2. 按 `PLAY/PAUSE` 暂停（触发保存），然后按板子复位键/重新上电（正常退出）。
3. 重启预期日志：
   ```
   [AUDIO] RESUME bookmark: id=<id> file=bk01_ch03.mp3 pos=<秒>s vol=<..>
   ```
4. 按 `PLAY/PAUSE` 确认续播：预期出现 `SEEK id=.. target=<秒>s` + `PLAY ... sec=<秒>/66`，
   从断点附近（±5s）继续播放。
5. 重复 1~4 共 **10 次**（每次可换不同章节/不同断点秒数，记录每次断点秒数与续播秒数，误差 ≤5s）。
6. 通过标准：10 次重启均有 `RESUME bookmark` 且续播位置误差 ≤5s；书签文件名按文件名匹配，`vol` 恢复。
7. 附加：若把书签对应文件从卡中删除后重启（可另测），应出现
   `[AUDIO] stale bookmark cleared: file=...` 并正常扫描，不报错。

## W06 T2 异常断电：丢失位置不超过保存周期（5 秒）

1. 点 `bk01_ch02`（44.4s）播放，播放 ≥ 10 秒后**直接断电**（不按暂停；拨电源或直接复位）。
2. 上电重启，观察 `RESUME bookmark` 的 pos 与断电前最后一次 `STAT pos=` 的差值。
   - 固件每 5 秒周期保存一次（`SAVE_INTERVAL_MS=5000`），丢失窗口 ≤5s。
3. 重复 2~3 次，记录每次：断电前播放秒数、书签 pos、差值（应 ≤5s）。
4. 通过标准：每次重启都能恢复书签，位置偏差 ≤5s。

## W06 T3 睡眠定时：2 分钟定时停止 3 次，误差 ≤2 秒

1. 点任意章节（如 `bk01_ch03`）播放。
2. 按 `SLEEP 2m`：预期日志 `[AUDIO] SLEEP SET 2 min (120s)`，信息行出现 `SLEEP 120s` 并逐次递减（`STAT sleep=Ns` 每 5s 打印）。
3. 计时 2 分钟（手机秒表），到时预期：
   ```
   [AUDIO] SLEEP TIMER fired, stop playback
   [AUDIO] STAT state=0 ...
   ```
   声音停止，状态变 `STOPPED`。记录实际停止时间与 2 分钟的偏差（应 ≤2s）。
4. 重复 3 次（每次重新点 `SLEEP 2m`）；另测一次「定时中按 SLEEP 取消」：日志 `[AUDIO] SLEEP CANCEL`，到点不停止、继续播放。
5. 通过标准：3 次均在 120s±2s 停止并保存进度；取消功能正常。

## 证据归档

- 采集命令（推荐，自动落盘）：
  ```
  python tools/serial_logger.py --outdir tests/w05 --tag t1
  python tools/serial_logger.py --outdir tests/w05 --tag t2
  ...
  ```
  或直接在 VS Code Monitor 中操作后把日志贴回，由助手归档到 `tests/w05/`。
- 结果对照：`tests/w05/t1_result.md` ~ `t3_result.md`（W05）、`tests/w05/w06_t1_result.md` ~ `t3_result.md`。
- 六项全部通过后：回填 Excel 第 14~19 行、提交 `feat/w05`、合入 `main`、发布 `v0.3.0`。
