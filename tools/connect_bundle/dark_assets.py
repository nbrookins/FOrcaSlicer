"""Write dark-mode variants of Snapmaker flutter_web assets: dark_assets.py FLUTTER_WEB_DIR."""
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from png_pixels import read_png, write_png  # noqa: E402

root = sys.argv[1]

# Toolhead drawing: light toolhead greys -> dark-theme greys (keeps the shading order).
GRAYS = {
    '#D9D9D9': '#3E4247', '#C9C9C9': '#4A4F55', '#C0C0C0': '#555A60', '#9B9B9B': '#5F646B',
    '#989898': '#5A5F66', '#818181': '#6B7077',
}
src = os.path.join(root, 'assets/assets/svgs/device/extruderBackground.svg')
dst = os.path.join(root, 'assets/assets/svgs/device/extruderBackground_dark.svg')
svg = open(src, encoding='utf-8').read()
for light, dark in GRAYS.items():
    svg = svg.replace(light, dark).replace(light.lower(), dark)
open(dst, 'w', encoding='utf-8').write(svg)
print('wrote', dst)

# Device page placeholders (Connect 1.10.5+: idle print task, offline camera/print task, offline control
# panel) are light-grey drawings on white. White becomes the dark panel colour #24282D; each grey
# lightens by how far it was below white, so outlines stay visible. Alpha is kept. WebP sources are
# read through sips; every dark variant is written as PNG.
PANEL = (0x24, 0x28, 0x2D)
GAIN = 2.2
PLACEHOLDERS = ['printtaskDefault.png', 'controlDefault.png', 'deviceNotConnected.webp']
images = os.path.join(root, 'assets/assets/images')
for name in PLACEHOLDERS:
    src = os.path.join(images, name)
    if not os.path.exists(src):
        continue
    stem, ext = os.path.splitext(name)
    if ext == '.webp':
        with tempfile.TemporaryDirectory() as tmp:
            png = os.path.join(tmp, stem + '.png')
            subprocess.run(['sips', '-s', 'format', 'png', src, '--out', png], check=True, capture_output=True)
            w, h, bpp, rows = read_png(png)
    else:
        w, h, bpp, rows = read_png(src)
    for row in rows:
        for x in range(0, w * bpp, bpp):
            for c in range(3):
                row[x + c] = min(255, int(PANEL[c] + (255 - row[x + c]) * GAIN))
    dst = os.path.join(images, stem + '_dark.png')
    write_png(dst, w, h, bpp, rows)
    print('wrote', dst)
