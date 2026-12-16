// themes.cpp -- the retro looks from "Desk Buddy retro display themes.pdf".
//
// Every theme follows the same recipe:
//   1. paint its background (a flat color, a texture, or a whole picture)
//   2. place the pet's eyes where the PDF has them (placeEyes)
//   3. paint the eyes through a Canvas that gives them the theme's look
//   4. add the text (time, mood, song...)
// Positions and colors were measured from the PDF pages (scaled to 320 x 170).
// The pieces shared with the music player skins (backgrounds, eye placement,
// LED dots...) live in theme_kit.cpp.

#include "themes.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "theme_kit.h"
#include "timeutil.h"

using namespace kit;   // placeEyes, loadBackground, cells... (theme_kit.h)

static const char* const NAMES[THEME_COUNT] = {"Modern", "BUDDY-OS", "Game Boy", "Nixie", "VFD",
                                               "Flip clock", "LED matrix", "LCD watch", "Synthwave"};
static const char* const IDS[THEME_COUNT] = {"modern", "buddyos", "gameboy", "nixie", "vfd",
                                             "flip", "led", "lcd", "synthwave"};

const char* themeName(uint8_t theme) { return theme < THEME_COUNT ? NAMES[theme] : "?"; }
const char* themeId(uint8_t theme) { return theme < THEME_COUNT ? IDS[theme] : "?"; }

int findTheme(const char* id) {
  for (int i = 0; i < THEME_COUNT; i++)
    if (!strcmp(id, IDS[i])) return i;
  return -1;
}

// ===========================================================================
// 0. Modern: exactly the design sheets
// ===========================================================================
static void drawModern(const ThemeView& v) {
  gfx::clear(bf::DESK.bg);
  bf::drawPose(gfx::faceCanvas(bf::DESK.bg), bf::DESK, v.pose, v.now);
}

// ===========================================================================
// 1. BUDDY-OS: green terminal (PDF page 1)
// ===========================================================================
static void drawBuddyOs(const ThemeView& v) {
  const uint32_t BG = 0x030E06, INK = 0x3CF56A, TEXT = 0x35D85E;
  gfx::clear(BG);

  char hm[8], clock[16];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  snprintf(clock, sizeof(clock), "%s%s%s", hm, ampm[0] ? " " : "", ampm);
  gfx::drawCp437(8, 8, "BUDDY-OS 1.0", TEXT, 1, 2);
  gfx::drawCp437(312 - 8 * gfx::cp437Length(clock), 8, clock, TEXT, 1, 2);

  // The eyes keep their shape and brightness but turn phosphor green (added as
  // light, so their glow fades smoothly into the dark glass).
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 112, 208, 85, 56, 0x000000, true, 1.15f);
  bf::drawPose(gfx::glowCanvas(pose.color, INK, 1.0f), t, pose, v.now);

  char line[200];
  if (v.musicValid && v.title[0]) {
    snprintf(line, sizeof(line), "> %s: %s", v.playing ? "playing" : "paused", v.title);
  } else {
    snprintf(line, sizeof(line), "> mood: %s", bf::poseName(v.mood));
    for (char* p = line; *p; p++)
      if (*p == '_') *p = ' ';
  }
  fitChars(line, 37);
  int end = gfx::drawCp437(8, 144, line, TEXT, 1, 2);
  if ((v.now / 530) % 2 == 0) gfx::drawCp437(end, 144, "\xE2\x96\x88", TEXT, 1, 2);   // blinking cursor
  gfx::darkenRows(1, 2, 0.75f);                                                        // scanlines
}

// ===========================================================================
// 2. Game Boy: pea-green LCD, every pixel a visible square (PDF page 2)
// ===========================================================================
static void drawGameBoy(const ThemeView& v) {
  // The four shades of the original Game Boy screen, darkest first.
  const uint32_t INK = 0x0F380F, MID = 0x306230, LIGHT = 0x8BAC0F;
  if (!loadBackground(faceKey(THEME_GAMEBOY))) {
    gameBoyGlass();
    gfx::cacheSave(faceKey(THEME_GAMEBOY));
  }

  // Draw the face on the coarse grid, then paint each lit cell as a solid block.
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 112, 208, 85, 52, 0, false);
  poseToCells(pose, t, v.now);
  for (int r = 0; r < ROWS; r++)
    for (int c = 0; c < COLS; c++)
      if (cells[r * COLS + c]) gfx::fillRect(CELL_X0 + c * CELL, CELL_Y0 + r * CELL, CELL, CELL, INK);

  char hm[8], lv[8];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  drawBold(10, 10, "BUDDY", INK);
  drawBold(310 - 8 * (int)strlen(hm), 10, hm, INK);

  drawBold(10, 147, "HP", INK);
  for (int i = 0; i < 10; i++) gfx::fillRect(31 + i * 9, 147, 7, 7, i < v.hp ? MID : LIGHT);
  snprintf(lv, sizeof(lv), "LV %02u", v.level);
  drawBold(310 - 8 * (int)strlen(lv), 147, lv, INK);
}

// ===========================================================================
// 3. Nixie: orange digits glowing inside glass tubes (PDF page 3)
// ===========================================================================
static void drawNixie(const ThemeView& v) {
  const uint32_t BG = 0x0C0805, CORE = 0xFFB566, HALO = 0xFF5A0A, EYE = 0xF7A04E;
  // Which digit goes in each tube. A real nixie clock leaves a tube dark rather
  // than showing a leading zero, so "9:41" lights only three tubes.
  char digits[5] = "    ";
  if (v.local >= 0) {
    LocalTime t = breakDown(v.local);
    int h = v.clock24 ? t.hour : (t.hour % 12 == 0 ? 12 : t.hour % 12);
    digits[0] = (v.clock24 || h >= 10) ? (char)('0' + h / 10) : ' ';
    digits[1] = (char)('0' + h % 10);
    digits[2] = (char)('0' + t.minute / 10);
    digits[3] = (char)('0' + t.minute % 10);
  }

  static const int TUBE_X[4] = {30, 92, 174, 236};
  const int TY = 57, TW = 54, TH = 92, TR = 16, BASELINE = 128;
  // The tubes never change (only which digit glows does), so they're drawn
  // once and kept in the cache: two versions, with and without the colon lit.
  uint32_t key = faceKey(THEME_NIXIE, v.local >= 0 ? 1 : 0);
  if (!loadBackground(key)) {
    gfx::clear(BG);
    for (int i = 0; i < 4; i++) nixieTube(TUBE_X[i], TY, TW, TH, TR);
    if (v.local >= 0) {   // the colon: two small neon dots
      glowDot(160, 91, 3, CORE, HALO);
      glowDot(160, 115, 3, CORE, HALO);
    }
    gfx::cacheSave(key);
  }
  for (int i = 0; i < 4; i++) {   // the lit digits
    if (digits[i] == ' ') continue;
    char d[2] = {digits[i], 0};
    int cx = TUBE_X[i] + TW / 2;
    gfx::drawTextCentered(FONT_NIXIE_GLOW, cx, BASELINE, d, HALO);
    gfx::drawTextCentered(FONT_NIXIE, cx, BASELINE, d, CORE);
  }

  // Small neon-outline eyes above the tubes: fill them glowing, then paint the
  // middle back to the background color.
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 138, 182, 34, 26, 0x000000, true);
  bf::drawPose(gfx::glowCanvas(pose.color, EYE, 1.0f), t, pose, v.now);
  t.glow = false;   // (a tint whose ink is the background color paints everything BG)
  bf::drawPose(gfx::tintCanvas(pose.color, BG, BG, 1.0f), t, innerEyes(pose, 2.6f / t.scale), v.now);
}

// ===========================================================================
// 4. VFD: teal vacuum fluorescent alarm clock with a dot mesh (PDF page 4)
// ===========================================================================
static void drawVfd(const ThemeView& v) {
  const uint32_t LIT = 0x55F0D2, HALO = 0x168070, DIM = 0x133331, GHOST = 0x0E2D29;
  if (!loadBackground(faceKey(THEME_VFD))) {
    vfdGlass();
    gfx::cacheSave(faceKey(THEME_VFD));
  }

  char hm[8];
  const char* ampm;
  bool timeOk = clockText(v, hm, sizeof(hm), &ampm);

  // Status words along the top, lit or dark like the segments of a real VFD.
  const char* words[5] = {ampm[0] ? ampm : "AM", "ALM", "PLAY", "SNOOZE", "WIFI"};
  bool lit[5] = {timeOk && ampm[0] != 0, false, v.musicValid && v.playing, false, v.weatherValid};
  gfx::setTracking(2);
  int x = 14;
  for (int i = 0; i < 5; i++) {
    if (lit[i]) glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, x, 19, words[i], LIT, HALO);
    else gfx::drawText(FONT_MONO_LABEL, x, 19, words[i], DIM);
    x += gfx::textWidth(FONT_MONO_LABEL, words[i]) + 16;
  }

  // Eyes and digits are painted through the mesh pattern.
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 38, 94, 95, 54, 0x000000, true);
  gfx::setPattern(gfx::PATTERN_MESH);
  bf::drawPose(gfx::glowCanvas(pose.color, LIT, 1.0f), t, pose, v.now);
  gfx::setPattern(gfx::PATTERN_NONE);

  // Big clock, right-aligned. Under each digit sits a faint "8": every segment
  // that could light up, which is what a dark VFD digit looks like.
  gfx::setTracking(4);
  char ghost[8];
  strcpy(ghost, hm);
  for (char* p = ghost; *p; p++)
    if (*p != ':') *p = '8';
  int dx = 300 - gfx::textWidth(FONT_MONO_DIGITS, hm);
  gfx::drawText(FONT_MONO_DIGITS, dx, 100, ghost, GHOST);
  gfx::drawText(FONT_MONO_DIGITS_GLOW, dx, 100, hm, HALO);
  gfx::setPattern(gfx::PATTERN_MESH);
  gfx::drawText(FONT_MONO_DIGITS, dx, 100, hm, LIT);
  gfx::setPattern(gfx::PATTERN_NONE);

  char line[40];
  weatherOrMood(v, line, sizeof(line));
  gfx::setTracking(2);
  int lx = 300 - gfx::textWidth(FONT_MONO_LABEL, line);
  glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, lx, 126, line, LIT, HALO);
  gfx::setTracking(0);
}

// ===========================================================================
// 5. Flip clock: one eye on each split-flap card (PDF page 5)
// ===========================================================================
static void drawFlip(const ThemeView& v) {
  const uint32_t BG = 0x161618, TOP = 0x333238, EYE = 0xF2F1EC, TEXT = 0xD6D5DA;
  static const int CARD_X[2] = {44, 168};
  const int CY = 22, CW = 108, CH = 98, CR = 9;
  if (!loadBackground(faceKey(THEME_FLIP))) {
    gfx::clear(BG);
    for (int x : CARD_X) flipCard(x, CY, CW, CH, CR);
    gfx::cacheSave(faceKey(THEME_FLIP));
  }

  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 98, 222, 72, 56, TOP, false);
  bf::drawPose(gfx::tintCanvas(pose.color, TOP, EYE, 1.0f), t, pose, v.now);

  // The split between the two flaps runs across the eye, with hinge tabs.
  for (int x : CARD_X) flipSplit(x, CY, CW, CH);

  char hm[8], date[24];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  gfx::setTracking(2);
  if (v.local >= 0 && v.dateKnown) {
    LocalTime lt = breakDown(v.local);
    snprintf(date, sizeof(date), "%s %d %s", DAYS3[lt.weekday], lt.day, MONTHS3[lt.month - 1]);
    gfx::drawText(FONT_NARROW, 32, 147, date, TEXT);
  }
  gfx::drawTextRight(FONT_NARROW, 288, 147, hm, TEXT);
  gfx::setTracking(0);
}

// ===========================================================================
// 6. LED matrix: red dot eyes and a scrolling amber line (PDF page 6)
// ===========================================================================

static void drawLed(const ThemeView& v) {
  const uint32_t EYE = 0xFF5A36, EYE_HALO = 0x5E1709;
  const uint32_t TEXT = 0xFFB43A, TEXT_HALO = 0x3A2209;
  const int TEXT_ROW = 41;   // the marquee uses cell rows 41..48 (pixels 124..147)
  if (!loadBackground(faceKey(THEME_LED))) {   // every LED, unlit
    ledBoard();
    gfx::cacheSave(faceKey(THEME_LED));
  }

  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 118, 202, 52, 55, 0, false);
  poseToCells(pose, t, v.now);
  for (int pass = 0; pass < 2; pass++)
    for (int r = 0; r < ROWS; r++)
      for (int c = 0; c < COLS; c++)
        if (cells[r * COLS + c]) ledDot(c, r, pass, EYE, EYE_HALO);

  // The scrolling line, in the 8 x 8 CP437 font: one LED per font pixel.
  char text[200], hm[8], extra[40];
  const char* ampm;
  if (v.musicValid && v.title[0]) {
    snprintf(text, sizeof(text), "%s \xC2\xB7 %s%s%s \xC2\xB7 ", v.playing ? "PLAYING" : "PAUSED", v.title,
             v.artist[0] ? " \xC2\xB7 " : "", v.artist);
  } else {
    clockText(v, hm, sizeof(hm), &ampm);
    weatherOrMood(v, extra, sizeof(extra));
    snprintf(text, sizeof(text), "%s%s%s \xC2\xB7 %s \xC2\xB7 ", hm, ampm[0] ? " " : "", ampm, extra);
  }
  upperAscii(text);
  // Lay the text out as LED columns (one per font column).
  static uint8_t columns[1400];
  int n = textColumns(text, columns, sizeof(columns));
  // Move one LED column every 70 ms, like a real sign; loop with a short gap.
  int total = n + 10;
  memset(columns + n, 0, 10);
  int shift = (int)((v.now / 70) % (uint32_t)total);
  for (int pass = 0; pass < 2; pass++) {
    for (int c = 0; c < COLS; c++) {
      uint8_t bits = columns[(c + shift) % total];
      for (int row = 0; row < 8; row++)
        if (bits & (1 << row)) ledDot(c, TEXT_ROW + row, pass, TEXT, TEXT_HALO);
    }
  }
}

// ===========================================================================
// 7. LCD watch: dark segments on grey-green glass with a soft shadow (PDF page 7)
// ===========================================================================
static void drawLcd(const ThemeView& v) {
  const uint32_t BG = 0xC4CAB0, INK = 0x1D251A, SHADOW = 0xADB399, GHOST = 0xB9BFA5, DIM = 0x9DA28A;
  if (!loadBackground(faceKey(THEME_LCD))) {
    lcdGlass();
    // Menu: PET is the selected mode.
    gfx::setTracking(2);
    int x = 14;
    const char* menu[4] = {"MODE", "ALARM", "PET", "STATS"};
    for (int i = 0; i < 4; i++) {
      if (i == 2) {
        gfx::drawCp437(x, 11, "\xE2\x96\xB8", INK, 1, 1);   // ▸
        x += 11;
      }
      x = gfx::drawText(FONT_MONO_LABEL, x, 19, menu[i], i == 2 ? INK : DIM) + 16;
    }
    // The ghost "88:88" every LCD digit shows faintly when it's off.
    gfx::setTracking(3);
    gfx::drawText(FONT_MONO_ITALIC, 300 - gfx::textWidth(FONT_MONO_ITALIC, "88:88"), 107, "88:88", GHOST);
    gfx::setTracking(0);
    gfx::cacheSave(faceKey(THEME_LCD));
  }

  // Eyes: a soft shadow first (2 px down-right), then the dark segments.
  bf::Pose shadow = v.pose, pose = v.pose;
  bf::Target ts = placeEyes(shadow, 37, 73, 84, 28, BG, false);
  bf::drawPose(gfx::tintCanvas(shadow.color, BG, SHADOW, 1.0f), ts, shadow, v.now);
  bf::Target t = placeEyes(pose, 35, 71, 82, 28, BG, false);
  bf::drawPose(gfx::tintCanvas(pose.color, BG, INK, 1.0f), t, pose, v.now);

  // MOOD and four bars (filled = happy).
  gfx::setTracking(1);
  gfx::drawText(FONT_MONO_LABEL, 20, 119, "MOOD", SHADOW);
  int bx = gfx::drawText(FONT_MONO_LABEL, 19, 118, "MOOD", INK) + 8;
  int bars = (v.hp * 4 + 5) / 10;
  for (int i = 0; i < 4; i++) {
    if (i < bars) gfx::fillRect(bx + i * 8, 109, 5, 10, INK);
    else gfx::strokeRoundRect(bx + i * 8, 109, 5, 10, 0, 1.0f, INK);
  }

  // Time in slanted digits, right-aligned over the ghost "88:88".
  char hm[8];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  gfx::setTracking(3);
  int tx = 300 - gfx::textWidth(FONT_MONO_ITALIC, hm);
  gfx::drawText(FONT_MONO_ITALIC, tx + 3, 109, hm, SHADOW);
  gfx::drawText(FONT_MONO_ITALIC, tx, 107, hm, INK);

  gfx::setTracking(2);
  if (ampm[0]) {
    gfx::drawTextRight(FONT_MONO_LABEL, 299, 51, ampm, SHADOW);
    gfx::drawTextRight(FONT_MONO_LABEL, 298, 50, ampm, INK);
  }
  if (v.local >= 0 && v.dateKnown) {
    LocalTime lt = breakDown(v.local);
    char date[16];
    snprintf(date, sizeof(date), "%.2s %d-%d", DAYS3[lt.weekday], lt.month, lt.day);
    gfx::drawTextRight(FONT_MONO_LABEL, 300, 132, date, SHADOW);
    gfx::drawTextRight(FONT_MONO_LABEL, 299, 131, date, INK);
  }
  gfx::setTracking(0);
}

// ===========================================================================
// 8. Synthwave: neon eyes on a striped sunset over a moving grid (PDF page 8)
// ===========================================================================

static void drawSynthwave(const ThemeView& v) {
  const uint32_t NEON = 0x35E0E4, TEXT = 0xFFD2F5, TEXT_HALO = 0xD02FA8;
  synthPrepare((v.now % 1400) / 1400.0f);   // the floor scrolls toward you every 1.4 s
  if (!loadBackground(faceKey(THEME_SYNTHWAVE))) {   // sky and sun don't move: cache them
    synthSky();
    gfx::cacheSave(faceKey(THEME_SYNTHWAVE));
  }
  synthFloor();

  // Neon-tube eyes: glowing fill, then the inside painted back to the picture
  // behind (sun, sky), then a faint cyan tint so the tube looks like glass.
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 128, 192, 56, 52, 0x000000, true);
  neonEyes(pose, t, NEON, 3.2f, synthPixel, nullptr, v.now);

  char hm[8], label[32];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  snprintf(label, sizeof(label), "%s", v.label);
  upperAscii(label);
  gfx::setTracking(2);
  glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, 10, 20, hm, TEXT, TEXT_HALO);
  glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, 310 - gfx::textWidth(FONT_MONO_LABEL, label), 20, label, TEXT,
           TEXT_HALO);
  gfx::setTracking(0);
}

// ===========================================================================

void drawTheme(uint8_t theme, const ThemeView& v) {
  switch (theme) {
    case THEME_BUDDY_OS: drawBuddyOs(v); break;
    case THEME_GAMEBOY: drawGameBoy(v); break;
    case THEME_NIXIE: drawNixie(v); break;
    case THEME_VFD: drawVfd(v); break;
    case THEME_FLIP: drawFlip(v); break;
    case THEME_LED: drawLed(v); break;
    case THEME_LCD: drawLcd(v); break;
    case THEME_SYNTHWAVE: drawSynthwave(v); break;
    default: drawModern(v); break;
  }
  gfx::setTracking(0);   // never leak a setting into the next screen
  gfx::setPattern(gfx::PATTERN_NONE);
}
