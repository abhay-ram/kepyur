#!/usr/bin/env python3
"""kepyur.ico: the Windows shortcut's and the launcher window's icon, from the app's own icon art.

The Android adaptive icon is a full-bleed noise texture with a green drone glyph (mipmap-*/ic_launcher_foreground
.png) over #17191C (values/ic_launcher_background.xml). This rounds its corners as the launchers do and writes one
frame per size, cropping tighter for the small ones so the glyph still reads at 16 px.

  python scripts/make-icon.py            (needs Pillow; writes kepyur.ico next to kepyur_gui.pyw)
"""
import os

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "android", "app", "src", "main", "res", "mipmap-xxxhdpi", "ic_launcher_foreground.png")
OUT = os.path.join(ROOT, "kepyur.ico")
BG = "#17191C"  # values/ic_launcher_background.xml
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)


def crop_fraction(size):
    """How much of the art to keep: the whole square when there is room, the middle for a 16 px frame."""
    if size >= 96:
        return 1.0
    if size >= 48:
        return 0.88
    return 0.70


def frame(src, size):
    """One size, drawn 4x larger and scaled down so the rounded corners stay smooth."""
    big = size * 4
    side = round(src.width * crop_fraction(size))
    left = (src.width - side) // 2
    art = src.crop((left, left, left + side, left + side)).convert("RGB").resize((big, big), Image.LANCZOS)
    flat = Image.new("RGB", (big, big), BG)
    flat.paste(art, (0, 0))  # the art is opaque; the background colour shows only if something is not
    mask = Image.new("L", (big, big), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, big - 1, big - 1), radius=round(big * 0.22), fill=255)
    out = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    out.paste(flat, (0, 0), mask)
    return out.resize((size, size), Image.LANCZOS)


def main():
    src = Image.open(SRC).convert("RGB")
    frames = {s: frame(src, s) for s in SIZES}
    big = max(SIZES)
    frames[big].save(OUT, format="ICO", sizes=[(s, s) for s in SIZES],
                     append_images=[frames[s] for s in SIZES if s != big])
    print(f"{OUT}: {os.path.getsize(OUT) / 1024:.1f} KB, sizes {', '.join(map(str, SIZES))}")


if __name__ == "__main__":
    main()
