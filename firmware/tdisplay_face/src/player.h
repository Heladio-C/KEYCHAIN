// player.h -- the music player's skins: one look per vibe (vibes.h).
//
// The Now Playing screen picks the skin from the song's vibe. Each skin borrows
// a retro theme's look (the Synthwave sunset for city pop, the VFD for
// electronic...) and shows the same things: the pet bobbing along, the title,
// artist, how far into the song you are, and a little animation that moves
// with the music's tempo.
//
// The animations are driven by the song's position (ThemeView::positionS), not
// by the clock, so they freeze by themselves when you pause.

#pragma once

#include <stdint.h>

#include "themes.h"

// Paint the whole frame as the Now Playing screen in this vibe's skin.
// (VIBE_UNKNOWN isn't drawn here: the Keychain uses its plain Modern player.)
void drawPlayerSkin(uint8_t vibe, const ThemeView& v);
