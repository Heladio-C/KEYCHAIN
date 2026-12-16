// gfx.h -- drawing text, boxes and faces into the T-Display's frame buffer.
//
// The frame buffer is 320 x 170 pixels, 2 bytes each (RGB565, bytes swapped for
// the ST7789 -- see toPanel()). main.cpp owns it and sends it to the screen; this
// module only paints into it. Nothing here touches Arduino or the hardware, so the
// same code also runs on a computer for testing (tools/sim_keychain).
//
// Colors are always written as 0xRRGGBB, like the BuddyFace renderer uses.
// Coordinates: (0, 0) is the top-left pixel, x goes right, y goes down.

#pragma once

#include <stdint.h>

#include "buddy_face.h"

namespace gfx {

// One character of a smooth font. Its picture is w x h pixels of "ink amount"
// (0..15, two pixels per byte). dx, dy say where the picture's top-left corner
// goes relative to the pen: the pen sits on the baseline (the line letters stand
// on), so dy is negative for anything above it. advance = how far the pen moves.
struct Glyph {
  uint16_t code;     // Unicode code point
  uint8_t w, h;
  int8_t dx, dy;
  uint8_t advance;
  uint32_t offset;   // where its pixels start in Font::bits
};

struct Font {
  const Glyph* glyphs;   // sorted by code, so a character is found by binary search
  uint16_t count;
  const uint8_t* bits;
  uint8_t ascent;        // pixels from the baseline up to the top of tall letters
  uint8_t lineHeight;    // ascent + descent
};

// ---------------------------------------------------------------------------
// Setup and plain shapes
// ---------------------------------------------------------------------------

// Connect to the frame buffer. swapRedBlue = the SWAP_RED_BLUE setting in main.cpp.
void begin(uint16_t* frame, int width, int height, bool swapRedBlue);

// 0xRRGGBB -> the 16-bit value stored in the frame buffer.
uint16_t toPanel(uint32_t rgb);

void clear(uint32_t rgb);                                       // whole screen
void fillRect(int x, int y, int w, int h, uint32_t rgb);         // sharp corners
void fillRoundRect(int x, int y, int w, int h, int r, uint32_t rgb);   // smooth corners of radius r
void fillCircle(int cx, int cy, int r, uint32_t rgb);            // smooth edge

// Multiply every pixel on rows y, y + step, y + 2*step ... by `keep` (0..1).
// With step 2 this makes the dark "scanlines" of an old monitor. keep = 0.75
// has a fast path (use it when drawing every frame).
void darkenRows(int firstRow, int step, float keep);

// A saved copy of the frame for the parts of a theme that never change (the
// nixie tubes, the LCD glass, the synthwave sky). Drawing those once and copying
// them back each frame is much faster than drawing them again. main.cpp gives
// the cache a frame-sized buffer in PSRAM; without one, cacheHas() is always
// false and themes simply draw everything every frame.
void setCache(uint16_t* buffer);
bool cacheHas(uint32_t key);   // true if the cache holds the picture saved under `key`
void cacheSave(uint32_t key);  // copy the frame into the cache, labelled `key` (skipped while clipped)
void cacheLoad();              // copy the cache into the frame (only inside the clip)
uint32_t cacheRgb(int x, int y, uint32_t fallback);   // one cached pixel as 0xRRGGBB (fallback if no cache)

// Only paint inside this rectangle until resetClip(). Used to make scrolling text
// disappear at the edge of its area instead of running over the face.
void setClip(int x, int y, int w, int h);
void resetClip();

// Nested clipping: pushClip narrows the current clip to (its overlap with) this
// rectangle, popClip goes back to what it was before. Drawing code that clips a
// small area uses these, so it still works inside a bigger clip (the wipe
// between two music skins draws a whole skin inside a clip).
void pushClip(int x, int y, int w, int h);
void popClip();

// ---------------------------------------------------------------------------
// Text (UTF-8, so "Beyoncé" and "Señorita" work)
// ---------------------------------------------------------------------------

// Read one character from a UTF-8 string and move `s` past it. Returns 0 at the end.
uint32_t nextCodepoint(const char*& s);

// Width in pixels if drawn with this font.
int textWidth(const Font& f, const char* utf8);

// Draw with the pen starting at (x, baseline). Returns the pen's x afterwards.
int drawText(const Font& f, int x, int baseline, const char* utf8, uint32_t rgb);

// Same, but cut with "…" if wider than maxWidth.
int drawTextFit(const Font& f, int x, int baseline, int maxWidth, const char* utf8, uint32_t rgb);

// Right edge at x / centered on x.
void drawTextRight(const Font& f, int x, int baseline, const char* utf8, uint32_t rgb);
void drawTextCentered(const Font& f, int cx, int baseline, const char* utf8, uint32_t rgb);

// The blocky BUDDY-OS font: each 8 x 8 character drawn sx times wider and sy
// times taller. Characters outside the CP437 set are swapped for close ones
// (é stays é, ã becomes a, curly quotes become straight). Returns the end x.
int drawCp437(int x, int y, const char* utf8, uint32_t rgb, int sx, int sy);

// How many CP437 characters a UTF-8 string turns into (for fitting a line).
int cp437Length(const char* utf8);

// The CP437 character used for a Unicode code point ('?' if there's none close).
uint8_t cp437Of(uint32_t code);

// ---------------------------------------------------------------------------
// Extra shapes for the retro themes
// ---------------------------------------------------------------------------

// Top color fading into the bottom color, row by row.
void fillRectGradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);

// See-through rectangle: alpha 0 = invisible, 255 = solid.
void blendRect(int x, int y, int w, int h, uint32_t rgb, uint8_t alpha);

// One pixel mixed with `rgb` by alpha (0..255).
void blendPixel(int x, int y, uint32_t rgb, uint8_t alpha);

// Write one pixel that's already in the panel's format (see toPanel()). The
// fastest way to fill a picture pixel by pixel; skips pixels outside the clip.
void setPixelRaw(int x, int y, uint16_t panelColor);

// The outline of a rounded rectangle, `thickness` pixels wide, smooth edges.
void strokeRoundRect(int x, int y, int w, int h, int r, float thickness, uint32_t rgb);

// A 1-pixel line with smooth edges (Xiaolin Wu's algorithm). Ends can be
// fractional, which keeps slow-moving lines from jumping a whole pixel.
void drawLine(float x0, float y0, float x1, float y1, uint32_t rgb, uint8_t alpha = 255);

// Extra pixels between letters for drawText()/textWidth() (0 = normal).
// Retro labels like "W E D  1 2  D E C" use 1-3. Set it back to 0 afterwards.
void setTracking(int px);

// A texture for everything painted after this call (text, glow canvas):
//   PATTERN_MESH  every 3rd row and column is dimmed to 40 %, so lit areas look
//                 like the dot grid of a vacuum fluorescent display (VFD).
enum Pattern : uint8_t { PATTERN_NONE, PATTERN_MESH };
void setPattern(Pattern p);

// ---------------------------------------------------------------------------
// Faces
// ---------------------------------------------------------------------------

// A Canvas for bf::drawPose() that paints the face in its real colors.
// bg replaces bf::COLOR_BG (the renderer's "background here").
bf::Canvas faceCanvas(uint32_t bg);

// A Canvas that repaints everything the face draws in one ink color, keeping
// only how bright each part is (like an old green monitor). A part as bright as
// refColor (the mood color) gets ink at full `gain`; darker parts get less.
bf::Canvas tintCanvas(uint32_t refColor, uint32_t bg, uint32_t ink, float gain);

// Like tintCanvas, but the ink is ADDED as light on top of whatever is already
// in the frame, instead of replacing it. Use it when the face sits on a picture
// (the synthwave sun) or a texture: its glow then lights up what's behind it.
// The eye itself is painted solid when gain >= 0.5; its glow rings always add.
// Draw with a Target whose bg is 0x000000. The current pattern applies.
bf::Canvas glowCanvas(uint32_t refColor, uint32_t ink, float gain);

// A Canvas that paints the background back wherever the face draws. With a
// slightly smaller copy of the eyes this turns filled eyes into outlines (neon
// tubes): fill, then "un-paint" the middle. fn(x, y, ctx) returns the
// background color of any pixel.
typedef uint32_t (*BgFn)(int x, int y, void* ctx);
bf::Canvas restoreCanvas(BgFn fn, void* ctx);

// A Canvas for a low-resolution grid: cells[y * w + x] becomes 255 where the face
// draws and 0 where it erases. Used for chunky pixels (Game Boy) and LED dots.
// Draw with a Target sized in cells (e.g. 106 x 56) and mono = true.
bf::Canvas cellCanvas(uint8_t* cells, int w, int h);

}  // namespace gfx

// The fonts (fonts_data.cpp, generated by tools/gen_fonts.py).
extern const gfx::Font FONT_SMALL;    // Inter Medium 15 px: labels, artist, date
extern const gfx::Font FONT_MEDIUM;   // Inter SemiBold 22 px: song title, headings
extern const gfx::Font FONT_BIG;      // Inter Display 64 px: clock digits and temperature only
extern const gfx::Font FONT_ICONS;    // 14 px icons, see the ICON_ strings below
// Retro theme fonts. *_GLOW = the same letters blurred, drawn first, dimmer.
extern const gfx::Font FONT_MONO_DIGITS, FONT_MONO_DIGITS_GLOW;   // Anonymous Pro Bold 50 px, digits (VFD)
extern const gfx::Font FONT_MONO_ITALIC;                          // Anonymous Pro Bold Italic 52 px, digits (LCD)
extern const gfx::Font FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW;     // Anonymous Pro Bold 14 px (VFD, LCD labels)
extern const gfx::Font FONT_NARROW;                               // TeX Gyre Heros Condensed Bold 16 px (flip clock)
extern const gfx::Font FONT_NIXIE, FONT_NIXIE_GLOW;               // Fira Sans ExtraLight 72 px, digits (nixie)
extern const uint8_t CP437_FONT[256][8];

#define ICON_BLUETOOTH "\xEE\x80\x80"   // U+E000 in UTF-8
#define ICON_PLAY "\xEE\x80\x81"        // U+E001
#define ICON_PAUSE "\xEE\x80\x82"       // U+E002
