#!/usr/bin/env python3
"""Turn the color LCD test snapshots (PPM, 320x172 or 172x320) into README
pictures that look like the panel: rounded corners in a black bezel, scaled up
2x. Usage: ppm_to_png.py lcd_readme_*.ppm --out docs/images
lcd_readme_main_landscape.ppm -> lcd_main.png, ..._portrait.ppm -> lcd_main_portrait.png"""
import argparse, os
from PIL import Image, ImageChops, ImageDraw

ap = argparse.ArgumentParser()
ap.add_argument('files', nargs='+')
ap.add_argument('--out', required=True)
ap.add_argument('--scale', type=int, default=2)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
RADIUS, PAD, BEZEL, SCREEN = 25, 7, (52, 56, 62), (4, 5, 7)      # pixels of the panel


def rounded(size, box, radius):
    """Smooth-edged mask of a rounded rectangle."""
    m = Image.new('L', (size[0] * 4, size[1] * 4), 0)
    ImageDraw.Draw(m).rounded_rectangle([v * 4 for v in box[:2]] + [v * 4 - 1 for v in box[2:]], radius * 4, fill=255)
    return m.resize(size, Image.LANCZOS)


for f in a.files:
    img = Image.open(f).convert('RGB')
    s = a.scale
    img = img.resize((img.width * s, img.height * s), Image.NEAREST)
    img = ImageChops.lighter(img, Image.new('RGB', img.size, SCREEN))
    pad = PAD * s
    size = (img.width + 2 * pad, img.height + 2 * pad)
    out = Image.new('RGBA', size, (0, 0, 0, 0))
    out.paste(Image.new('RGBA', size, BEZEL + (255,)), (0, 0), rounded(size, (0, 0) + size, (RADIUS + PAD) * s))
    layer = Image.new('RGBA', size, (0, 0, 0, 0))
    layer.paste(img, (pad, pad))
    out.paste(layer, (0, 0), rounded(size, (pad, pad, pad + img.width, pad + img.height), RADIUS * s))
    name = os.path.splitext(os.path.basename(f))[0].replace('readme_', '').replace('_landscape', '') + '.png'
    out.save(os.path.join(a.out, name), optimize=True)
    print('wrote', os.path.join(a.out, name))
