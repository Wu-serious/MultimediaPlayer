# MultimediaPlayer

基于 ESP32-S31-Korvo-1 硬件平台的多媒体播放器工程，使用 ESP-IDF + LVGL 开发。

本文件说明**项目根目录下除 `firmware/` 之外**的各部分是做什么的。`firmware/`（固件主工程）单独说明，不在此展开。

## 目录结构总览

```
MultimediaPlayer/                 ← 项目根 = Git 仓库根
├─ firmware/                      ← 固件主工程（另行说明，本文件不涉及）
├─ docs/                          ← 项目文档
├─ tests/                         ← 测试用例与结果
├─ tools/                         ← 工具脚本
├─ releases/                      ← 版本发布包
├─ README.md                      ← 本说明文件
├─ CHANGELOG.md                   ← 变更记录
├─ .gitignore                     ← Git 忽略规则
└─ .git/                          ← Git 仓库元数据
```

## 各部分说明（除 firmware）

| 部分 | 类型 | 用途 | 当前状态 |
|---|---|---|---|
| `docs/` | 目录 | 需求、硬件、架构设计、每周记录等 Markdown 文档 | 空，待填充 |
| `tests/` | 目录 | 测试用例与结果，如 W01 的 T1 清洁构建、T2 五点触摸、T3 分区预算 | 空，待填充 |
| `tools/` | 目录 | 素材转换（字体、图片）、打包发布等脚本 | 空，待填充 |
| `releases/` | 目录 | 各版本发布包（固件 bin、RELEASE_NOTES 等） | 空，待填充 |
| `CHANGELOG.md` | 文件 | 变更记录，按版本记录修改历史，从 v0.1.0 开始 | 空，待填充 |
| `README.md` | 文件 | 工程总说明：目录用途、构建/烧录方法、依赖版本 | 本文件 |
| `.gitignore` | 文件 | 定义不入库的文件（build/、managed_components/、sdkconfig、*.bin 等） | 空，待补充 |
| `.git/` | 目录 | Git 版本控制元数据，由 `git init` 生成，勿手动修改 | 已初始化 |

## 当前骨架状态

- 根目录骨架目录已建好，但 `docs/`、`tests/`、`tools/`、`releases/` 均为空。
- `README.md` 已补齐；`CHANGELOG.md`、`.gitignore` 仍为空，待后续填充。
- Git 仓库已初始化（存在 `.git/`）。
- 固件主工程 `firmware/` 的骨架情况另行说明。
