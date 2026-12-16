// gfx.cpp -- see gfx.h for what each function does.

#include "gfx.h"

#include <math.h>
#include <string.h>

namespace gfx {

namespace {

uint16_t* fb = nullptr;   // the frame buffer (owned by main.cpp)
int fbW = 0, fbH = 0;
bool swapRB = false;
int clipX0 = 0, clipY0 = 0, clipX1 = 0, clipY1 = 0;   // allowed area, x1/y1 excluded
int tracking = 0;                                      // extra pixels between letters
Pattern pattern = PATTERN_NONE;                        // texture for lit pixels (VFD mesh)
uint16_t* cache = nullptr;                             // saved background (see setCache)
uint32_t cacheKey = 0;                                 // what's in it; 0 = nothing
int clipStack[4][4];                                   // saved clips for pushClip/popClip
int clipDepth = 0;

// With PATTERN_MESH, pixels on every 3rd row or column only get 40 % of the ink.
inline int patterned(int x, int y, int alpha) {
  if (pattern == PATTERN_MESH && (x % 3 == 2 || y % 3 == 2)) return alpha * 2 / 5;
  return alpha;
}

// RGB565 stores red in 5 bits, green in 6, blue in 5. To blend two colors we
// split them into those parts, mix each part, and put them back together.
struct Rgb565 {
  int r, g, b;
};

inline Rgb565 split(uint16_t panelValue) {
  uint16_t c = (uint16_t)((panelValue << 8) | (panelValue >> 8));   // undo the byte swap
  return {c >> 11, (c >> 5) & 63, c & 31};
}

inline uint16_t join(Rgb565 c) {
  uint16_t v = (uint16_t)((c.r << 11) | (c.g << 5) | c.b);
  return (uint16_t)((v << 8) | (v >> 8));
}

// Paint pixel (x, y) with `ink`, covering `alpha` sixteenths (0..15) of it.
// 15 = fully replace; 7 = halfway between what was there and the ink.
inline void blendInk(int x, int y, Rgb565 ink, int alpha) {
  if (x < clipX0 || x >= clipX1 || y < clipY0 || y >= clipY1) return;
  alpha = patterned(x, y, alpha);
  if (alpha <= 0) return;
  uint16_t& px = fb[y * fbW + x];
  if (alpha >= 15) {
    px = join(ink);
    return;
  }
  Rgb565 old = split(px);
  old.r += ((ink.r - old.r) * alpha + 7) / 15;
  old.g += ((ink.g - old.g) * alpha + 7) / 15;
  old.b += ((ink.b - old.b) * alpha + 7) / 15;
  px = join(old);
}

const Glyph* findGlyph(const Font& f, uint32_t code) {
  int lo = 0, hi = (int)f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.glyphs[mid].code == code) return &f.glyphs[mid];
    if (f.glyphs[mid].code < code) lo = mid + 1;
    else hi = mid - 1;
  }
  return nullptr;
}

// The glyph to use for `code`: itself, or '?' if the font doesn't have it.
const Glyph* glyphOrFallback(const Font& f, uint32_t code) {
  const Glyph* g = findGlyph(f, code);
  return g ? g : findGlyph(f, '?');
}

void drawGlyph(const Font& f, const Glyph& g, int penX, int baseline, Rgb565 ink) {
  const uint8_t* p = f.bits + g.offset;
  int bytesPerRow = (g.w + 1) / 2;
  for (int row = 0; row < g.h; row++) {
    int y = baseline + g.dy + row;
    for (int col = 0; col < g.w; col++) {
      uint8_t two = p[row * bytesPerRow + col / 2];
      int alpha = (col & 1) ? (two & 0x0F) : (two >> 4);
      blendInk(penX + g.dx + col, y, ink, alpha);
    }
  }
}

Rgb565 inkOf(uint32_t rgb) { return split(toPanel(rgb)); }

// Same as blendInk, but alpha is 0..255 (finer steps, for glows and fades).
inline void blendInk255(int x, int y, Rgb565 ink, int alpha) {
  if (x < clipX0 || x >= clipX1 || y < clipY0 || y >= clipY1) return;
  alpha = patterned(x, y, alpha);
  if (alpha <= 0) return;
  uint16_t& px = fb[y * fbW + x];
  if (alpha >= 255) {
    px = join(ink);
    return;
  }
  Rgb565 old = split(px);
  old.r += ((ink.r - old.r) * alpha + 127) / 255;
  old.g += ((ink.g - old.g) * alpha + 127) / 255;
  old.b += ((ink.b - old.b) * alpha + 127) / 255;
  px = join(old);
}

// ---- CP437 ----

// Latin-1 letters (U+00C0..U+00FF) without their accents, for the characters
// CP437 doesn't have. Index = code - 0xC0.
const char* const LATIN1_BASE = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";

// Characters CP437 does have outside ASCII: {Unicode, CP437 byte}.
const uint16_t CP437_EXTRA[][2] = {
    {0xC7, 0x80}, {0xFC, 0x81}, {0xE9, 0x82}, {0xE2, 0x83}, {0xE4, 0x84}, {0xE0, 0x85}, {0xE5, 0x86},
    {0xE7, 0x87}, {0xEA, 0x88}, {0xEB, 0x89}, {0xE8, 0x8A}, {0xEF, 0x8B}, {0xEE, 0x8C}, {0xEC, 0x8D},
    {0xC4, 0x8E}, {0xC5, 0x8F}, {0xC9, 0x90}, {0xE6, 0x91}, {0xC6, 0x92}, {0xF4, 0x93}, {0xF6, 0x94},
    {0xF2, 0x95}, {0xFB, 0x96}, {0xF9, 0x97}, {0xFF, 0x98}, {0xD6, 0x99}, {0xDC, 0x9A}, {0xA2, 0x9B},
    {0xA3, 0x9C}, {0xA5, 0x9D}, {0xE1, 0xA0}, {0xED, 0xA1}, {0xF3, 0xA2}, {0xFA, 0xA3}, {0xF1, 0xA4},
    {0xD1, 0xA5}, {0xAA, 0xA6}, {0xBA, 0xA7}, {0xBF, 0xA8}, {0xAC, 0xAA}, {0xBD, 0xAB}, {0xBC, 0xAC},
    {0xA1, 0xAD}, {0xAB, 0xAE}, {0xBB, 0xAF}, {0xDF, 0xE1}, {0xB5, 0xE6}, {0xB1, 0xF1}, {0xF7, 0xF6},
    {0xB0, 0xF8}, {0xB7, 0xFA}, {0xB2, 0xFD}, {0x2022, 0x07}, {0x2018, '\''}, {0x2019, '\''},
    {0x201C, '"'}, {0x201D, '"'}, {0x2013, '-'}, {0x2014, '-'}, {0x2588, 0xDB}, {0x25B8, 0x10}, {0x25BA, 0x10},
    {0x2591, 0xB0}, {0x266A, 0x0D}, {0x266B, 0x0E}, {0x25BC, 0x1F},   // ░ ♪ ♫ ▼
};

// Unicode -> one CP437 byte (or '?').
uint8_t toCp437(uint32_t code) {
  if (code >= 0x20 && code < 0x7F) return (uint8_t)code;
  for (const auto& pair : CP437_EXTRA)
    if (pair[0] == code) return (uint8_t)pair[1];
  if (code >= 0xC0 && code <= 0xFF) return (uint8_t)LATIN1_BASE[code - 0xC0];
  return '?';
}

// ---- Face canvases ----

struct FaceCtx {
  uint32_t bg;
};
FaceCtx faceCtx;

void faceSpan(void* ctx, int y, int x0, int x1, uint32_t color) {
  const FaceCtx& k = *static_cast<FaceCtx*>(ctx);
  if (y < clipY0 || y >= clipY1) return;
  if (x0 < clipX0) x0 = clipX0;
  if (x1 >= clipX1) x1 = clipX1 - 1;
  if (x0 > x1) return;
  uint16_t c = toPanel(color == bf::COLOR_BG ? k.bg : color);
  uint16_t* p = fb + y * fbW + x0;
  for (int n = x1 - x0 + 1; n > 0; n--) *p++ = c;
}

struct TintCtx {
  float refLuma;
  uint32_t bg, ink;
  float gain;
  uint32_t lastIn;    // the last color seen, and what it turned into:
  uint16_t lastOut;   // faces reuse a few colors over and over, so this saves work
};
TintCtx tintCtx;

float luma(uint32_t rgb) {   // perceived brightness, 0..255
  return 0.299f * ((rgb >> 16) & 255) + 0.587f * ((rgb >> 8) & 255) + 0.114f * (rgb & 255);
}

void tintSpan(void* ctx, int y, int x0, int x1, uint32_t color) {
  TintCtx& k = *static_cast<TintCtx*>(ctx);
  if (color != k.lastIn) {
    k.lastIn = color;
    if (color == bf::COLOR_BG) {
      k.lastOut = toPanel(k.bg);
    } else {
      float t = luma(color) / k.refLuma;
      if (t > 1) t = 1;
      k.lastOut = toPanel(bf::mixColor(k.bg, k.ink, t * k.gain));
    }
  }
  if (y < clipY0 || y >= clipY1) return;
  if (x0 < clipX0) x0 = clipX0;
  if (x1 >= clipX1) x1 = clipX1 - 1;
  if (x0 > x1) return;
  uint16_t* p = fb + y * fbW + x0;
  for (int n = x1 - x0 + 1; n > 0; n--) *p++ = k.lastOut;
}

struct GlowCtx {
  float refLuma;
  Rgb565 ink;
  float gain;
  uint32_t lastIn;
  int lastAlpha;
};
GlowCtx glowCtx;

// Glow spans ADD light (pixel + ink * alpha, each channel capped at full
// brightness). That's how light really combines: a glow brightens what's behind
// it and never darkens it, unlike blendInk255, which mixes like paint.
void glowSpan(void* ctx, int y, int x0, int x1, uint32_t color) {
  GlowCtx& k = *static_cast<GlowCtx*>(ctx);
  if (color == bf::COLOR_BG) return;   // "erase" parts: leave the picture behind alone
  if (color != k.lastIn) {
    k.lastIn = color;
    float t = luma(color) / k.refLuma;
    // The eye itself comes in at t = 1; its three glow rings at about 0.1-0.3.
    // Raising t to the power 1.6 keeps the eye bright but makes the rings fainter,
    // so they read as a soft halo instead of three visible steps.
    t = t >= 0.98f ? 1 : powf(t, 1.6f);
    k.lastAlpha = (int)(t * k.gain * 255 + 0.5f);
  }
  if (y < clipY0 || y >= clipY1) return;
  if (x0 < clipX0) x0 = clipX0;
  if (x1 >= clipX1) x1 = clipX1 - 1;
  if (x0 > x1 || k.lastAlpha <= 0) return;
  uint16_t* row = fb + y * fbW;

  // The eye itself is solid (like a lit tube in front of the picture); only the
  // glow rings add their light on top.
  bool solid = k.lastAlpha >= (int)(k.gain * 255 * 0.98f) && k.gain >= 0.5f;
  if (solid && pattern == PATTERN_NONE && k.lastAlpha >= 255) {
    uint16_t c = join(k.ink);
    for (int x = x0; x <= x1; x++) row[x] = c;
    return;
  }
  if (solid) {
    for (int x = x0; x <= x1; x++) blendInk255(x, y, k.ink, k.lastAlpha);
    return;
  }
  // Glow: the light to add is the same for the whole run, so work it out once
  // (two versions with the mesh pattern: full, and 40 % on the mesh lines).
  Rgb565 add = {(k.ink.r * k.lastAlpha + 127) / 255, (k.ink.g * k.lastAlpha + 127) / 255,
                (k.ink.b * k.lastAlpha + 127) / 255};
  Rgb565 addDim = {add.r * 2 / 5, add.g * 2 / 5, add.b * 2 / 5};
  bool meshRow = pattern == PATTERN_MESH && y % 3 == 2;
  for (int x = x0; x <= x1; x++) {
    const Rgb565& a = (pattern == PATTERN_MESH && (meshRow || x % 3 == 2)) ? addDim : add;
    Rgb565 c = split(row[x]);
    c.r += a.r;
    c.g += a.g;
    c.b += a.b;
    if (c.r > 31) c.r = 31;
    if (c.g > 63) c.g = 63;
    if (c.b > 31) c.b = 31;
    row[x] = join(c);
  }
}

struct RestoreCtx {
  BgFn fn;
  void* ctx;
};
RestoreCtx restoreCtx;

void restoreSpan(void* ctx, int y, int x0, int x1, uint32_t color) {
  (void)color;
  const RestoreCtx& k = *static_cast<RestoreCtx*>(ctx);
  if (y < clipY0 || y >= clipY1) return;
  if (x0 < clipX0) x0 = clipX0;
  if (x1 >= clipX1) x1 = clipX1 - 1;
  for (int x = x0; x <= x1; x++) fb[y * fbW + x] = toPanel(k.fn(x, y, k.ctx));
}

struct CellCtx {
  uint8_t* cells;
  int w, h;
};
CellCtx cellCtx;

void cellSpan(void* ctx, int y, int x0, int x1, uint32_t color) {
  const CellCtx& k = *static_cast<CellCtx*>(ctx);
  if (y < 0 || y >= k.h) return;
  if (x0 < 0) x0 = 0;
  if (x1 >= k.w) x1 = k.w - 1;
  uint8_t v = color == bf::COLOR_BG ? 0 : 255;
  for (int x = x0; x <= x1; x++) k.cells[y * k.w + x] = v;
}

}  // namespace

// ---------------------------------------------------------------------------

void begin(uint16_t* frame, int width, int height, bool swapRedBlue) {
  fb = frame;
  fbW = width;
  fbH = height;
  swapRB = swapRedBlue;
  resetClip();
}

uint16_t toPanel(uint32_t rgb) {
  uint8_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
  if (swapRB) {
    uint8_t t = r;
    r = b;
    b = t;
  }
  uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
  return (uint16_t)((c << 8) | (c >> 8));
}

void clear(uint32_t rgb) {
  if (clipX0 != 0 || clipY0 != 0 || clipX1 != fbW || clipY1 != fbH) {   // clipped: only the clip area
    fillRect(clipX0, clipY0, clipX1 - clipX0, clipY1 - clipY0, rgb);
    return;
  }
  uint16_t c = toPanel(rgb);
  uint32_t two = ((uint32_t)c << 16) | c;
  uint32_t* p = reinterpret_cast<uint32_t*>(fb);
  for (int i = 0; i < fbW * fbH / 2; i++) p[i] = two;
}

void fillRect(int x, int y, int w, int h, uint32_t rgb) {
  uint16_t c = toPanel(rgb);
  int x0 = x < clipX0 ? clipX0 : x, x1 = x + w > clipX1 ? clipX1 : x + w;
  int y0 = y < clipY0 ? clipY0 : y, y1 = y + h > clipY1 ? clipY1 : y + h;
  for (int row = y0; row < y1; row++)
    for (int col = x0; col < x1; col++) fb[row * fbW + col] = c;
}

void fillRoundRect(int x, int y, int w, int h, int r, uint32_t rgb) {
  if (w <= 0 || h <= 0) return;
  if (2 * r > w) r = w / 2;
  if (2 * r > h) r = h / 2;
  Rgb565 ink = inkOf(rgb);
  // Corner circle centers. A pixel in a corner square is covered by how far its
  // center is inside that circle: 0.5 px inside or more = full, 0.5 px outside = none.
  float left = x + r, right = x + w - r, top = y + r, bottom = y + h - r;
  for (int py = y; py < y + h; py++) {
    float cy = py + 0.5f;
    for (int px = x; px < x + w; px++) {
      float cx = px + 0.5f;
      float ox = cx < left ? left - cx : (cx > right ? cx - right : 0);
      float oy = cy < top ? top - cy : (cy > bottom ? cy - bottom : 0);
      int alpha = 15;
      if (ox > 0 && oy > 0) {
        float cover = r - sqrtf(ox * ox + oy * oy) + 0.5f;
        alpha = cover >= 1 ? 15 : (cover <= 0 ? 0 : (int)(cover * 15 + 0.5f));
      }
      blendInk(px, py, ink, alpha);
    }
  }
}

void fillCircle(int cx, int cy, int r, uint32_t rgb) { fillRoundRect(cx - r, cy - r, 2 * r, 2 * r, r, rgb); }

void darkenRows(int firstRow, int step, float keep) {
  if (keep == 0.75f) {
    // Fast path: each channel minus a quarter of itself. Shifting the whole
    // 16-bit color right by 2 and masking off the bits that slid into the
    // neighboring channel gives every channel / 4 in one step.
    for (int y = firstRow; y < fbH; y += step) {
      if (y < clipY0 || y >= clipY1) continue;
      uint16_t* p = fb + y * fbW;
      for (int x = clipX0; x < clipX1; x++) {
        uint16_t c = (uint16_t)((p[x] << 8) | (p[x] >> 8));   // undo the byte swap
        c = (uint16_t)(c - ((c >> 2) & 0x39E7));               // 0x39E7 = the top bits of each channel cleared
        p[x] = (uint16_t)((c << 8) | (c >> 8));
      }
    }
    return;
  }
  int k = (int)(keep * 256);
  for (int y = firstRow; y < fbH; y += step) {
    if (y < clipY0 || y >= clipY1) continue;
    uint16_t* p = fb + y * fbW;
    for (int x = clipX0; x < clipX1; x++) {
      Rgb565 c = split(p[x]);
      c.r = c.r * k >> 8;
      c.g = c.g * k >> 8;
      c.b = c.b * k >> 8;
      p[x] = join(c);
    }
  }
}

void setCache(uint16_t* buffer) {
  cache = buffer;
  cacheKey = 0;
}

bool cacheHas(uint32_t key) { return cache && key != 0 && key == cacheKey; }

void cacheSave(uint32_t key) {
  // Only a complete picture may be saved. While clipped, part of the frame
  // still holds something else (the old skin during a wipe), so skip it.
  if (!cache || clipX0 != 0 || clipY0 != 0 || clipX1 != fbW || clipY1 != fbH) return;
  memcpy(cache, fb, (size_t)fbW * fbH * sizeof(uint16_t));
  cacheKey = key;
}

uint32_t cacheRgb(int x, int y, uint32_t fallback) {
  if (!cache || cacheKey == 0 || x < 0 || y < 0 || x >= fbW || y >= fbH) return fallback;
  uint16_t c = (uint16_t)((cache[y * fbW + x] << 8) | (cache[y * fbW + x] >> 8));
  // Back from 5/6/5 bits to 8 bits per channel. toPanel() turns this into
  // exactly the same 16-bit value again, so restoring from it is pixel-perfect.
  uint32_t r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
  if (swapRB) {
    uint32_t t = r;
    r = b;
    b = t;
  }
  return (r << 16) | (g << 8) | b;
}

void cacheLoad() {
  if (!cache) return;
  if (clipX0 == 0 && clipX1 == fbW) {   // full rows: one copy for the whole band
    memcpy(fb + clipY0 * fbW, cache + clipY0 * fbW, (size_t)fbW * (clipY1 - clipY0) * sizeof(uint16_t));
    return;
  }
  for (int y = clipY0; y < clipY1; y++)
    memcpy(fb + y * fbW + clipX0, cache + y * fbW + clipX0, (size_t)(clipX1 - clipX0) * sizeof(uint16_t));
}

void setClip(int x, int y, int w, int h) {
  clipX0 = x < 0 ? 0 : x;
  clipY0 = y < 0 ? 0 : y;
  clipX1 = x + w > fbW ? fbW : x + w;
  clipY1 = y + h > fbH ? fbH : y + h;
}

void resetClip() {
  clipDepth = 0;
  setClip(0, 0, fbW, fbH);
}

void pushClip(int x, int y, int w, int h) {
  if (clipDepth < 4) {
    int* s = clipStack[clipDepth++];
    s[0] = clipX0;
    s[1] = clipY0;
    s[2] = clipX1;
    s[3] = clipY1;
  }
  int x0 = x > clipX0 ? x : clipX0, y0 = y > clipY0 ? y : clipY0;
  int x1 = x + w < clipX1 ? x + w : clipX1, y1 = y + h < clipY1 ? y + h : clipY1;
  clipX0 = x0;
  clipY0 = y0;
  clipX1 = x1 > x0 ? x1 : x0;   // an empty overlap stays empty (nothing gets painted)
  clipY1 = y1 > y0 ? y1 : y0;
}

void popClip() {
  if (clipDepth == 0) return;
  int* s = clipStack[--clipDepth];
  clipX0 = s[0];
  clipY0 = s[1];
  clipX1 = s[2];
  clipY1 = s[3];
}

// UTF-8 stores a character in 1 to 4 bytes. The first byte's top bits say how
// many: 0xxxxxxx = 1, 110xxxxx = 2, 1110xxxx = 3, 11110xxx = 4. The following
// bytes all look like 10xxxxxx and carry 6 more bits each.
uint32_t nextCodepoint(const char*& s) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(s);
  uint8_t b = *p;
  if (b == 0) return 0;
  int extra;
  uint32_t code;
  if (b < 0x80) { extra = 0; code = b; }
  else if ((b & 0xE0) == 0xC0) { extra = 1; code = b & 0x1F; }
  else if ((b & 0xF0) == 0xE0) { extra = 2; code = b & 0x0F; }
  else if ((b & 0xF8) == 0xF0) { extra = 3; code = b & 0x07; }
  else { s++; return '?'; }   // a stray continuation byte: skip it
  p++;
  for (int i = 0; i < extra; i++, p++) {
    if ((*p & 0xC0) != 0x80) {   // cut off in the middle (e.g. a truncated title)
      s = reinterpret_cast<const char*>(p);
      return '?';
    }
    code = (code << 6) | (*p & 0x3F);
  }
  s = reinterpret_cast<const char*>(p);
  return code;
}

int textWidth(const Font& f, const char* utf8) {
  int w = 0;
  while (uint32_t code = nextCodepoint(utf8)) {
    const Glyph* g = glyphOrFallback(f, code);
    if (g) w += g->advance + tracking;
  }
  return w > 0 ? w - tracking : 0;   // no extra space after the last letter
}

int drawText(const Font& f, int x, int baseline, const char* utf8, uint32_t rgb) {
  Rgb565 ink = inkOf(rgb);
  while (uint32_t code = nextCodepoint(utf8)) {
    const Glyph* g = glyphOrFallback(f, code);
    if (!g) continue;
    if (g->w) drawGlyph(f, *g, x, baseline, ink);
    x += g->advance + tracking;
  }
  return x;
}

int drawTextFit(const Font& f, int x, int baseline, int maxWidth, const char* utf8, uint32_t rgb) {
  if (textWidth(f, utf8) <= maxWidth) return drawText(f, x, baseline, utf8, rgb);
  const char* ellipsis = "\xE2\x80\xA6";   // … in UTF-8
  int room = maxWidth - textWidth(f, ellipsis);
  Rgb565 ink = inkOf(rgb);
  int used = 0;
  while (uint32_t code = nextCodepoint(utf8)) {
    const Glyph* g = glyphOrFallback(f, code);
    if (!g) continue;
    if (used + g->advance > room) break;
    if (g->w) drawGlyph(f, *g, x + used, baseline, ink);
    used += g->advance + tracking;
  }
  return drawText(f, x + used, baseline, ellipsis, rgb);
}

void drawTextRight(const Font& f, int x, int baseline, const char* utf8, uint32_t rgb) {
  drawText(f, x - textWidth(f, utf8), baseline, utf8, rgb);
}

void drawTextCentered(const Font& f, int cx, int baseline, const char* utf8, uint32_t rgb) {
  drawText(f, cx - textWidth(f, utf8) / 2, baseline, utf8, rgb);
}

int drawCp437(int x, int y, const char* utf8, uint32_t rgb, int sx, int sy) {
  Rgb565 ink = inkOf(rgb);
  while (uint32_t code = nextCodepoint(utf8)) {
    int repeat = 1;
    uint8_t ch = toCp437(code);
    if (code == 0x2026) {   // "…" has no CP437 character: draw three dots
      ch = '.';
      repeat = 3;
    }
    for (int n = 0; n < repeat; n++) {
      const uint8_t* cols = CP437_FONT[ch];
      for (int col = 0; col < 8; col++)
        for (int row = 0; row < 8; row++)
          if (cols[col] & (1 << row))
            for (int dy = 0; dy < sy; dy++)
              for (int dx = 0; dx < sx; dx++) blendInk(x + col * sx + dx, y + row * sy + dy, ink, 15);
      x += 8 * sx;
    }
  }
  return x;
}

uint8_t cp437Of(uint32_t code) { return toCp437(code); }

int cp437Length(const char* utf8) {
  int n = 0;
  while (uint32_t code = nextCodepoint(utf8)) n += code == 0x2026 ? 3 : 1;
  return n;
}

void fillRectGradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom) {
  for (int row = 0; row < h; row++) fillRect(x, y + row, w, 1, bf::mixColor(top, bottom, h > 1 ? (float)row / (h - 1) : 0));
}

void blendRect(int x, int y, int w, int h, uint32_t rgb, uint8_t alpha) {
  Rgb565 ink = inkOf(rgb);
  for (int row = y; row < y + h; row++)
    for (int col = x; col < x + w; col++) blendInk255(col, row, ink, alpha);
}

void blendPixel(int x, int y, uint32_t rgb, uint8_t alpha) { blendInk255(x, y, inkOf(rgb), alpha); }

void setPixelRaw(int x, int y, uint16_t panelColor) {
  if (x < clipX0 || x >= clipX1 || y < clipY0 || y >= clipY1) return;
  fb[y * fbW + x] = panelColor;
}

void strokeRoundRect(int x, int y, int w, int h, int r, float thickness, uint32_t rgb) {
  // For every pixel, how far is its center from the rounded rectangle's edge?
  // (A "signed distance": negative inside, positive outside.) The outline is the
  // band from `thickness` inside the edge to the edge; pixels half in get half ink.
  Rgb565 ink = inkOf(rgb);
  float hw = w / 2.0f, hh = h / 2.0f, cx = x + hw, cy = y + hh;
  if (r > hw) r = (int)hw;
  if (r > hh) r = (int)hh;
  for (int py = y - 1; py <= y + h; py++) {
    for (int px = x - 1; px <= x + w; px++) {
      float qx = fabsf(px + 0.5f - cx) - (hw - r), qy = fabsf(py + 0.5f - cy) - (hh - r);
      float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
      float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0.0f) - r;
      float cover = fminf(0.5f - d, d + thickness + 0.5f);
      if (cover <= 0) continue;
      blendInk255(px, py, ink, cover >= 1 ? 255 : (int)(cover * 255));
    }
  }
}

void drawLine(float x0, float y0, float x1, float y1, uint32_t rgb, uint8_t alpha) {
  // Xiaolin Wu: walk along the long axis one pixel at a time; on the short axis
  // the line usually falls between two pixels, so share the ink between them.
  Rgb565 ink = inkOf(rgb);
  bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
  if (steep) {
    float t = x0; x0 = y0; y0 = t;
    t = x1; x1 = y1; y1 = t;
  }
  if (x0 > x1) {
    float t = x0; x0 = x1; x1 = t;
    t = y0; y0 = y1; y1 = t;
  }
  float gradient = x1 - x0 < 1e-6f ? 0 : (y1 - y0) / (x1 - x0);
  int xs = (int)floorf(x0 + 0.5f), xe = (int)floorf(x1 + 0.5f);
  float yy = y0 + gradient * (xs - x0);
  for (int x = xs; x <= xe; x++, yy += gradient) {
    int yi = (int)floorf(yy);
    float frac = yy - yi;
    int a1 = (int)((1 - frac) * alpha), a2 = (int)(frac * alpha);
    if (steep) {
      blendInk255(yi, x, ink, a1);
      blendInk255(yi + 1, x, ink, a2);
    } else {
      blendInk255(x, yi, ink, a1);
      blendInk255(x, yi + 1, ink, a2);
    }
  }
}

void setTracking(int px) { tracking = px; }

void setPattern(Pattern p) { pattern = p; }

bf::Canvas glowCanvas(uint32_t refColor, uint32_t ink, float gain) {
  float ref = luma(refColor);
  glowCtx.refLuma = ref < 40 ? 40 : ref;
  glowCtx.ink = inkOf(ink);
  glowCtx.gain = gain;
  glowCtx.lastIn = 0xFFFFFFFFu;
  return {fbW, fbH, glowSpan, &glowCtx};
}

bf::Canvas restoreCanvas(BgFn fn, void* ctx) {
  restoreCtx.fn = fn;
  restoreCtx.ctx = ctx;
  return {fbW, fbH, restoreSpan, &restoreCtx};
}

bf::Canvas cellCanvas(uint8_t* cells, int w, int h) {
  cellCtx.cells = cells;
  cellCtx.w = w;
  cellCtx.h = h;
  return {w, h, cellSpan, &cellCtx};
}

bf::Canvas faceCanvas(uint32_t bg) {
  faceCtx.bg = bg;
  return {fbW, fbH, faceSpan, &faceCtx};
}

bf::Canvas tintCanvas(uint32_t refColor, uint32_t bg, uint32_t ink, float gain) {
  float ref = luma(refColor);
  tintCtx.refLuma = ref < 40 ? 40 : ref;   // very dark mood colors would make everything max out
  tintCtx.bg = bg;
  tintCtx.ink = ink;
  tintCtx.gain = gain;
  tintCtx.lastIn = 0xFFFFFFFFu;   // "nothing cached yet"
  return {fbW, fbH, tintSpan, &tintCtx};
}

}  // namespace gfx
