# BuddyFace

Procedural, pupil-less eyes for **Desk Buddy** (320×170 color, T-Display-S3) and
**Keychain Buddy** (128×64 SSD1306 OLED). One expression table drives both robots.

```
buddy_face/
  expressions.py      THE source of truth: every mood, info state, reaction clip, accessory glyph
  face.py             reference renderer + animation player (Python)
tools/
  preview.py          desktop simulator: renders sheets + an animated GIF into out/
  gen_header.py       turns expressions.py into C++ tables for the firmware
firmware/
  platformio.ini      XIAO ESP32-S3 build
  src/main.cpp        keychain sketch: wake-up, auto tour, Serial commands
  lib/BuddyFace/src/
    buddy_face.h/.cpp renderer + player (C++ twin of face.py)
    expressions_ids.h   GENERATED enums: POSE_HAPPY, CLIP_PET, ...
    expressions_data.h  GENERATED tables
tests/
  render_test.cpp     renders with the C++ library on your computer
  compare.py          checks C++ output against Python, pixel for pixel
```

## Everyday workflow

```bash
pip install pillow
python tools/preview.py          # look at out/*.png and out/keychain_demo.gif
# edit buddy_face/expressions.py, look again...
python tools/gen_header.py       # push the changes into the firmware
cd firmware && pio run -t upload && pio device monitor
```

Serial commands (115200 baud), named after the planned message protocol:
`set_mood happy`, `play_clip pet`, `look_at -1 0`, `list`, `demo`.

## How one frame is made

```
Player.update(now)  ->  Pose          mood (eased 250 ms) or the current clip frame
                                       + motion (drift, shake, bob, spin...)
                                       + gaze (eyes travel, near eye grows)
                                       + blink (squash to 8 %, overshoot, settle)
drawPose(canvas, target, pose, now)
   eye shapes  -> polygons in design units (the 320x170 face from the sheets)
   to_px       -> face tilt, face shift, then target scale/offset
   fill        -> scanline fill on a 1/16-px grid with integer math (exact)
   canvas.span -> set bits in the SSD1306 buffer, or drawFastHLine on a TFT
```

Only the last step knows what kind of screen it is, which is how one renderer
serves both robots.

## The data model (expressions.py)

| Type | What it is | Key fields |
|---|---|---|
| `Eye` | one eye | `shape` (rect, arc, star, heart, spiral, cross), `x y` offset, `w h r`, `stroke`, `lid_out lid_in` (slanted top lid), `tilt`, `wave` |
| `Acc` | one accessory | `kind` (glyph, bar, dots, spinner, number), anchor `x y`, `size`, `value`, `color` |
| `Pose` | a whole face | `left right`, `color`, `level` (brightness), `face_tilt`, `dx dy`, `motion`, `blink` timing, `accs` |
| `Clip` | a reaction | list of `Key(t_ms, pose, ease)`; `hold=True` stays on the last key |
| `Glyph` | an accessory drawing | filled polygons and strokes; parts can `erase` or be `mono`/`color` only |

Lids: `lid_in > lid_out` reads angry, `lid_out > lid_in` reads sad/smug, equal
lids flatten the top (sleepy). Negative `h` on a rect draws it upside down
(the flip clip uses this so the eyes squash shut and reopen inverted).

When two poses with different eye shapes blend (rect to heart), the old shape
squashes shut, swaps, and the new one opens, so the swap hides inside a blink.

### Adding a mood

```python
# in MOODS
"proud": pose(0xFFD27A, lid(80, 70), accs=(g("sparkle", 280, 40, 1.0),)),
```

Then `python tools/preview.py` to see it, `python tools/gen_header.py`, and
`player.setMood(bf::POSE_PROUD, millis())` (or `set_mood proud` over Serial).

## Keychain screen notes (0.96" SSD1306, e.g. ELEGOO 3-pack)

- Buy the **Yellow Blue** version for the reference-video look: the top 16 rows
  are yellow, the rest blue, with a thin dark gap between them. The renderer lifts
  the face 6 px so the eye tops land in the yellow band. The **White** version
  works the same, just one color.
- It's 1-bit: no colors and no halo. Every face still reads because the
  designs change shape for each mood, not only color. `level` maps to the
  panel's contrast register (`contrastFor`) for late-night and battery-low dimming.
- **Pin order on ELEGOO is GND, VCC, SCL, SDA.** Other brands put VCC first.
  Wire by the printed labels: VCC to 3V3, GND to GND, SCL to D5, SDA to D4.
  Address 0x3C.
- A full frame is 1 KB over I2C: about 25 ms at 400 kHz, 12 ms at 800 kHz. The
  sketch asks for 800 kHz; drop to 400 kHz if you see glitches.

## Desk Buddy (T-Display-S3) sketch of the port

Untested; it shows the span hook with TFT_eSPI and a full-screen sprite:

```cpp
TFT_eSprite spr(&tft);                        // spr.createSprite(320, 170) in setup()
void tftSpan(void* ctx, int y, int x0, int x1, uint32_t c) {
  auto* s = static_cast<TFT_eSprite*>(ctx);
  s->drawFastHLine(x0, y, x1 - x0 + 1, s->color24to16(c == bf::COLOR_BG ? bf::DESK.bg : c));
}
bf::Canvas canvas{320, 170, tftSpan, &spr};
// each frame:
spr.fillSprite(spr.color24to16(bf::DESK.bg));
bf::drawPose(canvas, bf::DESK, player.update(millis()), millis());
spr.pushSprite(0, 0);
```

## Checking C++ against Python

```bash
g++ -std=c++17 -O2 -I firmware/lib/BuddyFace/src tests/render_test.cpp \
    firmware/lib/BuddyFace/src/buddy_face.cpp -o out/render_test
./out/render_test out && python tests/compare.py
```

Current result: all 70 poses identical on both screens; 666 of 667 demo frames
identical, the last one off by a single pixel (64-bit vs 32-bit float rounding
in the animation math).
