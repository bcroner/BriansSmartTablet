#!/usr/bin/env python3
"""Writes tablet_shell/font_data.inc: printable ASCII from a TrueType/OpenType font as an 8-bit
coverage atlas, two pixels per byte. The app scales it down. Needs Pillow; only run it to change the font.

  tools/make_font.py Inter-Medium.otf > tablet_shell/font_data.inc
"""
import sys
from PIL import Image, ImageDraw, ImageFont

SIZE = 40
font = ImageFont.truetype(sys.argv[1], SIZE)
ascent, descent = font.getmetrics()
height = ascent + descent
glyphs, data = [], []
for c in range(32, 127):
    adv = font.getlength(chr(c))
    w = int(adv + 0.999) + 4
    img = Image.new("L", (w, height), 0)
    ImageDraw.Draw(img).text((2, 0), chr(c), fill=255, font=font)
    glyphs.append((len(data) * 2, w, adv))
    px = [(v + 8) // 17 for v in img.tobytes()]
    if len(px) % 2:
        px.append(0)
    data += [px[i] | px[i + 1] << 4 for i in range(0, len(px), 2)]

print(f"// Made by tools/make_font.py from {font.getname()[0]} {font.getname()[1]} (SIL Open Font License 1.1). Do not edit.")
print(f"constexpr int kFontSize = {SIZE}, kFontHeight = {height}, kFontAscent = {ascent};")
print("struct FontGlyph { int offset; int width; float advance; };")
print("constexpr FontGlyph kFontGlyphs[95] = {")
for o, w, a in glyphs:
    print(f"    {{{o}, {w}, {a:.3f}f}},")
print("};\nconstexpr unsigned char kFontData[] = {")
for i in range(0, len(data), 32):
    print("    " + ",".join(map(str, data[i : i + 32])) + ",")
print("};")
