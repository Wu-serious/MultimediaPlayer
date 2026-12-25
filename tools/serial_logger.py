#!/usr/bin/env python3
"""Serial monitor that echoes to terminal and saves logs to a timestamped file.

Designed for W04 (and later) acceptance tests: run this instead of VS Code's
ESP-IDF Monitor, do the test on the board, and the assistant can read the saved
file directly from tests/w04/ without the user pasting logs.

Usage:
    python tools/serial_logger.py                 # COM7 @ 115200 -> tests/w04/serial_<ts>.txt
    python tools/serial_logger.py --tag t2        # ... -> tests/w04/serial_<ts>_t2.txt
    python tools/serial_logger.py --port COM7 --tag t3
    python tools/serial_logger.py --outdir tests/w04 --tag t2

Press Ctrl+C to stop. Close VS Code Monitor first (COM7 can only be opened once).
"""

import argparse
import datetime
import os
import re
import sys
import time
from pathlib import Path

import serial

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUTDIR = REPO_ROOT / "tests" / "w04"
ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")


def parse_args():
    p = argparse.ArgumentParser(description="ESP32 serial monitor with auto log file")
    p.add_argument("--port", default="COM7", help="serial port (default: COM7)")
    p.add_argument("--baud", type=int, default=115200, help="baud rate (default: 115200)")
    p.add_argument("--outdir", default=str(DEFAULT_OUTDIR),
                   help="output directory (default: <repo>/tests/w04)")
    p.add_argument("--tag", default="", help="optional filename tag, e.g. t2 / t3")
    p.add_argument("--strip-ansi", action="store_true",
                   help="strip ANSI color codes from saved lines")
    return p.parse_args()


def main():
    args = parse_args()
    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)

    ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    suffix = ("_" + args.tag) if args.tag else ""
    outpath = outdir / ("serial_" + ts + suffix + ".txt")

    try:
        ser = serial.Serial(port=args.port, baudrate=args.baud, timeout=0.2)
    except serial.SerialException as e:
        print("[logger] cannot open %s: %s" % (args.port, e), file=sys.stderr)
        print("[logger] Close VS Code ESP-IDF Monitor (or any other program holding COM7) first.",
              file=sys.stderr)
        return 1

    print("[logger] listening on %s @ %d" % (args.port, args.baud))
    print("[logger] saving to %s" % outpath)
    print("[logger] press Ctrl+C to stop")
    sys.stdout.flush()

    def reopen():
        """按复位键时 CP210x 会重枚举，句柄短暂失效。等待并重新打开串口。"""
        nonlocal ser
        for _ in range(360):  # 最多等待约 90 秒（CP210x 复位重枚举可能较慢）
            time.sleep(0.25)
            try:
                ser.close()
            except Exception:
                pass
            try:
                ser = serial.Serial(port=args.port, baudrate=args.baud, timeout=0.2)
                return True
            except (serial.SerialException, OSError):
                continue
        return False

    lines = 0
    reconnects = 0
    with open(outpath, "w", encoding="utf-8", newline="\n") as f:
        f.write("# serial_logger: port=%s baud=%d started=%s\n" % (
            args.port, args.baud, datetime.datetime.now().isoformat(timespec="seconds")))
        f.flush()
        try:
            while True:
                try:
                    raw = ser.readline()
                except (serial.SerialException, OSError) as e:
                    reconnects += 1
                    print("[logger] port lost (%s), reconnecting #%d ..." % (e, reconnects))
                    f.write("# [logger] PORT LOST: %s -> reconnecting #%d\n" % (e, reconnects))
                    f.flush()
                    sys.stdout.flush()
                    if reopen():
                        print("[logger] reconnected #%d" % reconnects)
                        f.write("# [logger] RECONNECTED #%d\n" % reconnects)
                        f.flush()
                        sys.stdout.flush()
                    else:
                        print("[logger] reconnect failed, giving up", file=sys.stderr)
                        f.write("# [logger] RECONNECT FAILED, stopped\n")
                        f.flush()
                        break
                    continue
                if not raw:
                    continue
                text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                clean = ANSI_RE.sub("", text) if args.strip_ansi else text
                f.write(clean + "\n")
                f.flush()
                print(clean)
                sys.stdout.flush()
                lines += 1
        except KeyboardInterrupt:
            pass
        finally:
            try:
                ser.close()
            except Exception:
                pass

    print("[logger] stopped: %d lines -> %s" % (lines, outpath))
    return 0


if __name__ == "__main__":
    sys.exit(main())
