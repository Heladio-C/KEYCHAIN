"""
compare.py -- check the C++ renderer against the Python reference.

Run tests/render_test first (see the comment at the top of render_test.cpp), then:
    python tests/compare.py

It renders the same things in Python and compares:
  * every pose on the keychain target (1-bit)      -> must match exactly
  * every pose on the Desk Buddy target (RGB)      -> must match exactly
  * every frame of the 30 fps Player demo (1-bit)  -> at most 2 pixels off per frame

Why animation gets a tiny allowance: Python does the animation math (easing,
sin, blending) in 64-bit floats, the ESP32 in 32-bit floats. The rasterizer
itself is exact (integer math on a 1/16 px grid), but once in a few hundred
frames a moving point lands within ~0.00002 px of a grid boundary and snaps the
other way, flipping one edge pixel for one frame. Static poses don't move, so
they must match bit for bit.
"""

from __future__ import annotations

import os
import sys

ROOT = os.path.join(os.path.dirname(__file__), "..")
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(ROOT, "tools"))

from buddy_face.expressions import all_poses                       # noqa: E402
from buddy_face.face import DESK, KEYCHAIN, MonoCanvas, RgbCanvas, draw_pose  # noqa: E402
import preview                                                       # noqa: E402

OUT = os.path.join(ROOT, "out")
FRAME = KEYCHAIN.width * KEYCHAIN.height // 8


def diff_bits(a: bytes, b: bytes) -> int:
    """Number of pixels that differ between two 1-bit SSD1306 buffers."""
    return sum(bin(x ^ y).count("1") for x, y in zip(a, b))


def main() -> int:
    names = list(all_poses())
    poses = list(all_poses().values())
    ok = True

    cpp = open(os.path.join(OUT, "cpp_poses.bin"), "rb").read()
    bad = []
    for i, p in enumerate(poses):
        c = MonoCanvas(KEYCHAIN.width, KEYCHAIN.height)
        draw_pose(c, KEYCHAIN, p, 0)
        d = diff_bits(bytes(c.buf), cpp[i * FRAME:(i + 1) * FRAME])
        if d:
            bad.append((names[i], d))
    print(f"keychain poses : {len(poses) - len(bad)}/{len(poses)} identical", bad or "")
    ok &= not bad

    cpp = open(os.path.join(OUT, "cpp_demo.bin"), "rb").read()
    bad = []
    n = 0
    for k, (now, c) in enumerate(preview.run_demo()):
        d = diff_bits(bytes(c.buf), cpp[k * FRAME:(k + 1) * FRAME])
        if d:
            bad.append((now, d))
        n += 1
    print(f"player demo    : {n - len(bad)}/{n} frames identical; others (time ms, pixels):", bad[:10] or "none")
    ok &= all(d <= 2 for _, d in bad) and len(cpp) == n * FRAME

    cpp = open(os.path.join(OUT, "cpp_desk.bin"), "rb").read()
    size = DESK.width * DESK.height * 3
    worst = 0
    off_pixels = 0
    for i, p in enumerate(poses):
        c = RgbCanvas(DESK.width, DESK.height, DESK.bg)
        draw_pose(c, DESK, p, 0)
        a, b = c.px, cpp[i * size:(i + 1) * size]
        for j in range(0, size, 3):
            m = max(abs(a[j] - b[j]), abs(a[j + 1] - b[j + 1]), abs(a[j + 2] - b[j + 2]))
            if m:
                off_pixels += 1
                worst = max(worst, m)
    print(f"desk poses     : {off_pixels} pixels differ in color, worst channel difference {worst}/255")
    ok &= worst == 0

    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
