// themes.h -- the retro looks for the Face screen, from
// "Desk Buddy retro display themes.pdf" (plus the original Modern look).
//
// Every theme draws the same pet: the eyes come from the same bf::Pose the
// Player animates, so blinking, moods and reactions work in all of them. Each
// theme only decides where the eyes go and how they're painted (glowing green,
// chunky Game Boy pixels, neon tubes, LED dots...), plus its own background and text.
//
// Switch themes: double-tap BOOT on the Face screen, Settings -> Face theme,
// or Serial `theme nixie`.

#pragma once

#include <stdint.h>

#include "buddy_face.h"

enum Theme : uint8_t {
  THEME_MODERN,      // the design sheets' color face
  THEME_BUDDY_OS,    // green terminal (also the low-power screen)
  THEME_GAMEBOY,     // pea-green LCD, chunky pixels, HP bar
  THEME_NIXIE,       // glowing orange digits in glass tubes
  THEME_VFD,         // teal alarm-clock display with a dot mesh
  THEME_FLIP,        // split-flap cards
  THEME_LED,         // red LED dot matrix with a scrolling amber line
  THEME_LCD,         // grey-green digital watch
  THEME_SYNTHWAVE,   // neon eyes, striped sun, moving grid ("City Pop")
  THEME_COUNT
};

const char* themeName(uint8_t theme);   // "Game Boy", for screens
const char* themeId(uint8_t theme);     // "gameboy", for Serial
int findTheme(const char* id);          // -1 if unknown

// Everything a theme may show, collected by the Keychain for one frame.
struct ThemeView {
  bf::Pose pose;          // the animated face for this frame (Player::update)
  uint8_t mood;           // the mood's pose id (for "> mood: happy")
  uint32_t now;           // millis(), for animation
  int64_t local;          // local time in seconds, -1 = not set
  bool dateKnown;
  bool clock24;
  bool celsius;
  bool weatherValid;
  float tempC;
  uint8_t weatherKind;
  bool musicValid;
  bool playing;
  const char* title;
  const char* artist;
  bool phoneConnected;
  uint8_t hp;             // 0..10 how happy the pet is (placeholder until the pet brain)
  uint8_t level;          // pet level (placeholder until the pet brain)
  const char* label;      // Synthwave's corner label (the music genre, later)
  // For the music player skins (player.cpp):
  const char* app;        // "Spotify", "Music"...
  float positionS;        // where the song is now, in seconds (stops when paused)
  float durationS;        // 0 = unknown (radio)
  uint32_t titleSinceMs;  // when the title last changed (scrolling starts over)
};

// Paint the whole frame in this theme.
void drawTheme(uint8_t theme, const ThemeView& v);
