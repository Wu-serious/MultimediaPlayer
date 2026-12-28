# W10 相册验收测试素材与日志

- `gen_w10_photos.py`：生成 20 张基线 JPEG 测试照片（`photos/`）与异常测试文件（`photos_extra/`）。运行：
  `C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe tests/w10/gen_w10_photos.py`
- `photos/`：20 张正常 JPEG（800×480~6000×4000，含横/竖/小图/超宽/长文件名/大小写后缀），拷贝到 SD 卡根目录 `photos/` 下使用。
- `photos_extra/`：异常测试文件（损坏、空文件、渐进式、超长文件名；8MB 过大文件由脚本生成，未入库）。单独拷入 SD 卡测试错误提示，不要与 20 张正常照片混用（否则列表数不是 20）。
- `serial_*_t1.txt` / `serial_*_t1_extra.txt`：W10 T1 串口证据（20 张浏览 + 63.33 分钟耳机播放 + 18 次连接/20 次断开）。
- `serial_*_t2.txt` / `t2_events_*.txt`：W10 T2 串口证据与毫秒时间戳事件（50 次图片切换 + 断连≤0.18s 暂停 + 音量联动）。
- `serial_*_t3.txt`：W10 T3 串口证据（坏图/空文件/渐进式/超大文件与拔卡后已加载页“图片已删除”）。
- `serial_20261228_150016_album_clockfix.txt`：相册懒建页时钟修复验证。
- `serial_20261228_200150_final_boot.txt`：硬件 JPEG + 最终显示配置版本开机验证。
- `serial_20261228_201534_dir_boot.txt`：目录页 + 缩略图版本开机/点选验证。
- `serial_20261228_202145_thumb_boot.txt`：真实缩略图版本开机验证。
- `w10_test_result.md`：W10 T1~T3 验收结果与问题/优化摘要。
