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
inline void blendPixel(int x, int y, Rgb565 ink, int alpha) {
  if (x < clipX0 || x >= clipX1 || y < clipY0 || y >= clipY1 || alpha <= 0) return;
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
      blendPixel(penX + g.dx + col, y, ink, alpha);
    }
  }
}

Rgb565 inkOf(uint32_t rgb) { return split(toPanel(rgb)); }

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
    {0x201C, '"'}, {0x201D, '"'}, {0x2013, '-'}, {0x2014, '-'}, {0x2588, 0xDB},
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
      blendPixel(px, py, ink, alpha);
    }
  }
}

void fillCircle(int cx, int cy, int r, uint32_t rgb) { fillRoundRect(cx - r, cy - r, 2 * r, 2 * r, r, rgb); }

void darkenRows(int firstRow, int step, float keep) {
  int k = (int)(keep * 256);
  for (int y = firstRow; y < fbH; y += step) {
    uint16_t* p = fb + y * fbW;
    for (int x = 0; x < fbW; x++) {
      Rgb565 c = split(p[x]);
      c.r = c.r * k >> 8;
      c.g = c.g * k >> 8;
      c.b = c.b * k >> 8;
      p[x] = join(c);
    }
  }
}

void setClip(int x, int y, int w, int h) {
  clipX0 = x < 0 ? 0 : x;
  clipY0 = y < 0 ? 0 : y;
  clipX1 = x + w > fbW ? fbW : x + w;
  clipY1 = y + h > fbH ? fbH : y + h;
}

void resetClip() { setClip(0, 0, fbW, fbH); }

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
    if (g) w += g->advance;
  }
  return w;
}

int drawText(const Font& f, int x, int baseline, const char* utf8, uint32_t rgb) {
  Rgb565 ink = inkOf(rgb);
  while (uint32_t code = nextCodepoint(utf8)) {
    const Glyph* g = glyphOrFallback(f, code);
    if (!g) continue;
    if (g->w) drawGlyph(f, *g, x, baseline, ink);
    x += g->advance;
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
    used += g->advance;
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
              for (int dx = 0; dx < sx; dx++) blendPixel(x + col * sx + dx, y + row * sy + dy, ink, 15);
      x += 8 * sx;
    }
  }
  return x;
}

int cp437Length(const char* utf8) {
  int n = 0;
  while (uint32_t code = nextCodepoint(utf8)) n += code == 0x2026 ? 3 : 1;
  return n;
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
