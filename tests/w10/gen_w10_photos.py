# -*- coding: utf-8 -*-
"""生成 W10 相册验收用的 20 张测试 JPEG（基线 JPEG）+ 一组异常测试文件。

用法：
    C:/Espressif/tools/python/v6.1/venv/Scripts/python.exe tests/w10/gen_w10_photos.py
输出：
    tests/w10/photos/        20 张正常可浏览的 JPEG（拷到 SD 卡 /photos/ 下）
    tests/w10/photos_extra/  异常测试文件（单独拷去测错误提示，不要混进 20 张里）
"""
import os
import random
from PIL import Image, ImageDraw, ImageFont, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
OUT_OK = os.path.join(HERE, "photos")
OUT_EXTRA = os.path.join(HERE, "photos_extra")
FONT_PATH = "C:/Windows/Fonts/Dengb.ttf"


def font(size):
    try:
        return ImageFont.truetype(FONT_PATH, size)
    except Exception:
        return ImageFont.load_default()


def vgrad(w, h, top, bottom):
    img = Image.new("RGB", (w, h), top)
    d = ImageDraw.Draw(img)
    for i in range(h):
        t = i / max(1, h - 1)
        c = tuple(int(top[k] + (bottom[k] - top[k]) * t) for k in range(3))
        d.line([(0, i), (w, i)], fill=c)
    return img


def hgrad(w, h, left, right):
    img = Image.new("RGB", (w, h), left)
    d = ImageDraw.Draw(img)
    for i in range(w):
        t = i / max(1, w - 1)
        c = tuple(int(left[k] + (right[k] - left[k]) * t) for k in range(3))
        d.line([(i, 0), (i, h)], fill=c)
    return img


def add_overlay(base, draw_fn):
    ov = Image.new("RGBA", base.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(ov)
    draw_fn(d, base.size[0], base.size[1])
    out = Image.alpha_composite(base.convert("RGBA"), ov)
    return out.convert("RGB")


def soft(base, radius):
    """小尺寸图做柔和虚化，模拟景深/光斑；大图跳过省时间"""
    if max(base.size) <= 2000 and radius > 0:
        return base.filter(ImageFilter.GaussianBlur(radius))
    return base


def clouds(base, n, color=(255, 255, 255, 190), seed=1):
    w, h = base.size
    rnd = random.Random(seed)

    def fn(d, w, h):
        for _ in range(n):
            cx = rnd.uniform(0.05, 0.95) * w
            cy = rnd.uniform(0.05, 0.45) * h
            rx = rnd.uniform(0.06, 0.16) * w
            ry = rx * rnd.uniform(0.3, 0.5)
            for k in range(4):
                d.ellipse([cx - rx * (1 - k * 0.15) + k * rx * 0.35, cy - ry,
                           cx + rx * (1 - k * 0.15) + k * rx * 0.35, cy + ry],
                          fill=color)
    return add_overlay(base, fn)


def bokeh(base, n, colors, seed=2):
    w, h = base.size
    rnd = random.Random(seed)

    def fn(d, w, h):
        for _ in range(n):
            cx = rnd.uniform(0, w)
            cy = rnd.uniform(0, h)
            r = rnd.uniform(0.015, 0.06) * min(w, h)
            col = colors[rnd.randrange(len(colors))]
            d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=col)
    return add_overlay(base, fn)


def scene_seaside(w, h):
    img = vgrad(w, h, (58, 138, 205), (190, 228, 245))
    img = clouds(img, 5, seed=11)
    img = add_overlay(img, lambda d, w, h: (
        d.rectangle([0, int(h * 0.62), w, h], fill=(24, 104, 168, 255)),
        d.rectangle([0, int(h * 0.62), w, int(h * 0.645)], fill=(235, 245, 250, 220)),
        d.polygon([(w * 0.36, h * 0.62), (w * 0.52, h * 0.42), (w * 0.68, h * 0.62)],
                  fill=(250, 250, 250, 235)),
        d.polygon([(w * 0.49, h * 0.47), (w * 0.52, h * 0.42), (w * 0.55, h * 0.47)],
                  fill=(210, 60, 55, 240)),
    ))
    return soft(img, 0.6)


def scene_rooftop(w, h):
    img = vgrad(w, h, (64, 180, 235), (225, 245, 250))
    img = clouds(img, 3, seed=21)
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.70, h * 0.08, w * 0.86, h * 0.36], fill=(255, 236, 150, 235)),
        d.rectangle([0, int(h * 0.60), w, h], fill=(222, 214, 200, 255)),
        d.rectangle([w * 0.08, h * 0.42, w * 0.30, h * 0.78], fill=(242, 238, 228, 255)),
        d.rectangle([w * 0.36, h * 0.50, w * 0.58, h * 0.78], fill=(232, 226, 214, 255)),
        d.rectangle([w * 0.62, h * 0.45, w * 0.88, h * 0.78], fill=(246, 242, 232, 255)),
        d.line([(0, h * 0.56), (w, h * 0.56)], fill=(90, 90, 96, 255), width=max(2, h // 120)),
    ))
    return img


def scene_sunset_mirror(w, h):
    horizon = int(h * 0.52)
    img = vgrad(w, h, (52, 36, 96), (245, 120, 80))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.41, horizon - h * 0.16, w * 0.59, horizon + h * 0.04],
                  fill=(255, 224, 150, 240)),
    ))
    # 下半水面：倒置渐变 + 压暗
    water = vgrad(w, h - horizon, (110, 60, 96), (18, 16, 38))
    img.paste(water, (0, horizon))
    img = add_overlay(img, lambda d, w, h: (
        d.rectangle([0, horizon - 2, w, horizon + 3], fill=(250, 200, 150, 230)),
        *[d.line([(w * 0.48 - w * 0.005 * k, horizon + 8 + k * h * 0.035),
                  (w * 0.52 + w * 0.005 * k, horizon + 8 + k * h * 0.035)],
                 fill=(255, 200, 140, 170), width=max(1, h // 160))
          for k in range(1, 12)],
    ))
    return soft(img, 0.8)


def scene_lake_dawn(w, h):
    img = vgrad(w, h, (250, 214, 140), (148, 200, 220))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.16, h * 0.18, w * 0.30, h * 0.42], fill=(255, 244, 190, 235)),
        d.polygon([(0, h * 0.60), (w * 0.22, h * 0.36), (w * 0.42, h * 0.58),
                   (w * 0.62, h * 0.40), (w * 0.82, h * 0.58), (w, h * 0.46),
                   (w, h * 0.64), (0, h * 0.64)], fill=(70, 120, 128, 255)),
        d.rectangle([0, int(h * 0.64), w, h], fill=(210, 228, 230, 255)),
        d.rectangle([0, int(h * 0.64), w, h], fill=(120, 170, 185, 120)),
    ))
    return soft(img, 0.7)


def scene_silhouette(w, h):
    img = vgrad(w, h, (60, 40, 90), (250, 150, 96))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.55, h * 0.30, w * 0.75, h * 0.66], fill=(255, 208, 130, 230)),
        d.polygon([(0, h * 0.78), (w * 0.3, h * 0.66), (w * 0.6, h * 0.78),
                   (w, h * 0.70), (w, h), (0, h)], fill=(28, 20, 38, 255)),
        # 少年侧影（头 + 肩）
        d.ellipse([w * 0.38, h * 0.44, w * 0.47, h * 0.56], fill=(20, 16, 30, 255)),
        d.polygon([(w * 0.34, h * 0.80), (w * 0.40, h * 0.56), (w * 0.46, h * 0.56),
                   (w * 0.52, h * 0.80)], fill=(20, 16, 30, 255)),
    ))
    return soft(img, 0.6)


def scene_snow(w, h):
    img = vgrad(w, h, (196, 220, 238), (246, 250, 253))
    img = add_overlay(img, lambda d, w, h: (
        d.polygon([(0, h * 0.72), (w * 0.25, h * 0.56), (w * 0.5, h * 0.72),
                   (w * 0.78, h * 0.52), (w, h * 0.70), (w, h), (0, h)],
                  fill=(250, 252, 255, 255)),
        d.polygon([(0, h * 0.82), (w * 0.35, h * 0.70), (w * 0.72, h * 0.84),
                   (w, h * 0.76), (w, h), (0, h)], fill=(228, 236, 246, 255)),
    ))
    return img


def scene_pure_bright(w, h):
    img = Image.new("RGB", (w, h), (248, 248, 246))
    img = add_overlay(img, lambda d, w, h: (
        d.rectangle([0, 0, w, h], outline=(240, 240, 236, 255), width=max(2, w // 200)),
        d.ellipse([w * 0.3, h * 0.3, w * 0.7, h * 0.7], fill=(252, 252, 250, 255)),
    ))
    return img


def scene_fireworks(w, h):
    img = vgrad(w, h, (8, 12, 34), (24, 26, 66))
    rnd = random.Random(8)
    cols = [(255, 196, 90, 235), (255, 110, 130, 230), (120, 210, 255, 230),
            (190, 150, 255, 230), (255, 240, 200, 235)]

    def fn(d, w, h):
        for cx, cy, r, col in [
            (w * 0.30, h * 0.22, min(w, h) * 0.16, cols[0]),
            (w * 0.70, h * 0.30, min(w, h) * 0.20, cols[1]),
            (w * 0.45, h * 0.52, min(w, h) * 0.17, cols[2]),
        ]:
            for k in range(18):
                ang = 3.14159 * 2 * k / 18 + rnd.uniform(-0.05, 0.05)
                x2 = cx + r * (0.6 + rnd.uniform(-0.15, 0.15)) * __import__("math").cos(ang)
                y2 = cy + r * (0.6 + rnd.uniform(-0.15, 0.15)) * __import__("math").sin(ang)
                d.line([(cx, cy), (x2, y2)], fill=col, width=max(2, min(w, h) // 220))
                d.ellipse([x2 - 3, y2 - 3, x2 + 3, y2 + 3], fill=col)
            d.ellipse([cx - 4, cy - 4, cx + 4, cy + 4], fill=(255, 255, 240, 240))
        # 城市剪影
        d.rectangle([0, h * 0.78, w, h], fill=(10, 12, 26, 255))
        for i in range(8):
            bx = w * i / 8 + w * 0.02
            bh = h * rnd.uniform(0.06, 0.16)
            d.rectangle([bx, h - bh, bx + w * 0.07, h], fill=(16, 18, 36, 255))
            for wy in range(4):
                for wx in range(2):
                    d.rectangle([bx + w * 0.015 + wx * w * 0.028,
                                 h - bh + h * 0.02 + wy * h * 0.03,
                                 bx + w * 0.028 + wx * w * 0.028,
                                 h - bh + h * 0.035 + wy * h * 0.03],
                                fill=(255, 214, 120, 210))
    return add_overlay(img, fn)


def scene_portrait(w, h):
    img = vgrad(w, h, (245, 226, 204), (196, 150, 118))
    img = soft(img, min(w, h) * 0.01)
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.20, h * 0.22, w * 0.80, h * 0.80], fill=(255, 244, 230, 140)),
        d.ellipse([w * 0.38, h * 0.28, w * 0.62, h * 0.50], fill=(92, 62, 48, 255)),
        d.polygon([(w * 0.16, h), (w * 0.34, h * 0.52), (w * 0.66, h * 0.52),
                   (w * 0.84, h)], fill=(66, 46, 84, 255)),
    ))
    return img


def scene_small(w, h):
    img = hgrad(w, h, (70, 170, 120), (40, 120, 200))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.34, h * 0.18, w * 0.66, h * 0.82], fill=(255, 236, 140, 235)),
    ))
    return img


def scene_square(w, h):
    img = Image.new("RGB", (w, h), (250, 176, 70))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.18, h * 0.18, w * 0.82, h * 0.82], fill=(255, 240, 210, 255)),
        d.ellipse([w * 0.30, h * 0.30, w * 0.70, h * 0.70], fill=(245, 120, 60, 255)),
        d.ellipse([w * 0.42, h * 0.42, w * 0.58, h * 0.58], fill=(255, 240, 190, 255)),
    ))
    return soft(img, 1.5)


def scene_panorama(w, h):
    img = vgrad(w, h, (96, 160, 214), (232, 240, 244))
    img = clouds(img, 7, seed=31)
    img = add_overlay(img, lambda d, w, h: (
        d.polygon([(0, h * 0.62), (w * 0.08, h * 0.30), (w * 0.18, h * 0.58),
                   (w * 0.28, h * 0.22), (w * 0.40, h * 0.60), (w * 0.52, h * 0.34),
                   (w * 0.64, h * 0.62), (w * 0.76, h * 0.40), (w * 0.88, h * 0.60),
                   (w, h * 0.36), (w, h * 0.66), (0, h * 0.66)], fill=(74, 104, 140, 255)),
        d.rectangle([0, int(h * 0.66), w, h], fill=(176, 208, 226, 255)),
        d.rectangle([0, int(h * 0.66), w, int(h * 0.70)], fill=(240, 248, 252, 200)),
    ))
    return img


def scene_checker(w, h):
    img = Image.new("RGB", (w, h), (18, 18, 18))
    d = ImageDraw.Draw(img)
    cell = max(16, min(w, h) // 8)
    for y in range(0, h, cell):
        for x in range(0, w, cell):
            if ((x // cell) + (y // cell)) % 2 == 0:
                d.rectangle([x, y, x + cell - 1, y + cell - 1], fill=(250, 250, 250))
    d.line([(0, 0), (w, h)], fill=(230, 40, 40), width=max(4, min(w, h) // 80))
    d.line([(w, 0), (0, h)], fill=(40, 120, 235), width=max(4, min(w, h) // 80))
    return img


def scene_night(w, h):
    img = vgrad(w, h, (8, 12, 24), (28, 42, 68))
    rnd = random.Random(14)

    def fn(d, w, h):
        for _ in range(120):
            x = rnd.uniform(0, w)
            y = rnd.uniform(0, h * 0.6)
            r = rnd.uniform(0.6, 1.8)
            d.ellipse([x - r, y - r, x + r, y + r], fill=(230, 235, 255, 190))
        # 月牙
        d.ellipse([w * 0.70, h * 0.08, w * 0.86, h * 0.32], fill=(245, 240, 210, 245))
        d.ellipse([w * 0.66, h * 0.06, w * 0.82, h * 0.30], fill=(16, 24, 42, 255))
        # 楼房 + 亮窗
        for i, bx in enumerate([0.05, 0.22, 0.40, 0.58, 0.78]):
            bw = w * 0.15
            bh = h * (0.30 + 0.08 * ((i * 3) % 4))
            x0, y0 = w * bx, h - bh
            d.rectangle([x0, y0, x0 + bw, h], fill=(12, 18, 34, 255))
            for wy in range(int(bh // (h * 0.08))):
                for wx in range(3):
                    if rnd.random() < 0.55:
                        d.rectangle([x0 + w * 0.02 + wx * w * 0.04,
                                     y0 + h * 0.03 + wy * h * 0.07,
                                     x0 + w * 0.045 + wx * w * 0.04,
                                     y0 + h * 0.065 + wy * h * 0.07],
                                    fill=(255, 206, 110, 230))
    return add_overlay(img, fn)


def scene_phone_land(w, h):
    img = vgrad(w, h, (52, 132, 214), (208, 232, 248))
    img = clouds(img, 8, seed=41)
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.72, h * 0.10, w * 0.86, h * 0.32], fill=(255, 240, 170, 240)),
        d.polygon([(0, h * 0.60), (w * 0.22, h * 0.44), (w * 0.45, h * 0.62),
                   (w * 0.68, h * 0.40), (w * 0.88, h * 0.60), (w, h * 0.50),
                   (w, h * 0.68), (0, h * 0.68)], fill=(58, 112, 128, 255)),
        d.polygon([(0, h * 0.66), (w * 0.30, h * 0.54), (w * 0.62, h * 0.70),
                   (w * 0.85, h * 0.58), (w, h * 0.66), (w, h), (0, h)],
                  fill=(76, 140, 86, 255)),
        # 弯道路
        d.polygon([(w * 0.46, h), (w * 0.50, h * 0.78), (w * 0.53, h * 0.66),
                   (w * 0.57, h * 0.66), (w * 0.56, h * 0.80), (w * 0.60, h)],
                  fill=(176, 170, 160, 255)),
        *[d.polygon([(w * (0.505 - 0.002 * k), h * (0.93 - 0.04 * k)),
                     (w * (0.525 - 0.002 * k), h * (0.93 - 0.04 * k)),
                     (w * (0.527 - 0.002 * k), h * (0.905 - 0.04 * k)),
                     (w * (0.507 - 0.002 * k), h * (0.905 - 0.04 * k))],
                    fill=(250, 240, 200, 235)) for k in range(6)],
    ))
    return img


def scene_phone_portrait(w, h):
    img = vgrad(w, h, (255, 224, 232), (214, 170, 214))
    img = bokeh(img, 18, [(255, 255, 255, 90), (255, 228, 240, 110),
                          (236, 210, 255, 100), (255, 240, 200, 90)], seed=9)
    img = add_overlay(img, lambda d, w, h: (
        # 花朵：多层花瓣
        d.ellipse([w * 0.18, h * 0.30, w * 0.82, h * 0.70], fill=(255, 168, 190, 255)),
        *[d.ellipse([w * (0.5 + 0.22 * __import__("math").cos(k * 3.14159 / 3 + 0.4)) - w * 0.15,
                     h * (0.5 + 0.12 * __import__("math").sin(k * 3.14159 / 3 + 0.4)) - h * 0.10,
                     w * (0.5 + 0.22 * __import__("math").cos(k * 3.14159 / 3 + 0.4)) + w * 0.15,
                     h * (0.5 + 0.12 * __import__("math").sin(k * 3.14159 / 3 + 0.4)) + h * 0.10],
                    fill=(255, 214, 224, 235)) for k in range(6)],
        d.ellipse([w * 0.40, h * 0.46, w * 0.60, h * 0.54], fill=(255, 226, 130, 255)),
        d.ellipse([w * 0.46, h * 0.485, w * 0.54, h * 0.515], fill=(240, 180, 70, 255)),
    ))
    return soft(img, 1.0)


def scene_big24(w, h):
    # 秋日森林：竖向树干 + 红橙黄树冠色带 + 光斑
    img = vgrad(w, h, (255, 214, 140), (120, 62, 36))
    rnd = random.Random(17)

    def fn(d, w, h):
        for i in range(14):
            x = w * (i + rnd.uniform(0.15, 0.85)) / 14
            tw = w * rnd.uniform(0.012, 0.04)
            col = (70, 40, 22, 255) if i % 3 else (96, 58, 30, 255)
            d.rectangle([x - tw / 2, h * 0.10, x + tw / 2, h], fill=col)
        for _ in range(260):
            cx = rnd.uniform(0, w)
            cy = rnd.uniform(0, h * 0.7)
            r = rnd.uniform(0.02, 0.07) * min(w, h)
            col = rnd.choice([(226, 74, 40, 150), (244, 140, 50, 150),
                              (250, 200, 70, 150), (190, 52, 40, 140)])
            d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=col)
        d.rectangle([0, 0, w, h], outline=(40, 20, 10, 120), width=max(2, w // 400))
    img = add_overlay(img, fn)
    img = bokeh(img, 12, [(255, 240, 190, 100), (255, 220, 150, 90)], seed=5)
    return img


def scene_longname(w, h):
    img = vgrad(w, h, (120, 196, 235), (240, 230, 200))
    img = clouds(img, 4, seed=51)
    img = add_overlay(img, lambda d, w, h: (
        d.pieslice([w * 0.40, h * 0.12, w * 0.60, h * 0.40], 180, 360, fill=(255, 220, 120, 245)),
        d.rectangle([0, int(h * 0.66), w, h], fill=(60, 150, 190, 255)),
        d.rectangle([0, int(h * 0.66), w, int(h * 0.69)], fill=(250, 245, 220, 220)),
        d.line([(w * 0.74, h * 0.66), (w * 0.74, h * 0.94)], fill=(245, 240, 230, 230),
               width=max(2, h // 150)),
        d.ellipse([w * 0.735, h * 0.09, w * 0.745, h * 0.105], fill=(245, 240, 230, 230)),
        d.line([(w * 0.74, h * 0.105), (w * 0.74, h * 0.66)], fill=(245, 240, 230, 230),
               width=max(1, h // 300)),
    ))
    return soft(img, 0.5)


def scene_bars(w, h):
    img = hgrad(w, h, (255, 80, 90), (90, 80, 255))
    bars = [(250, 70, 70), (250, 150, 50), (250, 230, 70), (90, 200, 90),
            (60, 170, 230), (110, 90, 220), (210, 90, 210), (250, 250, 250)]

    def fn(d, w, h):
        bw = w / len(bars)
        for i, c in enumerate(bars):
            d.rectangle([i * bw, h * 0.30, (i + 1) * bw - w * 0.004, h * 0.70],
                        fill=c + (235,))
        d.rectangle([0, h * 0.30, w, h * 0.70], outline=(255, 255, 255, 160),
                    width=max(2, h // 200))
    return add_overlay(img, fn)


def scene_bright_warm(w, h):
    img = vgrad(w, h, (255, 242, 190), (255, 214, 120))
    img = add_overlay(img, lambda d, w, h: (
        d.ellipse([w * 0.14, h * 0.18, w * 0.36, h * 0.54], fill=(255, 252, 230, 250)),
        d.rectangle([0, int(h * 0.74), w, h], fill=(246, 226, 170, 255)),
    ))
    img = clouds(img, 4, (255, 255, 250, 170), seed=61)
    return img


PHOTOS = [
    ("01_海边教室.jpg", 800, 480, scene_seaside),
    ("02_晴空天台.jpeg", 1280, 720, scene_rooftop),
    ("03_镜面晚霞.jpg", 1024, 768, scene_sunset_mirror),
    ("04_沙湖晨光.jpg", 1920, 1080, scene_lake_dawn),
    ("05_少年侧影.jpg", 1600, 1200, scene_silhouette),
    ("06_白色雪景.jpg", 1920, 1200, scene_snow),
    ("07_纯白高亮背景.jpg", 800, 480, scene_pure_bright),
    ("08_夜空烟火.jpg", 1080, 1920, scene_fireworks),
    ("09_竖屏人像.jpg", 1200, 1800, scene_portrait),
    ("10_小图居中测试.jpg", 320, 200, scene_small),
    ("11_正方形贴纸.jpg", 1000, 1000, scene_square),
    ("12_超宽全景.jpg", 2400, 600, scene_panorama),
    ("13_高对比棋盘.jpg", 640, 480, scene_checker),
    ("14_暗色夜景.jpg", 1024, 600, scene_night),
    ("15_手机原图_12MP.jpg", 4000, 3000, scene_phone_land),
    ("16_手机竖拍_12MP.JPG", 3000, 4000, scene_phone_portrait),
    ("17_24MP_超采样测试.jpg", 6000, 4000, scene_big24),
    ("18_很长的相册文件名省略号测试.jpg", 1920, 1080, scene_longname),
    ("19_渐变色彩条.jpg", 1440, 900, scene_bars),
    ("20_高亮暖黄背景.jpg", 1920, 1080, scene_bright_warm),
]


def draw_badge(img, idx, w, h):
    """右上角小角标，方便核对当前显示的是哪张图（避开 UI 左上时钟和底部信息区）"""
    d = ImageDraw.Draw(img, "RGBA")
    fsize = max(14, min(64, int(min(w, h) / 22)))
    f = font(fsize)
    label = f"{idx:02d} · {w}x{h}"
    tb = d.textbbox((0, 0), label, font=f)
    tw, th = tb[2] - tb[0], tb[3] - tb[1]
    pad = max(6, fsize // 3)
    x1 = w - pad - 8
    y0 = max(8, h // 40)
    x0 = x1 - tw - pad * 2
    d.rounded_rectangle([x0, y0, x1, y0 + th + pad * 2], radius=pad,
                        fill=(0, 0, 0, 150))
    d.text((x0 + pad - tb[0], y0 + pad - tb[1]), label, font=f, fill=(255, 255, 255, 235))


def main():
    os.makedirs(OUT_OK, exist_ok=True)
    os.makedirs(OUT_EXTRA, exist_ok=True)

    print(f"generating {len(PHOTOS)} photos -> {OUT_OK}")
    total = 0
    for i, (name, w, h, fn) in enumerate(PHOTOS, 1):
        img = fn(w, h)
        draw_badge(img, i, w, h)
        path = os.path.join(OUT_OK, name)
        # progressive=False 显式保证基线 JPEG；4:2:0 采样
        img.save(path, "JPEG", quality=85, optimize=True,
                 progressive=False, subsampling=2)
        sz = os.path.getsize(path)
        total += sz
        nb = len(name.encode("utf-8"))
        assert nb < 48, f"{name} too long: {nb} bytes"
        print(f"  {name}  {w}x{h}  {sz/1024:.1f} KB  name={nb}B")
    print(f"total photos size: {total/1024/1024:.2f} MB")

    # ---- 异常测试文件（单独目录，不要混进 20 张正常照片） ----
    print(f"generating abnormal test files -> {OUT_EXTRA}")

    # 1) 损坏文件：JPEG 头 + 垃圾数据
    with open(os.path.join(OUT_EXTRA, "坏图_损坏的文件.jpg"), "wb") as f:
        f.write(b"\xff\xd8\xff\xe0")
        rnd = random.Random(99)
        f.write(bytes(rnd.randrange(256) for _ in range(2048)))

    # 2) 0 字节空文件
    open(os.path.join(OUT_EXTRA, "空文件_0字节.jpg"), "wb").close()

    # 3) 渐进式 JPEG（esp_new_jpeg 基线解码器不支持）
    img = scene_bars(1024, 768)
    draw_badge(img, 99, 1024, 768)
    img.save(os.path.join(OUT_EXTRA, "渐进式_不支持.jpg"), "JPEG", quality=85, progressive=True)

    # 4) 超过 8MB 限制的大文件（正常图 + 尾部填充，触发「图片过大」）
    base = scene_seaside(800, 480)
    tmp = os.path.join(OUT_EXTRA, "_tmp.jpg")
    base.save(tmp, "JPEG", quality=85, progressive=False, subsampling=2)
    raw = open(tmp, "rb").read()
    os.remove(tmp)
    big_path = os.path.join(OUT_EXTRA, "过大_超过8MB限制.jpg")
    with open(big_path, "wb") as f:
        f.write(raw)
        f.write(b"\0" * (8 * 1024 * 1024 + 4096 - len(raw)))

    # 5) 超长文件名（UTF-8 >47 字节，扫描时会被忽略、不入列表）
    long_name = "超长文件名会被扫描忽略_这个名字故意超过四十七字节限制用来测试扫描是否跳过.jpg"
    print("  longname bytes =", len(long_name.encode("utf-8")))
    scene_small(320, 200).save(os.path.join(OUT_EXTRA, long_name), "JPEG",
                               quality=85, progressive=False, subsampling=2)

    for n in sorted(os.listdir(OUT_EXTRA)):
        p = os.path.join(OUT_EXTRA, n)
        print(f"  extra: {n}  {os.path.getsize(p)} B")

    # ---- 说明文件 ----
    with open(os.path.join(OUT_OK, "README.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write("W10 相册验收测试照片（20 张，全部为基线 JPEG，可被固件浏览）\r\n")
        f.write("使用方法：把本目录下所有 .jpg/.jpeg 文件复制到 SD 卡根目录的 photos 文件夹内\r\n")
        f.write("覆盖场景：\r\n")
        f.write("  - 800x480 原尺寸直显：01、07\r\n")
        f.write("  - 横图缩放（16:9 / 4:3 / 16:10）：02、03、04、05、06、15、18、19、20\r\n")
        f.write("  - 竖图缩放：08(1080x1920)、09(1200x1800)、16(3000x4000, 含 .JPG 大写后缀与两步缩放)\r\n")
        f.write("  - 小图居中：10(320x200)、11(1000x1000)、13(640x480)\r\n")
        f.write("  - 超宽图：12(2400x600)\r\n")
        f.write("  - 12MP/24MP 大图：15、16、17(6000x4000，触发 1/8+最近邻两步缩放)\r\n")
        f.write("  - 长文件名：18\r\n")
        f.write("  - 高亮/纯白/暗色背景（验证蒙层与白字可读性）：06、07、14、20\r\n")
        f.write("注意：不要复制 photos_extra 目录里的异常文件进这 20 张，否则“20张可浏览”不成立。\r\n")

    with open(os.path.join(OUT_EXTRA, "README.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write("W10 异常测试文件（单独用于错误提示/边界验证，不要混入 20 张正常照片）\r\n")
        f.write("  坏图_损坏的文件.jpg          -> 预期「图片已损坏，无法显示」\r\n")
        f.write("  空文件_0字节.jpg             -> 预期「图片已损坏，无法显示」\r\n")
        f.write("  渐进式_不支持.jpg             -> 预期「图片已损坏，无法显示」\r\n")
        f.write("  过大_超过8MB限制.jpg         -> 预期「图片过大，无法显示」\r\n")
        f.write("  超长文件名...jpg             -> 文件名 UTF-8 超过 47 字节，扫描时被跳过不出现在列表\r\n")
        f.write("  已删文件测试：设备进入相册并显示某张后，删掉该文件再重新选中该页\r\n")
        f.write("                -> 预期「图片已删除」\r\n")


if __name__ == "__main__":
    main()
