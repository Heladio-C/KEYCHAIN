// buttons.cpp -- see buttons.h.

#include "buttons.h"

const char* buttonEventName(ButtonEvent e) {
  switch (e) {
    case ButtonEvent::DOWN: return "down";
    case ButtonEvent::PRESS: return "press";
    case ButtonEvent::DOUBLE: return "double";
    case ButtonEvent::HOLD: return "hold";
    default: return "none";
  }
}

ButtonEvent ButtonGestures::update(bool isDown, uint32_t now) {
  // 1. Debounce: a mechanical button "chatters" for a few ms when it changes.
  //    Accept a change only if the last accepted change is DEBOUNCE_MS old.
  if (isDown != down_ && now - changedAt_ >= DEBOUNCE_MS) {
    down_ = isDown;
    changedAt_ = now;

    if (down_) {                       // --- just went down ---
      holdSent_ = false;
      isSecondTap_ = waitingForSecond_ && allowDouble_;
      waitingForSecond_ = false;
      return ButtonEvent::DOWN;
    }

    // --- just came up ---
    if (holdSent_) return ButtonEvent::NONE;          // the HOLD already went out
    if (isSecondTap_) {
      isSecondTap_ = false;
      return ButtonEvent::DOUBLE;
    }
    if (allowDouble_) {
      waitingForSecond_ = true;                        // decide later (step 3)
      return ButtonEvent::NONE;
    }
    return ButtonEvent::PRESS;
  }

  // 2. Still down: has it been long enough to count as a hold?
  if (down_ && !holdSent_ && now - changedAt_ >= HOLD_MS) {
    holdSent_ = true;
    isSecondTap_ = false;              // tap + hold counts as a hold
    return ButtonEvent::HOLD;
  }

  // 3. Up, after a first tap: no second tap came in time, so it was a single PRESS.
  if (!down_ && waitingForSecond_ && (now - changedAt_ >= DOUBLE_GAP_MS || !allowDouble_)) {
    waitingForSecond_ = false;
    return ButtonEvent::PRESS;
  }
  return ButtonEvent::NONE;
}
