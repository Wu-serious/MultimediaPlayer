# -*- coding: utf-8 -*-
"""gen_nm_fonts.py —— 多语言字库重生成（入库副本；依赖 lv_font_conv + 字体源文件，见下方路径常量）（汉字全集 + 日文假名/常用汉字 + 韩文常用音节）

背景：
- 原 sc16/sc22 = GB2312 6763 汉字；sc12/sc14 = 仅 ui.c 字面量字符子集（63KB/82KB）。
  动态文本（昵称/歌名/歌手/专辑）中不在子集的字符会 fallback 到 sc16，字号变大（如「习」）。
- 韩文/日文歌名、歌手名显示为方框（缺字形）。

本脚本生成 3 套字号（14/16/22, 4bpp, RLE 压缩）统一字符集：
  GB2312 全集 + 符号 + ASCII + ui.c 字符
  + 日文：平假名/片假名/半角片假名 + JIS X 0208 一级汉字（NotoSansSC）
  + 韩文：KS X 1001 常用 2350 音节（Malgun Gothic；NotoSansSC 无韩文）

W15 分区优化：
- 合并 sc12→sc14（原 sc12 的 28 处引用改指 FONT_CN14），去掉 sc12.bin；
- 去掉 --no-compress 启用 RLE 压缩（需 LV_USE_FONT_COMPRESSED=y），
  4 字号压缩后合计约 4.28 MB（省 1.13 MB），叠加去 sc12 后约 3.5 MB，
  assets 分区由 6.875 MB 缩至 4 MB，models 由 1 MB 扩至 3.875 MB。

用法：
  python tools/gen_nm_fonts.py [--out DIR] [--only sc14,sc16,sc22]
  默认输出到 firmware/player/assets/ 覆盖 sc14/sc16/sc22.bin
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
ROOT = REPO.parent
HERE = ROOT / "tools" / "lv_font_conv"
LV_FONT_CONV_JS = HERE / "node_modules" / "lv_font_conv" / "lv_font_conv.js"
DEFAULT_OUT = REPO / "firmware" / "player" / "assets"

# 字体源文件：可用环境变量覆盖（默认指向本机工作区路径，字体文件不入库）
NOTO_SC = Path(os.environ.get("NM_FONT_SC", str(ROOT / "课程文档/2.资料/Noto-Sans-SC-main/font/otf/NotoSansSC-Regular.otf")))
MALGUN_KR = Path(os.environ.get("NM_FONT_KR", r"C:/Windows/Fonts/malgun.ttf"))   # 本机 Windows 自带韩文字体（仅取字形位图，不入库字体文件）
UI_C = REPO / "firmware" / "player" / "main" / "ui" / "ui.c"
LRC_DIR = Path("D:/CloudMusic/VipSongsDownload")

EXTRA_SYMBOLS = "♪♫《》〈〉【】「」『』·—…“”‘’、。，；：？！（）℃°×÷→←↑↓■□●○★☆♥♡²¹³⁰⁴⁵⁶⁷⁸⁹½¼¾±≈≠≤≥∞№§©®™"


def base_chars() -> set:
    chars = set()
    for b1 in range(0xA1, 0xF8):
        for b2 in range(0xA1, 0xFF):
            try:
                ch = bytes([b1, b2]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if 0x4E00 <= ord(ch) <= 0x9FFF:
                chars.add(ch)
    if LRC_DIR.exists():
        for f in LRC_DIR.glob("*.lrc"):
            txt = f.read_bytes().decode("utf-8", "replace")
            chars.update(ch for ch in txt if ord(ch) >= 0x20 and ch not in "\r\n\t")
    if UI_C.exists():
        src = UI_C.read_text(encoding="utf-8")
        chars.update(ch for ch in src if ord(ch) > 0x7F)
    chars.update(EXTRA_SYMBOLS)
    chars.update(chr(c) for c in range(0x20, 0x7F))
    return {c for c in chars if ord(c) >= 0x20}


def jp_chars() -> set:
    chars = set()
    # 平假名 / 片假名 / 片假名长音 / 迭字符
    chars.update(chr(c) for c in range(0x3041, 0x3097))
    chars.update(chr(c) for c in range(0x30A1, 0x30FB))
    chars.update(chr(c) for c in (0x3005, 0x3006, 0x303B, 0x30FB, 0x30FC, 0x30FD, 0x30FE))
    # 名字里常见的“中点”：・(片假名中点 U+30FB)、•(U+2022)、‧(U+2027)、∙(U+2219)、⋅(U+22C5)、·(U+00B7)
    chars.update(chr(c) for c in (0x30FB, 0x2022, 0x2027, 0x2219, 0x22C5, 0x00B7))
    # 半角片假名
    chars.update(chr(c) for c in range(0xFF61, 0xFFA0))
    # JIS X 0208：符号区（行 1~3）+ 一级汉字（0x889F~0x9872）
    for hi in range(0x81, 0x84):
        for lo in range(0x40, 0xFD):
            if lo == 0x7F:
                continue
            try:
                ch = bytes([hi, lo]).decode("cp932")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                chars.add(ch)
    for hi in range(0x88, 0x99):
        for lo in range(0x40, 0xFD):
            if lo == 0x7F:
                continue
            try:
                ch = bytes([hi, lo]).decode("cp932")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1 and 0x4E00 <= ord(ch) <= 0x9FFF:
                chars.add(ch)
    return chars


def kr_chars() -> set:
    chars = set()
    for hi in range(0xB0, 0xC9):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes([hi, lo]).decode("euc-kr")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1 and 0xAC00 <= ord(ch) <= 0xD7A3:
                chars.add(ch)
    return chars


def run_conv(name: str, size: int, out_path: Path, sc_syms: str, kr_syms: str):
    args = [
        "node", str(LV_FONT_CONV_JS),
        "--bpp", "4",
        "--size", str(size),
        "--format", "bin",
        "-o", str(out_path),
        "--font", str(NOTO_SC), "--symbols", sc_syms,
    ]
    if kr_syms:
        args += ["--font", str(MALGUN_KR), "--symbols", kr_syms]
    print("生成 %s (%dpx, 4bpp, SC/JP %d 字符 + KR %d 字符)" % (name, size, len(sc_syms), len(kr_syms)))
    sys.stdout.flush()
    subprocess.run(args, check=True, cwd=str(HERE))
    print("  ->", out_path, "%.1f KB" % (out_path.stat().st_size / 1024.0))
    sys.stdout.flush()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    for p in (LV_FONT_CONV_JS, NOTO_SC, MALGUN_KR):
        if not p.exists():
            print("缺少输入文件:", p)
            return 1

    sc_set = base_chars() | jp_chars()
    kr_set = kr_chars()
    # 若韩文字体缺字（个别符号）不影响；其余符号全给 NotoSansSC
    sc_syms = "".join(sorted(sc_set, key=ord))
    kr_syms = "".join(sorted(kr_set, key=ord))
    print("字符集: SC/JP=%d KR=%d" % (len(sc_syms), len(kr_syms)))

    jobs = [("sc14", 14), ("sc16", 16), ("sc22", 22)]
    only = [s.strip() for s in args.only.split(",") if s.strip()]
    for name, size in jobs:
        if only and name not in only:
            continue
        run_conv(name, size, out_dir / (name + ".bin"), sc_syms, kr_syms)
    print("完成 ->", out_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main())
