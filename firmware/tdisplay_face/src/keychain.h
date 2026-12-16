// keychain.h -- the keychain's "app": screens, buttons, idle/low-power, and which
// face the pet shows.
//
// main.cpp is the hardware side (screen driver, pins, Serial, flash). It feeds this
// class button events and data (time, weather, music), calls tick() and draw() in
// loop(), and then applies what this class asks for (backlight level, low CPU
// speed, screen on/off, saving settings). Keeping the two apart means:
//   - this file has no Arduino code, so it also runs on a computer for testing
//   - Bluetooth (step 2) and Wi-Fi (step 4) only have to call setSong()/setWeather()
//
// Controls (two buttons):
//   KEY  (GPIO14)  press = next screen          hold = Settings (hold again = save + leave)
//   BOOT (GPIO0)   press = this screen's action:
//                    Face, Clock  -> pet the buddy   (Face: hold = love eyes,
//                                                     double-tap = next theme)
//                    Weather      -> refresh
//                    Now Playing  -> play/pause, double = next song, hold = previous song
//   In Settings:   KEY press = next row, BOOT press = change the value
//   Asleep:        any button wakes it (that press does nothing else)

#pragma once

#include <stdint.h>

#include "buddy_face.h"
#include "buttons.h"
#include "themes.h"
#include "vibes.h"

// ---------------------------------------------------------------------------
// What the keychain knows about the world. Step 1: typed in over Serial.
// Later: the iPhone over Bluetooth (time, music) and Wi-Fi (weather).
// ---------------------------------------------------------------------------

struct ClockData {
  bool valid = false;           // time has been set
  bool dateKnown = false;       // the date too (set_time with only HH:MM leaves it unknown)
  int64_t localAtSet = 0;       // local time when set, as seconds since 1970-01-01 00:00
  uint32_t setAtMs = 0;         // millis() at that moment; the clock counts on from here
};

enum WeatherKind : uint8_t { WX_CLEAR, WX_PARTLY, WX_CLOUDY, WX_FOG, WX_DRIZZLE, WX_RAIN, WX_SNOW, WX_STORM, WX_COUNT };
const char* weatherName(uint8_t kind);           // "clear", "partly cloudy", ...
int findWeather(const char* name);               // -1 if unknown

struct WeatherData {
  bool valid = false;
  float tempC = 0;
  bool hasHighLow = false;
  float highC = 0, lowC = 0;
  uint8_t kind = WX_CLEAR;
  int64_t updatedLocal = -1;    // local time it was fetched, -1 = unknown
};

struct MusicData {
  bool valid = false;           // something has been reported
  char title[96] = "";          // UTF-8, as the iPhone sends it
  char artist[64] = "";
  char app[24] = "";            // "Spotify", "Music", ...
  bool playing = false;
  float durationS = 0;          // 0 = unknown (radio stations send none)
  float elapsedS = 0;           // position at elapsedAtMs
  uint32_t elapsedAtMs = 0;
  uint32_t titleSinceMs = 0;    // when the title changed (restarts the scrolling)
  uint8_t vibe = VIBE_UNKNOWN;  // which kind of music (vibes.h): picks the player's skin
};

// ---------------------------------------------------------------------------
// Settings (saved in flash by main.cpp)
// ---------------------------------------------------------------------------

enum AlwaysOn : uint8_t { AON_OFF, AON_ON, AON_SMART, AON_COUNT };
static const uint16_t SLEEP_SECONDS[] = {15, 30, 60, 300};
static const uint8_t SLEEP_COUNT = 4;
static const uint8_t BRIGHTNESS_LEVELS[] = {50, 130, 255};   // backlight PWM duty, out of 255
static const uint8_t BRIGHTNESS_COUNT = 3;

struct Settings {
  uint8_t theme = THEME_MODERN; // the Face screen's look (themes.h)
  uint8_t alwaysOn = AON_ON;    // On = BUDDY-OS screen when idle, Off = screen off, Smart = BUDDY-OS 7:00-23:00
  uint8_t sleepAfter = 1;       // index into SLEEP_SECONDS (30 s)
  uint8_t brightness = 2;       // index into BRIGHTNESS_LEVELS (High)
  bool clock24 = false;         // false = 12-hour clock
  bool celsius = false;         // false = °F
};

// ---------------------------------------------------------------------------

enum Screen : uint8_t { SCREEN_FACE, SCREEN_CLOCK, SCREEN_WEATHER, SCREEN_MUSIC, SCREEN_SETTINGS };
static const uint8_t PAGE_COUNT = 4;   // the screens KEY cycles through (Settings is separate)
const char* screenName(Screen s);
int findScreen(const char* name);      // -1 if unknown

enum Power : uint8_t {
  POWER_AWAKE,         // normal: animated screens, full backlight
  POWER_IDLE_SCREEN,   // BUDDY-OS: one still picture, dim backlight, slow CPU
  POWER_SCREEN_OFF     // backlight and panel off, slow CPU
};

enum ButtonId : uint8_t { BUTTON_ACTION, BUTTON_NEXT };   // BOOT, KEY

// Things the keychain wants the phone to do. Step 1 just prints them;
// step 2 sends the music ones to the iPhone, step 4 handles the weather one.
enum PhoneCommand : uint8_t { CMD_NONE, CMD_PLAY_PAUSE, CMD_NEXT_TRACK, CMD_PREVIOUS_TRACK, CMD_REFRESH_WEATHER };
const char* commandName(PhoneCommand c);

class Keychain {
 public:
  void begin(const Settings& settings, uint32_t now);

  // --- input ---
  void onButton(ButtonId b, ButtonEvent e, uint32_t now);
  bool wantsDoublePress(ButtonId b) const;   // main.cpp passes this to ButtonGestures

  // --- data in ---
  void setTime(int64_t localSeconds, bool dateKnown, uint32_t now);
  void setWeather(const WeatherData& w, uint32_t now);
  void setSong(const char* title, const char* artist, const char* app, uint32_t now);
  void setPlaying(bool playing, uint32_t now);
  void setProgress(float elapsedS, float durationS, uint32_t now);
  void clearSong(uint32_t now);
  // The song's vibe. Lesson 1: set by hand (Serial `vibe retro`).
  // Later lessons: set by the on-device model when a new song starts.
  void setVibe(uint8_t vibe, uint32_t now);
  void setPhoneConnected(bool connected, uint32_t now);

  // --- manual control (Serial commands) ---
  void showScreen(Screen s, uint32_t now);
  void setManualMood(int poseId, uint32_t now);   // -1 = back to automatic
  void setTheme(uint8_t theme, uint32_t now);     // saved to flash right away
  void playClip(uint8_t clipId, uint32_t now);
  void lookAt(float x, float y, uint32_t now);
  void sleepNow(uint32_t now);
  void wakeUp(uint32_t now);
  void keepAwake(uint32_t now);   // counts as activity, like a button press
  void setSettingsForTest(const Settings& s) { settings_ = s; }   // desktop test only

  // --- every loop ---
  void tick(uint32_t now);        // timers: going idle, Smart mode, pet reactions
  bool frameDue(uint32_t now);    // true when draw() should run now
  void draw(uint32_t now);        // paint the current screen into the frame (gfx::begin first)

  // --- for main.cpp to apply ---
  Power power() const { return power_; }
  uint8_t backlight() const;      // 0..255
  bool takeSettingsToSave();      // true once after settings changed and Settings was left
  PhoneCommand takeCommand();     // next command for the phone, or CMD_NONE
  const Settings& settings() const { return settings_; }
  Screen screen() const { return screen_; }
  const ClockData& clock() const { return clock_; }
  const WeatherData& weather() const { return weather_; }
  const MusicData& music() const { return music_; }
  uint8_t faceMood() const;       // the pet's mood right now (ignores the screen)
  int64_t localNow(uint32_t now) const;   // -1 if the time isn't set

 private:
  // keychain.cpp
  void goToScreen(Screen s, uint32_t now);
  void goIdle(uint32_t now);
  Power idlePower(uint32_t now) const;
  void actionButton(ButtonEvent e, uint32_t now);
  void settingsButton(ButtonId b, ButtonEvent e, uint32_t now);
  void leaveSettings(uint32_t now);
  void toast(const char* text, uint32_t now);
  void queue(PhoneCommand c);
  uint8_t baseMood() const;
  uint8_t weatherMood(uint32_t now) const;
  uint8_t moodForScreen(uint32_t now) const;
  float songPosition(uint32_t now) const;
  uint32_t idleSignature(uint32_t now) const;
  uint8_t petHp() const;

  // screens.cpp (one function per screen)
  void drawFace(const bf::Pose& pose, uint32_t now);
  void drawClock(const bf::Pose& pose, uint32_t now);
  void drawWeather(const bf::Pose& pose, uint32_t now);
  void drawMusic(const bf::Pose& pose, uint32_t now);         // picks the skin, runs the wipe
  void drawModernPlayer(const bf::Pose& pose, uint32_t now);  // the plain player (no vibe yet)
  void drawPlayer(uint8_t vibe, const bf::Pose& pose, uint32_t now);
  ThemeView makeView(const bf::Pose& pose, uint32_t now) const;
  void drawSettings(const bf::Pose& pose, uint32_t now);
  void drawIdleScreen(uint32_t now);
  void drawMiniFace(const bf::Pose& pose, int cx, int cy, float scale, uint32_t now);
  void drawOverlays(uint32_t now);   // page dots + toast
  void idleLines(char* header, char* clock, char* line1, char* line2, uint32_t now) const;

  Settings settings_;
  bool settingsDirty_ = false;
  bool settingsToSave_ = false;
  ClockData clock_;
  WeatherData weather_;
  MusicData music_;
  bool phoneConnected_ = false;

  bf::Player player_;
  Screen screen_ = SCREEN_FACE;
  Screen beforeSettings_ = SCREEN_FACE;
  uint8_t settingsRow_ = 0;
  uint32_t screenSince_ = 0;
  uint32_t introUntil_ = 0;        // Weather: full-size face until then
  int manualMood_ = -1;
  int overrideMood_ = -1;          // short reactions (love eyes after a long pet)
  uint32_t overrideUntil_ = 0;

  Power power_ = POWER_AWAKE;
  uint32_t lastActivity_ = 0;
  bool swallow_[2] = {false, false};   // ignore the rest of the press that woke it up
  uint32_t lastFrame_ = 0;
  bool idleDrawn_ = false;
  uint32_t idleSig_ = 0;

  uint8_t prevVibe_ = VIBE_UNKNOWN;   // the skin being wiped away
  uint32_t vibeChangedAt_ = 0;

  char toast_[32] = "";
  uint32_t toastUntil_ = 0;
  PhoneCommand commands_[4] = {};
  uint8_t commandCount_ = 0;
};
