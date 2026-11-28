#!/usr/bin/env python3
"""Turn the e-paper test snapshots (1-bit PBM, 250x122) into README pictures
that look like the panel: dark-grey ink on warm paper, scaled up 3x, with a
thin bezel. Usage: pbm_to_png.py screen_*.pbm --out docs/images"""
import argparse, os
from PIL import Image, ImageDraw

ap = argparse.ArgumentParser()
ap.add_argument('files', nargs='+')
ap.add_argument('--out', required=True)
ap.add_argument('--scale', type=int, default=3)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
PAPER, INK, BEZEL = (232, 230, 222), (38, 40, 44), (30, 32, 36)
for f in a.files:
    with open(f) as fh:
        tok = fh.read().split()
    assert tok[0] == 'P1'
    w, h = int(tok[1]), int(tok[2])
    bits = tok[3:3 + w * h]
    img = Image.new('RGB', (w, h), PAPER)
    px = img.load()
    for i, b in enumerate(bits):
        if b == '1':
            px[i % w, i // w] = INK
    img = img.resize((w * a.scale, h * a.scale), Image.NEAREST)
    pad = 6 * a.scale // 3
    framed = Image.new('RGB', (img.width + 2 * pad, img.height + 2 * pad), BEZEL)
    framed.paste(img, (pad, pad))
    name = os.path.splitext(os.path.basename(f))[0] + '.png'
    framed.save(os.path.join(a.out, name), optimize=True)
    print('wrote', os.path.join(a.out, name))
