#!/usr/bin/env python3
"""Draws all fifty filter responses on one page from response.cpp's CSV.

    python3 contact_sheet.py filters.csv filters-overview.png

Each panel is one filter. Colour is the Q parameter and line style is Freq, so the two controls of
the hardware's filter page can be read off one picture. Needs Pillow and nothing else.
"""
import csv
import math
import sys
from collections import OrderedDict

from PIL import Image, ImageDraw, ImageFont

COLS, ROWS = 7, 8
W, H = 430, 290                     # one panel
TOP = 130
LO_HZ, HI_HZ = 30.0, 20000.0
LO_DB, HI_DB = -48.0, 30.0
INK, SOFT, GRID = (32, 33, 36), (110, 114, 120), (228, 230, 233)
Q_COLOUR = OrderedDict([("0.00", (42, 120, 214)), ("0.50", (237, 161, 0)), ("1.00", (208, 59, 59))])
FREQS = ["0.25", "0.50", "0.75"]
FREQ_STYLE = {"0.25": (2, 6), "0.50": None, "0.75": (10, 6)}     # dots, solid, dashes


def font(size, bold=False):
    for name in ("HelveticaNeue.ttc", "Helvetica.ttc", "DejaVuSans.ttf", "Arial.ttf"):
        try:
            return ImageFont.truetype(name, size, index=1 if bold and name.endswith("ttc") else 0)
        except OSError:
            continue
    return ImageFont.load_default()


def polyline(draw, pts, colour, width, dash):
    if dash is None:
        draw.line(pts, fill=colour, width=width, joint="curve")
        return
    on, off = dash
    pos = 0.0
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        length = math.hypot(x1 - x0, y1 - y0)
        done = 0.0
        while done < length:
            phase = pos % (on + off)
            step = min(length - done, (on - phase) if phase < on else (on + off - phase))
            step = max(step, 0.25)
            if phase < on:
                a, b = done / length, min(1.0, (done + step) / length)
                draw.line([(x0 + (x1 - x0) * a, y0 + (y1 - y0) * a),
                           (x0 + (x1 - x0) * b, y0 + (y1 - y0) * b)], fill=colour, width=width)
            done += step
            pos += step


def main(src, dst):
    data, names = OrderedDict(), {}
    with open(src, newline="") as fh:
        for mid, name, cls, q, f, hz, db in csv.reader(fh):
            names[int(mid)] = (name, cls)
            data.setdefault(int(mid), OrderedDict()).setdefault((q, f), []).append((float(hz), float(db)))

    img = Image.new("RGB", (COLS * W + 40, TOP + ROWS * H + 20), "white")
    d = ImageDraw.Draw(img)
    big, mid_f, small = font(34, True), font(19, True), font(14)
    d.text((28, 20), "The 50 filters, as they measure", fill=INK, font=big)
    x = 28
    for q, colour in Q_COLOUR.items():
        d.line([(x, 92), (x + 40, 92)], fill=colour, width=5)
        label = "Q %d" % round(float(q) * 127)
        d.text((x + 48, 82), label, fill=INK, font=mid_f)
        x += 130
    x += 30
    for f in FREQS:
        polyline(d, [(x, 92), (x + 56, 92)], SOFT, 3, FREQ_STYLE[f])
        d.text((x + 64, 82), "Freq %d" % round(float(f) * 255), fill=INK, font=mid_f)
        x += 170
    d.text((x + 20, 84), "Left to right 30 Hz to 20 kHz. Bottom to top -48 to +30 dB; "
                         "the darker line is 0 dB.", fill=SOFT, font=mid_f)

    for n, (mid, curves) in enumerate(data.items()):
        ox, oy = 20 + (n % COLS) * W, TOP + (n // COLS) * H
        px0, py0, px1, py1 = ox + 34, oy + 30, ox + W - 14, oy + H - 26

        def xy(hz, db):
            db = min(HI_DB, max(LO_DB, db))
            return (px0 + (px1 - px0) * math.log(hz / LO_HZ) / math.log(HI_HZ / LO_HZ),
                    py1 - (py1 - py0) * (db - LO_DB) / (HI_DB - LO_DB))

        for hz, label in ((100, "100"), (1000, "1k"), (10000, "10k")):
            gx = xy(hz, 0)[0]
            d.line([(gx, py0), (gx, py1)], fill=GRID)
            d.text((gx - 10, py1 + 4), label, fill=SOFT, font=small)
        for db in (-40, -20, 0, 20):
            gy = xy(1000, db)[1]
            d.line([(px0, gy), (px1, gy)], fill=(160, 164, 170) if db == 0 else GRID)
            d.text((ox + 4, gy - 8), "%+d" % db if db else "0", fill=SOFT, font=small)
        for (q, f), pts in curves.items():
            polyline(d, [xy(*p) for p in pts], Q_COLOUR[q], 2, FREQ_STYLE[f])
        name, cls = names[mid]
        d.text((px0, oy + 4), "%d  %s" % (mid, name), fill=INK, font=mid_f)
        d.text((px1 - 34, oy + 8), cls, fill=SOFT, font=small)
    img.save(dst)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
