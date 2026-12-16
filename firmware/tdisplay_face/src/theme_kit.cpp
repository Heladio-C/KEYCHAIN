// theme_kit.cpp -- see theme_kit.h. Positions and colors were measured from
// "Desk Buddy retro display themes.pdf" (scaled to 320 x 170).

#include "theme_kit.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "timeutil.h"

namespace kit {

// ===========================================================================
// The pet's eyes
// ===========================================================================

// The rest eye in expressions.py is 88 design units tall, and the two eye
// centers are 110 apart. Layouts are measured against these.
static const float REST_EYE_H = 88.0f;
static const float EYE_GAP = 110.0f;

bf::Target placeEyes(bf::Pose& pose, float leftX, float rightX, float y, float eyeH, uint32_t bg, bool glow,
                     float widen) {
  float s = eyeH / REST_EYE_H;                         // pixels per design unit
  float spread = ((rightX - leftX) / s - EYE_GAP) / 2;  // extra design units per eye
  pose.left.x -= spread;
  pose.right.x += spread;
  pose.left.w *= widen;
  pose.right.w *= widen;
  for (int i = 0; i < pose.accCount; i++) {   // glyphs beside one eye move with it
    bf::Acc& a = pose.acc[i];
    if (a.kind != bf::ACC_GLYPH) continue;
    if (a.x < 140) a.x -= spread;
    else if (a.x > 180) a.x += spread;
  }
  // The design face is centered on (160, 85): put that point between the eyes.
  return {W, H, s, (leftX + rightX) / 2 - 160 * s, y - 85 * s, false, bg, glow};
}

bf::Pose innerEyes(bf::Pose p, float t) {
  bf::Eye* eyes[2] = {&p.left, &p.right};
  for (bf::Eye* e : eyes) {
    bool solid = e->shape == bf::SHAPE_RECT || e->shape == bf::SHAPE_HEART || e->shape == bf::SHAPE_STAR;
    float h = fabsf(e->h) - 2 * t;
    if (!solid || e->w - 2 * t <= 1 || h <= 1) {
      e->x = -10000;   // a line already (arc, spiral, cross) or too thin: keep it whole
      continue;
    }
    e->w -= 2 * t;
    e->h = e->h < 0 ? -h : h;
    e->r = e->r > t ? e->r - t : 0;
  }
  p.accCount = 0;
  return p;
}

void neonEyes(const bf::Pose& pose, bf::Target t, uint32_t ink, float thickness, gfx::BgFn restore, void* ctx,
              uint32_t now) {
  bf::drawPose(gfx::glowCanvas(pose.color, ink, 1.0f), t, pose, now);   // glowing, filled
  bf::Pose inner = innerEyes(pose, thickness / t.scale);
  t.glow = false;
  bf::drawPose(gfx::restoreCanvas(restore, ctx), t, inner, now);        // hollow it out
  bf::drawPose(gfx::glowCanvas(pose.color, ink, 0.12f), t, inner, now);  // tinted glass
}

// ===========================================================================
// The low-resolution grid
// ===========================================================================

uint8_t cells[COLS * ROWS];

// pixel = CELL_X0 + CELL * cell, so the same design-to-pixel mapping in cells is
// scale / CELL and (offset - CELL_X0) / CELL.
bf::Target toCells(const bf::Target& t) {
  return {(int16_t)COLS, (int16_t)ROWS, t.scale / CELL, (t.ox - CELL_X0) / CELL, (t.oy - CELL_Y0) / CELL, true, 0, false};
}

void poseToCells(const bf::Pose& pose, const bf::Target& t, uint32_t now) {
  memset(cells, 0, sizeof(cells));
  bf::drawPose(gfx::cellCanvas(cells, COLS, ROWS), toCells(t), pose, now);
}

void ledDot(int c, int r, int pass, uint32_t core, uint32_t halo) {
  int x = CELL_X0 + c * CELL, y = CELL_Y0 + r * CELL;
  if (pass == 0) gfx::fillRect(x - 1, y - 1, 4, 4, halo);
  else gfx::fillRect(x, y, 2, 2, core);
}

int textColumns(const char* utf8, uint8_t* columns, int max) {
  int n = 0;
  while (n < max - 10) {
    uint32_t code = gfx::nextCodepoint(utf8);
    if (!code) break;
    const uint8_t* glyph = CP437_FONT[gfx::cp437Of(code)];
    int first = 0, last = 7;   // the CP437 font has blank columns built in: skip them
    while (first < 8 && glyph[first] == 0) first++;
    while (last >= 0 && glyph[last] == 0) last--;
    if (first > last) {   // a space: three dark columns
      for (int k = 0; k < 3; k++) columns[n++] = 0;
      continue;
    }
    for (int c = first; c <= last; c++) columns[n++] = glyph[c];
    columns[n++] = 0;
  }
  return n;
}

// ===========================================================================
// Backgrounds
// ===========================================================================

bool loadBackground(uint32_t key) {
  if (!gfx::cacheHas(key)) return false;
  gfx::cacheLoad();
  return true;
}

void gameBoyGlass() {
  gfx::clear(0x9BBC0F);
  for (int x = 0; x < W; x += CELL) gfx::fillRect(x, 0, 1, H, 0x91B10E);
  for (int y = 0; y < H; y += CELL) gfx::fillRect(0, y, W, 1, 0x91B10E);
}

void vfdGlass() {
  gfx::clear(0x040A0A);
  for (int y = 1; y < H; y += 3)
    for (int x = 1; x < W; x += 3) gfx::fillRect(x, y, 1, 1, 0x0C1918);
}

void ledBoard() {
  gfx::clear(0x170807);
  for (int r = 0; r < ROWS; r++)
    for (int c = 0; c < COLS; c++) gfx::fillRect(CELL_X0 + c * CELL, CELL_Y0 + r * CELL, 2, 2, 0x2E110E);
}

void lcdGlass() {
  gfx::clear(0xC4CAB0);
  for (int i = 0; i < 12; i++) {   // darker toward the edges, like glass in a bezel
    uint8_t a = (uint8_t)((12 - i) * 10);
    gfx::blendRect(i, i, W - 2 * i, 1, 0x9FA58B, a);
    gfx::blendRect(i, H - 1 - i, W - 2 * i, 1, 0x9FA58B, a);
    gfx::blendRect(i, i + 1, 1, H - 2 * i - 2, 0x9FA58B, a);
    gfx::blendRect(W - 1 - i, i + 1, 1, H - 2 * i - 2, 0x9FA58B, a);
  }
}

void nixieTube(int x, int y, int w, int h, int r, bool ghosts) {
  gfx::fillRoundRect(x, y, w, h, r, 0x150C07);
  // The anode mesh in front of the digits: diagonal lines both ways.
  gfx::pushClip(x + 3, y + 3, w - 6, h - 6);
  for (int k = -h; k < w; k += 7) {
    gfx::drawLine(x + k, y, x + k + h, y + h, 0x4A260E, 90);
    gfx::drawLine(x + k + h, y, x + k, y + h, 0x4A260E, 90);
  }
  gfx::popClip();
  // The unlit digits stacked behind the lit one, faintly visible.
  int baseline = y + h / 2 + 25;
  if (ghosts) {
    gfx::drawTextCentered(FONT_NIXIE, x + w / 2, baseline, "8", 0x2C1709);
    gfx::drawTextCentered(FONT_NIXIE, x + w / 2, baseline, "0", 0x2C1709);
  }
  gfx::strokeRoundRect(x, y, w, h, r, 1.5f, 0x5E3418);
}

void flipCard(int x, int y, int w, int h, int r) {
  gfx::fillRoundRect(x, y, w, h, r, 0x333238);
  gfx::pushClip(x, y + h / 2, w, h);   // the lower flap is a little darker (it faces down)
  gfx::fillRoundRect(x, y, w, h, r, 0x2A292E);
  gfx::popClip();
}

void flipSplit(int x, int y, int w, int h) {
  int mid = y + h / 2;
  gfx::fillRect(x, mid - 1, w, 2, 0x0D0D0F);
  gfx::fillRect(x - 1, mid - 3, 3, 6, 0x0D0D0F);
  gfx::fillRect(x + w - 2, mid - 3, 3, 6, 0x0D0D0F);
}

// ---------------------------------------------------------------------------
// Synthwave. The picture is worked out per row once per frame, so painting it
// (and "un-painting" the inside of the neon eyes) is mostly lookups.
// ---------------------------------------------------------------------------
static const float SUN_X = 160, SUN_Y = 88, SUN_R = 50;
static const int FLOOR_TOP = HORIZON + 2, FLOOR_ROWS = H - FLOOR_TOP;
static struct {
  uint32_t sky[H];      // sky color for each row above the horizon
  uint32_t sun[H];      // sun color for each row (0 = no sun / a stripe gap)
  float sunHalf[H];     // half the sun's width on that row
  float gridLine[H];    // 0..1: how much of a horizontal grid line is on that row
  // For each floor row, the 17 colors from "no grid line" (0) to "full line" (16),
  // already in the panel's format. Mixing colors per pixel is slow on the chip;
  // looking them up is fast.
  uint16_t floorLut[FLOOR_ROWS][17];
} synth;

static uint32_t floorColor(int y, float line) {
  float depth = (y - HORIZON) / 58.0f;
  return bf::mixColor(bf::mixColor(0x1A0530, 0x2C0439, depth), 0xF952DA, line * (0.35f + 0.65f * depth));
}

// 0..1: how much of a vertical grid line covers pixel (x, y) on the floor.
// The lines fan out from the middle: 52 px apart at the horizon, 90 px at the
// bottom. d = how far this pixel is from the nearest line.
static inline float verticalLine(int x, int y) {
  float spacing = 52 + 38 * (y - HORIZON) / 58.0f;
  float u = (x + 0.5f - 160) / spacing;
  float d = fabsf(u - floorf(u + 0.5f)) * spacing;
  float v = d < 1.2f ? 1.2f - d : 0;
  return v > 1 ? 1 : v;
}

void synthPrepare(float phase) {
  for (int y = 0; y < H; y++) {
    float t = (float)y / HORIZON;
    uint32_t sky = bf::mixColor(0x140A28, 0x2A0B3E, t);
    if (y > 90) sky = bf::mixColor(sky, 0x5A1458, (y - 90) / 21.0f * 0.25f);   // haze above the horizon
    synth.sky[y] = sky;
    // Sun: a circle, cut into bands by gaps every 12 rows, fading yellow -> orange -> pink.
    float dy = y + 0.5f - SUN_Y;
    bool gap = ((y - 40) % 12 + 12) % 12 >= 9;
    if (y < HORIZON && fabsf(dy) < SUN_R && !gap) {
      synth.sunHalf[y] = sqrtf(SUN_R * SUN_R - dy * dy);
      float s = (y - (SUN_Y - SUN_R)) / (HORIZON - (SUN_Y - SUN_R));
      synth.sun[y] = s < 0.5f ? bf::mixColor(0xFFD21A, 0xFD8C3E, s * 2) : bf::mixColor(0xFD8C3E, 0xFF4F7B, (s - 0.5f) * 2);
    } else {
      synth.sunHalf[y] = -1;
      synth.sun[y] = 0;
    }
    synth.gridLine[y] = 0;
  }
  // Horizontal grid lines: a line at depth z shows up 56 / z rows below the
  // horizon (twice as far away = half as low). The depths grow by x1.5 each
  // line, so sliding them all by `phase` (0..1) and wrapping loops seamlessly:
  // the floor scrolls toward you.
  for (int n = 0; n < 9; n++) {
    float z = powf(1.5f, n - phase);
    float ly = HORIZON + 56.0f / z;
    for (int y = (int)ly - 1; y <= (int)ly + 1; y++) {
      if (y <= HORIZON + 1 || y >= H) continue;
      float a = 1 - fabsf(y + 0.5f - ly);
      if (a > synth.gridLine[y]) synth.gridLine[y] = a;
    }
  }
  for (int r = 0; r < FLOOR_ROWS; r++)
    for (int i = 0; i <= 16; i++) synth.floorLut[r][i] = gfx::toPanel(floorColor(FLOOR_TOP + r, i / 16.0f));
}

uint32_t synthPixel(int x, int y, void* ctx) {
  (void)ctx;
  if (y < HORIZON) {
    uint32_t c = synth.sky[y];
    if (synth.sunHalf[y] >= 0) {
      float cover = synth.sunHalf[y] - fabsf(x + 0.5f - SUN_X) + 0.5f;   // smooth left/right edge
      if (cover > 0) c = bf::mixColor(c, synth.sun[y], cover > 1 ? 1 : cover);
    }
    return c;
  }
  if (y < FLOOR_TOP) return 0xF952DA;   // the bright horizon line
  float v = verticalLine(x, y);
  return floorColor(y, v > synth.gridLine[y] ? v : synth.gridLine[y]);
}

uint32_t cachedPixel(int x, int y, void* ctx) {
  return gfx::cacheRgb(x, y, ctx ? *static_cast<uint32_t*>(ctx) : 0);
}

void synthSky() {
  for (int y = 0; y < HORIZON; y++) {   // one color per row, then the sun's slice of it
    gfx::fillRect(0, y, W, 1, synth.sky[y]);
    if (synth.sunHalf[y] < 0) continue;
    int x0 = (int)(SUN_X - synth.sunHalf[y]) - 1, x1 = (int)(SUN_X + synth.sunHalf[y]) + 1;
    for (int x = x0; x <= x1; x++) gfx::setPixelRaw(x, y, gfx::toPanel(synthPixel(x, y, nullptr)));
  }
  for (int i = 1; i <= 4; i++) gfx::blendRect(0, HORIZON - i, W, 1, 0xF952DA, (uint8_t)(70 / i));   // horizon glow
  gfx::fillRect(0, HORIZON, W, FLOOR_TOP - HORIZON, 0xF952DA);
}

void synthFloor(int shadeFrom, uint32_t shade, uint8_t shadeAlpha) {
  uint16_t shaded[17];
  for (int y = FLOOR_TOP; y < H; y++) {   // one row at a time
    const uint16_t* lut = synth.floorLut[y - FLOOR_TOP];
    if (y >= shadeFrom) {   // under the band: the same 17 colors, darkened
      for (int i = 0; i <= 16; i++) shaded[i] = gfx::toPanel(bf::mixColor(floorColor(y, i / 16.0f), shade, shadeAlpha / 255.0f));
      lut = shaded;
    }
    float base = synth.gridLine[y];   // the horizontal line covers the whole row (or not)
    uint16_t baseColor = lut[(int)(base * 16 + 0.5f)];
    for (int x = 0; x < W; x++) gfx::setPixelRaw(x, y, baseColor);
    // Then only the few pixels near each vertical line, instead of testing all 320.
    float spacing = 52 + 38 * (y - HORIZON) / 58.0f;
    for (int k = -(int)(160 / spacing) - 1; k <= (int)(160 / spacing) + 1; k++) {
      int cx = (int)floorf(160 + k * spacing);
      for (int x = cx - 2; x <= cx + 2; x++) {
        float v = verticalLine(x, y);
        if (v > base) gfx::setPixelRaw(x, y, lut[(int)(v * 16 + 0.5f)]);
      }
    }
  }
}

// ===========================================================================
// Text
// ===========================================================================

const char* const DAYS3[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
const char* const MONTHS3[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
static const char* const WEATHER_WORDS[] = {"CLEAR", "PARTLY CLOUDY", "CLOUDY", "FOG", "DRIZZLE", "RAIN", "SNOW", "STORM"};

void upperAscii(char* s) {
  for (; *s; s++)
    if (*s >= 'a' && *s <= 'z') *s = (char)(*s - 'a' + 'A');
}

bool clockText(const ThemeView& v, char* out, size_t n, const char** ampm) {
  *ampm = "";
  if (v.local < 0) {
    snprintf(out, n, "--:--");
    return false;
  }
  LocalTime t = breakDown(v.local);
  if (v.clock24) {
    snprintf(out, n, "%02d:%02d", t.hour, t.minute);
  } else {
    snprintf(out, n, "%d:%02d", t.hour % 12 == 0 ? 12 : t.hour % 12, t.minute);
    *ampm = t.hour < 12 ? "AM" : "PM";
  }
  return true;
}

void moodWord(const ThemeView& v, char* out, size_t n) {
  snprintf(out, n, "%s", bf::poseName(v.mood));
  for (char* p = out; *p; p++)
    if (*p == '_') *p = ' ';
  upperAscii(out);
}

void weatherOrMood(const ThemeView& v, char* out, size_t n) {
  if (v.weatherValid) {
    float t = v.celsius ? v.tempC : v.tempC * 9 / 5 + 32;
    snprintf(out, n, "%d\xC2\xB0%s %s", (int)lroundf(t), v.celsius ? "C" : "F", WEATHER_WORDS[v.weatherKind % 8]);
  } else {
    char mood[24];
    moodWord(v, mood, sizeof(mood));
    snprintf(out, n, "MOOD %s", mood);
  }
}

void fitChars(char* s, int maxChars) {
  if (gfx::cp437Length(s) <= maxChars) return;
  const char* p = s;
  const char* cut = s;
  int count = 0;
  while (gfx::nextCodepoint(p)) {
    if (++count > maxChars - 3) break;
    cut = p;
  }
  strcpy(const_cast<char*>(cut), "...");
}

void duration(char* out, size_t n, float seconds) {
  int s = seconds < 0 ? 0 : (int)seconds;
  snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

int drawBold(int x, int y, const char* text, uint32_t rgb) {
  gfx::drawCp437(x + 1, y, text, rgb, 1, 1);
  return gfx::drawCp437(x, y, text, rgb, 1, 1);
}

void glowText(const gfx::Font& font, const gfx::Font& glow, int x, int baseline, const char* text, uint32_t core,
              uint32_t halo) {
  gfx::drawText(glow, x, baseline, text, halo);
  gfx::drawText(font, x, baseline, text, core);
}

void marquee(const gfx::Font& font, int x, int baseline, int width, const char* text, uint32_t rgb, uint32_t sinceMs,
             uint32_t now) {
  int tw = gfx::textWidth(font, text);
  gfx::pushClip(x, baseline - font.ascent - 2, width, font.lineHeight + 4);
  if (tw <= width) {
    gfx::drawText(font, x, baseline, text, rgb);
  } else {
    const int GAP = 48;   // space between the end and the next copy
    const float PX_PER_S = 30;
    const uint32_t PAUSE_MS = 1800;
    uint32_t slideMs = (uint32_t)((tw + GAP) * 1000 / PX_PER_S);
    uint32_t t = (now - sinceMs) % (PAUSE_MS + slideMs);
    int shift = t < PAUSE_MS ? 0 : (int)((t - PAUSE_MS) * PX_PER_S / 1000);
    gfx::drawText(font, x - shift, baseline, text, rgb);
    gfx::drawText(font, x - shift + tw + GAP, baseline, text, rgb);
  }
  gfx::popClip();
}

void glowDot(float cx, float cy, float r, uint32_t core, uint32_t glow) {
  int R = (int)(r * 3 + 2);
  for (int y = (int)cy - R; y <= (int)cy + R; y++) {
    for (int x = (int)cx - R; x <= (int)cx + R; x++) {
      float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
      if (d <= r) gfx::blendPixel(x, y, core, d > r - 1 ? (uint8_t)((r - d) * 255) : 255);
      if (d > r - 1) gfx::blendPixel(x, y, glow, (uint8_t)(110 * expf(-(d - r) / (r * 0.8f))));
    }
  }
}

}  // namespace kit
