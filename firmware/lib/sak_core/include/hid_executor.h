#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "app_config.h"
#include "command_builder.h"

// Pure C++ non-blocking multi-stage HID execution engine and mockable HidSink.
// Zero Arduino or ESP-IDF headers allowed.

struct HidSink {
  virtual ~HidSink() = default;
  virtual bool isReady() const { return true; }
  virtual void writeChar(char c) = 0;
  virtual void sendEnter() = 0;
  virtual void sendCombo(uint8_t m1, uint8_t m2, uint8_t key, uint8_t m3 = 0) = 0;
  virtual void releaseAll() = 0;
};

class HidExecutor {
 public:
  enum class TickResult {
    Idle,
    Running,
    StageChanged,
    ApprovalKeystrokeSent,
    Completed,
    Aborted,
  };

  explicit HidExecutor(HidSink& sink);

  bool isSinkReady() const { return sink_.isReady(); }
  bool startSingleLine(const std::string& text,
                       bool appendEnter,
                       uint16_t keyDelayMs,
                       uint32_t nowMs);
  bool startBuiltCommand(const BuiltCommand& cmd,
                         const AppConfig& cfg,
                         uint32_t nowMs);
  void abort();

  bool isActive() const { return active_; }
  bool isDeliveringShell() const {
    return active_ && phase_ != Phase::Idle && phase_ != Phase::Typing && phase_ != Phase::Macro;
  }
  bool isTyping() const { return active_ && (phase_ == Phase::Typing || phase_ == Phase::Macro); }
  uint8_t percent() const { return lastPercent_; }
  TickResult tick(uint32_t nowMs);

 private:
  enum class Phase {
    Idle,
    SendRunDialog,
    TypeCmdChar,
    SubmitCmd,
    WaitUacApproval,
    WaitCmdReady,
    SendTerminalShortcut,
    WaitShellReady,
    Typing,
    Macro,
  };

  void resetState();

  HidSink& sink_;
  bool active_ = false;
  Phase phase_ = Phase::Idle;

  std::string text_;
  size_t cursor_ = 0;
  size_t cmdCursor_ = 0;
  std::vector<HidMacroStep> macroSteps_;
  size_t macroIdx_ = 0;
  size_t macroCharIdx_ = 0;

  bool appendEnter_ = false;
  bool enterPending_ = false;
  bool allowMultiline_ = false;
  bool windowsTwoStageCmd_ = false;
  bool requestElevationPrompt_ = false;
  bool autoApproveUac_ = false;

  uint16_t keyDelayMs_ = 8;
  uint16_t shellDelayMs_ = 600;
  uint16_t uacDelayMs_ = 1500;
  uint16_t cmdReadyDelayMs_ = 800;
  uint16_t lineDelayMs_ = 30;

  uint32_t nextActionMs_ = 0;
  size_t totalSteps_ = 0;
  size_t completedSteps_ = 0;
  uint8_t lastPercent_ = 0;
};
