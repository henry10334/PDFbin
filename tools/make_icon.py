#!/usr/bin/env python3
"""Regenerate the PDFbin icon from the source logo.

Removes the light background (and the drop shadow) by isolating the saturated red tile,
pads the cut-out to a square, then emits:
  assets/pdfbin-logo.png   full-resolution RGBA cut-out (square canvas, transparent)
  assets/pdfbin-256.png    256px preview
  assets/pdfbin.ico        multi-size Windows icon (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)

Usage: python tools/make_icon.py [source.webp] [assets_dir]
Requires: Pillow (pip install pillow)
"""
import sys
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter

root = Path(__file__).resolve().parent.parent
src = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "assets/source/pdfbin-logo-source.webp"
out = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "assets"
out.mkdir(parents=True, exist_ok=True)

im = Image.open(src).convert("RGB")
r, g, b = im.split()
# The tile is strongly saturated red; the background, shadow and page are not.
red = ImageChops.multiply(ImageChops.multiply(
    r.point(lambda v: 255 if v >= 140 else 0),
    g.point(lambda v: 255 if v <= 130 else 0)),
    b.point(lambda v: 255 if v <= 130 else 0))
# Close small gaps (anti-aliased edges, glossy highlight), then fill interior holes
# (the white page and the "bin" lettering) by flood-filling the outside from a corner.
red = red.filter(ImageFilter.MaxFilter(7))
inv = ImageChops.invert(red)
ImageDraw.floodfill(inv, (0, 0), 128)
holes = inv.point(lambda v: 255 if v == 255 else 0)
mask = ImageChops.lighter(red, holes)
# Erode back to the true edge and a little further so no background-coloured halo survives,
# then feather the alpha for clean downscaling.
mask = mask.filter(ImageFilter.MinFilter(7)).filter(ImageFilter.MinFilter(5))
mask = mask.filter(ImageFilter.GaussianBlur(1.5))
bbox = mask.point(lambda v: 255 if v > 0 else 0).getbbox()

rgba = im.convert("RGBA")
rgba.putalpha(mask)
cut = rgba.crop(bbox)
# Icons must be square at every size: centre the tile on a transparent square canvas.
side = max(cut.size)
square = Image.new("RGBA", (side, side), (0, 0, 0, 0))
square.paste(cut, ((side - cut.width) // 2, (side - cut.height) // 2))

square.save(out / "pdfbin-logo.png")
square.resize((256, 256), Image.LANCZOS).save(out / "pdfbin-256.png")
square.save(out / "pdfbin.ico", sizes=[(16, 16), (20, 20), (24, 24), (32, 32), (40, 40),
                                       (48, 48), (64, 64), (96, 96), (128, 128), (256, 256)])
print(f"tile bbox {bbox} -> cut {cut.size} -> square {square.size}; "
      f"wrote pdfbin-logo.png, pdfbin-256.png, pdfbin.ico")
