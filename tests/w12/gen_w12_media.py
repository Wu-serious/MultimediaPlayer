#!/usr/bin/env python3
"""生成 W12 下载测试素材：3 个 MP3、3 个 TXT、3 张 JPEG 到 serve/media/。

MP3/JPEG 拷贝自仓库已有合法素材；TXT 为脚本生成的 UTF-8 中文短文。
"""
import os
import shutil

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
MEDIA = os.path.join(HERE, "serve", "media")
os.makedirs(MEDIA, exist_ok=True)

MP3_SRC = os.path.join(REPO, "assets", "sd_music", "w04", "02_alarm.mp3")
JPG_SRC = [
    os.path.join(REPO, "tests", "w10", "photos", "01_海边教室.jpg"),
    os.path.join(REPO, "tests", "w10", "photos", "02_晴空天台.jpeg"),
    os.path.join(REPO, "tests", "w10", "photos", "03_镜面晚霞.jpg"),
]

for i in range(1, 4):
    shutil.copyfile(MP3_SRC, os.path.join(MEDIA, "w12_music_%02d.mp3" % i))
for i, src in enumerate(JPG_SRC, 1):
    shutil.copyfile(src, os.path.join(MEDIA, "w12_photo_%02d.jpg" % i))

TXT_BODY = [
    ("W12 测试书籍一", "山川湖海，晨昏四季。\n这是 W12 下载入库测试 TXT 第一册。\n离线打开应能正常分页阅读。\n"),
    ("W12 测试书籍二", "风声雨声读书声，声声入耳。\n这是 W12 下载入库测试 TXT 第二册。\n"),
    ("W12 测试书籍三", "行到水穷处，坐看云起时。\n这是 W12 下载入库测试 TXT 第三册。\n离线重启后仍可阅读。\n"),
]
for i, (title, body) in enumerate(TXT_BODY, 1):
    with open(os.path.join(MEDIA, "w12_book_%02d.txt" % i), "w", encoding="utf-8", newline="\n") as f:
        f.write(title + "\n\n" + body)

for name in sorted(os.listdir(MEDIA)):
    p = os.path.join(MEDIA, name)
    print("%-24s %8d bytes" % (name, os.path.getsize(p)))
