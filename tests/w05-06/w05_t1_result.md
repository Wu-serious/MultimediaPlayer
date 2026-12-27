# W05 T1 测试结果：章节切换（10 次跨章切换正确，含首尾钳制）

- 日期：2026-12-24
- 固件：`feat/w05`（含点击延迟优化：索引缓存 + 32KB 顺序扫描 + 先出声后建索引 + audio_task 优先级 7 + UI 150ms）
- 素材：SD 卡根目录 12 个文件（7 首真实歌曲 + `bk01_ch01~05.mp3`）
- 日志：`tests/w05/serial_20261224_231327_w05_t1.txt`（416 行）

## 执行记录

| 步骤 | 操作 | 日志证据 |
|---|---|---|
| 起播 | 点 `bk01_ch01`（id=2） | `cmd=5 arg=1` → `PLAY id=2 file=bk01_ch01.mp3 ... ch=1/5 book=bk01` |
| NEXT | 连点 `NEXT CH`（11 次，含 10 次要求外多余 1 次） | 4 次跨章：`id=2->3->4->5->6`（ch1/5→ch5/5）；其余 7 次 `chapter boundary: book=bk01 ch=5/5 dir=1 (no jump)` |
| PREV | 连点 `PREV CH`（11 次） | 4 次跨章：`id=6->5->4->3->2`（ch5/5→ch1/5）；其余 7 次 `chapter boundary: book=bk01 ch=1/5 dir=-1 (no jump)` |

统计：`CHAPTER step` 8 次（4 前进 + 4 后退），`chapter boundary` 14 次（7 + 7），无越界访问其他曲目。

## 通过判定

- [x] 每次切换后 `PLAY ... ch=x/5 book=bk01` 正确
- [x] 到 `ch 5/5` 再 NEXT 钳制不越界；到 `ch 1/5` 再 PREV 钳制不越界
- [x] 无 `invalid index`、无 GMF ERROR、无 panic/重启，`err_cnt=0`
- [x] 结论：**通过**

## 额外观测（点击延迟优化验证）

```text
[AUDIO] PERF play id=2 total=348ms pre=4ms   idx=36ms  gmf=237ms   (首次，索引先建/后补)
[AUDIO] PERF play id=3 total=439ms pre=3ms   idx=67ms  gmf=317ms
[AUDIO] PERF play id=4 total=479ms pre=3ms   idx=100ms gmf=323ms
[AUDIO] PERF play id=5 total=421ms pre=3ms   idx=37ms  gmf=328ms
[AUDIO] PERF play id=6 total=437ms pre=3ms   idx=68ms  gmf=313ms
[AUDIO] PERF play id=5 total=372ms pre=3ms   idx=0ms   gmf=315ms   (回切，索引缓存命中)
[AUDIO] PERF play id=4 total=388ms pre=3ms   idx=0ms   gmf=332ms
[AUDIO] PERF play id=3 total=384ms pre=3ms   idx=0ms   gmf=327ms
[AUDIO] PERF play id=2 total=369ms pre=3ms   idx=0ms   gmf=313ms
```

- 回切时 `idx=0ms`，索引缓存生效；总耗时主要由 GMF 管线启停（~310-330ms）构成。
