"""Make the text fonts for the T-Display keychain firmware.

Writes firmware/tdisplay_face/src/fonts_data.cpp (the pixels) from:
  - Inter (OFL 1.1, rsms.me/inter): three smooth fonts for the normal screens
  - CP437 8 x 8 (luma.core, MIT): the blocky font for the BUDDY-OS low-power screen
  - a few small icons drawn here (Bluetooth, play, pause)

Run it again only if you change a size or the character list:
    python tools/gen_fonts.py [path/to/Inter folder]

How the smooth fonts are stored
-------------------------------
Each character is a small grayscale picture ("alpha mask"): 0 = no ink, 15 = full
ink, 16 levels so edges can be half-covered (anti-aliasing). Two pixels share one
byte (4 bits each), left pixel in the high half. The firmware blends the text color
onto whatever is already in the frame using that value.
"""

import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "firmware", "tdisplay_face", "src", "fonts_data.cpp")
INTER_DIR = sys.argv[1] if len(sys.argv) > 1 else "/usr/share/fonts/opentype/inter"
OFL_DIR = "/usr/share/fonts/truetype/google-fonts/ofl"
GYRE_DIR = "/usr/share/texmf/fonts/opentype/public/tex-gyre"

# Characters for the small and medium fonts: printable ASCII, Latin-1 letters and
# signs (é, ñ, ü, °, ·, ...), and the punctuation iPhone apps use in song titles.
TEXT_CHARS = [chr(c) for c in range(0x20, 0x7F)] + [chr(c) for c in range(0xA0, 0x100)]
TEXT_CHARS += list("‘’“”–—…•")   # ' ' " " – — … •
# The big font is only for the clock and the temperature.
BIG_CHARS = list("0123456789:-°")

# Labels on the retro themes: capitals, digits and punctuation are enough.
LABEL_CHARS = [chr(c) for c in range(0x20, 0x7F)] + list("\u00B0\u00B7")
DIGITS = list("0123456789:-")

# (C name, font file, pixel size, characters, glow)
# glow > 0 also makes NAME_GLOW: the same characters blurred by that many pixels,
# drawn underneath in a dimmer color so the text seems to light up the glass.
FONTS = [
    ("FONT_SMALL", f"{INTER_DIR}/Inter-Medium.otf", 15, TEXT_CHARS, 0),
    ("FONT_MEDIUM", f"{INTER_DIR}/Inter-SemiBold.otf", 22, TEXT_CHARS, 0),
    ("FONT_BIG", f"{INTER_DIR}/InterDisplay-Medium.otf", 64, BIG_CHARS, 0),
    # Retro themes (from "Desk Buddy retro display themes.pdf")
    ("FONT_MONO_DIGITS", f"{OFL_DIR}/anonymouspro/AnonymousPro-Bold.ttf", 50, DIGITS, 4),        # VFD clock
    ("FONT_MONO_ITALIC", f"{OFL_DIR}/anonymouspro/AnonymousPro-BoldItalic.ttf", 52, DIGITS, 0),  # LCD watch
    ("FONT_MONO_LABEL", f"{OFL_DIR}/anonymouspro/AnonymousPro-Bold.ttf", 14, LABEL_CHARS, 2),    # VFD + LCD labels
    ("FONT_NARROW", f"{GYRE_DIR}/texgyreheroscn-bold.otf", 16, LABEL_CHARS, 0),                  # flip clock
    ("FONT_NIXIE", f"{OFL_DIR}/firasans/FiraSans-ExtraLight.ttf", 72, list("0123456789"), 5),   # nixie tubes
]

# Icons live in the "private use" range of Unicode, so they can be drawn with the
# same text code: gfx::drawText(FONT_ICONS, x, y, "", color).
ICON_BLUETOOTH, ICON_PLAY, ICON_PAUSE = 0xE000, 0xE001, 0xE002
ICON_SIZE = 14          # pixels tall
SUPER = 8               # draw 8x bigger, then shrink: smooth edges


def to_alpha4(img):
    """8-bit grayscale image -> list of rows of 0..15."""
    w, h = img.size
    px = img.load()
    return [[(px[x, y] * 15 + 127) // 255 for x in range(w)] for y in range(h)]


def pack(rows, w):
    """Rows of 0..15 -> bytes, two pixels per byte, left pixel in the high 4 bits."""
    out = bytearray()
    for row in rows:
        for x in range(0, w, 2):
            hi = row[x]
            lo = row[x + 1] if x + 1 < w else 0
            out.append((hi << 4) | lo)
    return out


def trim(rows):
    """Cut empty columns/rows off the edges. Returns (rows, left, top)."""
    h = len(rows)
    w = len(rows[0]) if h else 0
    cols = [x for x in range(w) if any(rows[y][x] for y in range(h))]
    rws = [y for y in range(h) if any(rows[y])]
    if not cols or not rws:
        return [], 0, 0
    x0, x1, y0, y1 = cols[0], cols[-1], rws[0], rws[-1]
    return [r[x0:x1 + 1] for r in rows[y0:y1 + 1]], x0, y0


def render_font(path, size, chars, blur=0):
    """Returns (glyphs, bitmap, ascent, line_height). Each glyph is
    (codepoint, w, h, dx, dy, advance, offset): dx, dy = where the picture's
    top-left corner sits relative to the pen position on the baseline.
    blur > 0 makes the glow version: blurred, then brightened so the halo shows."""
    font = ImageFont.truetype(path, size)
    ascent, descent = font.getmetrics()
    glyphs, bitmap = [], bytearray()
    for ch in sorted(set(chars), key=ord):
        advance = int(round(font.getlength(ch)))
        canvas = Image.new("L", (size * 3, size * 2), 0)
        pen_x, base_y = size, int(size * 1.4)
        ImageDraw.Draw(canvas).text((pen_x, base_y), ch, fill=255, font=font, anchor="ls")
        if blur:
            canvas = canvas.filter(ImageFilter.GaussianBlur(blur)).point(lambda v: min(255, v * 2))
        rows, left, top = trim(to_alpha4(canvas))
        if not rows:   # a space: no pixels, just an advance
            glyphs.append((ord(ch), 0, 0, 0, 0, advance, len(bitmap)))
            continue
        w, h = len(rows[0]), len(rows)
        glyphs.append((ord(ch), w, h, left - pen_x, top - base_y, advance, len(bitmap)))
        bitmap += pack(rows, w)
    return glyphs, bitmap, ascent, ascent + descent


def render_icons():
    s = ICON_SIZE * SUPER
    icons = {}

    # Bluetooth rune: a vertical line with two arrow heads on the right.
    img = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(img)
    lw = int(1.6 * SUPER)
    cx, top, bot = s * 0.48, s * 0.06, s * 0.94
    left, right = s * 0.22, s * 0.76
    d.line([(cx, top), (cx, bot)], fill=255, width=lw)
    d.line([(left, s * 0.30), (right, s * 0.70), (cx, bot)], fill=255, width=lw, joint="curve")
    d.line([(left, s * 0.70), (right, s * 0.30), (cx, top)], fill=255, width=lw, joint="curve")
    icons[ICON_BLUETOOTH] = img

    img = Image.new("L", (s, s), 0)
    ImageDraw.Draw(img).polygon([(s * 0.18, s * 0.08), (s * 0.18, s * 0.92), (s * 0.90, s * 0.5)], fill=255)
    icons[ICON_PLAY] = img

    img = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(img)
    d.rounded_rectangle([s * 0.16, s * 0.08, s * 0.40, s * 0.92], radius=s * 0.05, fill=255)
    d.rounded_rectangle([s * 0.60, s * 0.08, s * 0.84, s * 0.92], radius=s * 0.05, fill=255)
    icons[ICON_PAUSE] = img

    glyphs, bitmap = [], bytearray()
    for code in sorted(icons):
        small = icons[code].resize((ICON_SIZE, ICON_SIZE), Image.LANCZOS)
        rows, left, top = trim(to_alpha4(small))
        w, h = len(rows[0]), len(rows)
        glyphs.append((code, w, h, left, top - ICON_SIZE, left + w + 2, len(bitmap)))
        bitmap += pack(rows, w)
    return glyphs, bitmap, ICON_SIZE, ICON_SIZE + 2


def c_font(name, glyphs, bitmap, ascent, line_h, note):
    lines = [f"// {name}: {note}, {len(glyphs)} characters, {len(bitmap)} bytes of pixels"]
    lines.append(f"static const uint8_t {name}_BITS[] = {{")
    for i in range(0, len(bitmap), 24):
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in bitmap[i:i + 24]) + ",")
    lines.append("};")
    lines.append(f"static const gfx::Glyph {name}_GLYPHS[] = {{")
    lines.append("  // code, w, h, dx, dy, advance, offset")
    for g in glyphs:
        code = g[0]
        label = chr(code) if 0x20 < code < 0x7F and chr(code) not in "\\" else f"U+{code:04X}"
        lines.append(f"  {{0x{code:04X}, {g[1]}, {g[2]}, {g[3]}, {g[4]}, {g[5]}, {g[6]}}},  // {label}")
    lines.append("};")
    lines.append(f"const gfx::Font {name} = {{{name}_GLYPHS, {len(glyphs)}, {name}_BITS, {ascent}, {line_h}}};")
    return "\n".join(lines)


def cp437_table():
    import luma.core.legacy.font as lf
    rows = []
    for i, cols in enumerate(lf.CP437_FONT):
        cols = list(cols) + [0] * (8 - len(cols))
        label = chr(i) if 0x20 < i < 0x7F and chr(i) != "\\" else f"0x{i:02X}"
        rows.append("  {" + ", ".join(f"0x{b:02X}" for b in cols) + "},  // " + label)
    return rows


def main():
    parts = []
    for name, path, size, chars, glow in FONTS:
        file = os.path.basename(path)
        glyphs, bitmap, ascent, line_h = render_font(path, size, chars)
        parts.append(c_font(name, glyphs, bitmap, ascent, line_h, f"{file} at {size} px"))
        if glow:
            glyphs, bitmap, ascent, line_h = render_font(path, size, chars, blur=glow)
            parts.append(c_font(name + "_GLOW", glyphs, bitmap, ascent, line_h, f"{file} at {size} px, blurred {glow} px"))
    glyphs, bitmap, ascent, line_h = render_icons()
    parts.append(c_font("FONT_ICONS", glyphs, bitmap, ascent, line_h, f"icons, {ICON_SIZE} px"))

    head = """// GENERATED by tools/gen_fonts.py -- edit that script, not this file.
//
// Smooth fonts: Inter by The Inter Project Authors (https://rsms.me/inter),
// Anonymous Pro by Mark Simonson, Fira Sans by Carrois Apostrophe / Mozilla:
// all SIL Open Font License 1.1. TeX Gyre Heros Condensed by GUST e-foundry:
// GUST Font License. CP437 font: luma.core (MIT license), Copyright (c)
// 2017-2023 Richard Hull and contributors.

#include "gfx.h"
"""
    cp = ["// CP437 (the IBM PC character set), 8 x 8. 8 bytes per character, one per",
          "// column from left to right; bit 0 = top row. 0xF8 = degree sign, 0xDB = full block.",
          "const uint8_t CP437_FONT[256][8] = {"] + cp437_table() + ["};"]
    with open(OUT, "w") as f:
        f.write(head + "\n" + "\n\n".join(parts) + "\n\n" + "\n".join(cp) + "\n")
    print("wrote", OUT, os.path.getsize(OUT), "bytes")


if __name__ == "__main__":
    main()
