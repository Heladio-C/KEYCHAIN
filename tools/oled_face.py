#!/usr/bin/env python3
"""
oled_face.py -- run the real buddy_face renderer on the Desk Buddy's OLED.

Hardware: Raspberry Pi 5 + 0.96" SSD1306 (128 x 64, yellow/blue two-tone,
I2C address 0x3C). Same wiring and setup as tools/oled_test.py.

Usage (from the repo root, inside the venv):
    python tools/oled_face.py                 # interactive: switch faces from the keyboard
    python tools/oled_face.py --mood happy    # start on a particular mood
    python tools/oled_face.py --demo          # loop the scripted demo from tools/preview.py
    python tools/oled_face.py --list          # print every mood, info state and clip name
    python tools/oled_face.py --stats         # also print render/send times every 5 s
    python tools/oled_face.py --24h           # 24-hour clock (default is 12-hour)

Keys (interactive mode):
    n / p     next / previous mood or info state (moods first, then info states)
    r         random mood or info state
    1-6       reaction clips: 1 wake, 2 pet, 3 land, 4 flip, 5 unflip, 6 yawn
    w a s d   look up / left / down / right        x   look straight ahead
    :         type a mood, info state or clip name, then Enter (Esc cancels)
    h         show this help again
    q         quit (Ctrl+C works too; the screen clears on exit)

Screen layout on the two-tone panel:
    rows 0-15   yellow band: clock on the left, corner icons on the right
                (sun, moon, battery, zz, ...), and the timer/charging bar,
                thinking dots and update spinner in between
    rows 16-63  blue area: the eyes and the accessories drawn around them
                (sunglasses, rain, "!", "?", sound waves, ...)
    The eyes never go into the yellow band: fit_eyes() slides the face down
    (and squashes extra-tall eyes like alarm or surprised a little) until
    they fit in the blue area. Accessories that belong to the face, like the
    party hat and the music notes, may still reach into the yellow band.
    It also keeps them from running off the bottom edge, so looking up or
    down moves the eyes only a few pixels (left/right keeps its full range).
    Three accessories sit below the bottom of this screen and don't show:
    lonely's tear, shy's blush and walking's dust.

How this fits with the rest of the repo:
    buddy_face/expressions.py  what every face looks like      -> unchanged
    buddy_face/face.py         Player + renderer               -> unchanged
    this file                  picks the scale/offset for this screen, decides
                               which accessories move up into the yellow band,
                               and sends the renderer's framebuffer to the OLED.
"""

from __future__ import annotations

import argparse
import difflib
import math
import os
import random
import select
import sys
import termios
import time
import tty
from dataclasses import replace

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))   # so "import buddy_face" finds the package
sys.path.insert(0, HERE)                        # so "import preview" works for --demo
from buddy_face.expressions import CLIPS, GLYPHS, MOODS, STATES   # noqa: E402
from buddy_face.face import (MonoCanvas, Player, Target, apply_blink, contrast_for,  # noqa: E402
                             disc_points, draw_acc, draw_eyes, draw_glyph, draw_part)

# ---------------------------------------------------------------------------
# Screen settings
# ---------------------------------------------------------------------------
I2C_PORT = 1          # /dev/i2c-1 (GPIO 2 = SDA, GPIO 3 = SCL)
I2C_ADDRESS = 0x3C    # what `i2cdetect -y 1` showed
FRAME_MS = 33         # ~30 frames per second, same as the firmware loop

# Pixels per design unit. 40/88 makes the 88-unit-tall rest eye 40 px tall,
# the size we picked for the blue area (eye-design-spec.md).
SCALE = 40 / 88

# Target = "where on this screen the 320 x 170 design face goes".
# face.py turns a design point (x, y) into pixels as (x * scale + ox, y * scale + oy).
# These offsets put the design's face center (160, 85) at pixel (64, 40), the
# middle of the blue area, so the eyes land at (39, 40) and (89, 40).
EYES = Target("desk_oled", 128, 64, SCALE, 64 - 160 * SCALE, 40 - 85 * SCALE, mono=True)

# For things we move into the yellow band we pick our own positions in pixels,
# so these targets have no offset: pixel = design * scale.
BAND = Target("desk_oled_band", 128, 64, SCALE, 0.0, 0.0, mono=True)

# Scratch target for measuring the eyes (see fit_eyes): the same mapping as
# EYES, but drawn 32 px lower on a 128-row canvas, so parts of an eye that
# are above or below the real screen still get drawn and can be measured.
MEASURE_PAD = 32
MEASURE = Target("desk_oled_measure", 128, 128, SCALE, EYES.ox, EYES.oy + MEASURE_PAD, mono=True)
CLOCK = Target("desk_oled_clock", 128, 64, 0.5, 0.0, 0.0, mono=True)

SCREEN_H = 64
BLUE_TOP = 16         # first blue row; rows 0-15 are the yellow band
BAND_MID = 7.5        # vertical center of the yellow band (rows 0-15)
ON = 0xFFFFFF         # any color other than face.BG turns pixels on
ICON_MAX_H = 12       # corner icons are shrunk to fit in this many rows...
ICON_MAX_W = 22       # ...and this many columns
ICON_GAP = 3          # pixels between neighboring corner icons
BAR_LEFT = 40         # the timer/charging bar starts right of the clock

# Glyphs that are status icons. They're drawn in the face's top-right corner
# in the design, which is the yellow band on this panel.
CORNER_GLYPHS = {"sun", "moon", "battery", "zz", "bolt", "snowflake",
                 "bell", "notify", "bt_off", "flame"}

NAMES = list(MOODS) + list(STATES)                  # what n / p step through
CLIP_KEYS = {str(i + 1): name for i, name in enumerate(CLIPS)}
LOOKS = {"w": (0.0, -1.0), "a": (-1.0, 0.0), "s": (0.0, 1.0), "d": (1.0, 0.0), "x": (0.0, 0.0)}

HELP = """\
Keys:  n/p next/previous face   r random   1-6 clips (1 wake 2 pet 3 land 4 flip 5 unflip 6 yawn)
       w/a/s/d look up/left/down/right   x look ahead   : type a name   h help   q quit"""


# ---------------------------------------------------------------------------
# Deciding where each accessory goes
# ---------------------------------------------------------------------------

def glyph_bbox(name, ax, ay, size):
    """Bounding box of GLYPHS[name] drawn at (ax, ay) with `size`, in design units.

    Strokes stick out past their center line by half their width, so each point
    is padded by that much. Parts marked only="color" are skipped because they
    aren't drawn on a 1-bit screen.
    Returns: (x0, y0, x1, y1).
    """
    xs, ys = [], []
    for part in GLYPHS[name].parts:
        if part.only == "color":
            continue
        pad = part.width * size / 2
        for (x, y) in part.pts:
            px, py = ax + x * size, ay + y * size
            xs += [px - pad, px + pad]
            ys += [py - pad, py + pad]
    return min(xs), min(ys), max(xs), max(ys)


def acc_bbox(acc):
    """Bounding box of a "glyph" or "number" accessory, in design units.

    A number is drawn as digit glyphs ("d0".."d9") placed 14 * size apart,
    exactly like face.draw_acc does it.
    Returns: (x0, y0, x1, y1).
    """
    if acc.kind == "number":
        boxes = [glyph_bbox("d" + ch, acc.x + i * 14 * acc.size, acc.y, acc.size)
                 for i, ch in enumerate(str(int(acc.value)))]
        return (min(b[0] for b in boxes), min(b[1] for b in boxes),
                max(b[2] for b in boxes), max(b[3] for b in boxes))
    return glyph_bbox(acc.glyph, acc.x, acc.y, acc.size)


def is_corner(acc):
    """True if this accessory is a status icon that belongs in the yellow band.

    That's every glyph in CORNER_GLYPHS, every number (the streak count), and
    any other glyph whose center sits in the design's top-right corner
    (the sweat drop in "hot", the sparkle in "smug").
    """
    if acc.kind == "number":
        return True
    if acc.kind != "glyph":
        return False
    if acc.glyph in CORNER_GLYPHS:
        return True
    x0, y0, x1, y1 = acc_bbox(acc)
    return (x0 + x1) / 2 > 240 and (y0 + y1) / 2 < 64


def split_accs(accs):
    """Sort a pose's accessories into three groups.

    Returns: (face, corner, band)
      face   -- drawn with the eyes in the blue area (shades, rain, "!", ...)
      corner -- status icons, drawn right-aligned in the yellow band
      band   -- bars, thinking dots and the spinner, drawn mid-band
    """
    face, corner, band = [], [], []
    for acc in accs:
        if acc.kind in ("bar", "dots", "spinner"):
            band.append(acc)
        elif is_corner(acc):
            corner.append(acc)
        else:
            face.append(acc)
    return face, corner, band


# ---------------------------------------------------------------------------
# Drawing one frame
# ---------------------------------------------------------------------------

def draw_corner_icons(canvas, pose, accs, anim_ms):
    """Draw status icons right-aligned in the yellow band, shrunk to fit.

    Each icon gets its own Target whose scale fits the icon into
    ICON_MAX_W x ICON_MAX_H pixels (never bigger than the face scale), and
    whose offset puts the icon's right edge at `right` and its middle on the
    band's center row. Icons keep the design's left-to-right order.

    Args:
      canvas  : the MonoCanvas being drawn.
      pose    : the pose with tilt/shift removed, so icons don't shake.
      accs    : the corner accessories (from split_accs).
      anim_ms : animation clock.
    Returns: the x pixel where the leftmost icon starts (126 if there were none),
             so the bar knows where to stop.
    """
    right = 126.0
    by_x = sorted(accs, key=lambda a: acc_bbox(a)[0] + acc_bbox(a)[2])
    for acc in reversed(by_x):                       # rightmost icon first
        x0, y0, x1, y1 = acc_bbox(acc)
        k = min(SCALE, ICON_MAX_H / (y1 - y0), ICON_MAX_W / (x1 - x0))
        target = Target("corner", 128, 64, k, right - x1 * k, BAND_MID - (y0 + y1) / 2 * k, mono=True)
        draw_acc(canvas, target, pose, acc, anim_ms)
        right -= (x1 - x0) * k + ICON_GAP
    return right + ICON_GAP


def draw_band_items(canvas, pose, accs, anim_ms, right_limit):
    """Draw bars, thinking dots and the spinner inside the yellow band.

    The design puts these under the eyes (y = 132-140), which is below the
    bottom of this screen. Each one is copied with new coordinates, worked
    out in pixels and divided by SCALE because BAND maps design -> pixels as
    pixel = design * SCALE.

      bar     : from x = BAR_LEFT to right_limit, centered on the band
                (a bar is 10 design units = 4.5 px tall).
      dots    : centered at (64, BAND_MID), normal size.
      spinner : centered at (64, BAND_MID), radius 13 design units = 6 px.
    """
    for acc in accs:
        if acc.kind == "bar":
            length = max(right_limit - BAR_LEFT, 10.0)
            moved = replace(acc, x=BAR_LEFT / SCALE, y=(BAND_MID - 5 * SCALE) / SCALE, size=length / SCALE)
        elif acc.kind == "dots":
            moved = replace(acc, x=64 / SCALE, y=BAND_MID / SCALE, size=1.0)
        else:
            moved = replace(acc, x=64 / SCALE, y=BAND_MID / SCALE, size=13.0)
        draw_acc(canvas, BAND, pose, moved, anim_ms)


def draw_clock(canvas, pose, use_24h):
    """Draw the time top-left with the renderer's own 7-segment digit glyphs.

    The CLOCK target has scale 0.5, so a 10 x 18 design-unit digit comes out
    5 x 9 px. Positions below are in pixels, divided by 0.5 to get design units.

    time.strftime("%I:%M") -> 12-hour time like "09:41" (we drop the leading 0)
    time.strftime("%H:%M") -> 24-hour time like "21:41"
    """
    text = time.strftime("%H:%M") if use_24h else time.strftime("%I:%M").lstrip("0")
    x = 2.0                                           # left edge, in pixels
    for ch in text:
        if ch == ":":
            for cy in (5.5, 10.0):                    # two dots, 1 px radius
                draw_part(canvas, CLOCK, pose, ("fill", disc_points((x + 1) / 0.5, cy / 0.5, 2.0)), ON)
            x += 4
        else:
            draw_glyph(canvas, CLOCK, pose, "d" + ch, x / 0.5, 3 / 0.5, 1.0, ON)
            x += 8


def lit_rows(canvas):
    """Find the first and last row that have any pixel turned on.

    Works one page (8 rows) at a time: OR-ing together the 128 bytes of a
    page gives a single byte whose bit k is 1 if row page*8 + k has a lit
    pixel anywhere across the screen. Much faster than checking all 8192
    pixels one by one.

    Args:
      canvas : a MonoCanvas.
    Returns: (top, bottom) row numbers, or (None, None) if nothing is lit.
    """
    top = bottom = None
    for page in range(canvas.height // 8):
        mask = 0
        for byte in canvas.buf[page * canvas.width:(page + 1) * canvas.width]:
            mask |= byte
        for k in range(8):
            if mask >> k & 1:                    # is bit k set?
                row = page * 8 + k
                if top is None:
                    top = row
                bottom = row
    return top, bottom


def fit_eyes(pose, phase):
    """Make sure both eyes stay inside the blue area (rows BLUE_TOP-63).

    The renderer draws some faces taller or higher than the blue area: the
    big eyes in surprised/alarm/timer_done, the raised eyes in thinking and
    updating, and any glance upward. This draws just the eyes on a scratch
    canvas, measures which rows they cover with lit_rows(), and adjusts.
    The scratch canvas (MEASURE target) has 32 extra rows above and below
    the screen, so an eye that sticks out past the top edge is measured at
    its full height instead of only the part that would be visible.

    The adjustments:

      - eyes taller than the blue area (48 rows): squash them vertically
        with face.apply_blink(pose, factor), the same function the blink
        uses (it scales each eye's height around its own center), then
        measure again;
      - eyes that fit but start above row 16: slide the whole face down by
        raising pose.dy. dy is in design units, so the pixel distance is
        divided by SCALE. Moving the whole face (not just the eyes) keeps
        face accessories like the party hat sitting where they belong.
      - eyes that run off the bottom edge (looking down): slide the face
        back up the same way, so glances up and down both move the eyes a
        few pixels without cutting them off.

    Strokes (happy arcs) don't shrink with apply_blink and pixels round, so
    it repeats the measure-and-adjust step (usually 1-3 rounds, at most 6);
    render_frame wipes any leftover rows afterward as a last resort.

    Args:
      pose  : this frame's pose (from Player.update()).
      phase : wobble phase for queasy eyes, same value draw_pose would use.
    Returns: (fitted_pose, eye_canvas)
      fitted_pose : the adjusted pose; use it for the face accessories too.
      eye_canvas  : a 128 x 64 MonoCanvas with just the eyes drawn.
    """
    room = SCREEN_H - BLUE_TOP                   # 48 rows of blue
    p = pose
    fits = False
    for _ in range(6):
        scratch = MonoCanvas(128, SCREEN_H + 2 * MEASURE_PAD)
        draw_eyes(scratch, MEASURE, p, phase)
        top, bottom = lit_rows(scratch)
        if top is None:                          # nothing to draw (e.g. eyes closed to 0)
            fits = True
            break
        top -= MEASURE_PAD                       # back to real screen rows
        bottom -= MEASURE_PAD
        height = bottom - top + 1
        if height > room:
            p = apply_blink(p, room / height)    # too tall: squash, then measure again
        elif top < BLUE_TOP:
            p = replace(p, dy=p.dy + (BLUE_TOP - top) / SCALE)   # slide the face down
        elif bottom > SCREEN_H - 1:
            p = replace(p, dy=p.dy - (bottom - (SCREEN_H - 1)) / SCALE)   # slide it back up
        else:
            fits = True                          # fits inside rows BLUE_TOP..63
            break

    layer = MonoCanvas(128, SCREEN_H)
    if fits:
        # The scratch drawing is the real one moved down exactly 32 rows =
        # 4 whole pages, so its pages 4-11 ARE this frame's eye layer, pixel
        # for pixel. Copying those 1024 bytes saves drawing the eyes again.
        start = (MEASURE_PAD // 8) * 128
        layer.buf[:] = scratch.buf[start:start + len(layer.buf)]
    else:
        draw_eyes(layer, EYES, p, phase)         # gave up adjusting: draw for real
    return p, layer


def render_frame(canvas, pose, now, show_clock=True, use_24h=False):
    """Draw one complete frame into `canvas`.

    Order:
      1. eyes, fitted into the blue area by fit_eyes()
      2. wipe the yellow band (rows 0-15). After fit_eyes() there's normally
         nothing there; this just guarantees the eyes are never yellow.
      3. accessories that stay with the face (party hat, notes, shades, ...),
         drawn AFTER the wipe so they may reach into the yellow band
      4. clock, corner icons and band items in the yellow band, using a copy
         of the pose with face_tilt/dx/dy set to 0, so motion like "shake" or
         "bob" moves the face but not the status bar

    Args:
      canvas     : a 128 x 64 MonoCanvas.
      pose       : what Player.update() returned for this frame.
      now        : the same clock in ms (animates dots, spinner, wobble).
      show_clock : draw the clock top-left.
      use_24h    : 24-hour clock instead of 12-hour.
    """
    phase = 2 * math.pi * (now % 900) / 900          # wobble phase, same as face.draw_pose
    face_accs, corner, band = split_accs(pose.accs)
    fitted, eyes = fit_eyes(pose, phase)
    canvas.buf[:] = eyes.buf                         # start the frame from the eye layer
    # Rows 0-15 are pages 0 and 1 of the SSD1306 layout: the first
    # 2 x 128 = 256 bytes of the buffer. Zeroing them turns those pixels off.
    canvas.buf[0:2 * 128] = bytes(2 * 128)
    for acc in face_accs:
        draw_acc(canvas, EYES, fitted, acc, now)
    flat = replace(pose, face_tilt=0.0, dx=0.0, dy=0.0)
    if show_clock:
        draw_clock(canvas, flat, use_24h)
    left = draw_corner_icons(canvas, flat, corner, now)
    draw_band_items(canvas, flat, band, now, min(left - 4, 104))


# ---------------------------------------------------------------------------
# Talking to the OLED
# ---------------------------------------------------------------------------

def make_device():
    """Open I2C bus 1 and start the SSD1306 driver (same as oled_test.py).

    luma is imported here instead of at the top, so the drawing functions in
    this file can be imported on a laptop that doesn't have luma installed.
    Returns: the luma device.
    """
    from luma.core.interface.serial import i2c
    from luma.oled.device import ssd1306
    return ssd1306(i2c(port=I2C_PORT, address=I2C_ADDRESS), width=128, height=64)


def send_frame(device, canvas):
    """Send the renderer's framebuffer straight to the screen.

    MonoCanvas already stores pixels the way the SSD1306 does (8 "pages" of
    128 bytes, one byte = 8 vertical pixels, bit 0 on top), and luma sets the
    chip to horizontal addressing at startup. So we skip the PIL image step:
    tell the chip "write columns 0-127 of pages 0-7", then send the 1024
    bytes. That's what luma's display() does internally after converting an
    image, and what the firmware will do with Adafruit's getBuffer().

    device.command(...) -> sends command bytes
    device.data(list)   -> sends data bytes (the pixels)
    """
    device.command(0x21, 0, 127,    # COLUMNADDR: start 0, end 127
                   0x22, 0, 7)      # PAGEADDR:   start 0, end 7
    device.data(list(canvas.buf))


# ---------------------------------------------------------------------------
# Keyboard
# ---------------------------------------------------------------------------

class KeyReader:
    """Read single key presses without waiting for Enter, without blocking.

    Use it with `with KeyReader() as keys:`. Entering puts the terminal in
    "cbreak" mode (each key arrives right away, Ctrl+C still works); leaving
    the block puts the terminal back the way it was, even after an error.
    If stdin isn't a terminal (e.g. running over a pipe), keys are disabled.
    """

    def __enter__(self):
        self.enabled = sys.stdin.isatty()
        if self.enabled:
            self.fd = sys.stdin.fileno()
            self.saved = termios.tcgetattr(self.fd)   # remember the old settings
            tty.setcbreak(self.fd)
        return self

    def __exit__(self, *exc):
        if self.enabled:
            termios.tcsetattr(self.fd, termios.TCSADRAIN, self.saved)
        return False

    def get(self):
        """Return one waiting key as a 1-character string, or None right away.

        select.select([stdin], [], [], 0) asks "is there input ready?" with a
        timeout of 0 seconds, so it never waits.
        """
        if not self.enabled:
            return None
        ready, _, _ = select.select([sys.stdin], [], [], 0)
        return sys.stdin.read(1) if ready else None


class Controller:
    """Turns key presses into Player commands (interactive mode).

    Attributes
      player : the face Player.
      index  : position in NAMES of the current mood/info state.
      typing : None normally; the text typed so far after ':' was pressed.
    """

    def __init__(self, player, start, now):
        self.player = player
        self.index = NAMES.index(start)
        self.typing = None
        self.set_face(start, now)

    def set_face(self, name, now):
        """Switch to a mood or info state and print which one it is."""
        self.index = NAMES.index(name)
        self.player.set_mood(name, now)
        kind = "mood" if name in MOODS else "info state"
        print(f"{kind}: {name}   ({self.index + 1}/{len(NAMES)})")

    def run_command(self, text, now):
        """Handle a typed name: a mood/info state, or a clip. Suggests close
        matches when the name is unknown (difflib.get_close_matches)."""
        if text in NAMES:
            self.set_face(text, now)
        elif text in CLIPS:
            self.player.play(text, now)
            print(f"clip: {text}")
        elif text:
            close = difflib.get_close_matches(text, NAMES + list(CLIPS), n=3)
            print(f"unknown: {text!r}" + (f"   did you mean: {', '.join(close)}" if close else ""))

    def handle(self, key, now):
        """React to one key press.
        Returns: False when it's time to quit, True otherwise."""
        if self.typing is not None:                   # in the middle of ':' typing
            if key in ("\n", "\r"):
                print()
                self.run_command(self.typing.strip(), now)
                self.typing = None
            elif key in ("\x7f", "\b"):                # Backspace
                if self.typing:
                    self.typing = self.typing[:-1]
                    sys.stdout.write("\b \b")
            elif key == "\x1b":                        # Esc
                self.typing = None
                print("  (cancelled)")
            else:
                self.typing += key
                sys.stdout.write(key)
            sys.stdout.flush()
            return True

        if key == "q":
            return False
        if key == "n":
            self.set_face(NAMES[(self.index + 1) % len(NAMES)], now)
        elif key == "p":
            self.set_face(NAMES[(self.index - 1) % len(NAMES)], now)
        elif key == "r":
            self.set_face(random.choice(NAMES), now)
        elif key in CLIP_KEYS:
            self.player.play(CLIP_KEYS[key], now)
            print(f"clip: {CLIP_KEYS[key]}")
        elif key in LOOKS:
            self.player.look_at(*LOOKS[key], now)
        elif key == ":":
            self.typing = ""
            sys.stdout.write("name: ")
            sys.stdout.flush()
        elif key == "h":
            print(HELP)
        return True


class Demo:
    """Plays tools/preview.py's DEMO_SCRIPT on a loop, in real time.

    The script is a list of (time ms, command, argument) entries, the same
    calls the firmware will make. Each loop starts a fresh Player so the
    timing matches the preview GIF exactly.
    """

    def __init__(self):
        from preview import DEMO_END_MS, DEMO_SCRIPT   # import here: only --demo needs it
        self.script, self.end = DEMO_SCRIPT, DEMO_END_MS
        self.player, self.i, self.t0 = Player(), 0, None

    def update(self, now):
        """Fire any script entries that are due and return this frame's pose.
        Returns: (pose, t) where t is the time inside the current loop."""
        if self.t0 is None or now - self.t0 >= self.end:
            self.player, self.i, self.t0 = Player(), 0, now
            print("demo: starting from the top")
        t = now - self.t0
        while self.i < len(self.script) and self.script[self.i][0] <= t:
            _, kind, arg = self.script[self.i]
            if kind == "mood":
                self.player.set_mood(arg, t)
                print(f"demo: {arg}")
            elif kind == "play":
                self.player.play(arg, t)
                print(f"demo: clip {arg}")
            else:
                self.player.look_at(arg[0], arg[1], t)
            self.i += 1
        return self.player.update(t), t


# ---------------------------------------------------------------------------
# Main loop
# ---------------------------------------------------------------------------

def parse_args():
    """Read the command-line options (see the docstring at the top)."""
    p = argparse.ArgumentParser(description="Run the buddy_face renderer on the Desk Buddy OLED.")
    p.add_argument("--mood", default="neutral", choices=NAMES, metavar="NAME",
                   help="mood or info state to start on (default: neutral)")
    p.add_argument("--demo", action="store_true", help="loop the scripted demo from tools/preview.py")
    p.add_argument("--list", action="store_true", help="print every mood, info state and clip, then exit")
    p.add_argument("--stats", action="store_true", help="print render/send times every 5 seconds")
    p.add_argument("--no-clock", action="store_true", help="hide the clock")
    p.add_argument("--24h", dest="use_24h", action="store_true", help="24-hour clock")
    return p.parse_args()


def main():
    args = parse_args()
    if args.list:
        print("moods:      ", " ".join(MOODS))
        print("info states:", " ".join(STATES))
        print("clips:      ", " ".join(CLIPS))
        return

    device = make_device()
    canvas = MonoCanvas(128, 64)
    t0 = time.monotonic()

    def now_ms():
        return int((time.monotonic() - t0) * 1000)

    demo = Demo() if args.demo else None
    ctl = None if demo else Controller(Player(seed=random.getrandbits(32) | 1), args.mood, now_ms())
    print("demo mode: q to quit" if demo else HELP)

    last_contrast = None
    render_ms = send_ms = 0.0
    frames, stats_t = 0, time.monotonic()

    try:
        with KeyReader() as keys:
            while True:
                frame_start = time.monotonic()
                now = now_ms()

                key = keys.get()                         # handle every waiting key
                while key is not None:
                    if demo is not None:
                        if key == "q":
                            return
                    elif not ctl.handle(key, now):
                        return
                    key = keys.get()

                if demo is not None:
                    pose, anim = demo.update(now)
                else:
                    pose, anim = ctl.player.update(now), now

                r0 = time.perf_counter()
                render_frame(canvas, pose, anim, not args.no_clock, args.use_24h)
                r1 = time.perf_counter()
                level = contrast_for(pose)               # dim states lower the panel's contrast
                if level != last_contrast:
                    device.contrast(level)
                    last_contrast = level
                send_frame(device, canvas)
                r2 = time.perf_counter()

                render_ms += (r1 - r0) * 1000
                send_ms += (r2 - r1) * 1000
                frames += 1
                if args.stats and time.monotonic() - stats_t >= 5:
                    secs = time.monotonic() - stats_t
                    print(f"stats: render {render_ms / frames:.1f} ms + send {send_ms / frames:.1f} ms"
                          f"  ->  {frames / secs:.0f} FPS")
                    render_ms = send_ms = 0.0
                    frames, stats_t = 0, time.monotonic()

                wait = FRAME_MS / 1000 - (time.monotonic() - frame_start)
                if wait > 0:
                    time.sleep(wait)
    except KeyboardInterrupt:
        pass
    finally:
        print("\nBye. (luma clears the screen on exit.)")


if __name__ == "__main__":
    main()
