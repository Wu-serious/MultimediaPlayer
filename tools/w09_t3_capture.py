#!/usr/bin/env python3
"""W09 T3 被动采集：书签重启恢复 10 次位置正确。

脚本**不主动复位**开发板——由用户自己按板载 RESET 键重启。脚本持续监听
串口，按每次启动行 "rst:0x..." 切分轮次（一次复位 = 一轮），逐轮核对：
    本轮 [BOOK] bookmark restored 的页码 == 上一轮最后一次 bookmark saved 的页码
日志增量写盘（每行 flush），随时中断也不丢已采数据。

用法：
  python tools/w09_t3_capture.py --rounds 11
"""
import argparse
import datetime
import re
import time
from pathlib import Path

import serial

RESTORED = re.compile(r"\[BOOK\] bookmark restored: .+? page=(\d+)/(\d+)")
SAVED = re.compile(r"\[BOOK\] bookmark saved: book=.+? page=(\d+)/(\d+)")
OPENED = re.compile(r"\[BOOK\] opened (.+?) in (\d+) ms")
BOOT = re.compile(r"rst:0x[0-9a-fA-F]+\s*\((\w+)\)")
ERR = re.compile(r"E \(|assert|Guru|panic|out of memory|OOM")


def fmt_opened(o):
    return ("%s in %dms" % o) if o else "NONE"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--outdir", default="tests/w09")
    ap.add_argument("--rounds", type=int, default=11,
                    help="需要采集的启动轮次（11 轮 = 1 次基线 + 10 次校验）")
    ap.add_argument("--duration", type=int, default=1800,
                    help="总监听超时（秒），到时自动收尾")
    ap.add_argument("--quiet", type=float, default=2.0,
                    help="最后一轮打开并翻页后静默多久认为结束")
    args = ap.parse_args()

    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    out = outdir / ("serial_%s_t3.txt" % datetime.datetime.now().strftime("%Y%m%d_%H%M%S"))
    fh = open(out, "w", encoding="utf-8", buffering=1)

    ser = serial.Serial(args.port, 115200, timeout=0.1)
    ser.dtr = False
    ser.rts = False

    cur = None              # 当前轮次状态
    prev_expect = None      # 上一轮最后保存的页码（本轮 restored 的期望）
    results = []            # (round, boot_type, restored, expect, saved_end, flips_saved, opened, ok)
    err_lines = 0
    buf = b""
    t0 = time.time()
    last_event = time.time()
    last_boot_t = None

    def finish_round(rnd, expect):
        restored = rnd["restored"]
        saved = rnd["saved"]
        ok = None
        if restored is not None and expect is not None:
            ok = (restored == expect)
        tag = "PASS" if ok else ("BASE" if expect is None else "FAIL")
        saved_end = saved[-1] if saved else None
        results.append((rnd["n"], rnd["boot"], restored, expect, saved_end,
                        len(saved), rnd["opened"], ok))
        print("[ROUND %d %s] boot=%s restored=%s expect=%s saved_end=%s flips_saved=%d opened=%s" %
              (rnd["n"], tag, rnd["boot"], restored, expect, saved_end,
               len(saved), fmt_opened(rnd["opened"])), flush=True)
        if saved_end is not None:
            return saved_end
        if restored is not None:
            return restored
        return expect

    print("=== 被动采集：脚本不会复位开发板，请你自己按 RESET 键 ===", flush=True)
    print("=== 第 1 轮：按 RESET 后等加载页过去 → 电子书 → 点开 1MB《长夜将明》→ 翻 2~5 页 ===", flush=True)
    print("=== 之后每按一次 RESET = 新一轮，共需 %d 次重启 ===" % args.rounds, flush=True)

    try:
        while True:
            now = time.time()
            d = ser.read(4096)
            if d:
                buf += d
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", errors="replace").rstrip("\r")
                    fh.write(line + "\n")
                    if ERR.search(line):
                        err_lines += 1
                    m = BOOT.search(line)
                    if m:
                        last_event = now
                        if cur is not None:
                            prev_expect = finish_round(cur, prev_expect)
                        n = len(results) + 1
                        cur = {"n": n, "boot": m.group(1), "restored": None,
                               "saved": [], "opened": None, "t_boot": now}
                        if n > 1:
                            print("=== ROUND %d/%d: 检测到复位(%s)，请点开 1MB 小说并翻几页 ===" %
                                  (n, args.rounds, m.group(1)), flush=True)
                        last_boot_t = now
                        continue
                    if cur is None:
                        continue
                    m = OPENED.search(line)
                    if m:
                        cur["opened"] = (m.group(1), int(m.group(2)))
                        last_event = now
                    m = RESTORED.search(line)
                    if m:
                        cur["restored"] = int(m.group(1))
                        last_event = now
                    m = SAVED.search(line)
                    if m:
                        cur["saved"].append(int(m.group(1)))
                        last_event = now

            now = time.time()
            # 采满轮次且最后一轮已恢复书签、静默一段时间 -> 收尾
            if (len(results) >= args.rounds and cur is not None
                    and cur["restored"] is not None
                    and now - last_event >= args.quiet):
                # 最后一轮的结果收尾（不再等下一次复位）
                results.append((cur["n"], cur["boot"], cur["restored"], prev_expect,
                                cur["saved"][-1] if cur["saved"] else None,
                                len(cur["saved"]), cur["opened"],
                                (cur["restored"] == prev_expect) if prev_expect is not None else None))
                r = results[-1]
                tag = "PASS" if r[7] else ("BASE" if r[3] is None else "FAIL")
                print("[ROUND %d %s] boot=%s restored=%s expect=%s saved_end=%s flips_saved=%d opened=%s" %
                      (r[0], tag, r[1], r[2], r[3], r[4], r[5], fmt_opened(r[6])), flush=True)
                break
            if now - t0 >= args.duration:
                if cur is not None:
                    prev_expect = finish_round(cur, prev_expect)
                print("=== 到达总时长 %ds，提前收尾 ===" % args.duration, flush=True)
                break
    finally:
        ser.close()
        fh.close()

    checks = [x for x in results if x[7] is not None]
    passed = sum(1 for x in checks if x[7])
    print("=== SAVED %s ===" % out, flush=True)
    print("=== T3 SUMMARY rounds=%d checks=%d passed=%d err_lines=%d ===" %
          (len(results), len(checks), passed, err_lines), flush=True)
    for r in results:
        tag = "PASS" if r[7] else ("BASE" if r[3] is None else "FAIL")
        print("  R%02d boot=%s restored=%s expect=%s saved_end=%s -> %s" %
              (r[0], r[1], r[2], r[3], r[4], tag), flush=True)


if __name__ == "__main__":
    main()
