# W06 T3 测试结果：睡眠定时（2 分钟定时停播 3 次，误差 ≤2 秒；取消生效）

- 日期：2026-12-25
- 固件：`feat/w05`（含暂停位置冻结修复 + 点击延迟优化）
- 日志：`tests/w05/serial_20261225_142744_w06_t3.txt`（317 行）
- 定时实现：FreeRTOS tick deadline（`POLL_TICK_MS=50` 检查粒度），到点保存进度 + 停播 + 关 PA
- 计时核对方法：STAT 每 5s 打印一次 `pos` 与 `sleep` 倒计时（两者严格 1:1 同步递减），用 `SET` 时刻 pos 与 `fired` 时 pos 增量核算真实定时时长

## 三次定时停播

| 次 | SET 后首条 STAT | 推算 SET 时 pos | `SLEEP TIMER fired` pos | 定时时长 | 误差 |
|---|---|---|---|---|---|
| 1 | pos=13s sleep=118s | ≈11s | 130s | ≈119s | -1s |
| 2 | pos=15s sleep=120s | ≈15s | 134s | ≈119s | -1s |
| 3 | pos=7s sleep=118s | ≈5s | 125s | ≈120s | 0s |

- 三次均在 120s 左右停播，误差 -1s / -1s / 0s，均 ≤2s 要求。
- 每次 `SLEEP TIMER fired` 后状态归 `STAT state=0 ... sleep=0s`，PA 关闭（`codec close: PA off`），并保存进度（pos=130s/134s/125s）。
- `sleep` 倒计时与播放位置严格同步：`118s@13s → 113s@18s → 108s@23s ...` 每次 -5s，说明定时基于 tick deadline，不受播放/系统负载影响。

> 注：用 ESP 启动毫秒时间戳直接相减会得到 +5~14s 的“假偏差”，原因是播放稳定时 GMF 不打印时间戳，SET 行前最近的一条 `I(ms)` 可能远早于 SET 实际发生时刻；以 STAT 的 `sleep` 倒计时与 `pos` 增量为准。

## 取消测试

```text
[AUDIO] cmd=11 arg=2 total=10
[AUDIO] SLEEP SET 2 min (120s)
[AUDIO] STAT ... pos=15s ... sleep=117s
[AUDIO] STAT ... pos=20s ... sleep=112s
[AUDIO] cmd=12 arg=0 total=11
[AUDIO] SLEEP CANCEL
[AUDIO] STAT ... pos=25s ... sleep=0s
... 一直播放到 pos=294s（自然播完），期间无 SLEEP TIMER fired
```

- SET 后约 8s 再按一次 `SLEEP 2m` 触发 `SLEEP CANCEL`，`sleep` 立即归 0；
- 之后播放持续到曲目自然结束（pos=294s=dur），CANCEL 之后 **0 次** `SLEEP TIMER fired`，取消生效。

## 异常检查

| 关键字 | 次数 |
|---|---|
| `ERROR` / `Guru` / `panic` / `err_cnt=[1-9]` | 0 |
| `progress save failed` | 0 |

## 通过判定

- [x] 2 分钟定时停播 3 次，误差 -1s / -1s / 0s ≤2s
- [x] 到点自动停播、关 PA、保存进度
- [x] 定时中取消生效（到点不停播，无 fired）
- [x] 无 ERROR / panic / 保存失败
- [x] 结论：**通过**

## W05 + W06 六项汇总

| 项目 | 结果 | 证据文件 |
|---|---|---|
| W05 T1 章节切换 | 通过 | `w05_t1_result.md` |
| W05 T2 章内定位 | 通过 | `w05_t2_result.md` |
| W05 T3 末章边界/自动连播 | 通过 | `w05_t3_result.md` |
| W06 T1 正常退出续播 | 通过 | `w06_t1_result.md` |
| W06 T2 异常断电续播 | 通过 | `w06_t2_result.md` |
| W06 T3 睡眠定时 | 通过 | `w06_t3_result.md` |

六项全部通过，可进入归档、Excel 回填与合入 `main` / 发布 `v0.3.0`。
