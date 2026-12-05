#include "hid_executor.h"

#include <cstddef>

namespace {

bool hasDisallowedSingleLineChar(const std::string& text) {
  for (char ch : text) {
    if (ch == '\r' || ch == '\n' || ch == '\0') {
      return true;
    }
  }
  return false;
}

}  // namespace

HidExecutor::HidExecutor(HidSink& sink) : sink_(sink) {}

bool HidExecutor::startSingleLine(const std::string& text,
                                  bool appendEnter,
                                  uint16_t keyDelayMs,
                                  uint32_t nowMs) {
  if (active_) {
    return false;
  }
  if ((text.empty() && !appendEnter) || hasDisallowedSingleLineChar(text)) {
    sink_.releaseAll();
    return false;
  }

  active_ = true;
  text_ = text;
  cursor_ = 0;
  appendEnter_ = appendEnter;
  enterPending_ = appendEnter;
  keyDelayMs_ = keyDelayMs;
  nextActionMs_ = nowMs;
  totalSteps_ = text_.size() + (appendEnter_ ? 1 : 0);
  completedSteps_ = 0;
  lastPercent_ = 0;
  return true;
}

void HidExecutor::abort() {
  active_ = false;
  text_.clear();
  cursor_ = 0;
  appendEnter_ = false;
  enterPending_ = false;
  sink_.releaseAll();
}

HidExecutor::TickResult HidExecutor::tick(uint32_t nowMs) {
  if (!active_) {
    return TickResult::Idle;
  }

  if (static_cast<int32_t>(nowMs - nextActionMs_) < 0) {
    return TickResult::Running;
  }

  if (cursor_ < text_.size()) {
    sink_.writeChar(text_[cursor_]);
    ++cursor_;
    ++completedSteps_;
  } else if (enterPending_) {
    sink_.sendEnter();
    enterPending_ = false;
    ++completedSteps_;
  }

  lastPercent_ = (totalSteps_ == 0)
                     ? 100
                     : static_cast<uint8_t>((completedSteps_ * 100U) / totalSteps_);

  if (cursor_ >= text_.size() && !enterPending_) {
    active_ = false;
    text_.clear();
    cursor_ = 0;
    appendEnter_ = false;
    lastPercent_ = 100;
    sink_.releaseAll();
    return TickResult::Completed;
  }

  nextActionMs_ = nowMs + static_cast<uint32_t>(keyDelayMs_);
  return TickResult::Running;
}
