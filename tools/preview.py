"""
preview.py -- desktop simulator: see the faces before the hardware arrives.

Usage (from the repo root):
    python tools/preview.py            # writes everything into out/

Outputs
  out/keychain_yellow_blue.png  every mood + info state on a two-tone 128x64 OLED
  out/keychain_white.png        the same on the all-white version of the panel
  out/desk_color.png            the same data on the Desk Buddy's 320x170 color screen
  out/keychain_demo.gif         the Player running reactions, blinks and gaze at 30 fps
"""

from __future__ import annotations

import os
import sys

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from buddy_face.expressions import MOODS, STATES            # noqa: E402
from buddy_face.face import (DESK, KEYCHAIN, MonoCanvas, Player, RgbCanvas,  # noqa: E402
                             draw_pose)

OUT = os.path.join(os.path.dirname(__file__), "..", "out")
FONT = "/usr/share/fonts/opentype/inter/Inter-SemiBold.otf"
MONO_FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

PANELS = {
    # (top 16 rows color, rest color). Two-tone panels have a fixed yellow strip.
    "yellow_blue": ((255, 214, 64), (72, 196, 255)),
    "white": ((236, 242, 250), (236, 242, 250)),
}


def oled_image(canvas: MonoCanvas, panel: str, px: int = 4, gap: int = 1) -> Image.Image:
    """Turn a 1-bit framebuffer into a picture of the real panel.

    Args:
      canvas : MonoCanvas holding the frame.
      panel  : key of PANELS ("yellow_blue" or "white").
      px     : size of one OLED pixel in the picture.
      gap    : dark gap between pixels (the visible pixel grid).
    Returns: a PIL RGB image. Two-tone panels also get the thin dark band
             between row 15 and row 16 that the real glass has.
    """
    top, rest = PANELS[panel]
    split_gap = px if panel == "yellow_blue" else 0
    w, h = canvas.width * px, canvas.height * px + split_gap
    img = Image.new("RGB", (w, h), (8, 9, 12))
    d = ImageDraw.Draw(img)
    off = (20, 21, 26)
    for y in range(canvas.height):
        oy = y * px + (split_gap if y >= 16 else 0)
        for x in range(canvas.width):
            c = (top if y < 16 else rest) if canvas.get(x, y) else off
            d.rectangle([x * px, oy, x * px + px - 1 - gap, oy + px - 1 - gap], fill=c)
    return img


def sheet(items: list, cols: int, title: str, subtitle: str) -> Image.Image:
    """Lay out (label, image) pairs on a cream page with a title, like the design sheets."""
    f_title = ImageFont.truetype(FONT, 44)
    f_sub = ImageFont.truetype(FONT.replace("SemiBold", "Regular"), 20)
    f_label = ImageFont.truetype(MONO_FONT, 18)
    cw, ch = items[0][1].size
    pad, gapx, gapy, head = 56, 36, 58, 150
    rows = (len(items) + cols - 1) // cols
    W = pad * 2 + cols * cw + (cols - 1) * gapx
    H = head + pad + rows * (ch + gapy)
    page = Image.new("RGB", (W, H), (243, 239, 233))
    d = ImageDraw.Draw(page)
    d.text((pad, 40), title, font=f_title, fill=(28, 25, 22))
    d.text((pad, 100), subtitle, font=f_sub, fill=(74, 68, 61))
    for i, (label, img) in enumerate(items):
        x = pad + (i % cols) * (cw + gapx)
        y = head + (i // cols) * (ch + gapy)
        d.rounded_rectangle([x - 10, y - 10, x + cw + 9, y + ch + 9], radius=14, fill=(216, 208, 197))
        page.paste(img, (x, y))
        d.text((x, y + ch + 16), label, font=f_label, fill=(28, 25, 22))
    return page


def all_named() -> list:
    """(name, Pose) for every mood then every info state."""
    return list(MOODS.items()) + list(STATES.items())


def render_mono(pose, anim_ms: int = 0) -> MonoCanvas:
    """Render one pose on the keychain target and return the framebuffer."""
    c = MonoCanvas(KEYCHAIN.width, KEYCHAIN.height)
    draw_pose(c, KEYCHAIN, pose, anim_ms)
    return c


def render_desk(pose, anim_ms: int = 0) -> Image.Image:
    """Render one pose on the Desk Buddy's color target and return a PIL image."""
    c = RgbCanvas(DESK.width, DESK.height, DESK.bg)
    draw_pose(c, DESK, pose, anim_ms)
    return Image.frombytes("RGB", (c.width, c.height), bytes(c.px))


# The scripted demo: (time ms, command, argument). tests/render_test.cpp runs the
# identical script so the C++ player can be checked frame by frame.
DEMO_SCRIPT = [
    (0, "mood", "neutral"), (900, "look", (-1, 0)), (1500, "look", (1, -0.4)), (2100, "look", (0, 0)),
    (2700, "play", "pet"), (4400, "mood", "happy"), (5600, "mood", "curious"), (6300, "look", (0.8, 0)),
    (7000, "look", (0, 0)), (7300, "mood", "startled"), (8200, "play", "land"), (9700, "mood", "neutral"),
    (10300, "play", "flip"), (11700, "play", "unflip"), (12400, "mood", "dizzy"), (13700, "mood", "love"),
    (15000, "mood", "sleepy"), (15400, "play", "yawn"), (17700, "play", "wake"), (18400, "mood", "laughing"),
    (19600, "mood", "thinking"), (21000, "mood", "neutral"),
]
DEMO_END_MS, FRAME_MS = 22000, 33


def run_demo():
    """Play DEMO_SCRIPT through a Player at 30 fps.

    The script fires the same calls the firmware will: mood changes from the
    emotion engine, clips from IMU/touch events, glances from look_at().
    Yields: (now_ms, MonoCanvas) for every frame.
    """
    p = Player()
    i = 0
    for now in range(0, DEMO_END_MS, FRAME_MS):
        while i < len(DEMO_SCRIPT) and DEMO_SCRIPT[i][0] <= now:
            _, kind, arg = DEMO_SCRIPT[i]
            if kind == "mood":
                p.set_mood(arg, now)
            elif kind == "play":
                p.play(arg, now)
            else:
                p.look_at(arg[0], arg[1], now)
            i += 1
        yield now, render_mono(p.update(now), now)


def demo_frames(panel: str = "yellow_blue") -> list:
    """The demo as a list of panel pictures (for the GIF)."""
    return [oled_image(c, panel, px=3, gap=0) for _, c in run_demo()]


def main() -> None:
    os.makedirs(OUT, exist_ok=True)
    named = all_named()
    for panel, nice in (("yellow_blue", "two-tone yellow/blue"), ("white", "white")):
        items = [(n, oled_image(render_mono(pz), panel)) for n, pz in named]
        sheet(items, 6, f"Keychain Buddy  ·  128 x 64 SSD1306 ({nice})",
              "Every mood and info state from the shared expression table, drawn by the same renderer the firmware uses."
              ).save(os.path.join(OUT, f"keychain_{panel}.png"))
    items = [(n, render_desk(pz)) for n, pz in named]
    sheet(items, 6, "Desk Buddy  ·  320 x 170 color (T-Display-S3)",
          "The same expression table on the color screen: one data file drives both robots."
          ).save(os.path.join(OUT, "desk_color.png"))
    frames = demo_frames()
    frames[0].save(os.path.join(OUT, "keychain_demo.gif"), save_all=True, append_images=frames[1:],
                   duration=33, loop=0, optimize=True)
    print("wrote", sorted(os.listdir(OUT)))


if __name__ == "__main__":
    main()
