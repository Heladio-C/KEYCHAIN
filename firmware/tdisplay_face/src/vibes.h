// vibes.h -- the kinds of music the keychain tells apart, and how each one looks.
//
// A "vibe" is a family of music (lo-fi, hip-hop, city pop...). The Now Playing
// screen dresses itself in the vibe's skin, one of the retro themes.
//
// These 8 vibes are also the 8 answers ("classes") the on-device model will
// choose from in the ML lessons: it reads a song's title and artist and says
// which vibe it is. Lesson 1 sets the vibe by hand (Serial `vibe retro`) so
// the screens can be built and tested before there's a model.
//
// Changing the list later means retraining the model, so the order matters:
// the model's output number i is VIBE_FIRST + i.

#pragma once

#include <stdint.h>

enum Vibe : uint8_t {
  VIBE_UNKNOWN,      // nothing decided yet: the plain Modern player
  VIBE_CHILL,        // lo-fi, chill, ambient, acoustic, piano
  VIBE_ELECTRONIC,   // EDM, house, techno, trance, dubstep, drum & bass
  VIBE_HIPHOP,       // hip-hop, rap, trap, R&B
  VIBE_CLASSIC,      // jazz, blues, soul, classical
  VIBE_ROCK,         // rock, indie, alternative, punk, metal
  VIBE_POP,          // pop, dance-pop, latin pop
  VIBE_RETRO,        // 80s, synth-pop, city pop, disco, funk
  VIBE_ANIME,        // anime, J-pop, K-pop, video game music
  VIBE_COUNT
};
static const uint8_t VIBE_FIRST = VIBE_CHILL;       // the model's class 0
static const uint8_t VIBE_CLASSES = VIBE_COUNT - 1; // 8 classes

struct VibeInfo {
  const char* id;      // for Serial: "chill", "retro"...
  const char* label;   // shown on the screen: "LO-FI", "CITY POP"...
  uint8_t theme;       // which retro theme the player borrows its look from (themes.h)
  uint8_t bpm;         // a typical tempo: how fast its pretend visualizer pulses
};

const VibeInfo& vibeInfo(uint8_t vibe);
int findVibe(const char* id);   // -1 if unknown
