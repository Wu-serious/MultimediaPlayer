#!/usr/bin/env python3
"""切换 manifest_server.py 的 /manifest.json 返回用例：python set_case.py <case|valid>"""
import os
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
name = (sys.argv[1] if len(sys.argv) > 1 else "valid").strip()
if not name.endswith(".json"):
    name += ".json"
p = os.path.join(ROOT, "serve", "cases", name)
if not os.path.isfile(p):
    sys.stderr.write("case not found: %s\n" % p)
    sys.exit(1)
os.makedirs(os.path.join(ROOT, "serve"), exist_ok=True)
with open(os.path.join(ROOT, "serve", "active.txt"), "w", encoding="utf-8") as f:
    f.write(name)
print("active case -> %s" % name)
