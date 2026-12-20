#!/usr/bin/env python3
"""Draw the "Mods" and "Language" labels onto the LiveArea background.

Tapping Revan (template.xml frame1) opens the mod menu and tapping Bastila
(frame2) the language picker. These labels sit either side of the holocron,
each with a small arrow pointing at its character, so the screen says which is
which. The lettering is the game's own: every letter is cut out of the
main-menu button art (override/ios_mm_*_en.tga in the patch OBB) as a mask, and
drawn in the yellow those buttons use when selected.

Usage: livearea_labels.py <patch.obb> <bg in.png> <bg out.png>
"""
import io
import sys
import zipfile

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

# letter -> (button, first column, width) in the 756x106 English button art
GLYPHS = {
    'M': ('mor', 178, 49), 'o': ('loa', 247, 33), 'd': ('loa', 325, 33),
    's': ('mor', 551, 29), 'L': ('loa', 204, 37), 'a': ('loa', 284, 35),
    'n': ('con', 328, 32), 'g': ('gp', 337, 32), 'u': ('con', 457, 30),
    'e': ('new', 273, 28),
}
YELLOW = (233, 210, 31)           # the text of a selected main-menu button (opt2)
TEXT_H = 14                       # capital height, pixels on the 840x500 LiveArea
# word, arrow side, the point the label hugs (x of its inner edge, centre y):
# against the holocron, clear of both characters
LABELS = (("Mods", "left", 352, 408), ("Language", "right", 488, 408))


def button(z, name):
    raw = z.read(f"override/ios_mm_{name}_en.tga")
    return np.asarray(Image.open(io.BytesIO(raw)).convert("RGBA")).astype(float)


def text_mask(a):
    """How much of each pixel is lettering rather than pill (0..1)."""
    rgb, al = a[..., :3], a[..., 3]
    h = al.shape[0]
    bg = np.median(rgb[h // 2 - 6:h // 2 + 6, 40:80].reshape(-1, 3), axis=0)
    m = np.clip((np.sqrt(((rgb - bg) ** 2).sum(-1)) - 18) / 60, 0, 1) * (al > 200)
    m[:, :30] = 0; m[:, -30:] = 0; m[:8, :] = 0; m[-8:, :] = 0   # the pill's rim
    return m


def word_mask(z, word, gap=4):
    masks, cols = {}, []
    for c in word:
        b, x0, w = GLYPHS[c]
        if b not in masks:
            masks[b] = text_mask(button(z, b))
        cols.append(masks[b][:, x0 - 2:x0 + w + 2])
    out = np.zeros((cols[0].shape[0], sum(c.shape[1] for c in cols) + gap * (len(cols) - 1)))
    x = 0
    for c in cols:
        out[:, x:x + c.shape[1]] = c
        x += c.shape[1] + gap
    rows = np.where(out.max(1) > 0.25)[0]
    out = out[rows[0]:rows[-1] + 1]                       # capital height
    im = Image.fromarray((out * 255).astype(np.uint8), "L")
    return im.resize((round(im.width * TEXT_H / im.height), TEXT_H), Image.LANCZOS)


def arrow(h, side):
    """A small solid triangle, drawn large and scaled down for clean edges."""
    s = 8
    w = round(h * 0.6)
    im = Image.new("L", (w * s, h * s), 0)
    d = ImageDraw.Draw(im)
    if side == "left":
        d.polygon([(w * s, 0), (0, h * s / 2), (w * s, h * s)], fill=255)
    else:
        d.polygon([(0, 0), (w * s, h * s / 2), (0, h * s)], fill=255)
    return im.resize((w, h), Image.LANCZOS)


def label(z, word, side):
    text = word_mask(z, word)
    ar = arrow(round(TEXT_H * 0.8), side)
    gap = 5
    W, H = text.width + gap + ar.width, TEXT_H
    m = Image.new("L", (W, H), 0)
    ay = (H - ar.height) // 2
    if side == "left":
        m.paste(ar, (0, ay)); m.paste(text, (ar.width + gap, 0))
    else:
        m.paste(text, (0, 0)); m.paste(ar, (text.width + gap, ay))
    return m


def main():
    obb, src, dst = sys.argv[1:4]
    z = zipfile.ZipFile(obb)
    bg = Image.open(src).convert("RGBA")
    for word, side, edge, cy in LABELS:
        m = label(z, word, side)
        x = edge - m.width if side == "left" else edge
        y = cy - m.height // 2
        pad = 3                                            # soft shadow for the starfield
        sh = Image.new("L", (m.width + 2 * pad, m.height + 2 * pad), 0)
        sh.paste(m, (pad, pad))
        sh = sh.filter(ImageFilter.GaussianBlur(1.5)).point(lambda v: min(255, v * 2))
        bg.alpha_composite(Image.merge("RGBA", (*[Image.new("L", sh.size, 0)] * 3, sh)),
                           (x - pad + 1, y - pad + 1))
        ink = Image.new("RGBA", m.size, YELLOW + (255,))
        ink.putalpha(m)
        bg.alpha_composite(ink, (x, y))
    bg.convert("RGB").save(dst)


if __name__ == "__main__":
    main()
