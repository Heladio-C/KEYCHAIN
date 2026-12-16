#!/bin/sh
# Build the desktop test of the keychain firmware (run from the repo root).
set -e
mkdir -p build
g++ -std=gnu++17 -O2 -Wall -Wextra -Wno-unused-parameter \
  -I firmware/lib/BuddyFace/src -I firmware/tdisplay_face/src \
  tools/sim_keychain/sim.cpp \
  firmware/tdisplay_face/src/keychain.cpp firmware/tdisplay_face/src/screens.cpp \
  firmware/tdisplay_face/src/gfx.cpp firmware/tdisplay_face/src/buttons.cpp firmware/tdisplay_face/src/themes.cpp \
  firmware/tdisplay_face/src/theme_kit.cpp firmware/tdisplay_face/src/vibes.cpp firmware/tdisplay_face/src/player.cpp \
  firmware/tdisplay_face/src/fonts_data.cpp firmware/lib/BuddyFace/src/buddy_face.cpp \
  -o build/sim_keychain
echo "built build/sim_keychain"
