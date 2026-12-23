#!/usr/bin/env python3
"""程序化生成厂区贴图（工业灰蓝 + 警示黄），输出到 src/quadruped_sim/textures/。

用法: python3 src/quadruped_sim/scripts/gen_textures.py
重新生成会直接覆盖同名 PNG。512x512，gzip 无失真。
"""

import os
import random

from PIL import Image, ImageDraw, ImageFilter

random.seed(42)
SIZE = 512
OUT = os.path.join(os.path.dirname(__file__), "..", "textures")
os.makedirs(OUT, exist_ok=True)


def save(img: Image.Image, name: str):
    img.save(os.path.join(OUT, name))
    print("generated", name)


def add_noise(img: Image.Image, strength: int = 8):
    """叠加细颗粒噪声，去掉纯平涂感。"""
    px = img.load()
    for _ in range(SIZE * SIZE // 12):
        x = random.randrange(SIZE)
        y = random.randrange(SIZE)
        r, g, b = px[x, y][:3]
        d = random.randint(-strength, strength)
        px[x, y] = (max(0, min(255, r + d)), max(0, min(255, g + d)), max(0, min(255, b + d)))
    return img


def concrete_floor():
    # 1024（软件渲染吃不下 2048 会渲染成黑色），8x8 分块：铺在 20m 地坪每格 2.5m
    big = 1024
    img = Image.new("RGB", (big, big), (154, 158, 163))
    d = ImageDraw.Draw(img)
    step = big // 8
    for c in range(step, big, step):
        d.line([(c, 0), (c, big)], fill=(122, 126, 131), width=4)
        d.line([(0, c), (big, c)], fill=(122, 126, 131), width=4)
    for _ in range(40):
        x, y, r = random.randrange(big), random.randrange(big), random.randint(40, 140)
        d.ellipse([x - r, y - r, x + r, y + r], fill=(146, 150, 155))
    img = img.filter(ImageFilter.GaussianBlur(1.2))
    px = img.load()
    for _ in range(big * big // 40):
        x, y = random.randrange(big), random.randrange(big)
        r, g, b = px[x, y]
        dd = random.randint(-6, 6)
        px[x, y] = (max(0, min(255, r + dd)), max(0, min(255, g + dd)), max(0, min(255, b + dd)))
    img.save(os.path.join(OUT, "floor_concrete.png"))
    print("generated floor_concrete.png")


def wall():
    img = Image.new("RGB", (SIZE, SIZE), (188, 192, 198))
    d = ImageDraw.Draw(img)
    # 竖向墙板拼缝
    for x in range(0, SIZE, 128):
        d.line([(x, 0), (x, SIZE)], fill=(166, 170, 176), width=2)
    # 底部踢脚警示条
    d.rectangle([0, SIZE - 60, SIZE, SIZE], fill=(60, 63, 68))
    stripe_w = 30
    for x in range(-SIZE, SIZE, stripe_w * 2):
        d.polygon([(x, SIZE - 60), (x + stripe_w, SIZE - 60),
                   (x + stripe_w + 60, SIZE), (x + 60, SIZE)], fill=(232, 180, 0))
    save(add_noise(img, 5), "wall.png")


def shelf():
    img = Image.new("RGB", (SIZE, SIZE), (84, 100, 118))  # 蓝灰钢
    d = ImageDraw.Draw(img)
    # 竖直立柱
    for x in (28, SIZE - 44):
        d.rectangle([x, 0, x + 16, SIZE], fill=(56, 68, 82))
        d.rectangle([x + 3, 0, x + 7, SIZE], fill=(110, 126, 144))  # 高光
    # 4 层横梁 + 层板上的货箱色块
    for lvl in range(4):
        y = 20 + lvl * 124
        d.rectangle([0, y, SIZE, y + 18], fill=(52, 62, 76))
        d.rectangle([0, y, SIZE, y + 5], fill=(120, 136, 154))  # 横梁高光
        for bx in range(52, SIZE - 60, 74):
            h = random.randint(50, 84)
            col = random.choice([(150, 118, 74), (124, 94, 58), (112, 122, 130), (140, 96, 60)])
            d.rectangle([bx, y + 18 + (86 - h), bx + 56, y + 104], fill=col)
            d.rectangle([bx, y + 18 + (86 - h), bx + 56, y + 24 + (86 - h)], fill=(0, 0, 0))
    save(add_noise(img, 6), "shelf.png")


def pillar():
    img = Image.new("RGB", (SIZE, SIZE), (196, 196, 190))
    d = ImageDraw.Draw(img)
    d.line([(10, 0), (10, SIZE)], fill=(178, 178, 172), width=4)   # 浇筑缝
    d.line([(SIZE - 10, 0), (SIZE - 10, SIZE)], fill=(178, 178, 172), width=4)
    # 底部 1/4 黄黑警示带
    top = SIZE * 3 // 4
    stripe_w = 34
    for x in range(-SIZE, SIZE, stripe_w * 2):
        d.polygon([(x, SIZE), (x, top), (x + stripe_w, top), (x + stripe_w, SIZE)],
                  fill=(232, 180, 0))
        d.polygon([(x + stripe_w, SIZE), (x + stripe_w, top),
                   (x + stripe_w * 2, top), (x + stripe_w * 2, SIZE)], fill=(34, 34, 36))
    save(add_noise(img, 6), "pillar.png")


def machine():
    img = Image.new("RGB", (SIZE, SIZE), (66, 78, 92))  # 深蓝灰设备壳
    d = ImageDraw.Draw(img)
    # 散热百叶
    for y in range(60, 300, 26):
        d.rectangle([60, y, SIZE - 60, y + 12], fill=(40, 48, 58))
        d.rectangle([60, y, SIZE - 60, y + 4], fill=(96, 110, 126))
    # 控制面板
    d.rectangle([80, 340, 260, 440], fill=(38, 44, 52))
    d.rectangle([94, 354, 180, 400], fill=(70, 190, 130))  # 屏幕
    d.ellipse([200, 360, 236, 396], fill=(210, 60, 50))    # 急停按钮
    # 顶部警示条
    stripe_w = 26
    for x in range(-60, SIZE, stripe_w * 2):
        d.polygon([(x, 30), (x + stripe_w, 30), (x + stripe_w + 30, 0), (x + 30, 0)],
                  fill=(232, 180, 0))
    save(add_noise(img, 6), "machine.png")


def crate():
    img = Image.new("RGB", (SIZE, SIZE), (176, 138, 85))  # 木箱
    d = ImageDraw.Draw(img)
    for y in range(0, SIZE, 64):   # 木板缝
        d.line([(0, y), (SIZE, y)], fill=(120, 88, 48), width=4)
    for x in range(0, SIZE, 128):  # 竖向骨架
        d.line([(x, 0), (x, SIZE)], fill=(140, 104, 58), width=6)
    # 四角钉
    for x in (16, SIZE - 16):
        for y in (16, SIZE - 16):
            d.ellipse([x - 5, y - 5, x + 5, y + 5], fill=(70, 56, 36))
    save(add_noise(img, 8), "crate.png")


def hazard_stripes():
    img = Image.new("RGB", (SIZE, SIZE), (34, 34, 36))
    d = ImageDraw.Draw(img)
    stripe_w = 40
    for x in range(-SIZE, SIZE * 2, stripe_w * 2):
        d.polygon([(x, 0), (x + stripe_w, 0), (x + stripe_w - SIZE, SIZE), (x - SIZE, SIZE)],
                  fill=(232, 180, 0))
    save(img, "hazard.png")


if __name__ == "__main__":
    concrete_floor()
    wall()
    shelf()
    pillar()
    machine()
    crate()
    hazard_stripes()
    print("done ->", os.path.abspath(OUT))
