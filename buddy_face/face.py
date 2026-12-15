"""
face.py -- reference renderer + animation player for the buddy faces.

This is the Python twin of firmware/lib/buddy_face/buddy_face.cpp. Both use
the SAME algorithm step for step, so what the desktop sim shows is what the
OLED shows. tests/compare.py checks that they agree pixel for pixel.

Pipeline for one frame:

    Player.update(now_ms)        -> Pose   (mood + clip + motion + gaze + blink)
    draw_pose(canvas, target, pose, now_ms)
        eye_outline(...)         -> polygons/polylines in design units
        to_px(...)               -> pixel coordinates for this screen
        fill_polygon(...)        -> horizontal spans
        canvas.span(y, x0, x1)   -> pixels (1-bit page buffer or RGB)

Everything up to the last step is screen-independent. The canvas is the only
part that knows whether the screen is a 1-bit SSD1306 or a color TFT.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from typing import Optional

from .expressions import (ACC_KINDS, CLIPS, FACE_CENTER, GLYPHS, HOME_L, HOME_R, MOODS, STATES,
                          Acc, Eye, Pose)

# Curve resolution. The C++ port uses the exact same numbers.
SEG_CORNER = 8     # line segments per rounded corner
SEG_DISC = 16      # points on a small filled circle (dots, spinner)
SEG_ARC = 16       # segments along a happy-arc curve
SEG_SPIRAL = 64    # segments along a spiral
SEG_STAR = 6       # points per edge of a 4-point star
SEG_HEART = 40     # points around a heart
SEG_WAVE = 10      # segments along a wavy top edge
SPIRAL_TURNS = 2.75
HEART_YMIN, HEART_YMAX = -11.92, 17.0   # bounds of the classic heart curve

BG = -1            # "paint background" color sentinel (C++: 0xFF000000)
TRANSITION_MS = 250


# ---------------------------------------------------------------------------
# Targets and canvases
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class Target:
    """Describes one physical screen.

    name    : label for logs.
    width   : screen width in pixels.
    height  : screen height in pixels.
    scale   : pixels per design unit (design face is 320 x 170).
    ox, oy  : pixel offset added after scaling (moves the face on the screen).
    mono    : True for 1-bit screens (SSD1306). Colors collapse to on/off.
    bg      : background color for color screens (0xRRGGBB).
    glow    : draw the soft halo behind the eyes (color screens only).
    """
    name: str
    width: int
    height: int
    scale: float
    ox: float
    oy: float
    mono: bool
    bg: int = 0x000000
    glow: bool = False


# Keychain: 128x64 SSD1306. Scale 0.4 maps the 320-wide design to 128 px.
# oy = -6 lifts the face so the tops of the eyes reach into the yellow band
# (rows 0-15) of a two-tone panel, like the reference video.
KEYCHAIN = Target("keychain", 128, 64, 0.4, 0.0, -6.0, mono=True)

# Desk Buddy: LilyGO T-Display-S3, 320x170 color, landscape. 1:1 with the design.
DESK = Target("desk", 320, 170, 1.0, 0.0, 0.0, mono=False, bg=0x121215, glow=True)


class MonoCanvas:
    """A 1-bit framebuffer in the SSD1306's native memory layout.

    The SSD1306 stores the screen as `height / 8` horizontal "pages". Each byte
    is one column of 8 vertical pixels inside a page; bit 0 is the top pixel.
    So pixel (x, y) lives in byte  x + (y // 8) * width,  bit  y % 8.
    Adafruit_SSD1306's getBuffer() uses this exact layout, so firmware can
    render straight into it.

    Attributes
      width, height : size in pixels.
      buf           : bytearray of width * height / 8 bytes (1024 for 128x64).
    """

    def __init__(self, width: int, height: int):
        self.width, self.height = width, height
        self.buf = bytearray(width * height // 8)

    def clear(self) -> None:
        """Turn every pixel off."""
        for i in range(len(self.buf)):
            self.buf[i] = 0

    def span(self, y: int, x0: int, x1: int, color: int) -> None:
        """Paint pixels x0..x1 (inclusive) on row y.

        Args:
          y      : row, already clipped to the screen.
          x0, x1 : first and last column, already clipped.
          color  : BG turns the pixels off; any other value turns them on.
        """
        base = (y >> 3) * self.width
        bit = 1 << (y & 7)
        if color == BG:
            mask = 0xFF ^ bit
            for x in range(x0, x1 + 1):
                self.buf[base + x] &= mask
        else:
            for x in range(x0, x1 + 1):
                self.buf[base + x] |= bit

    def get(self, x: int, y: int) -> bool:
        """Return True if pixel (x, y) is on."""
        return bool(self.buf[x + (y >> 3) * self.width] & (1 << (y & 7)))


class RgbCanvas:
    """A 24-bit color framebuffer (for the Desk Buddy preview).

    Attributes
      width, height : size in pixels.
      bg            : background color 0xRRGGBB.
      px            : bytearray of width * height * 3 (R, G, B per pixel).
    """

    def __init__(self, width: int, height: int, bg: int):
        self.width, self.height, self.bg = width, height, bg
        self.px = bytearray(width * height * 3)
        self.clear()

    def clear(self) -> None:
        """Fill the whole screen with the background color."""
        r, g, b = (self.bg >> 16) & 255, (self.bg >> 8) & 255, self.bg & 255
        self.px[:] = bytes((r, g, b)) * (self.width * self.height)

    def span(self, y: int, x0: int, x1: int, color: int) -> None:
        """Paint pixels x0..x1 on row y with `color` (BG = background)."""
        c = self.bg if color == BG else color
        rgb = bytes(((c >> 16) & 255, (c >> 8) & 255, c & 255))
        i = (y * self.width + x0) * 3
        self.px[i:i + (x1 - x0 + 1) * 3] = rgb * (x1 - x0 + 1)


# ---------------------------------------------------------------------------
# Small math helpers
# ---------------------------------------------------------------------------

def lerp(a: float, b: float, t: float) -> float:
    """Linear interpolation: a at t=0, b at t=1 (t outside 0..1 extrapolates)."""
    return a + (b - a) * t


def mix_color(a: int, b: int, t: float) -> int:
    """Blend two 0xRRGGBB colors channel by channel; t=0 -> a, t=1 -> b.
    Channels are clamped to 0..255 so overshooting eases stay valid."""
    out = 0
    for sh in (16, 8, 0):
        ca, cb = (a >> sh) & 255, (b >> sh) & 255
        v = int(math.floor(ca + (cb - ca) * t + 0.5))
        out |= max(0, min(255, v)) << sh
    return out


def ease(kind: str, t: float) -> float:
    """Map linear progress t (0..1) through an easing curve.

    Args:
      kind : "inout", "out", "back" or "linear" (see expressions.EASES).
      t    : progress, clamped to 0..1.
    Returns: eased progress. "back" briefly exceeds 1 (about 1.1) before settling.
    """
    t = max(0.0, min(1.0, t))
    if kind == "linear":
        return t
    if kind == "out":
        return 1 - (1 - t) ** 3
    if kind == "back":
        c1 = 1.0                     # overshoot strength (~10 %)
        c3 = c1 + 1
        return 1 + c3 * (t - 1) ** 3 + c1 * (t - 1) ** 2
    # "inout" (cubic)
    return 4 * t * t * t if t < 0.5 else 1 - ((-2 * t + 2) ** 3) / 2


def rotate(pts: list, cx: float, cy: float, deg: float) -> list:
    """Rotate points around (cx, cy) by `deg` degrees (+ = clockwise on screen).

    Args: pts -- list of (x, y). Returns: a new list of (x, y)."""
    if deg == 0:
        return pts
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    return [(cx + (x - cx) * c - (y - cy) * s, cy + (x - cx) * s + (y - cy) * c) for (x, y) in pts]


# ---------------------------------------------------------------------------
# Shape builders (design units). Each returns a list of (x, y) points.
# ---------------------------------------------------------------------------

def round_rect(cx: float, cy: float, w: float, h: float, r: float, wave: float = 0.0, phase: float = 0.0) -> list:
    """Outline of a rounded rectangle, clockwise starting at the top-left corner.

    Args:
      cx, cy : center.
      w, h   : size (negative values are treated as 0).
      r      : corner radius, clamped to half the smaller side.
      wave   : if non-zero, the flat top edge wobbles with this amplitude.
      phase  : radians; animates the wobble.
    Returns: list of points (4 * (SEG_CORNER + 1), plus SEG_WAVE - 1 when wavy).
    """
    w, h = max(w, 0.0), max(h, 0.0)
    r = max(0.0, min(r, w / 2, h / 2))
    x0, x1, y0, y1 = cx - w / 2, cx + w / 2, cy - h / 2, cy + h / 2
    corners = ((x0 + r, y0 + r, 180.0), (x1 - r, y0 + r, 270.0), (x1 - r, y1 - r, 0.0), (x0 + r, y1 - r, 90.0))
    pts = []
    for i, (ccx, ccy, a0) in enumerate(corners):
        for k in range(SEG_CORNER + 1):
            a = math.radians(a0 + 90.0 * k / SEG_CORNER)
            pts.append((ccx + r * math.cos(a), ccy + r * math.sin(a)))
        if i == 0 and wave != 0.0:
            # wobble along the flat part of the top edge; fades to 0 at both ends
            for k in range(1, SEG_WAVE):
                u = k / SEG_WAVE
                pts.append((x0 + r + u * (w - 2 * r),
                            y0 + wave * math.sin(2 * math.pi * u + phase) * math.sin(math.pi * u)))
    return pts


def clip_below(pts: list, ax: float, ay: float, bx: float, by: float) -> list:
    """Cut a polygon with a straight line and keep only the part BELOW it.

    This is how eyelids work: the line runs from the outer top corner (ax, ay)
    to the inner top corner (bx, by); everything above it is sliced off.
    Uses the Sutherland-Hodgman algorithm for one clip edge.

    Args:
      pts            : polygon points.
      ax, ay, bx, by : two points on the lid line (ax != bx).
    Returns: the clipped polygon (may be empty if the lid covers everything).
    """
    if ax == bx:
        return pts
    slope = (by - ay) / (bx - ax)

    def side(p):  # >= 0 means on or below the line (y grows downward)
        return (p[1] - ay) - slope * (p[0] - ax)

    out = []
    n = len(pts)
    for i in range(n):
        p, q = pts[i], pts[(i + 1) % n]
        sp, sq = side(p), side(q)
        if sp >= 0:
            out.append(p)
        if (sp >= 0) != (sq >= 0):
            t = sp / (sp - sq)
            out.append((p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t))
    return out


def arc_points(cx: float, cy: float, w: float, h: float) -> list:
    """Center line of the happy-eye arc: a quadratic Bezier.

    Ends at (cx -/+ w/2, cy + h/2), control point at (cx, cy - h/2), so the
    curve's peak passes through (cx, cy). Negative h gives a U instead of a ^.
    Returns: SEG_ARC + 1 points.
    """
    p0 = (cx - w / 2, cy + h / 2)
    p1 = (cx, cy - h / 2)
    p2 = (cx + w / 2, cy + h / 2)
    out = []
    for k in range(SEG_ARC + 1):
        t = k / SEG_ARC
        u = 1 - t
        out.append((u * u * p0[0] + 2 * u * t * p1[0] + t * t * p2[0],
                    u * u * p0[1] + 2 * u * t * p1[1] + t * t * p2[1]))
    return out


def star_points(cx: float, cy: float, w: float, h: float) -> list:
    """A 4-point sparkle with curved, pinched sides. Returns 4 * SEG_STAR points."""
    a, b = w / 2, h / 2
    tips = ((a, 0.0), (0.0, b), (-a, 0.0), (0.0, -b))
    k = 0.14
    out = []
    for i in range(4):
        p0, p2 = tips[i], tips[(i + 1) % 4]
        sx = 1.0 if (p0[0] + p2[0]) > 0 else -1.0
        sy = 1.0 if (p0[1] + p2[1]) > 0 else -1.0
        p1 = (k * sx * a, k * sy * b)
        for j in range(SEG_STAR):
            t = j / SEG_STAR
            u = 1 - t
            out.append((cx + u * u * p0[0] + 2 * u * t * p1[0] + t * t * p2[0],
                        cy + u * u * p0[1] + 2 * u * t * p1[1] + t * t * p2[1]))
    return out


def heart_points(cx: float, cy: float, w: float, h: float) -> list:
    """The classic parametric heart, fitted into a w x h box. Returns SEG_HEART points."""
    mid = (HEART_YMIN + HEART_YMAX) / 2
    span = HEART_YMAX - HEART_YMIN
    out = []
    for k in range(SEG_HEART):
        t = 2 * math.pi * k / SEG_HEART
        x = 16 * math.sin(t) ** 3
        y = -(13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t))
        out.append((cx + x / 32 * w, cy + (y - mid) / span * h))
    return out


def spiral_points(cx: float, cy: float, w: float, h: float, stroke: float) -> list:
    """Center line of an Archimedean spiral from the middle outward. Returns SEG_SPIRAL + 1 points."""
    rx = max(w / 2 - stroke / 2, 0.0)
    ry = max(h / 2 - stroke / 2, 0.0)
    out = []
    for k in range(SEG_SPIRAL + 1):
        u = k / SEG_SPIRAL
        a = u * SPIRAL_TURNS * 2 * math.pi
        out.append((cx + rx * u * math.cos(a), cy + ry * u * math.sin(a)))
    return out


def disc_points(cx: float, cy: float, r: float) -> list:
    """A circle as a SEG_DISC-sided polygon."""
    return [(cx + r * math.cos(2 * math.pi * k / SEG_DISC), cy + r * math.sin(2 * math.pi * k / SEG_DISC))
            for k in range(SEG_DISC)]


# ---------------------------------------------------------------------------
# Eye geometry
# ---------------------------------------------------------------------------

def eye_outline(e: Eye, home: tuple, side: int, phase: float = 0.0) -> list:
    """Turn one Eye into drawable pieces, in design units.

    Args:
      e     : the Eye.
      home  : (x, y) home center for this eye (HOME_L or HOME_R).
      side  : -1 for the left eye, +1 for the right eye. "Outer" lid = this direction.
      phase : wave animation phase in radians (Queasy).
    Returns: list of ("fill", points) or ("stroke", points, width) tuples.
             Tilt is already applied.
    """
    cx, cy = home[0] + e.x, home[1] + e.y
    parts = []
    if e.shape == "rect":
        h = abs(e.h)                     # negative h = upside down (lids end up at the bottom)
        pts = round_rect(cx, cy, e.w, h, e.r, e.wave, phase)
        if e.lid_out > 0 or e.lid_in > 0:
            top = cy - h / 2
            ax, bx = cx + side * e.w / 2, cx - side * e.w / 2      # outer x, inner x
            pts = clip_below(pts, ax, top + e.lid_out, bx, top + e.lid_in)
        if e.h < 0:
            pts = [(x, 2 * cy - y) for (x, y) in pts]
        parts.append(("fill", pts))
    elif e.shape == "arc":
        parts.append(("stroke", arc_points(cx, cy, e.w, e.h), e.stroke))
    elif e.shape == "star":
        parts.append(("fill", star_points(cx, cy, e.w, e.h)))
    elif e.shape == "heart":
        parts.append(("fill", heart_points(cx, cy, e.w, e.h)))
    elif e.shape == "spiral":
        parts.append(("stroke", spiral_points(cx, cy, e.w, e.h, e.stroke), e.stroke))
    elif e.shape == "cross":
        parts.append(("stroke", [(cx - e.w / 2, cy - e.h / 2), (cx + e.w / 2, cy + e.h / 2)], e.stroke))
        parts.append(("stroke", [(cx + e.w / 2, cy - e.h / 2), (cx - e.w / 2, cy + e.h / 2)], e.stroke))
    if e.tilt != 0:
        parts = [(p[0], rotate(p[1], cx, cy, e.tilt)) + p[2:] for p in parts]
    return parts


# ---------------------------------------------------------------------------
# Rasterizing
# ---------------------------------------------------------------------------

def to_px(pts: list, pose: Pose, target: Target) -> list:
    """Design units -> screen pixels for this pose and screen.

    Applies, in order: the face tilt around FACE_CENTER, the face shift
    (pose.dx, pose.dy), then the target's scale and offset.
    Returns: a new list of (x, y) in pixels (floats).
    """
    pts = rotate(pts, FACE_CENTER[0], FACE_CENTER[1], pose.face_tilt)
    s = target.scale
    return [((x + pose.dx) * s + target.ox, (y + pose.dy) * s + target.oy) for (x, y) in pts]


SUB = 16   # sub-pixel grid: polygon points are snapped to 1/16 px before filling


def fill_polygon(canvas, pts: list, color: int) -> None:
    """Fill a polygon (pixel coordinates) using the even-odd rule.

    For every pixel row we intersect the row's center line (y + 0.5) with every
    edge, sort the crossings, and paint between pairs. A pixel is painted when
    its center lies inside the polygon. This is the classic scanline fill.

    Points are first snapped to a 1/16-pixel grid and the crossings are worked
    out with whole numbers only. That makes the result exact: when an edge
    passes precisely through a pixel center (it happens with simple slopes like
    the Sad lid), Python and the ESP32 make the same call instead of rounding
    differently.

    Args:
      canvas : MonoCanvas / RgbCanvas (anything with width, height, span()).
      pts    : polygon points in pixels (floats).
      color  : 0xRRGGBB, or BG.
    """
    n = len(pts)
    if n < 3:
        return
    q = [(math.floor(x * SUB + 0.5), math.floor(y * SUB + 0.5)) for (x, y) in pts]
    half = SUB // 2
    ys = [p[1] for p in q]
    y_start = max(0, -((half - min(ys)) // SUB))          # ceil((min - half) / SUB)
    y_end = min(canvas.height - 1, (max(ys) - half) // SUB)
    for y in range(y_start, y_end + 1):
        sy = y * SUB + half                                # row center, in grid units
        xs = []
        j = n - 1
        for i in range(n):
            xi, yi = q[i]
            xj, yj = q[j]
            if (yi <= sy < yj) or (yj <= sy < yi):
                d = yj - yi
                num = xi * d + (sy - yi) * (xj - xi) - half * d
                den = SUB * d
                if den < 0:
                    num, den = -num, -den
                xs.append(-((-num) // den))                # first pixel whose center is right of the crossing
            j = i
        xs.sort()
        for k in range(0, len(xs) - 1, 2):
            a = max(xs[k], 0)
            b = min(xs[k + 1] - 1, canvas.width - 1)
            if b >= a:
                canvas.span(y, a, b, color)


STROKE_MAX_PTS = 96      # longest polyline (the spiral uses 65 points)
STROKE_LIMIT = 512.0     # points and half widths are clamped to +-512 px (same as the C++)


def _narrow_linear(a: int, lo: int, hi: int, ulo: int, uhi: int):
    """Narrow [ulo, uhi] to the whole numbers u with lo <= a*u <= hi.

    Returns (ulo, uhi), or None when nothing is left.
    """
    if a == 0:
        return (ulo, uhi) if lo <= 0 <= hi and ulo <= uhi else None
    if a < 0:                       # a*u in [lo, hi]  <=>  (-a)*u in [-hi, -lo]
        a, lo, hi = -a, -hi, -lo
    ulo = max(ulo, -((-lo) // a))   # ceil(lo / a)
    uhi = min(uhi, hi // a)         # floor(hi / a)
    return (ulo, uhi) if ulo <= uhi else None


def _capsule_row(cap: tuple, h: int, sy: int):
    """x range (1/16 px, inclusive, whole numbers) that one capsule covers on row line y = sy.

    A point is covered when its distance to the segment is <= h, which is the union of
    the two round ends and the straight part (0 <= dot <= l2 and |cross| <= h * length).
    Returns (xlo, xhi), or None when the capsule misses this row.
    """
    ax, ay, bx, by, dx, dy, l2, m = cap[:8]
    lo = hi = None
    for ex, ey in ((ax, ay), (bx, by)):
        ry = sy - ey
        if -h <= ry <= h:
            r = math.isqrt(h * h - ry * ry)
            lo = ex - r if lo is None else min(lo, ex - r)
            hi = ex + r if hi is None else max(hi, ex + r)
    if l2 > 0:
        ry = sy - ay
        big = 1 << 62
        u = _narrow_linear(dx, -ry * dy, l2 - ry * dy, -big, big)
        if u is not None:
            u = _narrow_linear(dy, ry * dx - m, ry * dx + m, u[0], u[1])
        if u is not None:
            lo = ax + u[0] if lo is None else min(lo, ax + u[0])
            hi = ax + u[1] if hi is None else max(hi, ax + u[1])
    return None if lo is None else (lo, hi)


def stroke_polyline(canvas, pts: list, width: float, color: int) -> None:
    """Draw a thick polyline with round joins and caps (pixel coordinates).

    Every segment, widened by half the width on all sides with round ends, is a
    "capsule"; the stroke is the union of its capsules. For each pixel row we work
    out exactly which pixel centers each capsule covers (one run, since a capsule
    is convex), merge the runs, and paint each merged run once. All the math is in
    whole numbers on the 1/16 px grid, so the C++ renderer matches bit for bit.

    Args:
      canvas : target canvas.
      pts    : polyline points in pixels.
      width  : line thickness in pixels.
      color  : 0xRRGGBB or BG.
    """
    if not pts:
        return
    pts = pts[:STROKE_MAX_PTS]
    half = SUB // 2
    h = math.floor(min(max(width / 2, 0.0), STROKE_LIMIT) * SUB + 0.5)
    if h <= 0:
        return
    lim = STROKE_LIMIT
    q = [(math.floor(min(max(x, -lim), lim) * SUB + 0.5), math.floor(min(max(y, -lim), lim) * SUB + 0.5))
         for (x, y) in pts]
    segs = list(zip(q, q[1:])) or [(q[0], q[0])]     # a single point becomes one round dot
    caps = []
    for (ax, ay), (bx, by) in segs:
        dx, dy = bx - ax, by - ay
        l2 = dx * dx + dy * dy
        caps.append((ax, ay, bx, by, dx, dy, l2, math.isqrt(h * h * l2), min(ay, by) - h, max(ay, by) + h))
    y_start = max(0, -((half - min(c[8] for c in caps)) // SUB))   # ceil((ylo - half) / SUB)
    y_end = min(canvas.height - 1, (max(c[9] for c in caps) - half) // SUB)
    for y in range(y_start, y_end + 1):
        sy = y * SUB + half
        runs = []
        for cap in caps:
            if sy < cap[8] or sy > cap[9]:
                continue
            r = _capsule_row(cap, h, sy)
            if r is None:
                continue
            a = max(-((half - r[0]) // SUB), 0)              # first pixel whose center is inside
            b = min((r[1] - half) // SUB, canvas.width - 1)   # last one
            if a <= b:
                runs.append((a, b))
        runs.sort()
        i = 0
        while i < len(runs):                                  # merge runs that overlap or touch
            a, b = runs[i]
            i += 1
            while i < len(runs) and runs[i][0] <= b + 1:
                b = max(b, runs[i][1])
                i += 1
            canvas.span(y, a, b, color)


def draw_part(canvas, target: Target, pose: Pose, part: tuple, color: int) -> None:
    """Draw one ("fill", pts) / ("stroke", pts, width) piece given in design units."""
    pts = to_px(part[1], pose, target)
    if part[0] == "fill":
        fill_polygon(canvas, pts, color)
    else:
        stroke_polyline(canvas, pts, part[2] * target.scale, color)


# ---------------------------------------------------------------------------
# Drawing a whole pose
# ---------------------------------------------------------------------------

def _shade(target: Target, pose: Pose, color: int) -> int:
    """Apply the pose's brightness on color screens (fade toward the background)."""
    if target.mono or color == BG:
        return color
    return mix_color(target.bg, color, max(0.0, min(1.0, pose.level)))


def draw_eyes(canvas, target: Target, pose: Pose, phase: float) -> None:
    """Draw both eyes (plus the halo on color screens that ask for it)."""
    if target.glow and not target.mono:
        for k, strength in ((3, 0.10), (2, 0.18), (1, 0.28)):
            col = _shade(target, pose, mix_color(target.bg, pose.color, strength))
            for e, home, side in ((pose.left, HOME_L, -1), (pose.right, HOME_R, 1)):
                big = replace(e, w=e.w + 8 * k, h=e.h + 8 * k, r=e.r + 4 * k, stroke=e.stroke + 6 * k)
                for part in eye_outline(big, home, side, phase):
                    draw_part(canvas, target, pose, part, col)
    col = _shade(target, pose, pose.color)
    for e, home, side in ((pose.left, HOME_L, -1), (pose.right, HOME_R, 1)):
        for part in eye_outline(e, home, side, phase):
            draw_part(canvas, target, pose, part, col)


def draw_glyph(canvas, target: Target, pose: Pose, name: str, ax: float, ay: float, size: float, color: int) -> None:
    """Draw GLYPHS[name] with its origin at (ax, ay), scaled by `size`.

    Part colors: erase parts clear pixels on 1-bit screens and use their own
    dark color (or the background) on color screens; other parts use their own
    color if set, else `color`.
    """
    for part in GLYPHS[name].parts:
        if part.only == "mono" and not target.mono:
            continue
        if part.only == "color" and target.mono:
            continue
        if part.erase:
            col = BG if target.mono or part.color is None else part.color
        else:
            col = part.color if part.color is not None else color
        col = _shade(target, pose, col)
        pts = [(ax + x * size, ay + y * size) for (x, y) in part.pts]
        if part.kind == "fill":
            draw_part(canvas, target, pose, ("fill", pts), col)
        else:
            draw_part(canvas, target, pose, ("stroke", pts, part.width * size), col)


def draw_acc(canvas, target: Target, pose: Pose, acc: Acc, anim_ms: int) -> None:
    """Draw one accessory. See expressions.ACC_KINDS for what x/y/size/value mean."""
    color = acc.color if acc.color is not None else pose.color
    dim = mix_color(target.bg, color, 0.25)
    if acc.kind == "glyph":
        draw_glyph(canvas, target, pose, acc.glyph, acc.x, acc.y, acc.size, color)
    elif acc.kind == "bar":
        length, hh = acc.size, 10.0
        track = round_rect(acc.x + length / 2, acc.y + hh / 2, length, hh, hh / 2)
        if target.mono:
            draw_part(canvas, target, pose, ("stroke", track + [track[0]], 2.5), color)
        else:
            draw_part(canvas, target, pose, ("fill", track), _shade(target, pose, dim))
        fw = length * max(0.0, min(1.0, acc.value))
        if fw > 0:
            bar = round_rect(acc.x + fw / 2, acc.y + hh / 2, fw, hh, hh / 2)
            draw_part(canvas, target, pose, ("fill", bar), _shade(target, pose, color))
    elif acc.kind == "dots":
        lit = (anim_ms // 300) % 3
        for i in range(3):
            r = (5.0 if i == lit else 3.5) * acc.size
            col = color if (i == lit or target.mono) else mix_color(target.bg, color, 0.45)
            draw_part(canvas, target, pose, ("fill", disc_points(acc.x + (i - 1) * 26 * acc.size, acc.y, r)),
                      _shade(target, pose, col))
    elif acc.kind == "spinner":
        rad = acc.size
        if not target.mono:
            ring = disc_points(acc.x, acc.y, rad)
            draw_part(canvas, target, pose, ("stroke", ring + [ring[0]], 5.0), _shade(target, pose, dim))
        a0 = math.radians((anim_ms % 1000) * 0.36)
        arc = [(acc.x + rad * math.cos(a0 + k / 24 * 1.5 * math.pi), acc.y + rad * math.sin(a0 + k / 24 * 1.5 * math.pi))
               for k in range(25)]
        draw_part(canvas, target, pose, ("stroke", arc, 5.0), _shade(target, pose, color))
    elif acc.kind == "number":
        for i, ch in enumerate(str(int(acc.value))):
            draw_glyph(canvas, target, pose, "d" + ch, acc.x + i * 14 * acc.size, acc.y, acc.size, color)


def draw_pose(canvas, target: Target, pose: Pose, anim_ms: int = 0) -> None:
    """Draw a full face onto `canvas`. Does NOT clear it first.

    Args:
      canvas  : MonoCanvas or RgbCanvas sized for `target`.
      target  : the screen description (KEYCHAIN, DESK, ...).
      pose    : the face to draw (usually Player.update()'s result).
      anim_ms : clock for looping details (thinking dots, spinner, wobble).
    """
    phase = 2 * math.pi * (anim_ms % 900) / 900
    draw_eyes(canvas, target, pose, phase)
    for acc in pose.accs:
        draw_acc(canvas, target, pose, acc, anim_ms)


def contrast_for(pose: Pose) -> int:
    """SSD1306 contrast register value (0..255) for a pose's brightness.

    1.0 -> 0xCF (the usual default); lower levels dim the whole panel.
    """
    return int(math.floor(max(0.0, min(1.0, pose.level)) * 0xCF + 0.5))


# ---------------------------------------------------------------------------
# Interpolation
# ---------------------------------------------------------------------------

_EYE_NUM = ("x", "y", "w", "h", "r", "stroke", "lid_out", "lid_in", "tilt", "wave")


def _lerp_eye_fields(a: Eye, b: Eye, t: float, shape: str) -> Eye:
    return Eye(shape, *[lerp(getattr(a, f), getattr(b, f), t) for f in _EYE_NUM])


def squash(e: Eye) -> Eye:
    """The eye flattened to 8 % of its height: what it looks like mid-blink."""
    return replace(e, h=e.h * 0.08, lid_out=e.lid_out * 0.08, lid_in=e.lid_in * 0.08)


def lerp_eye(a: Eye, b: Eye, t: float) -> Eye:
    """Blend two eyes.

    Same shape: every number is blended directly.
    Different shapes (e.g. rect -> heart): the old shape squashes shut during
    the first half, swaps, and the new shape opens during the second half.
    The swap hides inside what looks like a blink, so it never reads as a glitch.
    """
    if a.shape == b.shape:
        return _lerp_eye_fields(a, b, t, a.shape)
    if t < 0.5:
        return _lerp_eye_fields(a, squash(a), t * 2, a.shape)
    return _lerp_eye_fields(squash(b), b, (t - 0.5) * 2, b.shape)


def _same_accs(a: tuple, b: tuple) -> bool:
    return len(a) == len(b) and all(x.kind == y.kind and x.glyph == y.glyph for x, y in zip(a, b))


def lerp_pose(a: Pose, b: Pose, t: float) -> Pose:
    """Blend two whole faces.

    Numbers blend smoothly; things that can't blend (motion type, blink timing)
    switch at the halfway point. Accessories slide if both poses have the same
    list of accessories, otherwise they swap at halfway.

    Args: a, b -- poses; t -- 0 = a, 1 = b (eased values may overshoot).
    Returns: a new Pose.
    """
    if _same_accs(a.accs, b.accs):
        accs = tuple(Acc(x.kind, x.glyph, lerp(x.x, y.x, t), lerp(x.y, y.y, t), lerp(x.size, y.size, t),
                         lerp(x.value, y.value, t), y.color if t >= 0.5 else x.color)
                     for x, y in zip(a.accs, b.accs))
    else:
        accs = a.accs if t < 0.5 else b.accs
    late = t >= 0.5
    return Pose(
        left=lerp_eye(a.left, b.left, t),
        right=lerp_eye(a.right, b.right, t),
        color=mix_color(a.color, b.color, t),
        level=lerp(a.level, b.level, t),
        face_tilt=lerp(a.face_tilt, b.face_tilt, t),
        dx=lerp(a.dx, b.dx, t),
        dy=lerp(a.dy, b.dy, t),
        motion=b.motion if late else a.motion,
        blink=b.blink if late else a.blink,
        accs=accs,
    )


# ---------------------------------------------------------------------------
# Per-frame overlays: motion, gaze, blink
# ---------------------------------------------------------------------------

def blink_factor(e_ms: float) -> float:
    """Height multiplier during a blink, e_ms after it started.

    0-90 ms: closes to 8 %. 90-150 ms: reopens and overshoots to 106 %.
    150-200 ms: settles to 100 %. Outside that window: 1.0.
    """
    if e_ms < 0 or e_ms >= 200:
        return 1.0
    if e_ms < 90:
        u = e_ms / 90
        return 1 - 0.92 * u * u
    if e_ms < 150:
        u = (e_ms - 90) / 60
        return 0.08 + 0.98 * (1 - (1 - u) ** 2)
    return 1.06 - 0.06 * (e_ms - 150) / 50


def wave_at(now: int, period_ms: int, offset: float = 0.0) -> float:
    """sin() of a repeating clock: one full cycle every `period_ms`.

    Taking `now % period_ms` first keeps the angle small, so the result stays
    exact even after millis() has been running for days (floats lose precision
    on big numbers, and the ESP32 only has a fast single-precision FPU).
    """
    return math.sin(2 * math.pi * (now % period_ms) / period_ms + offset)


def apply_motion(p: Pose, now: int) -> Pose:
    """Add the pose's procedural motion (see expressions.MOTIONS) for time `now`.

    Args: p -- the base pose; now -- current time in ms.
    Returns: a new Pose with dx/dy (or eye tilt, for spin) adjusted.
    """
    m = p.motion
    if m == "drift":
        return replace(p, dx=p.dx + 2.0 * wave_at(now, 3700), dy=p.dy + 1.5 * wave_at(now, 5300, 1.0))
    if m == "shake":
        return replace(p, dx=p.dx + 3.0 * wave_at(now, 47), dy=p.dy + 2.0 * wave_at(now, 61, 0.5))
    if m == "jitter":
        return replace(p, dx=p.dx + (2.5 if (now // 45) % 2 else -2.5))
    if m == "bob":
        return replace(p, dy=p.dy + 5.0 * wave_at(now, 500))
    if m == "bounce":
        return replace(p, dy=p.dy - 8.0 * abs(wave_at(now, 250)))
    if m == "spin":
        a = (now % 1200) * 0.3
        return replace(p, left=replace(p.left, tilt=p.left.tilt + a), right=replace(p.right, tilt=p.right.tilt + a))
    return p   # still, wave (handled by the renderer's phase), dart (handled as gaze)


def apply_gaze(p: Pose, gx: float, gy: float) -> Pose:
    """Point the eyes. gx, gy in -1..1 (left/up negative).

    With no pupils, the whole eye travels: up to 32 design px sideways and 25
    up/down. The eye nearer the target grows a little and the far one shrinks,
    which reads as the head turning.
    """
    if gx == 0 and gy == 0:
        return p
    a = abs(gx)

    def one(e: Eye, near: bool) -> Eye:
        sw, sh = (1 + 0.05 * a, 1 + 0.10 * a) if near else (1 - 0.10 * a, 1 - 0.16 * a)
        return replace(e, x=e.x + gx * 32, y=e.y + gy * 25, w=e.w * sw, h=e.h * sh,
                       lid_out=e.lid_out * sh, lid_in=e.lid_in * sh)
    return replace(p, left=one(p.left, gx < 0), right=one(p.right, gx > 0))


def apply_blink(p: Pose, factor: float) -> Pose:
    """Squash both eyes vertically by `factor` (1 = open)."""
    if factor == 1.0:
        return p

    def one(e: Eye) -> Eye:
        return replace(e, h=e.h * factor, lid_out=e.lid_out * factor, lid_in=e.lid_in * factor)
    return replace(p, left=one(p.left), right=one(p.right))


# ---------------------------------------------------------------------------
# The player
# ---------------------------------------------------------------------------

def find_pose(name: str) -> Pose:
    """Look up a mood or info state by name. Raises KeyError if unknown."""
    return MOODS[name] if name in MOODS else STATES[name]


class Player:
    """Runs the face: mood transitions, reaction clips, blinking, gaze, motion.

    Typical loop (30 fps):
        player = Player()
        player.set_mood("happy", now)
        player.play("pet", now)           # e.g. when the touch pad fires
        pose = player.update(now)          # every frame
        draw_pose(canvas, KEYCHAIN, pose, now)

    Times are milliseconds from any monotonic clock (millis() on the ESP32).
    """

    def __init__(self, seed: int = 0x2545F491):
        """Start on the neutral mood. `seed` makes blink timing repeatable."""
        self._rng = seed & 0xFFFFFFFF or 1
        self.mood_name = "neutral"
        self.mood = MOODS["neutral"]
        self._from: Optional[Pose] = None     # pose we are transitioning away from
        self._trans_t0 = 0
        self.clip_name: Optional[str] = None
        self._clip = None
        self._clip_t0 = 0
        self._clip_from: Pose = self.mood
        self._gaze_from = (0.0, 0.0)
        self._gaze_to = (0.0, 0.0)
        self._gaze_t0 = -10_000
        self._blink_t0 = -10_000
        self._next_blink = 2000
        self._second_blink = -1
        self._last: Pose = self.mood          # last base pose (before motion/gaze/blink)

    # -- random numbers: xorshift32, identical in C++ ------------------------
    def _rand(self) -> int:
        x = self._rng
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        self._rng = x
        return x

    # -- commands ------------------------------------------------------------
    def set_mood(self, name: str, now: int) -> None:
        """Ease to the mood or info state `name` over TRANSITION_MS.

        If a clip is playing, the new mood is waiting for it when it ends.
        """
        if name == self.mood_name:
            return
        self._from = self._last
        self._trans_t0 = now
        self.mood_name = name
        self.mood = find_pose(name)

    def play(self, name: str, now: int) -> None:
        """Start reaction clip `name` (from expressions.CLIPS), interrupting any clip."""
        self._clip_from = self._last
        self._clip = CLIPS[name]
        self.clip_name = name
        self._clip_t0 = now

    def look_at(self, x: float, y: float, now: int) -> None:
        """Glance toward (x, y), each in -1..1. The move takes 160 ms with easing."""
        self._gaze_from = self.gaze(now)
        self._gaze_to = (max(-1.0, min(1.0, x)), max(-1.0, min(1.0, y)))
        self._gaze_t0 = now

    # -- queries -------------------------------------------------------------
    def gaze(self, now: int) -> tuple:
        """Current (gx, gy), eased between the last look_at() start and target."""
        u = ease("inout", (now - self._gaze_t0) / 160)
        return (lerp(self._gaze_from[0], self._gaze_to[0], u), lerp(self._gaze_from[1], self._gaze_to[1], u))

    def _base(self, now: int) -> Pose:
        """Mood (with transition) or the clip's current frame, before overlays."""
        if self._clip is not None:
            e = now - self._clip_t0
            prev_t, prev_pose = 0, self._clip_from
            for k in self._clip.keys:
                if e < k.t:
                    span = k.t - prev_t
                    u = (e - prev_t) / span if span > 0 else 1.0
                    return lerp_pose(prev_pose, k.pose, ease(k.ease, u))
                prev_t, prev_pose = k.t, k.pose
            if self._clip.hold:
                return prev_pose
            # clip finished: hand back to the mood with a normal transition
            self._from = prev_pose
            self._trans_t0 = self._clip_t0 + prev_t
            self._clip = None
            self.clip_name = None
        if self._from is not None:
            u = (now - self._trans_t0) / TRANSITION_MS
            if u < 1:
                return lerp_pose(self._from, self.mood, ease("inout", u))
            self._from = None
        return self.mood

    def update(self, now: int) -> Pose:
        """Compute the face to draw at time `now` (ms). Call once per frame.

        Returns: the final Pose = base (mood/clip) + motion + gaze + blink.
        """
        base = self._base(now)
        self._last = base
        p = apply_motion(base, now)
        gx, gy = self.gaze(now)
        if p.motion == "dart":
            gx = max(-1.0, min(1.0, gx + max(-1.0, min(1.0, 3 * wave_at(now, 1400)))))
        p = apply_gaze(p, gx, gy)
        if self._clip is None and p.blink is not None:
            if now >= self._next_blink:
                self._blink_t0 = now
                lo, hi = p.blink
                self._next_blink = now + lo + self._rand() % (hi - lo + 1)
                self._second_blink = now + 260 if self._rand() % 5 == 0 else -1
            elif 0 <= self._second_blink <= now:
                self._blink_t0 = now
                self._second_blink = -1
            p = apply_blink(p, blink_factor(now - self._blink_t0))
        return p
