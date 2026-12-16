// theme_kit.h -- building blocks shared by the Face themes (themes.cpp) and the
// music player skins (player.cpp): placing the eyes, the retro backgrounds,
// chunky pixels and LED dots, glowing text, and small text helpers.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "buddy_face.h"
#include "gfx.h"
#include "themes.h"

namespace kit {

static const int W = 320, H = 170;

// ---------------------------------------------------------------------------
// The pet's eyes
// ---------------------------------------------------------------------------

// Put the eyes where a layout wants them.
//   leftX, rightX, y : eye centers in pixels
//   eyeH             : how tall a resting eye should be, in pixels
//   bg, glow         : copied into the Target (see buddy_face.h)
//   widen            : > 1 makes the eyes wider than the design
// Returns the Target that maps design units to those pixels, and slides the eyes
// (and the glyphs beside them) sideways in `pose` to match the spacing.
bf::Target placeEyes(bf::Pose& pose, float leftX, float rightX, float y, float eyeH, uint32_t bg, bool glow,
                     float widen = 1.0f);

// A copy of the pose with each eye shrunk by `t` design units all round and no
// accessories, for turning filled eyes into outlines (fill, then paint this in
// the background).
bf::Pose innerEyes(bf::Pose p, float t);

// Neon-tube eyes on any picture: glowing outline `thickness` pixels wide, the
// inside painted back with restore(x, y), and a faint tint of glass.
void neonEyes(const bf::Pose& pose, bf::Target t, uint32_t ink, float thickness, gfx::BgFn restore, void* ctx,
              uint32_t now);

// ---------------------------------------------------------------------------
// The low-resolution grid (Game Boy pixels, LED dots): 106 x 56 cells of 3 x 3
// pixels, the first at (1, 1).
// ---------------------------------------------------------------------------
static const int CELL = 3, COLS = 106, ROWS = 56, CELL_X0 = 1, CELL_Y0 = 1;
extern uint8_t cells[COLS * ROWS];   // 255 = lit

bf::Target toCells(const bf::Target& t);                                   // a placement, in cells
void poseToCells(const bf::Pose& pose, const bf::Target& t, uint32_t now);   // draw the face into `cells`
// Light one LED. Pass 0 paints its halo (spills into the gaps), pass 1 its core.
// Do all halos first so one LED's halo never covers its neighbor's core.
void ledDot(int c, int r, int pass, uint32_t core, uint32_t halo);
// Lay out UTF-8 text as LED/pixel columns (CP437 font, 1 dark column between
// letters, 3 for a space). Returns how many columns were written.
int textColumns(const char* utf8, uint8_t* columns, int max);

// ---------------------------------------------------------------------------
// Backgrounds. Each draws a whole frame's worth; callers keep them in the cache:
//   if (!kit::loadBackground(key)) { kit::vfdGlass(); ...; gfx::cacheSave(key); }
// ---------------------------------------------------------------------------
bool loadBackground(uint32_t key);   // true = the cache had it and it's now in the frame
inline uint32_t faceKey(uint8_t theme, uint8_t variant = 0) { return 100 + theme * 4 + variant; }
inline uint32_t skinKey(uint8_t vibe, uint8_t variant = 0) { return 200 + vibe * 4 + variant; }

void gameBoyGlass();   // pea green with the faint pixel grid
void vfdGlass();       // near-black teal with a grid of unlit dots
void ledBoard();       // every LED, unlit
void lcdGlass();       // grey-green watch glass, darker toward the edges
void nixieTube(int x, int y, int w, int h, int r, bool ghosts = true);   // glass, mesh, ghost digits, rim
void flipCard(int x, int y, int w, int h, int r);    // two flaps, the lower one darker
void flipSplit(int x, int y, int w, int h);          // the split line + hinge tabs (draw over the eye)

// Synthwave: sky, striped sun, scrolling neon grid.
static const int HORIZON = 111;
void synthPrepare(float gridPhase);   // per-row tables for this frame; phase 0..1 scrolls the floor
void synthSky();                      // sky + sun + horizon (cache it)
// The grid floor (moves every frame). Rows from shadeFrom down are mixed with
// `shade` by shadeAlpha (0..255): a see-through dark band for text, at no extra cost.
void synthFloor(int shadeFrom = H, uint32_t shade = 0, uint8_t shadeAlpha = 0);
uint32_t synthPixel(int x, int y, void* ctx);   // any pixel of the picture (a gfx::BgFn)

// A gfx::BgFn that reads the cached background back (for neon eyes on top of
// a cached picture, like inside a nixie tube). ctx points to a uint32_t color
// to use if there's no cache.
uint32_t cachedPixel(int x, int y, void* ctx);

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
extern const char* const DAYS3[7];      // "SUN".."SAT"
extern const char* const MONTHS3[12];   // "JAN".."DEC"

void upperAscii(char* s);                                                  // a-z -> A-Z
bool clockText(const ThemeView& v, char* out, size_t n, const char** ampm);  // "9:41" + "PM"; false = no time
void moodWord(const ThemeView& v, char* out, size_t n);                    // "NOW PLAYING"
void weatherOrMood(const ThemeView& v, char* out, size_t n);               // "72°F CLEAR" or "MOOD HAPPY"
void fitChars(char* s, int maxChars);                                      // cut to maxChars, ending "..."
void duration(char* out, size_t n, float seconds);                         // 83.4 -> "1:23"
int drawBold(int x, int y, const char* text, uint32_t rgb);                // CP437, 2-px strokes
void glowText(const gfx::Font& font, const gfx::Font& glow, int x, int baseline, const char* text, uint32_t core,
              uint32_t halo);
void glowDot(float cx, float cy, float r, uint32_t core, uint32_t glow);    // a small neon light

// Text that scrolls when it's wider than `width`: waits 1.8 s, slides left until
// a second copy has taken its place, repeats. `sinceMs` = when the text appeared
// (the scrolling starts over for each new song). Clipped to its box.
void marquee(const gfx::Font& font, int x, int baseline, int width, const char* text, uint32_t rgb, uint32_t sinceMs,
             uint32_t now);

}  // namespace kit
