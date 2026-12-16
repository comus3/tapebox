#!/usr/bin/env python3
"""make_icon.py OUTDIR: draws Tapebox's icon (a cassette with a record dot on its corner) at 128, 64, 48, 32, 16 px
as OUTDIR/icon_128.png, icon_64.png... Its output is committed as gui/icons/icon_*.png;
a package or a desktop session installs them as the icon."""
import sys

from PIL import Image, ImageDraw

out = sys.argv[1]
K = 8
W = 48 * K
im = Image.new("RGBA", (W, W), (0, 0, 0, 0))
d = ImageDraw.Draw(im)

FACE, LIGHT, DARK, EDGE = (200, 197, 190, 255), (255, 255, 255, 255), (90, 88, 84, 255), (40, 40, 44, 255)


def r(x0, y0, x1, y1, fill):
    d.rectangle([x0 * K, y0 * K, x1 * K - 1, y1 * K - 1], fill=fill)


def disc(cx, cy, rad, fill, outline=None, w=0.0):
    d.ellipse([(cx - rad) * K, (cy - rad) * K, (cx + rad) * K, (cy + rad) * K], fill=fill, outline=outline,
              width=int(w * K))


# the shell: a bevelled grey box with a dark edge
r(2, 9, 46, 41, EDGE)
r(3, 10, 45, 40, FACE)
r(3, 10, 45, 11, LIGHT)
r(3, 10, 4, 40, LIGHT)
r(3, 39, 45, 40, DARK)
r(44, 10, 45, 40, DARK)
# the label: cream paper, a red band and an orange line across its top, two ruled lines to write on
r(6, 13, 42, 31, (252, 250, 242, 255))
r(6, 13, 42, 17, (205, 40, 30, 255))
r(6, 17, 42, 18, (240, 150, 30, 255))
r(6, 30, 42, 31, (190, 186, 176, 255))
# the window with the two reels: the left one carries the tape
d.rounded_rectangle([11 * K, 20 * K, 37 * K - 1, 29 * K - 1], radius=2 * K, fill=(26, 28, 36, 255))
disc(17.5, 24.5, 4.0, (96, 60, 34, 255))
for cx in (17.5, 30.5):
    disc(cx, 24.5, 2.6, (245, 244, 240, 255))
    disc(cx, 24.5, 1.0, (26, 28, 36, 255))
# the opening for the heads: a darker trapezium with two holes
d.polygon([(11 * K, 40 * K - 1), (14 * K, 33 * K), (34 * K, 33 * K), (37 * K, 40 * K - 1)], fill=(160, 157, 150, 255))
d.line([(14 * K, 33 * K), (34 * K, 33 * K)], fill=DARK, width=K // 2)
d.line([(11 * K, 40 * K - 1), (14 * K, 33 * K)], fill=DARK, width=K // 2)
d.line([(34 * K, 33 * K), (37 * K, 40 * K - 1)], fill=LIGHT, width=K // 2)
for cx in (18.5, 29.5):
    disc(cx, 36.6, 1.2, EDGE)
# the record dot, with a highlight, over the top right corner
disc(38.5, 11.5, 7.0, (205, 20, 20, 255), outline=(110, 0, 0, 255), w=0.6)
disc(36.3, 9.3, 1.9, (255, 150, 150, 255))

for size in (128, 64):
    im.resize((size, size), Image.LANCZOS).save(f"{out}/icon_{size}.png")
big = im.resize((48, 48), Image.LANCZOS)
for size in (48, 32, 16):
    big.resize((size, size), Image.LANCZOS).save(f"{out}/icon_{size}.png")
