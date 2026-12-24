#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Cut the gauge's cover pictures ahead of time, on this computer, for the car.

[2026-12-23] Run 074: the first time the car showed a cover, its Opera took 1814 ms to turn the
picture's white paper into transparency (analog.html coverPixels: a loop over all 384 000 pixels),
then drew the whole gauge again. The overlay closes the gauge when the page's heartbeat is over
2.5 s old, so the gauge closed as soon as it had opened. This does the same work here, once, and
writes covers.local.js with ready 800x480 PNG layers (alpha already in them). analog.html uses a
PNG cover as it is and keeps the old in-page cut for JPEG covers (desktop preview of an old file).

    python3 precut_covers.py [design folder]      # reads cover-fc.jpg / cover-fd.jpg, needs Pillow

The pictures are other people's artwork: covers.local.js stays on this computer (git ignores it).
"""
import base64, io, json, os, sys
from PIL import Image

W, H = 800, 480
SRC = (0, 170, 880, 170 + 528)          # ctx.drawImage(img, 0, 170, 880, 528, dx, 73, W, H)
DX = {'fc': 32, 'fd': 0}
DY = 73


def precut(path, key):
    img = Image.open(path).convert('RGB').crop(SRC).resize((W, H), Image.BILINEAR)
    layer = Image.new('RGBA', (W, H), (0, 0, 0, 0))
    layer.paste(img, (DX[key], DY))       # clipped at the canvas edge, as the canvas does
    px = layer.load()
    for y in range(H):
        for x in range(W):
            r, g, b, a = px[x, y]
            ink = 255 - min(r, g, b)
            fade = min(1.0, (y - 73) / 34.0, (x - 32) / 48.0 if key == 'fc' else 1.0)
            # Same as the page: alpha = max(0, ink - 15) * max(0, fade), truncated as a Uint8ClampedArray rounds
            alpha = max(0, ink - 15) * max(0.0, fade)
            px[x, y] = (r, g, b, int(round(min(255, alpha))))
    # A 256-colour palette PNG (alpha in the palette): about 70-90 KB instead of 450-510 KB as RGBA,
    # smaller than the JPEG. Alpha off by about 1/255 on average, nothing at the page's 31-36 % opacity.
    layer = layer.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    buf = io.BytesIO()
    layer.save(buf, 'PNG', optimize=True)
    return 'data:image/png;base64,' + base64.b64encode(buf.getvalue()).decode('ascii')


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '../design')
    covers = {}
    for key in ('fc', 'fd'):
        p = os.path.join(folder, 'cover-%s.jpg' % key)
        if os.path.exists(p):
            covers[key] = precut(p, key)
            print('%s: %d KB as PNG' % (key, len(covers[key]) * 3 // 4 // 1024))
    if not covers:
        sys.exit('no cover-fc.jpg / cover-fd.jpg in ' + folder)
    with open(os.path.join(folder, 'covers.local.js'), 'w') as f:
        f.write('window.gaugeCovers=' + json.dumps(covers, separators=(',', ':')) + ';')
    print('wrote covers.local.js (precut)')


if __name__ == '__main__':
    main()
