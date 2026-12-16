// vibes.cpp -- see vibes.h.

#include "vibes.h"

#include <string.h>

#include "themes.h"

// One row per vibe, in the same order as the enum.
static const VibeInfo VIBES[VIBE_COUNT] = {
    // id           label          skin              bpm
    {"none", "NOW PLAYING", THEME_MODERN, 100},
    {"chill", "LO-FI", THEME_BUDDY_OS, 75},
    {"electronic", "ELECTRONIC", THEME_VFD, 126},
    {"hiphop", "HIP-HOP", THEME_LED, 92},
    {"classic", "JAZZ & SOUL", THEME_NIXIE, 96},
    {"rock", "ROCK", THEME_FLIP, 122},
    {"pop", "POP", THEME_LCD, 116},
    {"retro", "CITY POP", THEME_SYNTHWAVE, 110},
    {"anime", "ANIME", THEME_GAMEBOY, 132},
};

const VibeInfo& vibeInfo(uint8_t vibe) { return VIBES[vibe < VIBE_COUNT ? vibe : (uint8_t)VIBE_UNKNOWN]; }

int findVibe(const char* id) {
  for (int i = 0; i < VIBE_COUNT; i++)
    if (!strcmp(id, VIBES[i].id)) return i;
  return -1;
}
