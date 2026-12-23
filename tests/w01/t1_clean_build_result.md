# W01 T1 两轮清洁构建结果

- 记录日期：2026-12-23
- 目标：从零（Full Clean）构建两轮，均能成功编译、烧录、启动，验证工程可重复构建
- 方法：每轮按 `ESP-IDF: Full Clean → Ctrl+E B (Build) → Ctrl+E F (Flash)` 执行，不打开 Monitor；烧录后由 COM7 复位抓取 6 秒启动日志

## 结果

✅ **通过**（两轮均正常启动，无 panic / 复位）

| 项 | 第一轮 | 第二轮 |
|---|---|---|
| 启动日志 | `clean_build_1_20261223.txt` | `clean_build_2_20261223.txt` |
| Compile time | Dec 23 2026 14:36:03 | Dec 23 2026 14:40:22 |
| ELF SHA256（前 8 位） | `2d9c7b2a5` | `3da14ff8c` |
| 分区表 7 项 / ota_0+ota_1 | ✅ | ✅ |
| 从 0x20000 启动 | ✅ | ✅ |
| LCD 800x480 / GT1151 / LVGL | ✅ | ✅ |
| Returned from app_main | ✅ | ✅ |
| panic / 重启 | 无 | 无 |

### 关于两轮 ELF SHA256 不同

属正常现象：ESP-IDF 在 app_desc 中嵌入编译时间戳（`Compile time` 两轮不同），且 `__DATE__/__TIME__` 等宏会进入二进制，因此每次全量重编的 ELF 哈希必然不同。这不代表构建不可复现——**源码、sdkconfig、分区表、依赖版本均一致**，功能与启动行为完全一致。若需字节级复现需固定 `SOURCE_DATE_EPOCH`，W01 验收不要求。

## 证据清单

- `tests/w01/clean_build_1_20261223.txt`
- `tests/w01/clean_build_2_20261223.txt`

## W01 三项验收汇总

| 用例 | 结果 | 证据 |
|---|---|---|
| T1 两轮清洁构建 | ✅ 通过 | 本文件 + 两份启动日志 |
| T2 五点触摸（50 次） | ✅ 通过 | `touch_5points_result.md` |
| T3 Flash/PSRAM + 分区预算 | ✅ 通过 | `docs/hw/flash_budget.md` + `boot_ota_0_20261222.txt` |
