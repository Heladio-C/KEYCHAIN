// keychain.cpp -- the keychain's behavior: buttons, screens, going idle, moods.
// The drawing of each screen is in screens.cpp.

#include "keychain.h"

#include <stdio.h>
#include <string.h>

#include "timeutil.h"

// ---------------------------------------------------------------------------
// Names (for Serial commands and the screens)
// ---------------------------------------------------------------------------

static const char* const WEATHER_NAMES[WX_COUNT] = {"clear", "partly cloudy", "cloudy", "fog",
                                                    "drizzle", "rain", "snow", "storm"};
static const char* const SCREEN_NAMES[] = {"face", "clock", "weather", "music", "settings"};
static const char* const COMMAND_NAMES[] = {"none", "play/pause", "next song", "previous song", "refresh weather"};

const char* weatherName(uint8_t kind) { return kind < WX_COUNT ? WEATHER_NAMES[kind] : "?"; }
const char* screenName(Screen s) { return s <= SCREEN_SETTINGS ? SCREEN_NAMES[s] : "?"; }
const char* commandName(PhoneCommand c) { return c <= CMD_REFRESH_WEATHER ? COMMAND_NAMES[c] : "?"; }

int findWeather(const char* name) {
  if (!strcmp(name, "partly")) return WX_PARTLY;   // one-word shortcut for Serial
  for (int i = 0; i < WX_COUNT; i++)
    if (!strcmp(name, WEATHER_NAMES[i])) return i;
  return -1;
}

int findScreen(const char* name) {
  for (int i = 0; i <= SCREEN_SETTINGS; i++)
    if (!strcmp(name, SCREEN_NAMES[i])) return i;
  return -1;
}

// How long things last.
static const uint32_t FRAME_MS = 33;           // ~30 frames per second while awake
static const uint32_t INTRO_MS = 1600;         // Weather: full-size face first
static const uint32_t LOVE_MS = 2500;          // Face: love eyes after a long pet
static const uint32_t TOAST_MS = 1400;         // little message at the bottom
static const uint8_t IDLE_BACKLIGHT = 40;      // BUDDY-OS screen brightness (out of 255)
static const int SMART_ON_HOUR = 7, SMART_OFF_HOUR = 23;   // Smart: BUDDY-OS between these hours
static const uint8_t SETTINGS_ROWS = 6;

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

void Keychain::begin(const Settings& settings, uint32_t now) {
  settings_ = settings;
  lastActivity_ = now;
  screenSince_ = now;
  player_.setMood(baseMood(), now);
  player_.play(bf::CLIP_WAKE, now);
}

// ---------------------------------------------------------------------------
// Buttons
// ---------------------------------------------------------------------------

bool Keychain::wantsDoublePress(ButtonId b) const {
  // Double-taps: next song on Now Playing, next theme on the Face. Everywhere
  // else a tap should react at once instead of waiting for a possible 2nd tap.
  return b == BUTTON_ACTION && (screen_ == SCREEN_MUSIC || screen_ == SCREEN_FACE) && power_ == POWER_AWAKE;
}

void Keychain::onButton(ButtonId b, ButtonEvent e, uint32_t now) {
  if (e == ButtonEvent::NONE) return;
  lastActivity_ = now;

  if (e == ButtonEvent::DOWN) {
    swallow_[b] = false;           // a new press starts fresh
    if (power_ != POWER_AWAKE) {   // asleep: this press only wakes it up
      wakeUp(now);
      swallow_[b] = true;          // ignore the PRESS/HOLD this same press turns into
    } else if (b == BUTTON_ACTION && screen_ == SCREEN_FACE) {
      // On the Face, the pet reacts the moment you touch it. (Its PRESS comes
      // ~0.3 s later, after the wait for a possible double-tap.)
      player_.play(bf::CLIP_PET, now);
    }
    return;
  }
  if (swallow_[b]) return;

  if (screen_ == SCREEN_SETTINGS) {
    settingsButton(b, e, now);
    return;
  }
  if (b == BUTTON_NEXT) {
    if (e == ButtonEvent::PRESS) goToScreen((Screen)((screen_ + 1) % PAGE_COUNT), now);
    if (e == ButtonEvent::HOLD) {
      beforeSettings_ = screen_;
      settingsRow_ = 0;
      goToScreen(SCREEN_SETTINGS, now);
    }
    return;
  }
  actionButton(e, now);
}

// What BOOT does depends on the screen.
void Keychain::actionButton(ButtonEvent e, uint32_t now) {
  switch (screen_) {
    case SCREEN_FACE:   // (the pet itself happens on DOWN, see onButton)
      if (e == ButtonEvent::DOUBLE) setTheme((uint8_t)((settings_.theme + 1) % THEME_COUNT), now);
      if (e == ButtonEvent::HOLD) {
        overrideMood_ = bf::POSE_LOVE;   // a long pet: love eyes for a moment
        overrideUntil_ = now + LOVE_MS;
      }
      break;

    case SCREEN_CLOCK:
      if (e == ButtonEvent::PRESS) player_.play(bf::CLIP_PET, now);
      break;

    case SCREEN_WEATHER:
      if (e == ButtonEvent::PRESS) {
        queue(CMD_REFRESH_WEATHER);
        introUntil_ = now + INTRO_MS;    // show the weather face again
        toast("Refreshing\xE2\x80\xA6", now);
      }
      break;

    case SCREEN_MUSIC:
      if (e == ButtonEvent::PRESS) {
        queue(CMD_PLAY_PAUSE);
        // Show the change right away. In step 2 the iPhone confirms it a moment later.
        if (music_.valid) setPlaying(!music_.playing, now);
      } else if (e == ButtonEvent::DOUBLE) {
        queue(CMD_NEXT_TRACK);
        toast("Next song", now);
      } else if (e == ButtonEvent::HOLD) {
        queue(CMD_PREVIOUS_TRACK);
        toast("Previous song", now);
      }
      break;

    default:
      break;
  }
}

// In Settings: KEY = next row, BOOT = change it, hold KEY = save and leave.
void Keychain::settingsButton(ButtonId b, ButtonEvent e, uint32_t now) {
  if (b == BUTTON_NEXT) {
    if (e == ButtonEvent::PRESS) settingsRow_ = (uint8_t)((settingsRow_ + 1) % SETTINGS_ROWS);
    if (e == ButtonEvent::HOLD) leaveSettings(now);
    return;
  }
  if (e != ButtonEvent::PRESS) return;
  switch (settingsRow_) {
    case 0: settings_.theme = (uint8_t)((settings_.theme + 1) % THEME_COUNT); break;
    case 1: settings_.alwaysOn = (uint8_t)((settings_.alwaysOn + 1) % AON_COUNT); break;
    case 2: settings_.sleepAfter = (uint8_t)((settings_.sleepAfter + 1) % SLEEP_COUNT); break;
    case 3: settings_.brightness = (uint8_t)((settings_.brightness + 1) % BRIGHTNESS_COUNT); break;
    case 4: settings_.clock24 = !settings_.clock24; break;
    case 5: settings_.celsius = !settings_.celsius; break;
  }
  settingsDirty_ = true;
}

void Keychain::leaveSettings(uint32_t now) {
  if (settingsDirty_) {
    settingsDirty_ = false;
    settingsToSave_ = true;   // main.cpp writes them to flash (only once, on the way out)
    toast("Saved", now);
  }
  goToScreen(beforeSettings_, now);
}

bool Keychain::takeSettingsToSave() {
  bool save = settingsToSave_;
  settingsToSave_ = false;
  return save;
}

// ---------------------------------------------------------------------------
// Screens and power
// ---------------------------------------------------------------------------

void Keychain::goToScreen(Screen s, uint32_t now) {
  screen_ = s;
  screenSince_ = now;
  if (s == SCREEN_WEATHER) introUntil_ = now + INTRO_MS;
  // The small face on the info screens glances toward the text on its left.
  // The player skins put the pet in the middle, so there it looks straight ahead.
  bool skinned = s == SCREEN_MUSIC && music_.vibe != VIBE_UNKNOWN;
  if (s == SCREEN_FACE || s == SCREEN_SETTINGS || skinned) player_.lookAt(0, 0, now);
  else player_.lookAt(-0.6f, 0.15f, now);
}

void Keychain::showScreen(Screen s, uint32_t now) {
  if (power_ != POWER_AWAKE) wakeUp(now);
  lastActivity_ = now;
  if (s == SCREEN_SETTINGS && screen_ != SCREEN_SETTINGS) {
    beforeSettings_ = screen_;
    settingsRow_ = 0;
  }
  if (screen_ == SCREEN_SETTINGS && s != SCREEN_SETTINGS && settingsDirty_) {
    settingsDirty_ = false;
    settingsToSave_ = true;
  }
  goToScreen(s, now);
}

// Which idle mode applies right now (On, Off, or Smart by the clock).
Power Keychain::idlePower(uint32_t now) const {
  if (settings_.alwaysOn == AON_OFF) return POWER_SCREEN_OFF;
  if (settings_.alwaysOn == AON_SMART) {
    int64_t t = localNow(now);
    if (t >= 0) {
      int hour = breakDown(t).hour;
      if (hour < SMART_ON_HOUR || hour >= SMART_OFF_HOUR) return POWER_SCREEN_OFF;
    }
  }
  return POWER_IDLE_SCREEN;
}

void Keychain::goIdle(uint32_t now) {
  if (screen_ == SCREEN_SETTINGS) leaveSettings(now);   // don't lose changes
  power_ = idlePower(now);
  idleDrawn_ = false;
}

void Keychain::sleepNow(uint32_t now) {
  if (power_ == POWER_AWAKE) goIdle(now);
}

void Keychain::wakeUp(uint32_t now) {
  power_ = POWER_AWAKE;
  lastActivity_ = now;
  goToScreen(SCREEN_FACE, now);
  player_.play(bf::CLIP_WAKE, now);   // the stretch-and-open-eyes clip
}

void Keychain::keepAwake(uint32_t now) { lastActivity_ = now; }

uint8_t Keychain::backlight() const {
  switch (power_) {
    case POWER_AWAKE: return BRIGHTNESS_LEVELS[settings_.brightness];
    case POWER_IDLE_SCREEN: return IDLE_BACKLIGHT;
    default: return 0;
  }
}

void Keychain::tick(uint32_t now) {
  if (overrideMood_ >= 0 && (int32_t)(now - overrideUntil_) >= 0) overrideMood_ = -1;

  if (power_ == POWER_AWAKE) {
    uint32_t idleMs = (uint32_t)SLEEP_SECONDS[settings_.sleepAfter] * 1000;
    if (now - lastActivity_ >= idleMs) goIdle(now);
  } else {
    Power want = idlePower(now);   // Smart mode switches at 7:00 and 23:00
    if (want != power_) {
      power_ = want;
      idleDrawn_ = false;
    }
  }

  // Steer the face toward the mood this screen calls for. setMood() eases over
  // 250 ms, so changing screens or moods never jumps.
  uint8_t want = moodForScreen(now);
  if (want != player_.mood()) player_.setMood(want, now);
}

bool Keychain::frameDue(uint32_t now) {
  switch (power_) {
    case POWER_AWAKE:
      if (now - lastFrame_ < FRAME_MS) return false;
      lastFrame_ = now;
      return true;
    case POWER_IDLE_SCREEN: {
      // Redraw only when something on the still screen changes (the minute, the
      // song, the weather...). In between, the ST7789 keeps showing the last picture.
      uint32_t sig = idleSignature(now);
      if (idleDrawn_ && sig == idleSig_) return false;
      idleDrawn_ = true;
      idleSig_ = sig;
      return true;
    }
    default:
      return false;   // screen off: nothing to draw
  }
}

// ---------------------------------------------------------------------------
// Data in
// ---------------------------------------------------------------------------

void Keychain::setTime(int64_t localSeconds, bool dateKnown, uint32_t now) {
  clock_.valid = true;
  clock_.dateKnown = dateKnown || clock_.dateKnown;
  if (!dateKnown && clock_.dateKnown) {
    // Only HH:MM given: keep today's date from the clock we already have.
    int64_t today = localNow(now);
    int64_t day = (today >= 0 ? today / 86400 : 0) * 86400;
    localSeconds = day + localSeconds % 86400;
  }
  clock_.localAtSet = localSeconds;
  clock_.setAtMs = now;
}

int64_t Keychain::localNow(uint32_t now) const {
  if (!clock_.valid) return -1;
  return clock_.localAtSet + (int64_t)((now - clock_.setAtMs) / 1000);
}

void Keychain::setWeather(const WeatherData& w, uint32_t now) {
  weather_ = w;
  weather_.valid = true;
  if (weather_.updatedLocal < 0) weather_.updatedLocal = localNow(now);
}

void Keychain::setSong(const char* title, const char* artist, const char* app, uint32_t now) {
  if (strcmp(title, music_.title) != 0) {   // a new song: restart scrolling and the position
    music_.titleSinceMs = now;
    music_.elapsedS = 0;
    music_.elapsedAtMs = now;
    music_.durationS = 0;
  }
  snprintf(music_.title, sizeof(music_.title), "%s", title);
  snprintf(music_.artist, sizeof(music_.artist), "%s", artist);
  snprintf(music_.app, sizeof(music_.app), "%s", app);
  music_.valid = true;
}

void Keychain::setPlaying(bool playing, uint32_t now) {
  if (playing == music_.playing) return;
  music_.elapsedS = songPosition(now);   // freeze or resume the position where it is
  music_.elapsedAtMs = now;
  music_.playing = playing;
}

void Keychain::setProgress(float elapsedS, float durationS, uint32_t now) {
  music_.elapsedS = elapsedS;
  music_.elapsedAtMs = now;
  music_.durationS = durationS;
}

void Keychain::clearSong(uint32_t now) {
  (void)now;
  music_ = MusicData();
}

void Keychain::setVibe(uint8_t vibe, uint32_t now) {
  if (vibe >= VIBE_COUNT || vibe == music_.vibe) return;
  prevVibe_ = music_.vibe;   // the old skin slides away while the new one comes in
  vibeChangedAt_ = now;
  music_.vibe = vibe;
  if (screen_ == SCREEN_MUSIC) {   // eyes forward on a skin, toward the text on the plain player
    if (vibe == VIBE_UNKNOWN) player_.lookAt(-0.6f, 0.15f, now);
    else player_.lookAt(0, 0, now);
  }
}

void Keychain::setPhoneConnected(bool connected, uint32_t now) {
  (void)now;
  phoneConnected_ = connected;
}

float Keychain::songPosition(uint32_t now) const {
  float pos = music_.elapsedS;
  if (music_.playing) pos += (now - music_.elapsedAtMs) / 1000.0f;
  if (music_.durationS > 0 && pos > music_.durationS) pos = music_.durationS;
  return pos;
}

// ---------------------------------------------------------------------------
// Manual control
// ---------------------------------------------------------------------------

void Keychain::setManualMood(int poseId, uint32_t now) {
  manualMood_ = poseId;
  lastActivity_ = now;
}

void Keychain::setTheme(uint8_t theme, uint32_t now) {
  settings_.theme = theme % THEME_COUNT;
  settingsToSave_ = true;   // a single value, rarely changed: save it straight away
  toast(themeName(settings_.theme), now);
}

void Keychain::playClip(uint8_t clipId, uint32_t now) {
  lastActivity_ = now;
  player_.play(clipId, now);
}

void Keychain::lookAt(float x, float y, uint32_t now) { player_.lookAt(x, y, now); }

// ---------------------------------------------------------------------------
// Moods (a stand-in until the emotion engine in step 5)
// ---------------------------------------------------------------------------

uint8_t Keychain::baseMood() const {
  return music_.valid && music_.playing ? bf::POSE_NOW_PLAYING : bf::POSE_NEUTRAL;
}

// How happy the pet is, 0..10, for the HP bar (Game Boy) and MOOD bars (LCD).
// A stand-in that just reads the current mood; the pet brain (step 5) will keep
// a real happiness value that pets, attention and music move up and down.
uint8_t Keychain::petHp() const {
  switch (faceMood()) {
    case bf::POSE_LOVE: return 10;
    case bf::POSE_HAPPY: case bf::POSE_EXCITED: case bf::POSE_LAUGHING: case bf::POSE_PLAYFUL: return 9;
    case bf::POSE_NOW_PLAYING: return 8;
    case bf::POSE_SLEEPY: case bf::POSE_CONFUSED: return 5;
    case bf::POSE_BORED: case bf::POSE_LONELY: return 4;
    case bf::POSE_SAD: case bf::POSE_GRUMPY: case bf::POSE_ANNOYED: return 3;
    case bf::POSE_HUNGRY: case bf::POSE_QUEASY: case bf::POSE_DIZZY: return 2;
    default: return 7;
  }
}

uint8_t Keychain::faceMood() const {
  if (manualMood_ >= 0) return (uint8_t)manualMood_;
  if (overrideMood_ >= 0) return (uint8_t)overrideMood_;
  return baseMood();
}

// The weather "in character": sunglasses, umbrella face, shivering...
uint8_t Keychain::weatherMood(uint32_t now) const {
  if (!weather_.valid) return bf::POSE_NO_WIFI;
  switch (weather_.kind) {
    case WX_DRIZZLE:
    case WX_RAIN:
    case WX_STORM: return bf::POSE_RAIN;
    case WX_SNOW: return bf::POSE_COLD;
    default: break;
  }
  if (weather_.tempC <= 7) return bf::POSE_COLD;          // 45 °F and below
  int64_t t = localNow(now);
  bool night = t >= 0 && (breakDown(t).hour < 7 || breakDown(t).hour >= 19);
  if (weather_.kind == WX_CLEAR || weather_.kind == WX_PARTLY) {
    if (night) return bf::POSE_LATE_NIGHT;
    return weather_.tempC >= 29 ? bf::POSE_HOT : bf::POSE_SUNNY;   // 85 °F and up = hot
  }
  return bf::POSE_NEUTRAL;   // cloudy, fog
}

uint8_t Keychain::moodForScreen(uint32_t now) const {
  if (screen_ == SCREEN_WEATHER) return weatherMood(now);
  return faceMood();
}

// ---------------------------------------------------------------------------
// Small things
// ---------------------------------------------------------------------------

void Keychain::toast(const char* text, uint32_t now) {
  snprintf(toast_, sizeof(toast_), "%s", text);
  toastUntil_ = now + TOAST_MS;
}

void Keychain::queue(PhoneCommand c) {
  if (commandCount_ < sizeof(commands_) / sizeof(commands_[0])) commands_[commandCount_++] = c;
}

PhoneCommand Keychain::takeCommand() {
  if (commandCount_ == 0) return CMD_NONE;
  PhoneCommand c = commands_[0];
  for (uint8_t i = 1; i < commandCount_; i++) commands_[i - 1] = commands_[i];
  commandCount_--;
  return c;
}

// A number that changes whenever anything on the BUDDY-OS screen would change.
// (FNV-1a hash of the text lines and the mood.)
uint32_t Keychain::idleSignature(uint32_t now) const {
  char header[24], clock[16], line1[64], line2[200];
  idleLines(header, clock, line1, line2, now);
  uint32_t h = 2166136261u;
  const char* parts[] = {header, clock, line1, line2};
  for (const char* p : parts)
    for (; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  h = (h ^ faceMood()) * 16777619u;
  return h;
}
