#!/usr/bin/env python3
"""生成 W13 下载异常测试清单 serve/cases/*.json（{HOST} 由服务器按请求 Host 替换）。

用例：
  valid.json   W12 的 9 个正常资源（回归用）
  abort.json   2 项：URL 指向 /fault/abort/（发一半断开）
  stall.json   1 项：URL 指向 /fault/stall/（连接后无数据）
  slow.json    1 项：URL 指向 /fault/slow/（2MB 大文件，配合 bps 限速取消）
  space.json   1 项：同 w12_music_01 的“新版本”且 size 巨大（配合 dl_test_limit.txt 触发空间不足）
"""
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


def item(rid, typ, name, url, size, sha, ver="1.0"):
    return {"id": rid, "type": typ, "name": name, "url": url,
            "size": size, "sha256": sha, "version": ver}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ip", default="192.168.43.130")
    ap.add_argument("--port", type=int, default=8443)
    args = ap.parse_args()
    host = "%s:%d" % (args.ip, args.port)
    os.makedirs(CASES, exist_ok=True)

    # ---- valid.json：复用 W12 的 9 项 ----
    w12 = os.path.join(HERE, "..", "w12", "serve", "cases", "valid.json")
    if os.path.isfile(w12):
        data = open(w12, encoding="utf-8").read()
        data = data.replace("{HOST}", host)
        with open(os.path.join(CASES, "valid.json"), "w", encoding="utf-8", newline="\n") as f:
            f.write(data)
        print("valid.json from w12")

    # ---- abort.json ----
    size, sha = file_info("w13_music_abort.mp3")
    items = [item("w13_abort_01", "music", "断网测试曲一",
                  "https://{HOST}/fault/abort/media/w13_music_abort.mp3?bytes=%d" % (size // 2),
                  size, sha)]
    with open(os.path.join(CASES, "abort.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump({"version": 1, "items": items}, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("abort.json")

    # ---- stall.json ----
    items = [item("w13_stall_01", "music", "无响应测试曲",
                  "https://{HOST}/fault/stall/media/w13_music_abort.mp3", size, sha)]
    with open(os.path.join(CASES, "stall.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump({"version": 1, "items": items}, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("stall.json")

    # ---- slow.json：2MB 大 TXT ----
    size, sha = file_info("w13_book_big.txt")
    items = [item("w13_slow_01", "book", "大文件测试书",
                  "https://{HOST}/fault/slow/media/w13_book_big.txt?bps=65536", size, sha)]
    with open(os.path.join(CASES, "slow.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump({"version": 1, "items": items}, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("slow.json size=%d" % size)

    # ---- space.json：同 ID 覆盖 + 巨大 size（配合 dl_test_limit.txt） ----
    items = [item("w12_music_01", "music", "测试音频一（新版）",
                  "https://{HOST}/media/w12_music_01.mp3",
                  0xFFFFFFFF, "0" * 64, "2.0")]
    with open(os.path.join(CASES, "space.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump({"version": 1, "items": items}, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print("space.json")

    with open(os.path.join(HERE, "serve", "active.txt"), "w", encoding="utf-8") as f:
        f.write("valid.json\n")
    print("host", host, "->", CASES)


if __name__ == "__main__":
    main()