#pragma once

#include <cstdint>
#include <string>

// Pure C++ non-blocking HID execution engine and mockable HidSink.
// Zero Arduino or ESP-IDF headers allowed.

struct HidSink {
  virtual ~HidSink() = default;
  virtual bool isReady() const { return true; }
  virtual void writeChar(char c) = 0;
  virtual void sendEnter() = 0;
  virtual void sendCombo(uint8_t m1, uint8_t m2, uint8_t key) = 0;
  virtual void releaseAll() = 0;
};

class HidExecutor {
 public:
  enum class TickResult {
    Idle,
    Running,
    Completed,
    Aborted,
  };

  explicit HidExecutor(HidSink& sink);

  bool isSinkReady() const { return sink_.isReady(); }
  bool startSingleLine(const std::string& text,
                       bool appendEnter,
                       uint16_t keyDelayMs,
                       uint32_t nowMs);
  void abort();

  bool isActive() const { return active_; }
  uint8_t percent() const { return lastPercent_; }
  TickResult tick(uint32_t nowMs);

 private:
  HidSink& sink_;
  bool active_ = false;
  std::string text_;
  size_t cursor_ = 0;
  bool appendEnter_ = false;
  bool enterPending_ = false;
  uint16_t keyDelayMs_ = 8;
  uint32_t nextActionMs_ = 0;
  size_t totalSteps_ = 0;
  size_t completedSteps_ = 0;
  uint8_t lastPercent_ = 0;
};
