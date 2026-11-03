#!/usr/bin/env python3
"""Draws Ambience's store icon: store/icon.png, 512 x 512 with alpha (the store shows it in a circle).

Three drops falling onto three soft waves, on the paper-coloured disc. Colours only from the round-screen palette
(yk_round.h) and mixes of them, the same way as usb-disk's tools/make_icon.py. Needs Pillow.
Run from the app's root:  python3 tools/make_icon.py
"""
import math
import os
from PIL import Image, ImageDraw

SIZE, SS = 512, 4
PAPER = (0x17, 0x1C, 0x19, 255)
PANEL = (0x30, 0x37, 0x2F, 255)
CORAL = (0xDF, 0x79, 0x5D, 255)
CREAM = (0xF3, 0xE6, 0xC8, 255)
SAGE = (0x8F, 0xB0, 0x96, 255)
INK2 = (0xA5, 0xAA, 0x9E, 255)

S = SIZE * SS
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
d.ellipse((0, 0, S - 1, S - 1), fill=PAPER)
r = S * 0.40
d.ellipse((S / 2 - r, S / 2 - r, S / 2 + r, S / 2 + r), fill=PANEL)


def drop(cx, cy, h, color):
    """A drop of height h whose round end is at the bottom, centred on cx."""
    rad = h * 0.30
    by = cy + h / 2 - rad
    d.ellipse((cx - rad, by - rad, cx + rad, by + rad), fill=color)
    ty = cy - h / 2
    a = math.asin(rad / (by - ty))
    pts = [(cx, ty)]
    for t in range(0, 181):
        ang = math.pi + a - (math.pi + 2 * a) * t / 180  # around the lower circle
        pts.append((cx + rad * math.cos(ang), by - rad * math.sin(ang)))
    d.polygon(pts, fill=color)


def wave(cy, amp, width, color, phase=0.0):
    x0, x1 = S / 2 - width / 2, S / 2 + width / 2
    pts = [(x, cy + amp * math.sin(phase + (x - x0) / width * 2 * math.pi * 1.5)) for x in
           [x0 + (x1 - x0) * i / 1600 for i in range(1601)]]
    w = S * 0.015  # a round pen: a disc at every step along the curve
    for x, y in pts:
        d.ellipse((x - w, y - w, x + w, y + w), fill=color)


h = S * 0.17
drop(S * 0.38, S * 0.33, h * 0.85, CREAM)
drop(S * 0.50, S * 0.28, h, CORAL)
drop(S * 0.62, S * 0.35, h * 0.75, CREAM)
wave(S * 0.58, S * 0.022, S * 0.50, SAGE)
wave(S * 0.67, S * 0.022, S * 0.42, SAGE, 0.6)
wave(S * 0.76, S * 0.018, S * 0.30, INK2, 1.2)

out = img.resize((SIZE, SIZE), Image.LANCZOS)
os.makedirs("store", exist_ok=True)
out.save("store/icon.png")
print("store/icon.png", out.size)
