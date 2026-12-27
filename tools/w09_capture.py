#!/usr/bin/env python3
"""W09 串口自动采集：等待 [BOOK] 关键日志或累计翻页次数后自动停止。

用法：
  python tools/w09_capture.py --tag t1 --duration 180 --stop-key "[BOOK] opened"
  python tools/w09_capture.py --tag t2 --duration 600 --flip-count 100
"""
import argparse
import datetime
import re
import time
from pathlib import Path

import serial

KEY = re.compile(
    r"\[BOOK\]|\[UI\] flip|\[SD\]|UI assets|E \(|assert|Guru|panic|"
    r"min_heap|psram_free|ESP_ERR|out of memory|OOM"
)
FLIP = re.compile(r"\[UI\] flip -> page (\d+) done in (\d+) ms")
STAT = re.compile(r"\[AUDIO\] STAT .* min_heap=(\d+) err_cnt=(\d+)")
ERR = re.compile(r"E \(|assert|Guru|panic|out of memory|OOM|rst:")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--outdir", default="tests/w09")
    ap.add_argument("--tag", default="t1")
    ap.add_argument("--duration", type=int, default=120)
    ap.add_argument("--stop-key", default="")
    ap.add_argument("--flip-count", type=int, default=0,
                    help="累计 [UI] flip 达此次数后自动收尾（0=不按次数停止）")
    args = ap.parse_args()

    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    out = outdir / ("serial_%s_%s.txt" % (
        datetime.datetime.now().strftime("%Y%m%d_%H%M%S"), args.tag))

    ser = serial.Serial(args.port, 115200, timeout=0.2)
    # 复位开发板，从头采集
    ser.dtr = False
    ser.rts = True
    time.sleep(0.15)
    ser.rts = False
    t0 = time.time()
    buf = []
    flips = []
    heaps = []
    errs = 0
    hit = False
    try:
        while time.time() - t0 < args.duration:
            d = ser.read(4096)
            if d:
                txt = d.decode("utf-8", errors="replace")
                buf.append(txt)
                for line in txt.splitlines():
                    m = FLIP.search(line)
                    if m:
                        flips.append((int(m.group(1)), int(m.group(2))))
                        print("[FLIP %d] page=%s %sms" %
                              (len(flips), m.group(1), m.group(2)), flush=True)
                        if args.flip_count and len(flips) >= args.flip_count:
                            hit = True
                    ms = STAT.search(line)
                    if ms:
                        heaps.append((int(ms.group(1)), int(ms.group(2))))
                    if ERR.search(line):
                        errs += 1
                    if KEY.search(line):
                        print(line, flush=True)
                    if args.stop_key and args.stop_key in line:
                        hit = True
                if hit:
                    # 再多采 2 秒，收尾日志
                    end = time.time() + 2
                    while time.time() < end:
                        d2 = ser.read(4096)
                        if d2:
                            buf.append(d2.decode("utf-8", errors="replace"))
                    break
    finally:
        ser.close()

    full = "".join(buf)
    out.write_text(full, encoding="utf-8")
    print("=== SAVED %s (%d bytes) hit=%s ===" % (out, len(full), hit), flush=True)
    if flips:
        pages = [p for p, _ in flips]
        durs = [d for _, d in flips]
        print("=== FLIP SUMMARY count=%d page %d->%d ms min/avg/max=%d/%d/%d ===" %
              (len(flips), pages[0], pages[-1], min(durs),
               sum(durs) // len(durs), max(durs)), flush=True)
    if heaps:
        print("=== HEAP samples=%d min_heap first=%d last=%d min=%d max_err_cnt=%d ===" %
              (len(heaps), heaps[0][0], heaps[-1][0],
               min(h for h, _ in heaps), max(e for _, e in heaps)), flush=True)
    print("=== ERR_LINES=%d ===" % errs, flush=True)


if __name__ == "__main__":
    main()
