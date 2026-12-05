#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#ifndef DISABLE_ALL_LIBRARY_WARNINGS
#define DISABLE_ALL_LIBRARY_WARNINGS 1
#endif
#include <TFT_eSPI.h>

#include "mode_controller.h"

// ST7735S 160x80 landscape UI with dirty-flag redraw and partial dynamic updates
// to prevent SPI flicker on the LILYGO T-Dongle-S3.
class DisplayUi {
 public:
  void begin();

  void showStatus(DeviceMode mode,
                  bool bleConnected,
                  const std::string& bleName,
                  bool sdHealthy,
                  const std::string& sdStatus,
                  size_t scriptCount,
                  const std::string& lastStatus);

  void showInfo(const std::string& volumeLabel, size_t bondCount);

  // passkeyOrZero == 0 renders the waiting state before a 6-digit passkey
  // (100000..999999) is issued.
  void showPairingWindow(uint8_t secsLeft, uint32_t passkeyOrZero);

  void showConfirmAction(const std::string& actionId,
                         const std::string& preview,
                         bool includesAutoUac,
                         uint8_t secsLeft);

  void showRunning(const std::string& actionId,
                   uint8_t percent,
                   const std::string& stageLabel);

  void showBondResetCountdown(uint8_t secsLeft);

  void cycleIdlePage();
  uint8_t idlePage() const { return idlePage_; }

 private:
  enum class ScreenKind : uint8_t {
    None,
    Status,
    Info,
    PairingWindow,
    ConfirmAction,
    Running,
    BondResetCountdown,
  };

  struct RenderState {
    ScreenKind kind = ScreenKind::None;
    DeviceMode mode = DeviceMode::Run;
    bool bleConnected = false;
    std::string bleName;
    bool sdHealthy = false;
    std::string sdStatus;
    size_t scriptCount = 0;
    std::string lastStatus;
    std::string volumeLabel;
    size_t bondCount = 0;
    uint8_t secsLeft = 0;
    uint32_t passkeyOrZero = 0;
    std::string actionId;
    std::string preview;
    bool includesAutoUac = false;
    uint8_t percent = 0;
    std::string stageLabel;
  };

  void drawHeaderBar(uint16_t bgColor,
                     uint16_t fgColor,
                     const std::string& leftText,
                     const std::string& rightText);
  void drawConfirmFooter(uint8_t secsLeft);
  void drawRunningProgress(uint8_t percent);
  void drawPairingCountdownBadge(uint8_t secsLeft);
  void drawBondResetDigit(uint8_t secsLeft);

  TFT_eSPI tft_;
  bool initialized_ = false;
  uint8_t idlePage_ = 0;
  RenderState last_;
};
