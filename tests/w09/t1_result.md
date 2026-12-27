# W09 T1 测试结果：1MB 中文 TXT 可分块打开 —— 通过（2026-12-27）

- 采集：`tests/w09/serial_20261227_184828_t1_1mb.txt`（18:48:28 起，检测到 `[BOOK] opened 长夜将明` 后收尾）
- 固件：W09 工作区 `player.bin` 0x351c80（ota_0 余 17%）；SD 卡 `/books/` 2 本 UTF-8 TXT
- 素材：`长夜将明 - 测试作者.txt` 1,033,101 B（1.03 MB，30 章），主机预生成 UTF-8 中文长文本
- 操作：桌面 → 电子书 → 点开第二本 1MB 小说

## 结果对照

| 通过标准 | 实测 | 结论 |
|---|---|---|
| 1MB 中文 TXT 可分块打开 | `[BOOK] paged 长夜将明 - 测试作者.txt: 1033101 bytes -> 1344 pages, 30 chapters (max_lines=9 max_w=694 line_h=20)`；`[BOOK] opened ... in 362 ms` | ✅ |
| 分块/流式，不整本入内存 | 流式 UTF-8 2048B 缓冲 + 页偏移数组 `(1344+1)×4 ≈ 5.4 KB` + 单页缓冲 6 KB，合计约 14 KB；打开前后 `psram_free` 9,218,664 B → `min_heap` 9,245,472 B 保持稳定，无大块 PSRAM 占用 | ✅ |
| 无崩溃/错误内容/数据损坏 | 全程 0 条 `rst:`/Guru/panic/assert/OOM/`E (`；`err_cnt=0`；章节识别 30 章与源文件一致 | ✅ |
| SD 卡分类扫描正确 | `[SD] scan done: 2 file(s) in books`，两本 TXT 路径/字节数均正确（34,845 B 与 1,033,101 B） | ✅ |

## 伴生验证

- 打开 34KB《山河小记 - 测试作者.txt》：`34845 bytes -> 47 pages, 6 chapters`，`opened in 12 ms`，与主机分页测试（47 页/6 章）完全一致。
- 书签恢复：`[BOOK] bookmark restored: 山河小记 - 测试作者.txt page=40/47`，说明 NVS 书签在重启/重开后能正确恢复位置（T3 方向初步佐证）。
- 修复回顾：本次打开前已修复 `book_open()` 中 `metrics_prepare()` 被 `memset(&s,0)` 清零导致「一页一个字」的问题，分页参数 `max_lines=9 max_w=694 line_h=20` 正常生效。

## 结论

**T1 通过**：1.03 MB 中文 TXT 以流式分块方式在 362 ms 内完成分页打开（1344 页 / 30 章），内存占用约 14 KB、无崩溃无错误、数据完好。
