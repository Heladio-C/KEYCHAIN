#!/usr/bin/env python3
"""
oled_test.py -- Desk Buddy hardware test #1 on the Raspberry Pi 5
0.96" SSD1306 OLED (128x64, I2C, 4 pins)

What it does, in order:
  1. Connects to the OLED at address 0x3C on I2C bus 1.
  2. Shows a "hello" screen with a 1-pixel border so you can check that all
     four edges of the panel light up.
  3. Measures how long one full frame takes to send. The blink needs ~25 FPS,
     so this should be about 25-35 ms with I2C at 400 kHz.
  4. Draws the Desk Buddy rest eyes in the blue area (rows 16-63) and blinks
     them every 3-6 seconds with the 180 ms keyframes from the spec.
     1 in 5 blinks is a double blink. The yellow band on top (rows 0-15)
     shows a clock and a placeholder battery icon.
     Ctrl+C stops it and clears the screen.

Wiring (Pi 5 header):
  OLED VCC -> pin 1 (3.3 V)     NOT pin 2 or 4 (those are 5 V)
  OLED GND -> pin 6 (GND)
  OLED SDA -> pin 3 (GPIO 2)
  OLED SCL -> pin 5 (GPIO 3)

Setup: I2C enabled + dtparam=i2c_arm_baudrate=400000, then
  pip install luma.oled   (inside a virtual environment)
"""

import random
import time

from luma.core.error import Error as LumaError     # base class for luma's errors
from luma.core.interface.serial import i2c          # the I2C connection
from luma.core.render import canvas                 # "draw a frame" helper
from luma.oled.device import ssd1306                # the driver for this chip
# If the picture comes out shifted by ~2 px with junk on one side, your module
# is really an SH1106: change the line above to
#   from luma.oled.device import sh1106 as ssd1306
from PIL import ImageFont

# ------------------------------------------------------------------
# Screen + bus settings
# ------------------------------------------------------------------
I2C_PORT = 1          # the Pi's main I2C bus = /dev/i2c-1 (GPIO 2 and 3)
I2C_ADDRESS = 0x3C    # what i2cdetect showed (some modules use 0x3D)

# ------------------------------------------------------------------
# Two-tone screen layout (yellow/blue module)
#   rows 0-15  = yellow band -> status bar (clock, icons)
#   rows 16-63 = blue area   -> eyes
# There's a thin dark gap between the two, so the eyes stay fully inside
# the blue area. Otherwise their tops would turn yellow and look cut off.
# ------------------------------------------------------------------
STATUS_BOTTOM = 15   # last yellow row
BLUE_TOP = 16        # first blue row

# ------------------------------------------------------------------
# Desk Buddy eye geometry, sized for the 128x48 blue area.
# Same shape as eye-design-spec.md (70x88, r 28, 110 apart in design
# units), scaled by 40/88 = 0.4545 instead of 0.4, so the eyes are ~15%
# bigger than the first version.
# ------------------------------------------------------------------
EYE_W, EYE_H, EYE_R = 32, 40, 13   # rest eye: width, height, corner radius
LEFT_EYE_X, RIGHT_EYE_X = 39, 89   # eye centers, 50 px apart around x = 64
EYE_Y = 40                         # center of the blue area (16 + 48/2)

# Blink = squash the eye vertically. Each keyframe is
# (milliseconds since the blink started, eye height in pixels at that moment).
BLINK = [
    (0, 40),     # 1 open (rest height)
    (50, 20),    # 2 closing, about half height
    (90, 2),     # 3 closed, a 2 px line
    (130, 20),   # 4 opening, about half height
    (180, 43),   # 5 settle: a bit taller than rest (overshoot), still below row 16
    (240, 40),   #   ...then back to rest
]


def make_device():
    """Open the I2C connection and start the OLED driver.

    i2c(port, address)       -> a serial interface object that sends bytes
                                over /dev/i2c-<port> to that address.
    ssd1306(serial, w, h)    -> sends the chip's startup commands and returns
                                a device you can draw to. Raises a luma error
                                if nothing answers at the address.
    Returns: the device object.
    """
    serial = i2c(port=I2C_PORT, address=I2C_ADDRESS)
    return ssd1306(serial, width=128, height=64)


def load_font(size):
    """Load a TrueType font at `size` pixels tall.

    ImageFont.truetype(path, size) -> a font object Pillow can draw text with.
    Falls back to Pillow's small built-in font if DejaVu isn't installed.
    Returns: a font object.
    """
    try:
        return ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", size)
    except OSError:
        return ImageFont.load_default()


# Loaded once at startup, not every frame (opening a font file is slow).
STATUS_FONT = load_font(11)


def draw_eye(draw, cx, cy, w, h):
    """Draw one filled rounded-rectangle eye centered on (cx, cy).

    draw  -> a Pillow ImageDraw object (canvas() hands you one)
    The corner radius can't be more than half the shortest side, so when the
    eye squashes to a 2 px line the radius shrinks to 1.

    draw.rounded_rectangle((x0, y0, x1, y1), radius, fill)
        (x0, y0) = top-left pixel, (x1, y1) = bottom-right pixel (inclusive,
        hence the -1), fill="white" turns those pixels on.
    Returns: nothing.
    """
    r = min(EYE_R, min(w, h) // 2)
    x0 = cx - w // 2
    y0 = cy - h // 2
    draw.rounded_rectangle((x0, y0, x0 + w - 1, y0 + h - 1), radius=r, fill="white")


def draw_status_bar(draw):
    """Draw the yellow-band status bar: clock on the left, battery icon on
    the right (a placeholder for now; the real level comes later).

    time.strftime("%H:%M") -> the Pi's current time as text, e.g. "14:05"
    draw.rectangle((x0, y0, x1, y1), outline=..., fill=...) -> corners are
        inclusive pixels; outline draws the edge, fill fills the inside.
    The icon sits at x 110-125, y 4-11, the corner-icon spot from the eye
    spec (sun, moon, battery and drop will all go here later).
    Returns: nothing.
    """
    draw.text((2, 2), time.strftime("%H:%M"), font=STATUS_FONT, fill="white")
    draw.rectangle((110, 4, 123, 11), outline="white")   # battery body
    draw.rectangle((124, 6, 125, 9), fill="white")       # battery tip
    draw.rectangle((112, 6, 119, 9), fill="white")       # charge level (~2/3)


def show_eyes(device, h):
    """Draw the status bar and both eyes at height h, then send the frame.

    `with canvas(device) as draw:` makes a blank black 128x64 image and gives
    you a drawing object for it. When the `with` block ends, canvas() sends
    the finished image to the OLED (device.display(image)). That send is the
    slow part, so it's what we time.
    Returns: how long the frame took, in milliseconds.
    """
    t0 = time.perf_counter()               # high-resolution timer, in seconds
    with canvas(device) as draw:
        draw_status_bar(draw)
        draw_eye(draw, LEFT_EYE_X, EYE_Y, EYE_W, h)
        draw_eye(draw, RIGHT_EYE_X, EYE_Y, EYE_W, h)
    return (time.perf_counter() - t0) * 1000


def show_hello(device):
    """Border + text, to check every edge of the panel and the address.

    device.bounding_box  -> (0, 0, 127, 63), the whole screen
    draw.rectangle(box, outline="white") -> 1 px outline, no fill
    draw.text((x, y), text, font, fill)  -> (x, y) is the top-left of the text
    Returns: nothing.
    """
    small = load_font(10)
    big = load_font(16)
    with canvas(device) as draw:
        draw.rectangle(device.bounding_box, outline="white")
        draw.text((4, 4), f"OLED OK at 0x{I2C_ADDRESS:02X}", font=small, fill="white")
        draw.text((4, 28), "DeskBuddy", font=big, fill="white")


def blink(device):
    """Play the blink keyframes on schedule (~240 ms total).

    For each keyframe, sleep until it's due (measured from the blink start),
    then draw it. If a frame runs late, the next one is drawn right away
    instead of drifting further behind.
    Returns: nothing.
    """
    start = time.monotonic()               # clock that never jumps backward
    for t_ms, h in BLINK:
        wait = start + t_ms / 1000 - time.monotonic()
        if wait > 0:
            time.sleep(wait)
        show_eyes(device, h)


def main():
    try:
        device = make_device()
    except LumaError as e:
        print(f"Couldn't talk to the OLED: {e}")
        print("Check: I2C enabled, `i2cdetect -y 1` shows 3c, VCC on pin 1,")
        print("GND on pin 6, SDA on pin 3, SCL on pin 5.")
        return

    print(f"OLED started at 0x{I2C_ADDRESS:02X}")

    show_hello(device)
    time.sleep(2.5)

    # Frame-speed check: send 10 frames and average.
    times = [show_eyes(device, EYE_H) for _ in range(10)]
    avg = sum(times) / len(times)
    print(f"Frame send time: {avg:.1f} ms  (~{1000 / avg:.0f} FPS max)")
    if avg > 40:
        print("  Slow. Is dtparam=i2c_arm_baudrate=400000 in /boot/firmware/config.txt"
              " (and did you reboot)?")

    # Blink forever. random.uniform(a, b) -> a float between a and b.
    next_blink = time.monotonic() + random.uniform(3, 6)
    print("Blinking. Ctrl+C to stop.")
    try:
        while True:
            if time.monotonic() >= next_blink:
                blink(device)
                if random.random() < 0.2:      # random() -> 0.0-1.0, so 1 in 5
                    time.sleep(0.12)
                    blink(device)              # double blink
                next_blink = time.monotonic() + random.uniform(3, 6)
            time.sleep(0.01)                   # don't spin the CPU at 100%
    except KeyboardInterrupt:
        # luma clears the screen automatically when the script exits.
        print("\nStopped.")


if __name__ == "__main__":
    main()