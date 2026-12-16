// Desktop test for the T-Display keychain firmware.
//
// Runs the same keychain.cpp / screens.cpp / gfx.cpp / buttons.cpp the ESP32 runs,
// with a fake clock and fake buttons, and saves chosen frames as images
// (PPM files; make_previews.py turns them into PNGs). No hardware needed.
//
// Build + run from the repo root:
//   sh tools/sim_keychain/build.sh && ./build/sim_keychain build/frames

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "buttons.h"
#include "gfx.h"
#include "keychain.h"
#include "themes.h"
#include "timeutil.h"
#include "vibes.h"

static const int W = 320, H = 170;
static uint16_t frame[W * H];
static uint16_t cacheBuffer[W * H];   // on the ESP32 this one lives in PSRAM
static Keychain app;
static const char* outDir = "frames";
static int failures = 0;

static void expect(bool ok, const char* what) {
  printf("  [%s] %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) failures++;
}

static void save(const char* name, uint32_t now) {
  app.draw(now);
  char path[256];
  snprintf(path, sizeof(path), "%s/%s.ppm", outDir, name);
  FILE* f = fopen(path, "wb");
  fprintf(f, "P6\n%d %d\n255\n", W, H);
  for (int i = 0; i < W * H; i++) {
    uint16_t c = (uint16_t)((frame[i] << 8) | (frame[i] >> 8));   // undo the panel byte swap
    uint8_t rgb[3] = {(uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3)};
    fwrite(rgb, 1, 3, f);
  }
  fclose(f);
}

// Advance time in small steps so tick() runs like loop() would.
static uint32_t run(uint32_t now, uint32_t ms) {
  for (uint32_t t = 0; t < ms; t += 10) app.tick(now + t);
  return now + ms;
}

static void press(ButtonId b, ButtonEvent e, uint32_t now) {
  app.onButton(b, ButtonEvent::DOWN, now);
  app.onButton(b, e, now);
}

// ---------------------------------------------------------------------------
// Button gesture tests: feed raw up/down samples every 5 ms
// ---------------------------------------------------------------------------
struct Step {
  bool down;
  uint32_t ms;
};

static int events(ButtonGestures& g, bool allowDouble, const Step* steps, int n, ButtonEvent* out) {
  uint32_t now = 1000;
  int count = 0;
  g.allowDouble(allowDouble);
  for (int i = 0; i < n; i++) {
    for (uint32_t t = 0; t < steps[i].ms; t += 5, now += 5) {
      ButtonEvent e = g.update(steps[i].down, now);
      if (e != ButtonEvent::NONE && e != ButtonEvent::DOWN) out[count++] = e;
    }
  }
  return count;
}

static void testButtons() {
  printf("buttons\n");
  ButtonEvent ev[8];
  {
    ButtonGestures g;
    Step s[] = {{false, 50}, {true, 120}, {false, 400}};
    int n = events(g, false, s, 3, ev);
    expect(n == 1 && ev[0] == ButtonEvent::PRESS, "tap = PRESS");
  }
  {
    ButtonGestures g;
    // bounce: down/up flicker within 25 ms
    Step s[] = {{false, 50}, {true, 5}, {false, 5}, {true, 5}, {false, 5}, {true, 150}, {false, 400}};
    int n = events(g, false, s, 7, ev);
    expect(n == 1 && ev[0] == ButtonEvent::PRESS, "contact bounce still counts as one PRESS");
  }
  {
    ButtonGestures g;
    Step s[] = {{false, 50}, {true, 900}, {false, 400}};
    int n = events(g, false, s, 3, ev);
    expect(n == 1 && ev[0] == ButtonEvent::HOLD, "long press = HOLD only (no PRESS on release)");
  }
  {
    ButtonGestures g;
    Step s[] = {{false, 50}, {true, 100}, {false, 120}, {true, 100}, {false, 400}};
    int n = events(g, true, s, 5, ev);
    expect(n == 1 && ev[0] == ButtonEvent::DOUBLE, "two quick taps = DOUBLE");
  }
  {
    ButtonGestures g;
    Step s[] = {{false, 50}, {true, 100}, {false, 120}, {true, 100}, {false, 400}};
    int n = events(g, false, s, 5, ev);
    expect(n == 2 && ev[0] == ButtonEvent::PRESS && ev[1] == ButtonEvent::PRESS,
           "two quick taps with double off = two PRESSes");
  }
  {
    ButtonGestures g;
    Step s[] = {{false, 50}, {true, 100}, {false, 600}};
    int n = events(g, true, s, 3, ev);
    expect(n == 1 && ev[0] == ButtonEvent::PRESS, "single tap with double on = PRESS after the wait");
  }
}

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------
int main(int argc, char** argv) {
  if (argc > 1) outDir = argv[1];
  mkdir(outDir, 0755);
  gfx::begin(frame, W, H, false);
  gfx::setCache(cacheBuffer);
  testButtons();

  printf("screens\n");
  Settings settings;
  uint32_t now = 1000;
  app.begin(settings, now);
  save("00_wake", now + 300);
  now = run(now, 2500);
  save("01_face", now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // pet
  save("02_face_pet", now + 250);
  now = run(now, 1500);
  press(BUTTON_ACTION, ButtonEvent::HOLD, now);    // long pet = love
  now = run(now, 400);
  save("03_face_love", now);
  expect(app.faceMood() == bf::POSE_LOVE, "hold BOOT on Face = love eyes");
  now = run(now, 2600);
  expect(app.faceMood() == bf::POSE_NEUTRAL, "love eyes go back after 2.5 s");

  // Empty states first
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  expect(app.screen() == SCREEN_CLOCK, "KEY press: Face -> Clock");
  now = run(now, 400);
  save("10_clock_empty", now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  now = run(now, 2000);
  save("11_weather_empty", now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  now = run(now, 1600);
  save("12_music_empty", now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  expect(app.screen() == SCREEN_FACE, "KEY press: Now Playing -> Face (wraps)");

  // Data in
  app.setTime(makeLocal(2026, 12, 15, 14, 5, 0), true, now);
  WeatherData w;
  w.tempC = (72 - 32) * 5 / 9.0f;
  w.kind = WX_CLEAR;
  w.hasHighLow = true;
  w.highC = (75 - 32) * 5 / 9.0f;
  w.lowC = (58 - 32) * 5 / 9.0f;
  app.setWeather(w, now);
  app.setSong("Blinding Lights", "The Weeknd", "Spotify", now);
  app.setProgress(83, 200, now);
  app.setPlaying(true, now);
  app.setPhoneConnected(true, now);
  now = run(now, 500);
  save("20_face_music", now);
  expect(app.faceMood() == bf::POSE_NOW_PLAYING, "music playing -> now_playing face");

  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  now = run(now, 300);
  save("21_clock_dots", now);
  now = run(now, 1500);
  save("22_clock", now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  now = run(now, 600);
  save("23_weather_intro", now);
  now = run(now, 1500);
  save("24_weather", now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);
  expect(app.takeCommand() == CMD_REFRESH_WEATHER, "BOOT on Weather = refresh command");
  now = run(now, 1700);
  save("25_weather_toast", now - 600);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  expect(app.wantsDoublePress(BUTTON_ACTION), "double-press only on Now Playing");
  now = run(now, 1500);
  save("26_music", now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);
  expect(app.takeCommand() == CMD_PLAY_PAUSE && !app.music().playing, "BOOT press = play/pause (paused now)");
  now = run(now, 300);
  save("27_music_paused", now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);
  press(BUTTON_ACTION, ButtonEvent::DOUBLE, now);
  app.takeCommand();
  expect(app.takeCommand() == CMD_NEXT_TRACK, "double = next song");
  save("28_music_toast", now + 200);
  now = run(now, 1500);

  app.setSong("Die With A Smile (feat. Bruno Mars) [Extended Version]", "Lady Gaga & Bruno Mars", "Music", now);
  app.setProgress(12, 251, now);
  save("29_music_long_t0", now + 100);
  save("30_music_long_scroll", now + 4500);
  app.setSong("Señorita", "Shawn Mendes, Camila Cabello · Beyoncé “Live”", "Spotify", now);
  save("31_music_accents", now + 100);

  // Settings
  press(BUTTON_NEXT, ButtonEvent::HOLD, now);
  expect(app.screen() == SCREEN_SETTINGS, "hold KEY = Settings");
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // brightness High -> Low
  expect(app.backlight() == BRIGHTNESS_LEVELS[0], "brightness changes right away");
  now = run(now, 300);
  save("40_settings", now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // Low -> Medium
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // Medium -> High
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // 24-hour
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  press(BUTTON_ACTION, ButtonEvent::PRESS, now);   // Celsius
  press(BUTTON_NEXT, ButtonEvent::HOLD, now);      // save + leave
  expect(app.takeSettingsToSave(), "leaving Settings asks main.cpp to save");
  expect(app.screen() == SCREEN_MUSIC, "back to the screen you came from");
  expect(app.settings().clock24 && app.settings().celsius, "24-hour + Celsius set");
  now = run(now, 200);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);   // -> Face
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);   // -> Clock
  now = run(now, 1600);
  save("41_clock_24h", now);
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  now = run(now, 2000);
  save("42_weather_celsius", now);

  // Themes: double-tap BOOT on the Face
  printf("themes\n");
  app.showScreen(SCREEN_FACE, now);
  app.takeSettingsToSave();
  uint8_t before = app.settings().theme;
  press(BUTTON_ACTION, ButtonEvent::DOUBLE, now);
  expect(app.settings().theme == (before + 1) % THEME_COUNT, "double-tap BOOT on the Face = next theme");
  expect(app.takeSettingsToSave(), "the new theme is saved to flash");
  app.setSettingsForTest(app.settings());
  Settings plain = app.settings();
  plain.clock24 = false;
  plain.celsius = false;
  app.setSettingsForTest(plain);
  app.setTime(makeLocal(2026, 12, 15, 14, 5, 0), true, now);
  app.setSong("Plastic Love", "Mariya Takeuchi", "Spotify", now);
  app.setPlaying(true, now);
  for (int th = 0; th < THEME_COUNT; th++) {
    app.setTheme((uint8_t)th, now);
    app.setManualMood(bf::POSE_NEUTRAL, now);
    now = run(now, 1600);   // past the toast and the page dots
    char name[64];
    snprintf(name, sizeof(name), "60_theme_%d_%s", th, themeId((uint8_t)th));
    save(name, now);
    app.setManualMood(bf::POSE_HAPPY, now);
    now = run(now, 400);
    snprintf(name, sizeof(name), "61_theme_%d_%s_happy", th, themeId((uint8_t)th));
    save(name, now);
  }
  // The cached background must give exactly the same picture as drawing it all.
  static uint16_t first[W * H];
  bool same = true;
  for (int th = 0; th < THEME_COUNT; th++) {
    app.setTheme((uint8_t)th, now);
    now = run(now, 1600);
    gfx::setCache(cacheBuffer);   // empty: this frame draws everything and fills the cache
    app.draw(now);
    memcpy(first, frame, sizeof(frame));
    app.draw(now);                // same moment again, now from the cache
    if (memcmp(first, frame, sizeof(frame)) != 0) {
      printf("  cache differs for %s\n", themeName((uint8_t)th));
      same = false;
    }
  }
  expect(same, "cached theme backgrounds draw exactly the same picture");

  app.setPlaying(false, now);
  app.clearSong(now);
  app.setManualMood(-1, now);
  app.setTheme(THEME_LED, now);
  now = run(now, 1600);
  save("62_led_no_music", now + 4000);
  app.setTheme(THEME_MODERN, now);

  // Music player skins (lesson 1 of the ML music player)
  printf("player\n");
  app.setTime(makeLocal(2026, 12, 15, 21, 41, 0), true, now);
  app.showScreen(SCREEN_MUSIC, now);
  app.setSong("Plastic Love", "Mariya Takeuchi", "Spotify", now);
  app.setProgress(83, 474, now);
  app.setPlaying(true, now);
  app.setManualMood(-1, now);
  for (int vb = VIBE_UNKNOWN; vb < VIBE_COUNT; vb++) {
    app.keepAwake(now);     // (no button presses here: don't let it fall asleep)
    app.setVibe((uint8_t)vb, now);
    now = run(now, 1700);   // past the wipe and the page dots
    char name[64];
    snprintf(name, sizeof(name), "70_skin_%d_%s", vb, vibeInfo((uint8_t)vb).id);
    save(name, now);
  }
  expect(app.music().vibe == VIBE_ANIME, "setVibe stores the vibe");
  // the wipe: halfway through, the left half is the new skin
  app.keepAwake(now);
  app.setVibe(VIBE_RETRO, now);
  save("71_wipe_anime_to_retro", now + 300);
  now = run(now, 1700);
  // paused: the visualizers settle, the nixie tubes dim
  app.keepAwake(now);
  app.setVibe(VIBE_ELECTRONIC, now);
  now = run(now, 1700);
  save("72_electronic_playing", now);
  app.setPlaying(false, now);
  save("73_electronic_paused", now + 50);
  app.setVibe(VIBE_CLASSIC, now);
  now = run(now, 1700);
  save("74_classic_paused", now);
  app.setPlaying(true, now);
  app.setSong("Die With A Smile (feat. Bruno Mars) [Extended Version]", "Lady Gaga & Bruno Mars", "Music", now);
  app.setProgress(12, 251, now);
  app.setVibe(VIBE_POP, now);
  app.keepAwake(now);
  now = run(now, 1700);
  save("75_pop_long_title", now);
  // every skin's cached background must match a full redraw
  static uint16_t firstSkin[W * H];
  bool sameSkins = true;
  for (int vb = VIBE_FIRST; vb < VIBE_COUNT; vb++) {
    app.keepAwake(now);
    app.setVibe((uint8_t)vb, now);
    now = run(now, 1700);
    gfx::setCache(cacheBuffer);
    app.draw(now);
    memcpy(firstSkin, frame, sizeof(frame));
    app.draw(now);
    if (memcmp(firstSkin, frame, sizeof(frame)) != 0) {
      printf("  cache differs for skin %s\n", vibeInfo((uint8_t)vb).id);
      sameSkins = false;
    }
  }
  expect(sameSkins, "cached skin backgrounds draw exactly the same picture");
  expect(app.power() == POWER_AWAKE, "the player renders were all taken awake");
  app.setVibe(VIBE_UNKNOWN, now);
  app.clearSong(now);
  app.keepAwake(now);
  now = run(now, 1000);

  // Going idle: BUDDY-OS
  printf("idle\n");
  app.setPlaying(true, now);
  app.keepAwake(now);
  uint32_t lastPress = now;
  now = run(now, 29000);
  expect(app.power() == POWER_AWAKE, "still awake after 29 s");
  now = run(now, 1500);
  expect(app.power() == POWER_IDLE_SCREEN, "BUDDY-OS after 30 s without a press");
  expect(app.backlight() == 40, "dim backlight while idle");
  int redraws = 0;
  for (uint32_t t = 0; t < 180000; t += 20) {
    app.tick(now + t);
    if (app.frameDue(now + t)) {
      redraws++;
      if (redraws == 1) save("50_buddy_os", now + t);
    }
  }
  now += 180000;
  printf("  redraws in 3 min idle: %d (one on entering, then one per new minute)\n", redraws);
  expect(redraws >= 3 && redraws <= 5, "BUDDY-OS redraws only when the minute changes");
  app.setSong("Espresso", "Sabrina Carpenter", "Spotify", now);
  expect(app.frameDue(now), "a new song redraws BUDDY-OS right away");
  save("51_buddy_os_new_song", now);
  app.clearSong(now);
  app.setManualMood(bf::POSE_HAPPY, now);
  app.sleepNow(now);
  app.frameDue(now);
  save("52_buddy_os_mood", now);
  app.setManualMood(bf::POSE_SUNNY, now);
  app.sleepNow(now);
  save("53_buddy_os_sunny", now);
  app.setManualMood(-1, now);
  app.sleepNow(now);

  // Wake with a button: the press only wakes
  press(BUTTON_NEXT, ButtonEvent::PRESS, now);
  expect(app.power() == POWER_AWAKE && app.screen() == SCREEN_FACE, "a button wakes it, onto the Face, and does nothing else");
  save("54_wake", now + 400);
  (void)lastPress;

  // Always-on Off: screen off when idle
  Settings off = app.settings();
  off.alwaysOn = AON_OFF;
  Keychain app2;
  app2.begin(off, now);
  uint32_t t2 = now + 31000;
  for (uint32_t t = now; t < t2; t += 10) app2.tick(t);
  expect(app2.power() == POWER_SCREEN_OFF && app2.backlight() == 0, "Always-on Off: screen off when idle");

  // Smart: off at night
  Settings smart = app.settings();
  smart.alwaysOn = AON_SMART;
  Keychain app3;
  app3.begin(smart, now);
  app3.setTime(makeLocal(2026, 12, 15, 23, 30, 0), true, now);
  for (uint32_t t = now; t < t2; t += 10) app3.tick(t);
  expect(app3.power() == POWER_SCREEN_OFF, "Smart: screen off at 23:30");
  app3.setTime(makeLocal(2026, 12, 16, 9, 0, 0), true, t2);
  app3.tick(t2 + 10);
  expect(app3.power() == POWER_IDLE_SCREEN, "Smart: BUDDY-OS at 9:00");

  // Date math
  LocalTime lt = breakDown(makeLocal(2026, 12, 15, 14, 5, 9));
  expect(lt.year == 2026 && lt.month == 12 && lt.day == 15 && lt.weekday == 2 && lt.hour == 14 && lt.second == 9,
         "Dec 15 2026 is a Tuesday, time round-trips");
  lt = breakDown(makeLocal(2028, 2, 29, 0, 0, 0));
  expect(lt.month == 2 && lt.day == 29 && lt.weekday == 2, "leap day 2028 (a Tuesday)");

  printf("%s (%d failures)\n", failures ? "FAILED" : "all checks passed", failures);
  return failures ? 1 : 0;
}
