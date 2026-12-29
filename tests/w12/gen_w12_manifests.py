#!/usr/bin/env python3
"""生成 W12 资源清单测试用例 serve/cases/*.json（{HOST} 由服务器按请求 Host 替换）。"""
import argparse
import hashlib
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
MEDIA = os.path.join(HERE, "serve", "media")
CASES = os.path.join(HERE, "serve", "cases")


def file_info(name):
    p = os.path.join(MEDIA, name)
    data = open(p, "rb").read()
    return len(data), hashlib.sha256(data).hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ip", default="192.168.43.130")
    ap.add_argument("--port", type=int, default=8443)
    args = ap.parse_args()
    host = "%s:%d" % (args.ip, args.port)
    os.makedirs(CASES, exist_ok=True)
    items = []
    specs = [
        ("w12_music_01", "music", "测试音频一", "w12_music_01.mp3", "1.0"),
        ("w12_music_02", "music", "测试音频二", "w12_music_02.mp3", "1.0"),
        ("w12_music_03", "music", "测试音频三", "w12_music_03.mp3", "1.0"),
        ("w12_book_01", "book", "测试书籍一", "w12_book_01.txt", "1.0"),
        ("w12_book_02", "book", "测试书籍二", "w12_book_02.txt", "1.0"),
        ("w12_book_03", "book", "测试书籍三", "w12_book_03.txt", "1.0"),
        ("w12_photo_01", "photo", "测试图片一", "w12_photo_01.jpg", "1.0"),
        ("w12_photo_02", "photo", "测试图片二", "w12_photo_02.jpg", "1.0"),
        ("w12_photo_03", "photo", "测试图片三", "w12_photo_03.jpg", "1.0"),
    ]
    for rid, typ, name, fname, ver in specs:
        size, sha = file_info(fname)
        items.append({
            "id": rid, "type": typ, "name": name,
            "url": "https://{HOST}/media/" + fname,
            "size": size, "sha256": sha, "version": ver,
        })
    valid = {"version": 1, "items": items}
    with open(os.path.join(CASES, "valid.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(valid, f, ensure_ascii=False, indent=2)
        f.write("\n")
    bad = json.loads(json.dumps(valid))
    sha = bad["items"][0]["sha256"]
    bad["items"][0]["sha256"] = ("0" if sha[0] != "0" else "1") + sha[1:]
    with open(os.path.join(CASES, "bad_sha.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(bad, f, ensure_ascii=False, indent=2)
        f.write("\n")
    with open(os.path.join(HERE, "serve", "active.txt"), "w", encoding="utf-8") as f:
        f.write("valid.json\n")
    print("host", host, "items", len(items), "->", CASES)


if __name__ == "__main__":
    main()
