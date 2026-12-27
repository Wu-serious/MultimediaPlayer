# W06 T1 测试结果：正常退出续播（重启后进度误差 ≤5 秒，重复 10 次）

- 日期：2026-12-25
- 固件：`feat/w05`（含暂停位置冻结修复 + 点击延迟优化）
- 素材：`bank` 内 12 首真实歌曲（含 `bk01_ch01~05.mp3` 章节素材）
- 日志：`tests/w05/serial_20261225_140724_w06_t1.txt`（2267 行）
- 采集脚本：`tools/serial_logger.py` 已加串口重连容错（复位导致 CP210x 重枚举时自动重连）

## 执行记录

按「播放 ≥10s → PLAY/PAUSE 暂停 → 按复位键重启 → 按 PLAY/PAUSE 续播」循环，实际完成 **12 轮**（其中第 5 轮直接按复位键未先暂停，等价周期保存后的断电恢复）。

| 轮次 | 暂停点 | 重启书签 RESUME | 续播起播 PLAY | 误差 |
|---|---|---|---|---|
| 1 | id=1 pos=13s | id=1 pos=13s vol=25 | id=1 sec=13/292 | 0s |
| 2 | id=4 pos=11s | id=4 pos=11s vol=25 | id=4 sec=11/66 ch=3/5 | 0s |
| 3 | id=6 pos=11s | id=6 pos=11s vol=25 | id=6 sec=11/44 ch=5/5 | 0s |
| 4 | id=9 pos=12s | id=9 pos=12s vol=25 | id=9 sec=12/294 | 0s |
| 5 | （直接复位，周期保存） | id=11 pos=10s vol=25 | id=11 sec=10/295 | ≤5s |
| 6 | id=12 pos=11s | id=12 pos=11s vol=25 | id=12 sec=11/348 | 0s |
| 7 | id=4 pos=11s | id=4 pos=11s vol=25 | id=4 sec=11/66 ch=3/5 | 0s |
| 8 | id=9 pos=10s | id=9 pos=10s vol=25 | id=9 sec=10/294 | 0s |
| 9 | id=10 pos=11s | id=10 pos=11s vol=25 | id=10 sec=11/259 | 0s |
| 10 | id=7 pos=11s | id=7 pos=11s vol=25 | id=7 sec=11/272 | 0s |
| 11 | id=10 pos=18s | id=10 pos=18s vol=25 | id=10 sec=18/259 | 0s |
| 12 | id=1 pos=13s | id=1 pos=13s vol=25 | id=1 sec=13/292 | 0s |

## 暂停位置冻结修复验证

暂停后 `STAT state=2` 的 `pos` 保持冻结在暂停秒数，不再归零（此前 bug 会显示 `pos=0s`）：

```text
[AUDIO] pause id=1 pos=13s
[AUDIO] STAT state=2 track=1 vol=25 ... pos=13s dur=292s ...
[AUDIO] pause id=10 pos=18s
[AUDIO] STAT state=2 track=10 vol=25 ... pos=18s dur=259s ...
```

## 异常检查

| 关键字 | 次数 |
|---|---|
| `ERROR` / `Guru` / `panic` / `err_cnt=[1-9]` | 0 |
| `progress save failed` | 0 |
| `PORT LOST` / `RECONNECT`（本轮串口掉线） | 0 |

连续 12 次复位重启，书签按**文件名**匹配（非下标），无错位、无失效书签、无重启异常。

## 通过判定

- [x] 正常退出续播 10 次以上（实际 12 轮），每次均有 `RESUME bookmark` 且按文件名恢复
- [x] 续播位置与断点误差 0s（第 5 轮直接复位 ≤5s）≤ 5s 要求
- [x] 音量 `vol=25` 全部恢复
- [x] 暂停后 UI/`STAT` 位置冻结正确，不再归零
- [x] 无 ERROR / panic / 保存失败 / 书签错位
- [x] 结论：**通过**

## 下一步

W06 T1 通过。下一项 **W06 T2 异常断电**（播放 ≥10s 后不暂停直接按复位键，丢失位置 ≤5s，重复 2~3 次）。
