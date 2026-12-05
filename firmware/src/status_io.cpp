#include "status_io.h"

#include <Arduino.h>

#include "board_pins.h"

namespace {

constexpr uint8_t kLedBrightness = 4;  // ~4/31 per T-Dongle-S3 brightness budget
constexpr uint32_t kLedAnimIntervalMs = 25;

constexpr uint32_t kButtonDebounceMs = 10;      // <15 ms abort responsiveness
constexpr uint32_t kShortPressMaxMs = 1000;
constexpr uint32_t kPairHoldMinMs = 2500;
constexpr uint32_t kPairHoldMaxMs = 4500;
constexpr uint32_t kBondCountdownStartMs = 5000;
constexpr uint32_t kBondResetHoldMs = 8000;
constexpr uint32_t kMaxIdlePollGapMs = 250;

uint8_t scaleChannel(uint8_t value, uint16_t pct) {
  return static_cast<uint8_t>((static_cast<uint32_t>(value) * pct) / 100U);
}

uint16_t triangleWavePercent(uint32_t elapsedMs, uint32_t periodMs, uint16_t minPct, uint16_t maxPct) {
  if (periodMs == 0) {
    return maxPct;
  }
  const uint32_t phase = elapsedMs % periodMs;
  const uint32_t half = periodMs / 2U;
  const uint32_t span = static_cast<uint32_t>(maxPct - minPct);
  if (phase < half) {
    return static_cast<uint16_t>(minPct + (span * phase) / half);
  }
  return static_cast<uint16_t>(minPct + (span * (periodMs - phase)) / half);
}

}  // namespace

void StatusIo::begin() {
  pinMode(PIN_LED_DI, OUTPUT);
  pinMode(PIN_LED_CI, OUTPUT);
  digitalWrite(PIN_LED_DI, LOW);
  digitalWrite(PIN_LED_CI, LOW);

  pinMode(PIN_BUTTON, INPUT_PULLUP);
  const bool initialPressed = (digitalRead(PIN_BUTTON) == LOW);
  const uint32_t nowMs = static_cast<uint32_t>(millis());

  lastRawPressed_ = initialPressed;
  debouncedPressed_ = initialPressed;
  lastDebounceMs_ = nowMs;

  prevExecuting_ = false;
  hasPolled_ = false;
  lastPollMs_ = nowMs;
  pressActive_ = false;
  pressStartMs_ = nowMs;
  ignoreUntilRelease_ = initialPressed;
  bondResetFired_ = false;

  initialized_ = true;
  ledState_ = LedState::Advertising;
  ledStateStartMs_ = nowMs;
  lastLedTickMs_ = nowMs;
  needLedStartSync_ = false;
  ledDirty_ = true;
  hasSentLed_ = false;

  tickLed(nowMs);
}

void StatusIo::setLedState(LedState state) {
  if (state == ledState_) {
    return;
  }
  ledState_ = state;
  needLedStartSync_ = true;
  ledDirty_ = true;
}

void StatusIo::tickLed(uint32_t nowMs) {
  if (!initialized_) {
    return;
  }

  if (needLedStartSync_) {
    ledStateStartMs_ = nowMs;
    needLedStartSync_ = false;
  }

  const bool animated = (ledState_ == LedState::PairingWindow ||
                         ledState_ == LedState::AwaitingConfirm ||
                         ledState_ == LedState::Typing);
  if (!ledDirty_) {
    if (!animated ||
        static_cast<int32_t>(nowMs - lastLedTickMs_) < static_cast<int32_t>(kLedAnimIntervalMs)) {
      return;
    }
  }

  ledDirty_ = false;
  lastLedTickMs_ = nowMs;
  const uint32_t elapsed = static_cast<uint32_t>(nowMs - ledStateStartMs_);

  uint8_t bri = kLedBrightness;
  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;

  switch (ledState_) {
    case LedState::Advertising:
      // Dim Cyan
      r = 0;
      g = 130;
      b = 150;
      break;

    case LedState::PairingWindow: {
      // Flashing Purple (250 ms ON / 250 ms OFF)
      const bool on = ((elapsed / 250U) % 2U) == 0U;
      if (on) {
        r = 180;
        g = 0;
        b = 220;
      } else {
        bri = 0;
      }
      break;
    }

    case LedState::Ready:
      // Solid Green
      r = 0;
      g = 200;
      b = 0;
      break;

    case LedState::AwaitingConfirm: {
      // Pulsing Yellow
      const uint16_t pct = triangleWavePercent(elapsed, 800U, 20U, 100U);
      r = scaleChannel(220, pct);
      g = scaleChannel(180, pct);
      b = 0;
      break;
    }

    case LedState::Typing: {
      // Pulsing Blue
      const uint16_t pct = triangleWavePercent(elapsed, 500U, 20U, 100U);
      r = 0;
      g = scaleChannel(80, pct);
      b = scaleChannel(255, pct);
      break;
    }

    case LedState::EditMode:
      // Solid Amber
      r = 240;
      g = 120;
      b = 0;
      break;

    case LedState::Fault:
      // Solid Red
      r = 220;
      g = 0;
      b = 0;
      break;
  }

  writeApa102(bri, r, g, b);
}

void StatusIo::sendApa102Byte(uint8_t value) {
  for (uint8_t mask = 0x80; mask != 0; mask >>= 1) {
    digitalWrite(PIN_LED_DI, (value & mask) != 0 ? HIGH : LOW);
    digitalWrite(PIN_LED_CI, HIGH);
    digitalWrite(PIN_LED_CI, LOW);
  }
}

void StatusIo::writeApa102(uint8_t brightness, uint8_t r, uint8_t g, uint8_t b) {
  if (hasSentLed_ &&
      brightness == lastBri_ &&
      r == lastR_ &&
      g == lastG_ &&
      b == lastB_) {
    return;
  }

  lastBri_ = brightness;
  lastR_ = r;
  lastG_ = g;
  lastB_ = b;
  hasSentLed_ = true;

  // APA102 frame: 4x 0x00 start, [0xE0|bri, B, G, R], 4x 0xFF end.
  for (int i = 0; i < 4; ++i) {
    sendApa102Byte(0x00);
  }
  sendApa102Byte(static_cast<uint8_t>(0xE0U | (brightness & 0x1FU)));
  sendApa102Byte(b);
  sendApa102Byte(g);
  sendApa102Byte(r);
  for (int i = 0; i < 4; ++i) {
    sendApa102Byte(0xFF);
  }
}

void StatusIo::updateDebounce(uint32_t nowMs) const {
  const bool rawPressed = (digitalRead(PIN_BUTTON) == LOW);
  if (rawPressed != lastRawPressed_) {
    lastRawPressed_ = rawPressed;
    lastDebounceMs_ = nowMs;
  }
  if (static_cast<int32_t>(nowMs - lastDebounceMs_) >= static_cast<int32_t>(kButtonDebounceMs)) {
    debouncedPressed_ = rawPressed;
  }
}

bool StatusIo::isButtonHeld() const {
  if (!initialized_) {
    return false;
  }
  updateDebounce(static_cast<uint32_t>(millis()));
  return debouncedPressed_;
}

void StatusIo::resetIdleGesture() {
  pressActive_ = false;
  bondResetFired_ = false;
  if (debouncedPressed_) {
    ignoreUntilRelease_ = true;
  }
}

ButtonEvent StatusIo::pollButton(uint32_t nowMs,
                                 bool isExecuting,
                                 uint8_t& outBondResetCountdown) {
  outBondResetCountdown = 0;
  if (!initialized_) {
    return ButtonEvent::None;
  }

  updateDebounce(nowMs);

  // If pollButton was paused (e.g. during awaiting_button) while an idle hold
  // timer was active, drop that stale hold so it cannot trigger BondReset on resume.
  if (hasPolled_ && pressActive_ &&
      static_cast<int32_t>(nowMs - lastPollMs_) > static_cast<int32_t>(kMaxIdlePollGapMs)) {
    pressActive_ = false;
    bondResetFired_ = false;
    if (debouncedPressed_) {
      ignoreUntilRelease_ = true;
    }
  }
  hasPolled_ = true;
  lastPollMs_ = nowMs;

  if (!debouncedPressed_) {
    ignoreUntilRelease_ = false;
  }

  if (isExecuting) {
    // Entering execution while the confirmation button is still physically held
    // must wait for release before a fresh press can abort.
    if (!prevExecuting_) {
      prevExecuting_ = true;
      pressActive_ = false;
      bondResetFired_ = false;
      if (debouncedPressed_) {
        ignoreUntilRelease_ = true;
      }
      return ButtonEvent::None;
    }

    if (debouncedPressed_ && !ignoreUntilRelease_) {
      ignoreUntilRelease_ = true;
      pressActive_ = false;
      return ButtonEvent::ImmediatePress;
    }
    return ButtonEvent::None;
  }

  prevExecuting_ = false;

  if (ignoreUntilRelease_) {
    return ButtonEvent::None;
  }

  if (debouncedPressed_) {
    if (!pressActive_) {
      pressActive_ = true;
      pressStartMs_ = nowMs;
      bondResetFired_ = false;
      return ButtonEvent::None;
    }

    const uint32_t heldMs = static_cast<uint32_t>(nowMs - pressStartMs_);
    if (heldMs >= kBondResetHoldMs && !bondResetFired_) {
      bondResetFired_ = true;
      pressActive_ = false;
      ignoreUntilRelease_ = true;
      return ButtonEvent::BondReset;
    }

    if (heldMs >= kBondCountdownStartMs && heldMs < kBondResetHoldMs) {
      const uint32_t remainingMs = kBondResetHoldMs - heldMs;
      outBondResetCountdown = static_cast<uint8_t>((remainingMs + 999U) / 1000U);
    }
    return ButtonEvent::None;
  }

  // Button released while an idle press was active.
  if (pressActive_) {
    const uint32_t heldMs = static_cast<uint32_t>(nowMs - pressStartMs_);
    pressActive_ = false;
    bondResetFired_ = false;

    if (heldMs < kShortPressMaxMs) {
      return ButtonEvent::ShortPress;
    }
    if (heldMs >= kPairHoldMinMs && heldMs <= kPairHoldMaxMs) {
      return ButtonEvent::OpenPairingWindow;
    }
  }

  return ButtonEvent::None;
}
