// screens.cpp -- drawing each screen of the keychain (320 x 170).
//
// Every frame is drawn from scratch: clear the frame, draw the face, draw the text.
// At 30 frames per second that's simpler than tracking what changed, and the
// screen only shows a frame once it's complete (main.cpp sends whole frames).

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gfx.h"
#include "keychain.h"
#include "player.h"
#include "timeutil.h"

// Colors (0xRRGGBB). BG is the renderer's own background, so faces blend in.
static const uint32_t BG = 0x121215;
static const uint32_t TEXT = 0xF2F2F5;     // main text
static const uint32_t TEXT2 = 0x9C9CA8;    // secondary text (artist, date)
static const uint32_t TEXT3 = 0x5E5E68;    // hints, empty states
static const uint32_t TRACK = 0x2C2C33;    // empty part of the progress bar
static const uint32_t PILL = 0x26262D;     // toast and selected-row background

// The BUDDY-OS look (retro theme 1 in "Desk Buddy retro display themes.pdf").
static const uint32_t OS_BG = 0x030E06;
static const uint32_t OS_INK = 0x3CF56A;    // the eyes
static const uint32_t OS_TEXT = 0x35D85E;   // the text, a little dimmer
static const float OS_EYE_LEVEL = 0.72f;   // eyes at 72 % brightness

static const char* const DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char* const MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

// "9:41" + "PM" (12-hour) or "21:41" + "" (24-hour).
static void formatTime(char* out, size_t n, int64_t local, bool h24, const char** ampm) {
  LocalTime t = breakDown(local);
  if (h24) {
    snprintf(out, n, "%02d:%02d", t.hour, t.minute);
    if (ampm) *ampm = "";
  } else {
    int h = t.hour % 12;
    snprintf(out, n, "%d:%02d", h == 0 ? 12 : h, t.minute);
    if (ampm) *ampm = t.hour < 12 ? "AM" : "PM";
  }
}

// "72°" or "72°F". The keychain stores °C; the setting picks what you see.
static void formatTemp(char* out, size_t n, float c, bool celsius, bool withUnit) {
  float v = celsius ? c : c * 9 / 5 + 32;
  int whole = (int)lroundf(v);
  snprintf(out, n, "%d\xC2\xB0%s", whole, withUnit ? (celsius ? "C" : "F") : "");
}

// "1:23"
static void formatDuration(char* out, size_t n, float seconds) {
  int s = seconds < 0 ? 0 : (int)seconds;
  snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

// Cut a UTF-8 string to at most maxChars characters, ending in "..." if cut.
static void truncateUtf8(char* s, int maxChars) {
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

// ---------------------------------------------------------------------------
// Pieces shared by several screens
// ---------------------------------------------------------------------------

// The face, shrunk and centered on (cx, cy). The renderer's Target says how
// design units (the 320 x 170 face) map to pixels: pixel = design * scale + offset.
// The design face is centered on (160, 85).
void Keychain::drawMiniFace(const bf::Pose& pose, int cx, int cy, float scale, uint32_t now) {
  bf::Target mini = {320, 170, scale, cx - 160 * scale, cy - 85 * scale, false, BG, true};
  bf::drawPose(gfx::faceCanvas(BG), mini, pose, now);
}

static void drawBluetooth(bool connected) {
  gfx::drawText(FONT_ICONS, 296, 22, ICON_BLUETOOTH, connected ? TEXT2 : TRACK);
}

// Page dots (for a moment after changing screens) and the toast message.
void Keychain::drawOverlays(uint32_t now) {
  if (screen_ < PAGE_COUNT && now - screenSince_ < 1400) {
    for (int i = 0; i < PAGE_COUNT; i++) {
      int x = 160 + (int)((i - (PAGE_COUNT - 1) / 2.0f) * 12);
      gfx::fillCircle(x, 164, 3, i == screen_ ? TEXT : TEXT3);
    }
  }
  if (toast_[0] && (int32_t)(toastUntil_ - now) > 0) {
    int w = gfx::textWidth(FONT_SMALL, toast_) + 28;
    gfx::fillRoundRect(160 - w / 2, 134, w, 24, 12, PILL);
    gfx::drawTextCentered(FONT_SMALL, 160, 151, toast_, TEXT);
  }
}

// ---------------------------------------------------------------------------
// One frame
// ---------------------------------------------------------------------------

void Keychain::draw(uint32_t now) {
  if (power_ == POWER_IDLE_SCREEN) {
    drawIdleScreen(now);
    return;
  }
  bf::Pose pose = player_.update(now);   // blink, gaze, motion, clips for this moment
  gfx::clear(BG);
  switch (screen_) {
    case SCREEN_FACE: drawFace(pose, now); break;
    case SCREEN_CLOCK: drawClock(pose, now); break;
    case SCREEN_WEATHER: drawWeather(pose, now); break;
    case SCREEN_MUSIC: drawMusic(pose, now); break;
    case SCREEN_SETTINGS: drawSettings(pose, now); break;
  }
  drawOverlays(now);
}

// ---------------------------------------------------------------------------
// Face: the pet, full size (exactly the design sheets)
// ---------------------------------------------------------------------------

// Everything the themes and player skins can show, for one frame.
ThemeView Keychain::makeView(const bf::Pose& pose, uint32_t now) const {
  ThemeView v;
  v.pose = pose;
  v.mood = faceMood();
  v.now = now;
  v.local = localNow(now);
  v.dateKnown = clock_.dateKnown;
  v.clock24 = settings_.clock24;
  v.celsius = settings_.celsius;
  v.weatherValid = weather_.valid;
  v.tempC = weather_.tempC;
  v.weatherKind = weather_.kind;
  v.musicValid = music_.valid;
  v.playing = music_.playing;
  v.title = music_.title;
  v.artist = music_.artist;
  v.phoneConnected = phoneConnected_;
  v.hp = petHp();
  v.level = 1;   // the pet brain (step 5) will level it up
  // Synthwave's corner label: the song's vibe while music plays.
  if (music_.valid && music_.playing) v.label = vibeInfo(music_.vibe).label;
  else v.label = bf::poseName(v.mood);
  v.app = music_.app;
  v.positionS = songPosition(now);
  v.durationS = music_.durationS;
  v.titleSinceMs = music_.titleSinceMs;
  return v;
}

// The Face screen: the chosen theme paints the frame.
void Keychain::drawFace(const bf::Pose& pose, uint32_t now) { drawTheme(settings_.theme, makeView(pose, now)); }

// One player skin: the vibe's look, or the plain player when there's no vibe
// (or no song at all).
void Keychain::drawPlayer(uint8_t vibe, const bf::Pose& pose, uint32_t now) {
  if (vibe == VIBE_UNKNOWN || !music_.valid) drawModernPlayer(pose, now);
  else drawPlayerSkin(vibe, makeView(pose, now));
}

// Now Playing. When the vibe changes, the new skin wipes in from the left over
// 0.6 s: draw the old skin, then the new one clipped to the part of the screen
// it has reached so far, then a bright line at the edge.
void Keychain::drawMusic(const bf::Pose& pose, uint32_t now) {
  const uint32_t WIPE_MS = 600;
  uint32_t since = now - vibeChangedAt_;
  if (prevVibe_ == music_.vibe || since >= WIPE_MS) {
    drawPlayer(music_.vibe, pose, now);
    return;
  }
  float t = bf::ease(bf::EASE_INOUT, (float)since / WIPE_MS);
  int edge = (int)(320 * t);
  drawPlayer(prevVibe_, pose, now);
  gfx::pushClip(0, 0, edge, 170);
  drawPlayer(music_.vibe, pose, now);
  gfx::popClip();
  gfx::blendRect(edge - 6, 0, 6, 170, 0xFFFFFF, 40);
  gfx::fillRect(edge - 2, 0, 2, 170, 0xFFFFFF);
}

// ---------------------------------------------------------------------------
// Clock: big time, date, small face on the right
// ---------------------------------------------------------------------------

void Keychain::drawClock(const bf::Pose& pose, uint32_t now) {
  drawMiniFace(pose, 266, 82, 0.36f, now);
  drawBluetooth(phoneConnected_);

  int64_t t = localNow(now);
  if (t < 0) {
    gfx::drawText(FONT_BIG, 16, 100, "--:--", TEXT3);
    gfx::drawText(FONT_MEDIUM, 16, 132, "Time not set", TEXT2);
    gfx::drawText(FONT_SMALL, 16, 156, "Serial: set_time 21:41 2026-12-15", TEXT3);
    return;
  }
  char hm[8];
  const char* ampm;
  formatTime(hm, sizeof(hm), t, settings_.clock24, &ampm);
  int x = gfx::drawText(FONT_BIG, 14, 100, hm, TEXT);
  if (ampm[0]) gfx::drawText(FONT_SMALL, x + 6, 100, ampm, TEXT2);

  if (clock_.dateKnown) {
    LocalTime lt = breakDown(t);
    char date[32];
    snprintf(date, sizeof(date), "%s, %s %d", DAYS[lt.weekday], MONTHS[lt.month - 1], lt.day);
    gfx::drawText(FONT_MEDIUM, 16, 134, date, TEXT2);
  }
}

// ---------------------------------------------------------------------------
// Weather: the face acts it out first, then temperature and details
// ---------------------------------------------------------------------------

void Keychain::drawWeather(const bf::Pose& pose, uint32_t now) {
  char temp[12], text[48];
  if ((int32_t)(introUntil_ - now) > 0) {   // in character first, full size
    bf::drawPose(gfx::faceCanvas(BG), bf::DESK, pose, now);
    bool toastShowing = toast_[0] && (int32_t)(toastUntil_ - now) > 0;
    if (weather_.valid && !toastShowing) {   // a caption under the face, e.g. "72° · Clear"
      formatTemp(temp, sizeof(temp), weather_.tempC, settings_.celsius, false);
      snprintf(text, sizeof(text), "%s \xC2\xB7 %s", temp, weatherName(weather_.kind));
      char* name = strstr(text, weatherName(weather_.kind));
      name[0] = (char)(name[0] - 'a' + 'A');
      gfx::drawTextCentered(FONT_MEDIUM, 160, 152, text, TEXT2);
    }
    return;
  }

  drawMiniFace(pose, 258, 82, 0.36f, now);   // a bit left, so the sun glyph fits
  drawBluetooth(phoneConnected_);

  if (!weather_.valid) {
    gfx::drawText(FONT_BIG, 14, 100, "--\xC2\xB0", TEXT3);
    gfx::drawText(FONT_MEDIUM, 16, 132, "No weather yet", TEXT2);
    gfx::drawText(FONT_SMALL, 16, 156, "Serial: set_weather 72 clear", TEXT3);
    return;
  }
  formatTemp(temp, sizeof(temp), weather_.tempC, settings_.celsius, false);
  gfx::drawText(FONT_BIG, 14, 100, temp, TEXT);

  // "Partly cloudy": the name with a capital first letter.
  snprintf(text, sizeof(text), "%s", weatherName(weather_.kind));
  text[0] = (char)(text[0] - 'a' + 'A');
  gfx::drawText(FONT_MEDIUM, 16, 132, text, TEXT2);

  if (weather_.hasHighLow) {
    char hi[12], lo[12];
    formatTemp(hi, sizeof(hi), weather_.highC, settings_.celsius, false);
    formatTemp(lo, sizeof(lo), weather_.lowC, settings_.celsius, false);
    snprintf(text, sizeof(text), "H %s   L %s", hi, lo);
    gfx::drawText(FONT_SMALL, 16, 156, text, TEXT3);
  }
  if (weather_.updatedLocal >= 0) {
    char hm[8];
    const char* ampm;
    formatTime(hm, sizeof(hm), weather_.updatedLocal, settings_.clock24, &ampm);
    snprintf(text, sizeof(text), "Updated %s%s%s", hm, ampm[0] ? " " : "", ampm);
    gfx::drawText(FONT_SMALL, 16, 24, text, TEXT3);
  }
}

// ---------------------------------------------------------------------------
// Now Playing: app, scrolling title, artist, progress; the face bobs along
// ---------------------------------------------------------------------------

// The plain player, used until the song has a vibe.
void Keychain::drawModernPlayer(const bf::Pose& pose, uint32_t now) {
  const int X = 16, W = 202;   // text area; the face sits to the right of it
  gfx::clear(BG);
  uint32_t accent = pose.color;
  drawMiniFace(pose, 268, 84, 0.34f, now);
  drawBluetooth(phoneConnected_);

  if (!music_.valid) {
    gfx::drawText(FONT_MEDIUM, X, 74, "Nothing playing", TEXT2);
    gfx::drawText(FONT_SMALL, X, 98, "Play music on your iPhone", TEXT3);
    return;
  }

  // Row 1: play/pause icon and the app's name.
  gfx::drawText(FONT_ICONS, X, 30, music_.playing ? ICON_PLAY : ICON_PAUSE, accent);
  gfx::drawTextFit(FONT_SMALL, X + 20, 29, W - 20, music_.app[0] ? music_.app : "iPhone", TEXT2);

  // Title. If it's too wide it scrolls: wait 1.8 s, slide left until a second
  // copy has taken its place, repeat. The clip keeps it out of the face's area.
  const char* title = music_.title[0] ? music_.title : "Unknown song";
  int tw = gfx::textWidth(FONT_MEDIUM, title);
  gfx::pushClip(X, 44, W, 32);
  if (tw <= W) {
    gfx::drawText(FONT_MEDIUM, X, 68, title, TEXT);
  } else {
    const int GAP = 48;               // space between the end and the next copy
    const float PX_PER_S = 30;
    const uint32_t PAUSE_MS = 1800;
    uint32_t slideMs = (uint32_t)((tw + GAP) * 1000 / PX_PER_S);
    uint32_t t = (now - music_.titleSinceMs) % (PAUSE_MS + slideMs);
    int shift = t < PAUSE_MS ? 0 : (int)((t - PAUSE_MS) * PX_PER_S / 1000);
    gfx::drawText(FONT_MEDIUM, X - shift, 68, title, TEXT);
    gfx::drawText(FONT_MEDIUM, X - shift + tw + GAP, 68, title, TEXT);
  }
  gfx::popClip();

  if (music_.artist[0]) gfx::drawTextFit(FONT_SMALL, X, 93, W, music_.artist, TEXT2);

  // Progress bar (only when the app reports a length; radio streams don't).
  if (music_.durationS > 0) {
    float pos = songPosition(now);
    int fill = (int)(W * pos / music_.durationS);
    gfx::fillRoundRect(X, 114, W, 4, 2, TRACK);
    if (fill > 0) gfx::fillRoundRect(X, 114, fill < 4 ? 4 : fill, 4, 2, accent);
    char a[16], b[17];
    formatDuration(a, sizeof(a), pos);
    b[0] = '-';
    formatDuration(b + 1, sizeof(b) - 1, music_.durationS - pos);
    gfx::drawText(FONT_SMALL, X, 136, a, TEXT3);
    gfx::drawTextRight(FONT_SMALL, X + W, 136, b, TEXT3);
  }
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

void Keychain::drawSettings(const bf::Pose& pose, uint32_t now) {
  (void)now;
  static const char* const AON[] = {"Off", "On", "Smart"};
  static const char* const SLEEP[] = {"15 s", "30 s", "1 min", "5 min"};
  static const char* const BRIGHT[] = {"Low", "Medium", "High"};
  const char* labels[] = {"Face theme", "Always-on screen", "Sleep after", "Brightness", "Clock", "Temperature"};
  const char* values[] = {themeName(settings_.theme), AON[settings_.alwaysOn], SLEEP[settings_.sleepAfter],
                          BRIGHT[settings_.brightness], settings_.clock24 ? "24-hour" : "12-hour",
                          settings_.celsius ? "\xC2\xB0" "C" : "\xC2\xB0" "F"};
  uint32_t accent = pose.color;

  gfx::drawText(FONT_MEDIUM, 16, 26, "Settings", TEXT);
  for (int i = 0; i < 6; i++) {
    int top = 34 + i * 20;
    bool selected = i == settingsRow_;
    if (selected) {
      gfx::fillRoundRect(8, top, 304, 19, 6, PILL);
      gfx::fillRoundRect(10, top + 4, 3, 11, 1, accent);
    }
    gfx::drawText(FONT_SMALL, 20, top + 14, labels[i], selected ? TEXT : TEXT2);
    gfx::drawTextRight(FONT_SMALL, 302, top + 14, values[i], selected ? accent : TEXT2);
  }
  gfx::drawTextCentered(FONT_SMALL, 160, 164, "KEY next \xC2\xB7 BOOT change \xC2\xB7 hold KEY save", TEXT3);
}

// ---------------------------------------------------------------------------
// BUDDY-OS: the still low-power screen
// ---------------------------------------------------------------------------

// The text on the BUDDY-OS screen. Also used to notice when it needs a redraw.
void Keychain::idleLines(char* header, char* clock, char* line1, char* line2, uint32_t now) const {
  strcpy(header, "BUDDY-OS 1.0");

  int64_t t = localNow(now);
  if (t < 0) {
    strcpy(clock, "--:--");
  } else {
    char hm[8];
    const char* ampm;
    formatTime(hm, sizeof(hm), t, settings_.clock24, &ampm);
    snprintf(clock, 16, "%s%s%s", hm, ampm[0] ? " " : "", ampm);
  }

  if (weather_.valid) {
    char temp[12];
    formatTemp(temp, sizeof(temp), weather_.tempC, settings_.celsius, true);
    snprintf(line1, 64, "> %s %s", temp, weatherName(weather_.kind));
  } else {
    strcpy(line1, "> weather: --");
  }

  if (music_.valid && music_.title[0]) {
    snprintf(line2, 200, "> %s: %s%s%s", music_.playing ? "playing" : "paused", music_.title,
             music_.artist[0] ? " - " : "", music_.artist);
  } else {
    snprintf(line2, 200, "> mood: %s", bf::poseName(faceMood()));
    for (char* p = line2; *p; p++)
      if (*p == '_') *p = ' ';   // "now_playing" -> "now playing"
  }
  truncateUtf8(line1, 38);
  truncateUtf8(line2, 37);   // leave room for the cursor block
}

void Keychain::drawIdleScreen(uint32_t now) {
  char header[24], clock[16], line1[64], line2[200];
  idleLines(header, clock, line1, line2, now);

  gfx::clear(OS_BG);
  // Text: the 8 x 8 font drawn twice as tall (8 x 16), like an old terminal.
  gfx::drawCp437(8, 6, header, OS_TEXT, 1, 2);
  gfx::drawCp437(312 - 8 * gfx::cp437Length(clock), 6, clock, OS_TEXT, 1, 2);

  // The eyes: the current mood's shape, holding still (no blink, no motion),
  // in green. The tint canvas keeps how bright each part is, so the glow stays.
  bf::Pose pose = bf::poseAt(faceMood());
  uint32_t moodColor = pose.color;
  pose.level = 1.0f;
  const float s = 0.62f;
  bf::Target os = {320, 170, s, 160 - 160 * s, 74 - 85 * s, false, 0x000000, true};
  bf::drawPose(gfx::tintCanvas(moodColor, OS_BG, OS_INK, OS_EYE_LEVEL), os, pose, 0);

  gfx::drawCp437(8, 118, line1, OS_TEXT, 1, 2);
  int end = gfx::drawCp437(8, 140, line2, OS_TEXT, 1, 2);
  gfx::drawCp437(end, 140, "\xE2\x96\x88", OS_TEXT, 1, 2);   // block cursor
  gfx::darkenRows(1, 2, 0.7f);                                // scanlines
}
