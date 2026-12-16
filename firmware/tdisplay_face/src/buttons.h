// buttons.h -- turns "is the button down right now?" into presses, double-presses
// and holds.
//
// The T-Display-S3 has two buttons, so each one has to do several jobs:
//
//   DOWN    the moment it goes down (used to wake the screen right away)
//   PRESS   a short tap, reported when you let go
//   DOUBLE  two taps close together (only if allowDouble is on, see below)
//   HOLD    kept down for HOLD_MS; reported while you're still holding it
//
// A double-press has a cost: after the first tap the code must wait DOUBLE_GAP_MS
// to see whether a second one follows, so every single tap is reported that much
// later. That's why it's switched on only on screens that use it (Now Playing).
//
// No Arduino calls in here: main.cpp reads the pin and passes the result in.

#pragma once

#include <stdint.h>

enum class ButtonEvent : uint8_t { NONE, DOWN, PRESS, DOUBLE, HOLD };

const char* buttonEventName(ButtonEvent e);

class ButtonGestures {
 public:
  static const uint32_t DEBOUNCE_MS = 25;     // ignore contact bounce shorter than this
  static const uint32_t HOLD_MS = 650;        // down this long = HOLD
  static const uint32_t DOUBLE_GAP_MS = 280;  // 2nd tap must start this soon after the 1st ends

  // Turn double-press detection on or off. Turning it off while a first tap is
  // waiting reports that tap as a PRESS on the next update().
  void allowDouble(bool on) { allowDouble_ = on; }

  // Call every loop with the button's raw state. Returns at most one event.
  ButtonEvent update(bool isDown, uint32_t now);

  bool isDown() const { return down_; }

 private:
  bool allowDouble_ = false;
  bool down_ = false;            // debounced state
  uint32_t changedAt_ = 0;       // when the debounced state last changed
  bool holdSent_ = false;        // this press already turned into a HOLD
  bool waitingForSecond_ = false;  // a tap ended; a 2nd tap would make it a DOUBLE
  bool isSecondTap_ = false;     // the current press is that 2nd tap
};
