// player.cpp -- the music player skins (see player.h).
//
// Every skin has the same structure:
//   1. background: from the cache, or drawn once and saved (kit::loadBackground)
//   2. the pet, painted in the skin's style
//   3. title, artist, progress
//   4. something that moves to the beat
//
// About "the beat": the keychain can't hear the music (the iPhone only sends the
// song's title, artist and position), so the visualizers here are pretend ones:
// they pulse at the vibe's typical tempo (vibes.cpp) and wiggle with a few
// slow sine waves. Once there's a microphone, they could follow the real sound.

#include "player.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "theme_kit.h"
#include "vibes.h"

using namespace kit;

// ===========================================================================
// Shared pieces
// ===========================================================================

// Everything a skin needs to know about the song, worked out once per frame.
struct Song {
  const char* title;
  const char* artist;
  bool playing;
  float beats;      // how many beats into the song (positionS x tempo); stops when paused
  float kick;       // 1 right on each beat, fading to 0 before the next one
  float progress;   // 0..1 through the song (0 when the length is unknown)
  char pos[12];     // "1:23"
  char len[12];     // "3:20" ("" when unknown)
};

static Song songOf(uint8_t vibe, const ThemeView& v) {
  Song s;
  s.title = v.title && v.title[0] ? v.title : "Unknown song";
  s.artist = v.artist ? v.artist : "";
  s.playing = v.playing;
  s.beats = v.positionS * vibeInfo(vibe).bpm / 60.0f;
  float beatPhase = s.beats - floorf(s.beats);   // 0..1 inside the current beat
  s.kick = s.playing ? expf(-5 * beatPhase) : 0;
  s.progress = v.durationS > 0 ? v.positionS / v.durationS : 0;
  if (s.progress > 1) s.progress = 1;
  duration(s.pos, sizeof(s.pos), v.positionS);
  if (v.durationS > 0) duration(s.len, sizeof(s.len), v.durationS);
  else s.len[0] = 0;
  return s;
}

// A pretend spectrum analyzer: how tall bar i of n should be (0..1).
//   - low bars (bass) jump on every beat
//   - each bar also wobbles at its own speed, so they don't move together
//   - high bars get a little "hi-hat" tick halfway between beats
static float spectrumBar(int i, int n, const Song& s, float seconds) {
  if (!s.playing) return 0.06f;   // paused: everything settles to the floor
  float pos = (float)i / (n - 1);   // 0 = lowest frequency, 1 = highest
  float wobble = 0.5f + 0.5f * sinf(seconds * (3.1f + i * 1.7f) + i * 2.3f) * sinf(seconds * (1.3f + i * 0.9f));
  float offBeat = s.beats + 0.5f - floorf(s.beats + 0.5f);
  float hat = offBeat < 0.15f ? 0.3f * pos : 0;
  float level = (0.25f + 0.35f * (1 - pos)) * (0.4f + 0.6f * wobble) + s.kick * (0.6f * (1 - pos) + 0.15f) + hat;
  return level > 1 ? 1 : level;
}

// A copy of `text` with a-z capitalized, for the all-caps retro displays.
static void upperCopy(char* out, size_t n, const char* text) {
  snprintf(out, n, "%s", text);
  upperAscii(out);
}

// ===========================================================================
// LO-FI -> BUDDY-OS terminal
// ===========================================================================
static void skinChill(const ThemeView& v, const Song& s) {
  const uint32_t BG = 0x030E06, INK = 0x3CF56A, TEXT = 0x35D85E;
  gfx::clear(BG);

  char hm[8], right[32];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  snprintf(right, sizeof(right), "\xE2\x99\xAA lo-fi  %s%s%s", hm, ampm[0] ? " " : "", ampm);   // ♪ lo-fi 2:05 PM
  gfx::drawCp437(8, 8, "BUDDY-OS 1.0", TEXT, 1, 2);
  gfx::drawCp437(312 - 8 * gfx::cp437Length(right), 8, right, TEXT, 1, 2);

  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 124, 196, 60, 40, 0x000000, true, 1.15f);
  bf::drawPose(gfx::glowCanvas(pose.color, INK, 1.0f), t, pose, v.now);

  char line[200];
  snprintf(line, sizeof(line), "> %s: %s", s.playing ? "playing" : "paused", s.title);
  fitChars(line, 38);
  gfx::drawCp437(8, 98, line, TEXT, 1, 2);
  snprintf(line, sizeof(line), "> by: %s", s.artist[0] ? s.artist : "?");
  fitChars(line, 38);
  gfx::drawCp437(8, 118, line, TEXT, 1, 2);

  // A progress bar made of text: "> [█████░░░░░░░░] 1:23/3:20"
  int n = snprintf(line, sizeof(line), "> ");
  if (s.len[0]) {
    const int SLOTS = 14;
    int filled = (int)(s.progress * SLOTS + 0.5f);
    n += snprintf(line + n, sizeof(line) - n, "[");
    for (int i = 0; i < SLOTS; i++) n += snprintf(line + n, sizeof(line) - n, i < filled ? "\xE2\x96\x88" : "\xE2\x96\x91");
    snprintf(line + n, sizeof(line) - n, "] %s/%s", s.pos, s.len);
  } else {
    snprintf(line + n, sizeof(line) - n, "%s elapsed", s.pos);
  }
  int end = gfx::drawCp437(8, 138, line, TEXT, 1, 2);
  if ((v.now / 530) % 2 == 0) gfx::drawCp437(end, 138, "\xE2\x96\x88", TEXT, 1, 2);   // blinking cursor
  gfx::darkenRows(1, 2, 0.75f);                                                       // scanlines
}

// ===========================================================================
// ELECTRONIC -> VFD
// ===========================================================================
static void skinElectronic(const ThemeView& v, const Song& s) {
  const uint32_t LIT = 0x55F0D2, HALO = 0x168070, DIM = 0x133331, GHOST = 0x0E2D29, MID = 0x2FA894;
  if (!loadBackground(skinKey(VIBE_ELECTRONIC))) {
    vfdGlass();
    gfx::cacheSave(skinKey(VIBE_ELECTRONIC));
  }

  // Status words, lit or dark like VFD segments.
  const char* words[5] = {s.playing ? "PLAY" : "PAUSE", "SHUF", "RPT", vibeInfo(VIBE_ELECTRONIC).label, "BT"};
  bool lit[5] = {true, false, false, true, v.phoneConnected};
  gfx::setTracking(2);
  int x = 14;
  for (int i = 0; i < 5; i++) {
    if (lit[i]) glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, x, 19, words[i], LIT, HALO);
    else gfx::drawText(FONT_MONO_LABEL, x, 19, words[i], DIM);
    x += gfx::textWidth(FONT_MONO_LABEL, words[i]) + 14;
  }

  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 38, 84, 64, 40, 0x000000, true);
  gfx::setPattern(gfx::PATTERN_MESH);
  bf::drawPose(gfx::glowCanvas(pose.color, LIT, 1.0f), t, pose, v.now);
  gfx::setPattern(gfx::PATTERN_NONE);

  // How far into the song, as the big digits (with every unlit segment faintly there).
  gfx::setTracking(4);
  char ghost[12];
  strcpy(ghost, s.pos);
  for (char* p = ghost; *p; p++)
    if (*p != ':') *p = '8';
  int dx = 304 - gfx::textWidth(FONT_MONO_DIGITS, s.pos);
  gfx::drawText(FONT_MONO_DIGITS, dx, 80, ghost, GHOST);
  gfx::drawText(FONT_MONO_DIGITS_GLOW, dx, 80, s.pos, HALO);
  gfx::setPattern(gfx::PATTERN_MESH);
  gfx::drawText(FONT_MONO_DIGITS, dx, 80, s.pos, LIT);
  gfx::setPattern(gfx::PATTERN_NONE);

  char title[100], artist[70];
  upperCopy(title, sizeof(title), s.title);
  upperCopy(artist, sizeof(artist), s.artist);
  gfx::setTracking(2);
  marquee(FONT_MONO_LABEL, 14, 107, 292, title, LIT, v.titleSinceMs, v.now);
  marquee(FONT_MONO_LABEL, 14, 124, 292, artist, MID, v.titleSinceMs, v.now);
  gfx::setTracking(0);

  // The spectrum: 28 bars of mesh, each with a soft glow behind it.
  const int BARS = 28, BOTTOM = 162, MAX_H = 28;
  for (int i = 0; i < BARS; i++) {
    int h = 2 + (int)(spectrumBar(i, BARS, s, v.positionS) * (MAX_H - 2));
    int bx = 18 + i * 10;
    gfx::blendRect(bx - 1, BOTTOM - h - 1, 9, h + 2, HALO, 70);
    gfx::setPattern(gfx::PATTERN_MESH);
    gfx::blendRect(bx, BOTTOM - h, 7, h, LIT, 255);
    gfx::setPattern(gfx::PATTERN_NONE);
  }
}

// ===========================================================================
// HIP-HOP -> LED matrix
// ===========================================================================
static void skinHipHop(const ThemeView& v, const Song& s) {
  const uint32_t EYE = 0xFF5A36, EYE_HALO = 0x5E1709, AMBER = 0xFFB43A, AMBER_HALO = 0x3A2209;
  const uint32_t GREEN = 0x5CFF6A, GREEN_HALO = 0x103A14;
  if (!loadBackground(skinKey(VIBE_HIPHOP))) {
    ledBoard();
    gfx::cacheSave(skinKey(VIBE_HIPHOP));
  }

  bf::Pose pose = v.pose;
  pose.accCount = 0;   // at LED size the floating music notes just look like a blob on the eye
  bf::Target t = placeEyes(pose, 122, 198, 38, 40, 0, false);
  poseToCells(pose, t, v.now);

  // Spectrum: 17 bars, each 4 LEDs wide, up to 12 LEDs tall (rows 25..36).
  // Green at the bottom, amber higher up, red at the very top, like a real meter.
  static uint8_t bars[COLS];
  memset(bars, 0, sizeof(bars));
  const int BARS = 17, BAR_BOTTOM = 36, BAR_MAX = 12;
  for (int i = 0; i < BARS; i++) {
    int h = 1 + (int)(spectrumBar(i, BARS, s, v.positionS) * (BAR_MAX - 1));
    for (int c = 0; c < 4; c++) bars[2 + i * 6 + c] = (uint8_t)h;
  }

  // The scrolling line (rows 41..48), one column every 70 ms.
  char text[200];
  snprintf(text, sizeof(text), "%s \xC2\xB7 %s%s%s \xC2\xB7 ", s.playing ? "NOW PLAYING" : "PAUSED", s.title,
           s.artist[0] ? " \xC2\xB7 " : "", s.artist);
  upperAscii(text);
  static uint8_t columns[1400];
  int n = textColumns(text, columns, sizeof(columns));
  int total = n + 10;
  memset(columns + n, 0, 10);
  int shift = (int)((v.now / 70) % (uint32_t)total);

  const int TEXT_ROW = 41, PROGRESS_ROW = 52;
  int progressCols = (int)(s.progress * (COLS - 4));
  for (int pass = 0; pass < 2; pass++) {
    for (int r = 0; r < ROWS; r++)
      for (int c = 0; c < COLS; c++)
        if (cells[r * COLS + c]) ledDot(c, r, pass, EYE, EYE_HALO);
    for (int c = 0; c < COLS; c++) {
      for (int k = 0; k < bars[c]; k++) {
        uint32_t core = k >= 10 ? EYE : (k >= 6 ? AMBER : GREEN);
        uint32_t halo = k >= 10 ? EYE_HALO : (k >= 6 ? AMBER_HALO : GREEN_HALO);
        ledDot(c, BAR_BOTTOM - k, pass, core, halo);
      }
      uint8_t bits = columns[(c + shift) % total];
      for (int row = 0; row < 8; row++)
        if (bits & (1 << row)) ledDot(c, TEXT_ROW + row, pass, AMBER, AMBER_HALO);
    }
    for (int c = 2; c < 2 + progressCols; c++) ledDot(c, PROGRESS_ROW, pass, EYE, EYE_HALO);
  }
}

// ===========================================================================
// JAZZ & SOUL -> Nixie: the tubes count the song's minutes and seconds, and the
// pet glows inside a fourth tube.
// ===========================================================================
static void skinClassic(const ThemeView& v, const Song& s) {
  const uint32_t BG = 0x0C0805, GLASS = 0x150C07, CORE = 0xFFB566, HALO = 0xFF5A0A, DIMCORE = 0x7A4520;
  const uint32_t EYE = 0xF7A04E, TEXT = 0xFFB566, TEXT2 = 0xA8693A;
  static const int TUBE_X[3] = {26, 100, 156};   // minutes, tens of seconds, seconds
  const int TY = 18, TW = 50, TH = 84, TR = 14, EYE_TUBE_X = 226, EYE_TUBE_W = 68;
  if (!loadBackground(skinKey(VIBE_CLASSIC))) {
    gfx::clear(BG);
    for (int x : TUBE_X) nixieTube(x, TY, TW, TH, TR);
    nixieTube(EYE_TUBE_X, TY, EYE_TUBE_W, TH, TR, false);
    glowDot(88, TY + 30, 3, CORE, HALO);   // the colon
    glowDot(88, TY + 54, 3, CORE, HALO);
    gfx::cacheSave(skinKey(VIBE_CLASSIC));
  }

  // M:SS (songs over 9 minutes stay on 9: there are only three tubes).
  int secs = (int)v.positionS;
  int m = secs / 60 > 9 ? 9 : secs / 60;
  char digits[3] = {(char)('0' + m), (char)('0' + secs % 60 / 10), (char)('0' + secs % 10)};
  for (int i = 0; i < 3; i++) {
    char d[2] = {digits[i], 0};
    int cx = TUBE_X[i] + TW / 2, base = TY + TH / 2 + 25;
    if (s.playing) gfx::drawTextCentered(FONT_NIXIE_GLOW, cx, base, d, HALO);
    gfx::drawTextCentered(FONT_NIXIE, cx, base, d, s.playing ? CORE : DIMCORE);   // paused: tubes dim
  }

  // The pet's eyes as neon outlines inside the 4th tube; the hollow middle is
  // painted back from the cached glass so the mesh still shows through.
  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, EYE_TUBE_X + 18, EYE_TUBE_X + EYE_TUBE_W - 18, TY + TH / 2, 24, 0x000000, true);
  uint32_t glass = GLASS;
  neonEyes(pose, t, EYE, 2.6f, cachedPixel, &glass, v.now);

  marquee(FONT_MEDIUM, 26, 132, 268, s.title, TEXT, v.titleSinceMs, v.now);
  gfx::drawTextFit(FONT_SMALL, 26, 154, 200, s.artist, TEXT2);
  if (s.len[0]) gfx::drawTextRight(FONT_SMALL, 294, 154, s.len, TEXT2);
}

// ===========================================================================
// ROCK -> Flip clock cards
// ===========================================================================
static void skinRock(const ThemeView& v, const Song& s) {
  const uint32_t BG = 0x161618, TOP = 0x333238, EYE = 0xF2F1EC, TEXT = 0xD6D5DA, TEXT2 = 0x8E8D93;
  static const int CARD_X[2] = {56, 178};
  const int CY = 12, CW = 86, CH = 78, CR = 8;
  if (!loadBackground(skinKey(VIBE_ROCK))) {
    gfx::clear(BG);
    for (int x : CARD_X) flipCard(x, CY, CW, CH, CR);
    gfx::cacheSave(skinKey(VIBE_ROCK));
  }
  bf::Pose pose = v.pose;
  pose.accCount = 0;   // the eyes are printed on the cards: nothing floats around them
  bf::Target t = placeEyes(pose, 99, 221, CY + CH / 2, 44, TOP, false);
  bf::drawPose(gfx::tintCanvas(pose.color, TOP, EYE, 1.0f), t, pose, v.now);
  for (int x : CARD_X) flipSplit(x, CY, CW, CH);

  marquee(FONT_MEDIUM, 32, 120, 256, s.title, EYE, v.titleSinceMs, v.now);
  char artist[70], times[32];
  upperCopy(artist, sizeof(artist), s.artist);
  snprintf(times, sizeof(times), "%s%s%s", s.pos, s.len[0] ? " / " : "", s.len);
  gfx::setTracking(2);
  int tw = gfx::textWidth(FONT_NARROW, times);
  gfx::drawTextRight(FONT_NARROW, 288, 142, times, TEXT2);
  gfx::drawTextFit(FONT_NARROW, 32, 142, 256 - tw - 12, artist, TEXT);
  gfx::setTracking(0);
  gfx::fillRoundRect(32, 152, 256, 3, 1, TOP);
  if (s.progress > 0) gfx::fillRoundRect(32, 152, (int)(256 * s.progress) + 2, 3, 1, EYE);
}

// ===========================================================================
// POP -> LCD watch
// ===========================================================================
static void skinPop(const ThemeView& v, const Song& s) {
  const uint32_t BG = 0xC4CAB0, INK = 0x1D251A, SHADOW = 0xADB399, GHOST = 0xB9BFA5, DIM = 0x9DA28A;
  if (!loadBackground(skinKey(VIBE_POP))) {
    lcdGlass();
    gfx::setTracking(2);
    int x = 14;
    const char* menu[4] = {"MODE", "PET", "MUSIC", "STATS"};   // MUSIC is the selected mode
    for (int i = 0; i < 4; i++) {
      if (i == 2) {
        gfx::drawCp437(x, 11, "\xE2\x96\xB8", INK, 1, 1);   // ▸
        x += 11;
      }
      x = gfx::drawText(FONT_MONO_LABEL, x, 19, menu[i], i == 2 ? INK : DIM) + 16;
    }
    gfx::setTracking(3);
    gfx::drawText(FONT_MONO_ITALIC, 300 - gfx::textWidth(FONT_MONO_ITALIC, "88:88"), 94, "88:88", GHOST);
    for (int i = 0; i < 20; i++) gfx::fillRect(176 + i * 6, 102, 4, 7, GHOST);   // unlit progress segments
    gfx::setTracking(0);
    gfx::cacheSave(skinKey(VIBE_POP));
  }

  bf::Pose shadow = v.pose, pose = v.pose;
  bf::Target ts = placeEyes(shadow, 37, 73, 72, 28, BG, false);
  bf::drawPose(gfx::tintCanvas(shadow.color, BG, SHADOW, 1.0f), ts, shadow, v.now);
  bf::Target t = placeEyes(pose, 35, 71, 70, 28, BG, false);
  bf::drawPose(gfx::tintCanvas(pose.color, BG, INK, 1.0f), t, pose, v.now);

  // Play state under the eyes: ► PLAY or II PAUSE.
  gfx::setTracking(1);
  if (s.playing) gfx::drawCp437(19, 100, "\xE2\x96\xBA", INK, 1, 1);
  else gfx::drawText(FONT_MONO_LABEL, 19, 108, "II", INK);
  gfx::drawText(FONT_MONO_LABEL, 31, 108, s.playing ? "PLAY" : "PAUSE", INK);

  gfx::setTracking(2);
  gfx::drawTextRight(FONT_MONO_LABEL, 299, 41, vibeInfo(VIBE_POP).label, SHADOW);
  gfx::drawTextRight(FONT_MONO_LABEL, 298, 40, vibeInfo(VIBE_POP).label, INK);

  // Elapsed time in slanted digits, then the segment progress bar under them.
  gfx::setTracking(3);
  int tx = 300 - gfx::textWidth(FONT_MONO_ITALIC, s.pos);
  gfx::drawText(FONT_MONO_ITALIC, tx + 3, 96, s.pos, SHADOW);
  gfx::drawText(FONT_MONO_ITALIC, tx, 94, s.pos, INK);
  int lit = (int)(s.progress * 20 + 0.5f);
  for (int i = 0; i < lit; i++) gfx::fillRect(176 + i * 6, 102, 4, 7, INK);
  if (s.len[0]) {
    char left[16];
    left[0] = '-';
    duration(left + 1, sizeof(left) - 1, v.durationS - v.positionS);
    gfx::setTracking(2);
    gfx::drawTextRight(FONT_MONO_LABEL, 300, 126, left, INK);
  }

  // Title and artist scroll along the bottom, in capitals.
  char text[200];
  snprintf(text, sizeof(text), "%s%s%s", s.title, s.artist[0] ? " - " : "", s.artist);
  upperAscii(text);
  gfx::setTracking(1);
  marquee(FONT_MONO_LABEL, 16, 154, 288, text, SHADOW, v.titleSinceMs, v.now);   // a shadow 1 px off...
  marquee(FONT_MONO_LABEL, 15, 153, 288, text, INK, v.titleSinceMs, v.now);      // ...then the text
  gfx::setTracking(0);
}

// ===========================================================================
// CITY POP -> Synthwave
// ===========================================================================
static void skinRetro(const ThemeView& v, const Song& s) {
  const uint32_t NEON = 0x35E0E4, PINK = 0xFFD2F5, PINK_HALO = 0xD02FA8, TITLE = 0xFFE6FA, ARTIST = 0xF07AD2;
  // The floor moves one grid line every two beats (and stops when paused).
  float half = s.beats / 2;
  synthPrepare(half - floorf(half));
  if (!loadBackground(skinKey(VIBE_RETRO))) {
    synthSky();
    gfx::cacheSave(skinKey(VIBE_RETRO));
  }
  const int BAND = 120;   // a see-through dark band from here down keeps the words readable
  synthFloor(BAND, 0x0A0214, 175);

  bf::Pose pose = v.pose;
  bf::Target t = placeEyes(pose, 134, 186, 54, 42, 0x000000, true);
  neonEyes(pose, t, NEON, 3.0f, synthPixel, nullptr, v.now);

  char hm[8];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  gfx::setTracking(2);
  glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, 10, 20, hm, PINK, PINK_HALO);
  const char* label = vibeInfo(VIBE_RETRO).label;
  glowText(FONT_MONO_LABEL, FONT_MONO_LABEL_GLOW, 310 - gfx::textWidth(FONT_MONO_LABEL, label), 20, label, PINK,
           PINK_HALO);
  gfx::setTracking(0);

  marquee(FONT_MEDIUM, 14, 142, 292, s.title, TITLE, v.titleSinceMs, v.now);
  char times[32];
  snprintf(times, sizeof(times), "%s%s%s", s.pos, s.len[0] ? " / " : "", s.len);
  int tw = gfx::textWidth(FONT_SMALL, times);
  gfx::drawTextFit(FONT_SMALL, 14, 160, 292 - tw - 12, s.artist, ARTIST);
  gfx::drawTextRight(FONT_SMALL, 306, 160, times, 0xB06AA8);
  // Progress: a thin neon line along the very bottom with a bright head.
  gfx::blendRect(0, 167, kit::W, 2, NEON, 50);
  int px = (int)(kit::W * s.progress);
  gfx::fillRect(0, 167, px, 2, NEON);
  if (s.progress > 0) glowDot((float)px, 168, 2, 0xE8FFFF, NEON);
}

// ===========================================================================
// ANIME -> Game Boy: the song in an RPG dialog box
// ===========================================================================
static void skinAnime(const ThemeView& v, const Song& s) {
  const uint32_t INK = 0x0F380F, MID = 0x306230, LIGHT = 0x8BAC0F;
  if (!loadBackground(skinKey(VIBE_ANIME))) {
    gameBoyGlass();
    // The dialog box: a thick dark frame with a thin inner line.
    gfx::fillRect(8, 82, 304, 46, INK);
    gfx::fillRect(10, 84, 300, 42, 0x9BBC0F);
    gfx::fillRect(12, 86, 296, 1, MID);
    gfx::fillRect(12, 123, 296, 1, MID);
    gfx::cacheSave(skinKey(VIBE_ANIME));
  }

  char hm[8];
  const char* ampm;
  clockText(v, hm, sizeof(hm), &ampm);
  drawBold(10, 10, s.playing ? "\xE2\x99\xAA NOW PLAYING" : "\xE2\x99\xAA PAUSED", INK);
  drawBold(310 - 8 * (int)strlen(hm), 10, hm, INK);

  bf::Pose pose = v.pose;
  pose.accCount = 0;   // in chunky pixels the music notes merge into the eyes
  bf::Target t = placeEyes(pose, 128, 192, 50, 36, 0, false);
  poseToCells(pose, t, v.now);
  for (int r = 0; r < ROWS; r++)
    for (int c = 0; c < COLS; c++)
      if (cells[r * COLS + c]) gfx::fillRect(CELL_X0 + c * CELL, CELL_Y0 + r * CELL, CELL, CELL, INK);

  char line[120];
  snprintf(line, sizeof(line), "%s", s.title);
  fitChars(line, 35);
  drawBold(18, 92, line, INK);
  snprintf(line, sizeof(line), "%s", s.artist);
  fitChars(line, 36);
  gfx::drawCp437(18, 108, line, MID, 1, 1);
  if (s.playing && s.beats - floorf(s.beats) < 0.5f) gfx::drawCp437(296, 112, "\xE2\x96\xBC", INK, 1, 1);   // ▼ on the beat

  // Progress as an HP-style bar, then the time.
  drawBold(10, 142, "\xE2\x99\xAB", INK);   // ♫
  int filled = (int)(s.progress * 20 + 0.5f);
  for (int i = 0; i < 20; i++) gfx::fillRect(26 + i * 9, 142, 7, 7, i < filled ? MID : LIGHT);
  char times[32];
  snprintf(times, sizeof(times), "%s%s%s", s.pos, s.len[0] ? "/" : "", s.len);
  drawBold(310 - 8 * (int)strlen(times), 142, times, INK);
}

// ===========================================================================

void drawPlayerSkin(uint8_t vibe, const ThemeView& v) {
  Song s = songOf(vibe, v);
  switch (vibe) {
    case VIBE_CHILL: skinChill(v, s); break;
    case VIBE_ELECTRONIC: skinElectronic(v, s); break;
    case VIBE_HIPHOP: skinHipHop(v, s); break;
    case VIBE_CLASSIC: skinClassic(v, s); break;
    case VIBE_ROCK: skinRock(v, s); break;
    case VIBE_POP: skinPop(v, s); break;
    case VIBE_RETRO: skinRetro(v, s); break;
    case VIBE_ANIME: skinAnime(v, s); break;
    default: break;
  }
  gfx::setTracking(0);
  gfx::setPattern(gfx::PATTERN_NONE);
}
