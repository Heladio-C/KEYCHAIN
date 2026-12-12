"""
expressions.py -- THE single source of truth for every face the buddies can make.

Both robots read this file:
  * Keychain Buddy  -> 128 x 64 SSD1306 OLED, 1 bit per pixel (on/off)
  * Desk Buddy      -> 320 x 170 color screen (LilyGO T-Display-S3)

Nothing in here knows about pixels. Every number is in DESIGN UNITS: the
320 x 170 face from the eye-design sheets, origin at the top-left, y pointing
down. A renderer (face.py in Python, buddy_face.cpp in C++) scales design
units to whatever screen it is drawing on.

How the pieces fit:
  Eye    -- the shape of ONE eye (rounded rect, happy arc, star, heart, ...)
  Acc    -- one accessory drawn on top (a tear, "zz", sunglasses, a bar...)
  Pose   -- a whole face: left eye + right eye + color + accessories + how it moves
  Key    -- a pose pinned to a time inside a reaction clip
  Clip   -- a short animation (pet, drop, flip, yawn, wake-up)
  Glyph  -- a reusable accessory drawing (list of filled polygons / strokes)

To change a face: edit it here, then run
    python tools/gen_header.py
which rewrites firmware/lib/buddy_face/expressions_gen.h for the C++ side.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field, replace
from typing import Optional

# ---------------------------------------------------------------------------
# Enumerations. The ORDER of each list is the numeric id used in C++, so only
# ever append to these lists; never reorder them.
# ---------------------------------------------------------------------------

SHAPES = ["rect", "arc", "star", "heart", "spiral", "cross"]
"""Eye shapes.
rect   -- rounded rectangle; the rest shape. Lids and a wavy top only apply here.
arc    -- a thick upside-down U (the "^ ^" happy eye). Negative h flips it to a U.
star   -- 4-point sparkle (Excited).
heart  -- heart (Love).
spiral -- spiral (Dizzy). Its tilt spins it.
cross  -- an X (Shutting down).
"""

MOTIONS = ["drift", "still", "shake", "jitter", "bob", "bounce", "spin", "wave", "dart"]
"""Procedural motion the player adds on top of a pose every frame.
drift  -- slow 1-2 px wander so the face is never perfectly still (default)
still  -- no motion at all (Focused)
shake  -- fast +-3 px tremble (Startled, Alarm)
jitter -- quick 2 px left/right shiver (Cold)
bob    -- smooth up/down, ~2 Hz (music, walking)
bounce -- fast hops, ~8 Hz (Laughing)
spin   -- rotates the eyes continuously (Dizzy spirals)
wave   -- animates the wavy top edge (Queasy)
dart   -- glances left and right (Phone lost)
"""

ACC_KINDS = ["glyph", "bar", "dots", "spinner", "number"]
"""Accessory kinds.
glyph   -- draws a named entry from GLYPHS at (x, y) scaled by size
bar     -- progress bar: (x, y) = top-left, size = length, value = fill 0..1
dots    -- three "thinking" dots centered on (x, y); the bright dot cycles
spinner -- a rotating ring centered on (x, y), size = radius
number  -- digits of int(value), top-left at (x, y), size = scale
"""

EASES = ["inout", "out", "back", "linear"]
"""Easing curves for the segment that ARRIVES at a clip key.
inout  -- slow start, slow end (default for most moves)
out    -- fast start, slow end (snappy pops)
back   -- overshoots ~10 % then settles (bounces, "settle" frames)
linear -- constant speed
"""

# Where each eye sits when its x/y offset is 0, and the point the whole face
# rotates around for face_tilt.
HOME_L = (105.0, 85.0)
HOME_R = (215.0, 85.0)
FACE_CENTER = (160.0, 85.0)
DESIGN_W, DESIGN_H = 320, 170


# ---------------------------------------------------------------------------
# Data types
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class Eye:
    """The shape of one eye, in design units.

    Fields
      shape   : one of SHAPES.
      x, y    : offset of the eye's center from its home position (HOME_L/HOME_R).
      w, h    : width and height of the shape's bounding box.
                For "arc", w is the span between the two ends of the stroke's
                center line and h is how high the middle rises (negative = U shape).
                For "rect", negative h draws the eye upside down, so lids cut the
                bottom instead. Blending from +h to -h squashes the eye shut and
                reopens it flipped (used by the flip clip).
      r       : corner radius for "rect" (clamped to half of w or h).
      stroke  : line thickness for "arc", "spiral" and "cross".
      lid_out : how far the top edge drops on the OUTER side (away from the nose).
      lid_in  : how far the top edge drops on the INNER side (toward the nose).
                lid_in > lid_out reads angry/grumpy; lid_out > lid_in reads sad/smug;
                equal lids flatten the top (sleepy, bored).
      tilt    : rotation of this eye around its own center, degrees, + = clockwise.
      wave    : amplitude of a wobble along the top edge ("rect" only; Queasy).
    """
    shape: str = "rect"
    x: float = 0.0
    y: float = 0.0
    w: float = 70.0
    h: float = 88.0
    r: float = 28.0
    stroke: float = 22.0
    lid_out: float = 0.0
    lid_in: float = 0.0
    tilt: float = 0.0
    wave: float = 0.0


@dataclass(frozen=True)
class Acc:
    """One accessory layered on top of the eyes.

    Fields
      kind  : one of ACC_KINDS.
      glyph : name of a GLYPHS entry (kind "glyph" only).
      x, y  : anchor point in design units (meaning depends on kind; see ACC_KINDS).
      size  : scale factor for glyphs/numbers/dots, length for bars, radius for spinners.
      value : bar fill (0..1) or the number to show.
      color : 0xRRGGBB, or None to use the pose's color. Ignored on 1-bit screens.
    """
    kind: str = "glyph"
    glyph: str = ""
    x: float = 0.0
    y: float = 0.0
    size: float = 1.0
    value: float = 0.0
    color: Optional[int] = None


@dataclass(frozen=True)
class Pose:
    """A complete face.

    Fields
      left, right : the two Eye shapes.
      color       : 0xRRGGBB mood color (Desk Buddy); 1-bit screens ignore it.
      level       : brightness 0..1. Color screens fade the color; the SSD1306
                    maps it to its global contrast register.
      face_tilt   : rotates the whole face around FACE_CENTER (degrees, + = clockwise).
      dx, dy      : shifts the whole face (bounces, sinking).
      motion      : one of MOTIONS, added by the player every frame.
      blink       : (min_ms, max_ms) between random blinks, or None = never blink.
      accs        : tuple of Acc, drawn in order after the eyes.
    """
    left: Eye
    right: Eye
    color: int
    level: float = 1.0
    face_tilt: float = 0.0
    dx: float = 0.0
    dy: float = 0.0
    motion: str = "drift"
    blink: Optional[tuple] = (3000, 6000)
    accs: tuple = ()


@dataclass(frozen=True)
class Key:
    """One keyframe of a clip: reach `pose` at `t` ms after the clip starts,
    moving there with the `ease` curve."""
    t: int
    pose: Pose
    ease: str = "inout"


@dataclass(frozen=True)
class Clip:
    """A reaction animation.

    keys : list of Key in time order. The first key's t is the lead-in: the
           player eases from whatever face was showing into key 0 over that time.
    hold : True = stay on the last key until something else is played.
           False = when the clip ends, ease back to the current mood.
    """
    keys: tuple
    hold: bool = False


@dataclass(frozen=True)
class Part:
    """One piece of a glyph, in the glyph's own coordinates (design units).

    kind  : "fill" (closed polygon) or "stroke" (open polyline with round ends).
    pts   : tuple of (x, y) points.
    width : stroke thickness ("stroke" only).
    color : 0xRRGGBB override, or None to use the accessory's / pose's color.
    erase : True = paint background instead (punches holes, e.g. sunglass lenses).
    only  : None = draw everywhere, "mono" = 1-bit screens only, "color" = color only.
    """
    kind: str
    pts: tuple
    width: float = 0.0
    color: Optional[int] = None
    erase: bool = False
    only: Optional[str] = None


@dataclass(frozen=True)
class Glyph:
    """A named accessory drawing: just a tuple of Parts."""
    parts: tuple


# ---------------------------------------------------------------------------
# Small helpers for authoring poses
# ---------------------------------------------------------------------------

REST = Eye()


def mirror(e: Eye) -> Eye:
    """Return the right-eye twin of a left eye.

    Args: e -- an Eye written for the LEFT side.
    Returns: the same Eye with its x offset and tilt negated. Lids need no
             change because they are already described as outer/inner.
    """
    return replace(e, x=-e.x, tilt=-e.tilt)


def pose(color: int, left: Eye = REST, right: Optional[Eye] = None, **kw) -> Pose:
    """Build a Pose with less typing.

    Args:
      color : mood color 0xRRGGBB.
      left  : left Eye (default: the rest shape).
      right : right Eye; None = mirror of `left` (symmetric face).
      **kw  : any other Pose field (level, motion, accs, ...).
    Returns: a frozen Pose.
    """
    return Pose(left=left, right=mirror(left) if right is None else right, color=color, **kw)


def g(name: str, x: float = 0.0, y: float = 0.0, size: float = 1.0, color: Optional[int] = None) -> Acc:
    """Shorthand for a glyph accessory: GLYPHS[name] anchored at (x, y)."""
    return Acc(kind="glyph", glyph=name, x=x, y=y, size=size, color=color)


def lid(top_out: float, top_in: float, **kw) -> Eye:
    """A rest-size rect eye whose top edge sits at design y `top_out` on the
    outer side and `top_in` on the inner side (absolute y, like the SVG mockups).

    Returns: an Eye with lid_out / lid_in measured from the rest eye's top (y = 41).
    """
    base = replace(REST, **kw)
    top = 85.0 + base.y - base.h / 2.0
    return replace(base, lid_out=top_out - top, lid_in=top_in - top)


# ---------------------------------------------------------------------------
# Glyph geometry helpers (run in Python only; C++ receives the finished points)
# ---------------------------------------------------------------------------

def _disc(cx, cy, r, n=16):
    return tuple((cx + r * math.cos(2 * math.pi * k / n), cy + r * math.sin(2 * math.pi * k / n)) for k in range(n))


def _ellipse(cx, cy, rx, ry, rot_deg=0.0, n=20):
    a = math.radians(rot_deg)
    out = []
    for k in range(n):
        t = 2 * math.pi * k / n
        x, y = rx * math.cos(t), ry * math.sin(t)
        out.append((cx + x * math.cos(a) - y * math.sin(a), cy + x * math.sin(a) + y * math.cos(a)))
    return tuple(out)


def _rrect(x, y, w, h, r, n=6):
    pts = []
    for (ccx, ccy, a0) in ((x + r, y + r, 180), (x + w - r, y + r, 270), (x + w - r, y + h - r, 0), (x + r, y + h - r, 90)):
        for k in range(n + 1):
            a = math.radians(a0 + 90 * k / n)
            pts.append((ccx + r * math.cos(a), ccy + r * math.sin(a)))
    return tuple(pts)


def _cubic(p0, p1, p2, p3, n=8, include_start=True):
    out = []
    for k in range(0 if include_start else 1, n + 1):
        t = k / n
        u = 1 - t
        out.append((u**3 * p0[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t**3 * p3[0],
                    u**3 * p0[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t**3 * p3[1]))
    return out


def _quad(p0, p1, p2, n=10):
    out = []
    for k in range(n + 1):
        t = k / n
        u = 1 - t
        out.append((u * u * p0[0] + 2 * u * t * p1[0] + t * t * p2[0], u * u * p0[1] + 2 * u * t * p1[1] + t * t * p2[1]))
    return tuple(out)


def _half_disc_bottom(cx, cy, r, n=8):
    # from the left end, down through the bottom, to the right end (y grows downward)
    return [(cx - r * math.cos(math.pi * k / n), cy + r * math.sin(math.pi * k / n)) for k in range(n + 1)]


def _sparkle(cx, cy, size, n=6, k=0.14):
    a = b = size / 2
    tips = [(a, 0), (0, b), (-a, 0), (0, -b)]
    out = []
    for i in range(4):
        p0, p2 = tips[i], tips[(i + 1) % 4]
        sx = 1 if (p0[0] + p2[0]) > 0 else -1
        sy = 1 if (p0[1] + p2[1]) > 0 else -1
        p1 = (k * sx * a, k * sy * b)
        for j in range(n):
            t = j / n
            u = 1 - t
            out.append((cx + u * u * p0[0] + 2 * u * t * p1[0] + t * t * p2[0],
                        cy + u * u * p0[1] + 2 * u * t * p1[1] + t * t * p2[1]))
    return tuple(out)


def _rect_poly(x, y, w, h, rot_deg=0.0):
    cx, cy = x + w / 2, y + h / 2
    a = math.radians(rot_deg)
    out = []
    for (px, py) in ((-w / 2, -h / 2), (w / 2, -h / 2), (w / 2, h / 2), (-w / 2, h / 2)):
        out.append((cx + px * math.cos(a) - py * math.sin(a), cy + px * math.sin(a) + py * math.cos(a)))
    return tuple(out)


def F(pts, color=None, erase=False, only=None):
    """A filled-polygon Part."""
    return Part("fill", tuple(pts), 0.0, color, erase, only)


def S(pts, width, color=None, only=None):
    """A stroked-polyline Part."""
    return Part("stroke", tuple(pts), width, color, False, only)


def _drop_pts():
    left = _cubic((0, 0), (-4, 6), (-7, 10), (-7, 14), 6)
    bottom = _half_disc_bottom(0, 14, 7, 8)[1:]
    right = _cubic((7, 14), (7, 10), (4, 6), (0, 0), 6, include_start=False)[:-1]
    return tuple(left + bottom + right)


def _z(x, y, s):
    return S(((x, y), (x + 10 * s, y), (x, y + 12 * s), (x + 10 * s, y + 12 * s)), 3.5 * s)


def _flame(outer=True):
    if outer:
        pts = _cubic((262, 18), (256, 30), (250, 34), (250, 44), 6)
        pts += _half_disc_bottom(262, 44, 12, 10)[1:]
        pts += _cubic((274, 44), (274, 38), (270, 34), (268, 30), 5, include_start=False)
        pts += _cubic((268, 30), (267, 34), (265, 36), (263, 36), 4, include_start=False)
        pts += _cubic((263, 36), (263, 30), (264, 26), (262, 18), 4, include_start=False)[:-1]
    else:
        pts = _cubic((262, 32), (259, 38), (257, 40), (257, 45), 5)
        pts += _half_disc_bottom(262, 45, 5, 6)[1:]
        pts += _cubic((267, 45), (267, 41), (265, 38), (262, 32), 5, include_start=False)[:-1]
    return tuple(pts)


def _bell():
    pts = _cubic((282, 42), (282, 30), (286, 24), (292, 24), 6)
    pts += _cubic((292, 24), (298, 24), (302, 30), (302, 42), 6, include_start=False)
    pts += [(306, 46), (278, 46)]
    return tuple(pts)


# 7-segment-style digits on a 10 x 18 box, as stroke polylines.
_DIGITS = {
    "0": [((0, 0), (10, 0), (10, 18), (0, 18), (0, 0))],
    "1": [((5, 0), (5, 18))],
    "2": [((0, 0), (10, 0), (10, 9), (0, 9), (0, 18), (10, 18))],
    "3": [((0, 0), (10, 0), (10, 18), (0, 18)), ((0, 9), (10, 9))],
    "4": [((0, 0), (0, 9), (10, 9)), ((10, 0), (10, 18))],
    "5": [((10, 0), (0, 0), (0, 9), (10, 9), (10, 18), (0, 18))],
    "6": [((10, 0), (0, 0), (0, 18), (10, 18), (10, 9), (0, 9))],
    "7": [((0, 0), (10, 0), (4, 18))],
    "8": [((0, 0), (10, 0), (10, 18), (0, 18), (0, 0)), ((0, 9), (10, 9))],
    "9": [((10, 9), (0, 9), (0, 0), (10, 0), (10, 18), (0, 18))],
}

# ---------------------------------------------------------------------------
# Colors (from the design sheets)
# ---------------------------------------------------------------------------

AMBER = 0xFFB547
YELLOW = 0xFFE14D
PALE = 0xFFF0B8
STARTLE = 0xDDEBFF
PINK = 0xFF5FC8
RED = 0xFF4F6E
MINT = 0x5FE3B0
LAVENDER = 0xC3A6FF
SLEEPY = 0x8E7CC3
BLUE = 0x7EA3D9
ORANGE = 0xFF7A52
LIME = 0xB8E64C
CREAM = 0xF5F1E6
BEZEL = 0xD8D0C5

# ---------------------------------------------------------------------------
# GLYPHS -- accessory drawings. "Relative" glyphs are drawn around their own
# (0, 0) and placed with Acc x/y; "absolute" glyphs are drawn in face coordinates
# and placed at (0, 0).
# ---------------------------------------------------------------------------

GLYPHS: dict[str, Glyph] = {
    # --- relative glyphs ---
    "drop": Glyph((F(_drop_pts()),)),                               # tip at (0,0), 21 tall
    "zz": Glyph((_z(0, 14, 1.2), _z(18, 0, 0.8))),                  # big z + small z
    "bang": Glyph((S(((0, 0), (0, 44)), 11), F(_disc(0, 62, 6.5)))),  # "!" 69 tall
    "question": Glyph((S(((-11, 0), (-9, -8), (0, -12), (9, -8), (11, 0), (7, 6), (0, 10), (0, 18)), 6),
                       F(_disc(0, 29, 4.5)))),
    "sparkle": Glyph((F(_sparkle(0, 0, 20)),)),
    "sun": Glyph((F(_disc(0, 0, 7)),) + tuple(
        S(((10 * math.cos(a), 10 * math.sin(a)), (15 * math.cos(a), 15 * math.sin(a))), 2.5)
        for a in [k * math.pi / 4 for k in range(8)])),
    "moon": Glyph((F(_disc(0, 0, 11)), F(_disc(5, -4, 9), erase=True))),
    "battery": Glyph((S(_rrect(-17, -8, 32, 16, 3, 3) + ((-17, -5),), 2.5),
                      F(((17, -3), (21, -3), (21, 3), (17, 3))),
                      F(((-13, -4), (-7, -4), (-7, 4), (-13, 4)), color=0xFF4F4F))),
    "bolt": Glyph((F(((2, -24), (-12, 2), (-1, 2), (-6, 24), (12, -4), (1, -4))),)),
    "snowflake": Glyph((S(((0, -16), (0, 16)), 3), S(((-14, -8), (14, 8)), 3), S(((-14, 8), (14, -8)), 3))),
    "waves": Glyph((S(_quad((0, -19), (8, 0), (0, 19)), 4), S(_quad((10, -29), (24, 0), (10, 29)), 4))),
    # --- absolute glyphs (face coordinates) ---
    "ticks_wide": Glyph(tuple(S(p, 4) for p in (((56, 56), (48, 48)), ((50, 76), (40, 76)),
                                                ((264, 56), (272, 48)), ((270, 76), (280, 76))))),
    "ticks_top": Glyph(tuple(S(p, 4) for p in (((48, 22), (40, 14)), ((272, 22), (280, 14))))),
    "laugh_ticks": Glyph(tuple(S(p, 4) for p in (((70, 52), (64, 44)), ((250, 52), (256, 44))))),
    "shiver": Glyph(tuple(S(p, 3) for p in (((54, 80), (62, 80)), ((52, 94), (60, 94)),
                                            ((258, 80), (266, 80)), ((260, 94), (268, 94))))),
    "alarm_ticks": Glyph(tuple(S(p, 3.5) for p in (((44, 60), (36, 54)), ((40, 84), (30, 84)), ((44, 108), (36, 114)),
                                                   ((276, 100), (284, 94)), ((280, 124), (290, 124)),
                                                   ((276, 148), (284, 154))))),
    "blush": Glyph(tuple(S(((x, 150), (x + 8, 142)), 4, color=0xFF6E8E) for x in (108, 122, 136, 218, 232, 246))),
    "shades": Glyph((
        F(_rrect(58, 48, 94, 70, 18), color=0x2B2420, erase=True),
        F(_rrect(168, 48, 94, 70, 18), color=0x2B2420, erase=True),
        S(_rrect(58, 48, 94, 70, 18) + ((58, 66),), 5, color=CREAM),
        S(_rrect(168, 48, 94, 70, 18) + ((168, 66),), 5, color=CREAM),
        S(((152, 60), (168, 60)), 5, color=CREAM),
        S(((80, 104), (94, 64)), 6, color=0x5A4E44),
        S(((190, 104), (204, 64)), 6, color=0x5A4E44),
    )),
    "rain": Glyph(tuple(F(tuple((x + px, y + py) for px, py in _drop_pts())) for x, y in
                        ((36, 34), (288, 52), (47, 112), (290, 116)))),
    "notes": Glyph((
        F(_ellipse(266, 54, 9, 6.5, -20), color=PINK),
        S(((274, 52), (274, 24)), 4, color=PINK),
        S(tuple(_cubic((274, 24), (284, 28), (288, 36), (282, 44), 5)), 4, color=PINK),
        F(_ellipse(46, 126, 6, 4.5, -20), color=0xC24A99),
        S(((51, 124), (51, 104)), 3, color=0xC24A99),
    )),
    "bt_off": Glyph((S(((258, 32), (276, 48), (266, 56), (266, 24), (276, 32), (258, 48)), 3.5, color=0x5FB8FF),
                     S(((254, 20), (282, 62)), 3.5, color=ORANGE))),
    "notify": Glyph((F(_disc(284, 30, 7), color=PINK),
                     S(_disc(284, 30, 13, 20) + ((297, 30),), 2, color=0xB04A8E))),
    "bell": Glyph((F(_bell(), color=YELLOW), F(_disc(292, 51, 3), color=YELLOW))),
    "hat": Glyph((F(((86, 66), (124, 66), (105, 22)), color=PINK),
                  S(((95, 48), (115, 48)), 5, color=YELLOW),
                  F(_disc(105, 20, 6), color=MINT))),
    "confetti": Glyph(tuple(F(_rect_poly(x, y, 5, 9, r), color=c) for x, y, r, c in
                            ((40, 38, 20, MINT), (284, 30, -30, LAVENDER), (262, 118, 15, PINK),
                             (48, 124, -20, BLUE), (160, 20, 40, YELLOW)))
                      + (F(_disc(300, 80, 3.5), color=ORANGE),)),
    "flame": Glyph((F(_flame(True), color=ORANGE), F(_flame(False), color=YELLOW, only="color"),
                    F(_flame(False), erase=True, only="mono"))),          # hollow core on 1-bit screens
    "dust": Glyph((F(_ellipse(105, 146, 26, 4), color=0x5C4420, only="color"),
                   F(_ellipse(215, 146, 26, 4), color=0x5C4420, only="color"),
                   F(_disc(58, 150, 6), color=BEZEL), F(_disc(70, 157, 3.5), color=BEZEL),
                   F(_disc(252, 150, 6), color=BEZEL), F(_disc(264, 157, 3.5), color=BEZEL))),
}
for _d, _lines in _DIGITS.items():
    GLYPHS["d" + _d] = Glyph(tuple(S(l, 3.5) for l in _lines))


# ---------------------------------------------------------------------------
# MOODS -- set 1 (the PDF) and set 2 (the canvas)
# ---------------------------------------------------------------------------

HAPPY_EYE = Eye(shape="arc", y=-8, w=66, h=46, stroke=22)

MOODS: dict[str, Pose] = {
    # ----- set 1 -----
    "neutral": pose(AMBER),
    "happy": pose(YELLOW, HAPPY_EYE),
    "excited": pose(PINK, Eye(shape="star", w=86, h=86),
                    accs=(g("sparkle", 40, 40, 0.75, 0xB8479A), g("sparkle", 285, 136, 0.75, 0xB8479A))),
    "love": pose(RED, Eye(shape="heart", w=84, h=78), blink=None),
    "curious": pose(MINT, Eye(w=62, h=72, r=24, y=9, tilt=-4),
                    right=Eye(w=82, h=108, r=30, y=-9, tilt=-4)),
    "listening": pose(AMBER, Eye(w=76, h=76, r=30), face_tilt=6, accs=(g("waves", 282, 85, 0.9, 0x8A6526),)),
    "surprised": pose(PALE, Eye(w=82, h=104, r=34), blink=None),
    "thinking": pose(LAVENDER, Eye(x=14, y=-22, w=62, h=72, r=24),
                     right=Eye(x=14, y=-22, w=62, h=72, r=24), accs=(Acc(kind="dots", x=160, y=135),)),
    "sleepy": pose(SLEEPY, lid(89, 89, y=4, w=76), blink=(6000, 9000),
                   accs=(g("zz", 268, 46, 1.0),)),
    "sad": pose(BLUE, Eye(w=80, h=82, r=24, y=11, lid_out=16)),
    "annoyed": pose(ORANGE, Eye(w=82, h=75, r=18, y=5, lid_in=17)),
    "dizzy": pose(LIME, Eye(shape="spiral", w=72, h=72, stroke=7), motion="spin", blink=None),
    # ----- set 2 -----
    "startled": pose(STARTLE, Eye(x=-17, y=-11, w=32, h=32, r=16), motion="shake", blink=None,
                     accs=(g("ticks_wide"),)),
    "grumpy": pose(0xD9825A, lid(66, 82), blink=(4000, 7000)),
    "lonely": pose(0x5E7FAE, Eye(y=17, w=50, h=60, r=22), accs=(g("drop", 105, 140, 1.0, 0x9FC0EC),)),
    "bored": pose(0xB3A892, lid(85, 85, x=24), right=lid(85, 85, x=24)),   # both eyes stare the same way
    "hungry": pose(0xC98A2E, Eye(x=7, y=11, w=68, h=40, r=20), right=Eye(x=13, y=11, w=76, h=48, r=24),
                   accs=(g("drop", 262, 114, 0.8, 0xE6B863),)),
    "smug": pose(0xF2B63C, lid(88, 76), accs=(g("sparkle", 274, 44, 1.0, PALE),)),
    "playful": pose(0x4FD8FF, Eye(shape="arc", y=-9, w=62, h=44, stroke=22), right=Eye(w=76, h=98, r=30),
                    blink=None),
    "shy": pose(0xFFA3B5, Eye(x=19, y=12, w=56, h=70, r=24), right=Eye(x=19, y=12, w=56, h=70, r=24),
                accs=(g("blush"),)),
    "confused": pose(0x9BE1E8, Eye(x=-1, w=76, h=98, r=30), right=Eye(y=11, w=62, h=36, r=16), face_tilt=-6),
    "queasy": pose(0x7FCB6A, Eye(y=12, w=70, h=64, r=18, tilt=-4, wave=8), motion="wave"),
    "laughing": pose(0xFFEB7A, Eye(shape="arc", y=-6, w=58, h=38, stroke=22), motion="bounce", blink=None,
                     accs=(g("laugh_ticks", color=0xFFEB7A), g("drop", 254, 98, 0.75, 0xBFE9FF))),
    "focused": pose(CREAM, Eye(w=70, h=46, r=18), motion="still", blink=(8000, 10000)),
}

# ---------------------------------------------------------------------------
# INFO STATES -- set 1 and set 2
# ---------------------------------------------------------------------------

STATES: dict[str, Pose] = {
    # ----- set 1 -----
    "sunny": pose(AMBER, accs=(g("shades"), g("sun", 290, 30, 1.0, YELLOW))),
    "late_night": pose(0x7E6BB0, lid(89, 89, y=4, w=76), level=0.55, blink=(6000, 9000),
                       accs=(g("moon", 292, 32, 1.0, 0xE8E0B0), g("zz", 268, 58, 0.7))),
    "rain": pose(BLUE, Eye(w=72, h=82, r=28), accs=(g("rain", color=0x5F86C2),)),
    "hot": pose(0xFF9A2E, Eye(w=72, h=54, r=26, y=4), accs=(g("drop", 265, 26, 1.1, 0x9FC8FF),)),
    "timer_running": pose(AMBER, Eye(y=-6), motion="still",
                          accs=(Acc(kind="bar", x=70, y=140, size=180, value=0.6),)),
    "timer_done": pose(AMBER, Eye(x=-7, w=82, h=108, r=34), right=Eye(x=-6, w=82, h=108, r=34),
                       motion="shake", blink=None, accs=(g("bang", 282, 46, 1.0),)),
    "battery_low": pose(0x7A5528, lid(89, 89, y=4), level=0.45, blink=(6000, 9000),
                        accs=(g("battery", 286, 28, 1.0, 0xE6E0D6),)),
    "no_wifi": pose(AMBER, Eye(w=72, h=86, r=28), right=Eye(w=58, h=62, r=24, y=7),
                    accs=(g("question", 282, 60, 1.0),)),
    # ----- set 2 -----
    "charging": pose(YELLOW, HAPPY_EYE, accs=(g("bolt", 274, 44, 1.0, 0x8CE28C),
                                             Acc(kind="bar", x=70, y=140, size=180, value=0.4, color=0x8CE28C))),
    "shutting_down": pose(0x9A7230, Eye(shape="cross", w=34, h=34, stroke=10), level=0.85, motion="still",
                          blink=None),
    "cold": pose(0xBFE3FF, Eye(w=62, h=82, r=26), motion="jitter",
                 accs=(g("snowflake", 276, 42, 1.0, 0xDDEFFF), g("shiver"))),
    "now_playing": pose(AMBER, Eye(y=-6), motion="bob", accs=(g("notes"),)),
    "phone_lost": pose(AMBER, Eye(x=-32, w=76, h=96, r=30), right=Eye(x=-32, w=62, h=78, r=26),
                       motion="dart", accs=(g("bt_off"),)),
    "notification": pose(AMBER, Eye(x=13, y=-9, w=68, h=86, r=28), right=Eye(x=14, y=-11, w=74, h=94, r=30),
                         accs=(g("notify"),)),
    "buddy_nearby": pose(AMBER, Eye(x=32, w=62, h=78, r=26), right=Eye(x=32, w=76, h=96, r=30),
                         accs=(g("waves", 294, 85, 1.0, MINT),)),
    "alarm": pose(PALE, Eye(x=-2, w=86, h=112, r=36), motion="shake", blink=None,
                  accs=(g("bell"), g("alarm_ticks", color=PALE))),
    "birthday": pose(YELLOW, HAPPY_EYE, accs=(g("hat"), g("confetti"))),
    "streak": pose(0xF2B63C, lid(88, 76), accs=(g("flame"), Acc(kind="number", x=280, y=34, size=1.0,
                                                                  value=7, color=YELLOW))),
    "walking": pose(AMBER, Eye(y=-8), motion="bob", accs=(g("dust"),)),
    "updating": pose(LAVENDER, Eye(x=4, y=-19, w=58, h=72, r=24), motion="still",
                     accs=(Acc(kind="spinner", x=160, y=132, size=14),)),
}

# ---------------------------------------------------------------------------
# REACTION CLIPS (set 2 "Reactions" sheet)
# ---------------------------------------------------------------------------

_N = MOODS["neutral"]
_SLEEPY = MOODS["sleepy"]


def _p(base: Pose, eye: Eye, right: Optional[Eye] = None, **kw) -> Pose:
    """Copy `base` with new eyes (right mirrors left unless given) and any field overrides."""
    return replace(base, left=eye, right=mirror(eye) if right is None else right, **kw)


CLIPS: dict[str, Clip] = {
    # Off -> thin line -> tall stretch -> wide squash -> rest. ~480 ms.
    "wake": Clip((
        Key(0, _p(_N, Eye(w=66, h=0, r=0))),
        Key(80, _p(_N, Eye(w=66, h=8, r=4)), "out"),
        Key(220, _p(_N, Eye(w=50, h=134, r=24)), "out"),
        Key(340, _p(_N, Eye(w=90, h=66, r=30)), "inout"),
        Key(480, _N, "back"),
    )),
    # Press -> happy arcs -> bounce -> hold -> back to rest.
    "pet": Clip((
        Key(60, _p(_N, Eye(y=9, w=86, h=64, r=28)), "out"),
        Key(160, MOODS["happy"], "out"),
        Key(400, _p(MOODS["happy"], replace(HAPPY_EYE, y=-16)), "out"),
        Key(560, MOODS["happy"], "back"),
        Key(1300, MOODS["happy"], "linear"),
        Key(1500, _N, "inout"),
    )),
    # Played when the IMU sees the landing after a free fall (Startled holds during the fall).
    "land": Clip((
        Key(30, _p(MOODS["startled"], Eye(y=40, w=98, h=26, r=13), motion="still", accs=()), "out"),
        Key(110, _p(MOODS["startled"], Eye(y=-11, w=46, h=120, r=22), motion="still", accs=()), "out"),
        Key(230, _p(MOODS["surprised"], Eye(x=-3, w=80, h=110, r=34)), "back"),
        Key(1000, _p(MOODS["surprised"], Eye(x=-3, w=80, h=110, r=34)), "linear"),
        Key(1230, _N, "inout"),
    )),
    # Held upside down: eyes slide to the down edge, pile up, protest. Holds until flipped back.
    # (On the keychain the top ~15 design px are off-screen, so the pile sits at y >= 11.)
    "flip": Clip((
        Key(150, _p(_N, Eye(y=-36, w=70, h=70, r=28)), "inout"),
        Key(300, _p(_N, Eye(y=-54, w=86, h=40, r=20), color=0xFF9A50), "out"),
        Key(800, _p(MOODS["annoyed"], Eye(y=-50, w=80, h=-44, r=10, lid_in=16), motion="shake",
                    accs=(g("ticks_top", color=ORANGE),)), "inout"),
    ), hold=True),
    # Flipped back: drop home with a bounce.
    "unflip": Clip((
        Key(120, _p(_N, Eye(y=23, w=82, h=84, r=30)), "out"),
        Key(370, _N, "back"),
    )),
    # Squeeze shut, stretch tall, droop lower, doze.
    "yawn": Clip((
        Key(120, _SLEEPY, "inout"),
        Key(320, _p(_SLEEPY, Eye(shape="arc", y=14, w=62, h=-14, stroke=12), accs=()), "inout"),
        Key(720, _p(_SLEEPY, Eye(y=-5, w=54, h=108, r=27), color=0xA596D9, accs=()), "inout"),
        Key(1320, _p(_SLEEPY, lid(100, 100, r=20), accs=()), "inout"),
        Key(1920, _p(_SLEEPY, lid(100, 100, r=20)), "linear"),
    )),
}


def all_poses() -> dict[str, Pose]:
    """Every named pose: moods, then info states, then clip keys as "clip.N".

    Returns: an ordered dict name -> Pose. This order is the C++ pose id order.
    """
    out: dict[str, Pose] = {}
    out.update(MOODS)
    out.update(STATES)
    for cname, clip in CLIPS.items():
        for i, k in enumerate(clip.keys):
            out[f"{cname}.{i}"] = k.pose
    return out
