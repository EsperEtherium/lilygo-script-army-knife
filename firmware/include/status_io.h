#pragma once

#include <cstdint>

enum class LedState {
  Advertising,
  PairingWindow,
  Ready,
  AwaitingConfirm,
  Typing,
  EditMode,
  Fault,
};

enum class ButtonEvent {
  None,
  ImmediatePress,
  ShortPress,
  OpenPairingWindow,
  BondReset,
};

// Controls the bit-banged APA102 RGB LED (GPIO40/39) and debounced GPIO0 button.
class StatusIo {
 public:
  void begin();
  void setLedState(LedState state);
  void tickLed(uint32_t nowMs);

  // Debounced current pressed state (true when GPIO0 is held LOW).
  bool isButtonHeld() const;

  // Polls GPIO0 for physical abort during execution (ImmediatePress within <15 ms)
  // or idle gestures (<1.0 s ShortPress, 2.5-4.5 s OpenPairingWindow, >=8.0 s BondReset
  // with 3..1 countdown during 5..8 s).
  ButtonEvent pollButton(uint32_t nowMs,
                         bool isExecuting,
                         uint8_t& outBondResetCountdown);

  // Clears any in-progress idle hold gesture until the button is released.
  void resetIdleGesture();

 private:
  void updateDebounce(uint32_t nowMs) const;
  void writeApa102(uint8_t brightness, uint8_t r, uint8_t g, uint8_t b);
  void sendApa102Byte(uint8_t value);

  bool initialized_ = false;
  LedState ledState_ = LedState::Advertising;
  uint32_t ledStateStartMs_ = 0;
  uint32_t lastLedTickMs_ = 0;
  bool needLedStartSync_ = true;
  bool ledDirty_ = true;
  bool hasSentLed_ = false;
  uint8_t lastBri_ = 0;
  uint8_t lastR_ = 0;
  uint8_t lastG_ = 0;
  uint8_t lastB_ = 0;

  mutable bool lastRawPressed_ = false;
  mutable bool debouncedPressed_ = false;
  mutable uint32_t lastDebounceMs_ = 0;

  bool prevExecuting_ = false;
  bool hasPolled_ = false;
  uint32_t lastPollMs_ = 0;
  bool pressActive_ = false;
  uint32_t pressStartMs_ = 0;
  bool ignoreUntilRelease_ = false;
  bool bondResetFired_ = false;
};
