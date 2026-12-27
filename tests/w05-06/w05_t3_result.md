# W05 T3 测试结果：末章边界与书内自动连播（无越界、不访问无效文件）

- 日期：2026-12-24
- 固件：`feat/w05`（含点击延迟优化）
- 素材：`bk01_ch01.mp3`（id=2，22.2s）~ `bk01_ch05.mp3`（id=6，44.4s），共 5 章
- 日志：`tests/w05/serial_20261224_231740_w05_t3.txt`（223 行）

## 执行记录

1. **末章自然播完（bk01_ch05，id=6）**
   - 采集启动时已在播 `track=6 ch=5/5`，`STAT pos=3s→8s→13s→18s dur=44s` 正常递增
   - `[AUDIO] EOF id=6`
   - `[AUDIO] BOOK END: last chapter id=6, no invalid access`
   - 状态回到 `STAT state=0 track=6 pos=44s dur=44s ch=5/5 err_cnt=0`
   - 末章结束后停止，未跳转任何无效 id，未访问非书内曲目

2. **首章自然播完自动连播（bk01_ch01，id=2）**
   - 点击 `bk01_ch01`（`cmd=5 arg=1`）→ `PLAY id=2 file=bk01_ch01.mp3 ch=1/5 book=bk01`
   - `STAT pos=2→7→12→17s dur=22s` 正常
   - `[AUDIO] EOF id=2`
   - `[AUDIO] AUTO NEXT CHAPTER (book=bk01 ch=1/5)`
   - `[AUDIO] PLAY id=3 file=bk01_ch02.mp3 sec=0/44 ch=2/5 book=bk01`

3. **后续自动连播链（额外验证）**
   - `EOF id=3` → `AUTO NEXT CHAPTER (ch=2/5)` → `PLAY id=4 bk01_ch03.mp3 ch=3/5`
   - `EOF id=4` → `AUTO NEXT CHAPTER (ch=3/5)` → `PLAY id=5 bk01_ch04.mp3 ch=4/5`
   - `EOF id=5` → `AUTO NEXT CHAPTER (ch=4/5)` → `PLAY id=6 bk01_ch05.mp3 ch=5/5`
   - 采集在 `ch=5/5` 播放中结束（未播到第二次末章收尾，但上文第 1 步已完整验证末章 BOOK END）

## 统计

| 事件 | 次数 |
|---|---|
| `[AUDIO] EOF` | 5（id=6、2、3、4、5） |
| `[AUDIO] BOOK END` | 1（id=6 末章，无越界） |
| `[AUDIO] AUTO NEXT CHAPTER` | 4（ch 1→2、2→3、3→4、4→5） |
| 无效访问 / `invalid index` | 0 |
| ERROR / panic / 重启 | 0 |

> 说明：`PLAY id=2 ... sec=0/0` 中 `dur=0` 是首次播放「先出声、后建索引」的预期行为，随后 `STAT` 显示 `dur=22s` 正常；`sec=0/44` 等为索引已命中时的时长值。

## 通过判定

- [x] 末章（`ch 5/5`）自然播完正确停止：`BOOK END: last chapter ... no invalid access`，不越界
- [x] 非末章（`ch 1/5`）自然播完自动连播下一章：`AUTO NEXT CHAPTER` → `PLAY bk01_ch02`
- [x] 连续连播链 1→2→3→4→5 全部正确，无跳错章节
- [x] 无 ERROR / panic / `invalid index`，`err_cnt=0`
- [x] 结论：**通过**

## 下一步

W05 三项（T1/T2/T3）全部通过。下一项 **W06 T1 正常退出续播**。
