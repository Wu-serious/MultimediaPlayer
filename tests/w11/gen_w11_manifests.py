#!/usr/bin/env python3
"""生成 W11 资源清单测试用例到 tests/w11/serve/cases/（{HOST} 由服务器按请求 Host 替换）。

用法:
  python gen_w11_manifests.py --ip 192.168.1.20 --port 8443 --fw-version 0.6.1-w11
若 serve/firmware_b.bin 存在，会在 valid.json 的 firmware 项写入真实 size / sha256。
"""
import argparse
import hashlib
import json
import os

ROOT = os.path.dirname(os.path.abspath(__file__))
CASES = os.path.join(ROOT, "serve", "cases")


def dump(name, obj_or_text):
    os.makedirs(CASES, exist_ok=True)
    p = os.path.join(CASES, name)
    if isinstance(obj_or_text, str):
        text = obj_or_text
    else:
        text = json.dumps(obj_or_text, ensure_ascii=False, indent=2) + "\n"
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return len(text.encode("utf-8"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ip", required=True, help="PC LAN IP used in manifest URLs")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--fw-version", default="0.6.1-w11")
    ap.add_argument("--fw-bin", default=os.path.join(ROOT, "serve", "firmware_b.bin"))
    args = ap.parse_args()
    host = "%s:%d" % (args.ip, args.port)
    base_url = "https://{HOST}"  # server replaces {HOST} with Host header

    # 注意：清单 URL 用 {HOST} 占位，因此设备请求 /manifest.json 时的 Host 头必须与证书 SAN 的 IP 一致
    valid_items = [
        {"id": "music_001", "type": "music", "name": "测试歌曲（示例）",
         "url": base_url + "/media/demo.mp3", "size": 1024},
        {"id": "book_001", "type": "book", "name": "测试电子书（示例）",
         "url": base_url + "/media/demo.txt", "size": 512},
        {"id": "photo_001", "type": "photo", "name": "测试图片（示例）",
         "url": base_url + "/media/demo.jpg", "size": 2048},
    ]
    fw = {"id": "fw_player", "type": "firmware", "name": "播放器固件",
          "url": base_url + "/firmware_b.bin", "size": 1024, "version": args.fw_version}
    if os.path.isfile(args.fw_bin):
        with open(args.fw_bin, "rb") as f:
            data = f.read()
        fw["size"] = len(data)
        fw["sha256"] = hashlib.sha256(data).hexdigest()
        print("firmware_b.bin: %d bytes sha256=%s" % (len(data), fw["sha256"]))
    else:
        print("NOTE: %s 不存在，valid.json 的 firmware 项使用占位 size=1024 且无 sha256" % args.fw_bin)
    valid_items.append(fw)
    valid = {"version": 1, "items": valid_items}

    sizes = {}
    sizes["valid.json"] = dump("valid.json", valid)
    sizes["invalid_json.json"] = dump("invalid_json.json", '{"version": 1, "items": [ {"id": "a", ')
    m = json.loads(json.dumps(valid)); del m["items"][0]["name"]
    sizes["missing_field.json"] = dump("missing_field.json", m)
    m = json.loads(json.dumps(valid)); m["items"][0]["type"] = "video"
    sizes["bad_type.json"] = dump("bad_type.json", m)
    m = json.loads(json.dumps(valid)); m["items"][0]["url"] = "http://{HOST}/media/demo.mp3"
    sizes["http_url.json"] = dump("http_url.json", m)
    sizes["empty_items.json"] = dump("empty_items.json", {"version": 1, "items": []})
    m = json.loads(json.dumps(valid)); m["items"][1]["id"] = m["items"][0]["id"]
    sizes["duplicate_id.json"] = dump("duplicate_id.json", m)
    m = {"version": 1, "items": [{"id": "item_%02d" % i, "type": "music",
                                  "name": "歌曲 %d" % i, "url": base_url + "/media/demo.mp3",
                                  "size": 1024} for i in range(33)]}
    sizes["too_many.json"] = dump("too_many.json", m)
    m = json.loads(json.dumps(valid)); del m["items"][3]["version"]
    sizes["fw_no_version.json"] = dump("fw_no_version.json", m)
    m = json.loads(json.dumps(valid)); m["items"][0]["size"] = 0
    sizes["bad_size.json"] = dump("bad_size.json", m)
    m = json.loads(json.dumps(valid)); del m["version"]
    sizes["missing_version.json"] = dump("missing_version.json", m)
    big = json.dumps(valid, ensure_ascii=False) + (" " * 70000)
    sizes["oversize.json"] = dump("oversize.json", big)

    print("host for online.txt: %s" % host)
    print("online.txt URL: https://%s/manifest.json" % host)
    for k in sorted(sizes):
        print("  %-24s %d bytes" % (k, sizes[k]))


if __name__ == "__main__":
    main()
