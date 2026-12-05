#include "display_ui.h"

#include <Arduino.h>

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "board_pins.h"

namespace {

constexpr int16_t kScreenWidth = 160;
constexpr int16_t kScreenHeight = 80;
constexpr int16_t kHeaderHeight = 16;
constexpr size_t kMaxColsFont1 = 26;  // 160 / 6 px per GLCD char

struct ModeStyle {
  DeviceMode mode;
  const char* label;
  uint16_t headerBg;
  uint16_t headerFg;
};

constexpr ModeStyle kModeStyles[] = {
    {DeviceMode::Run, "RUN", TFT_DARKGREEN, TFT_WHITE},
    {DeviceMode::Transitioning, "TRANSIT", TFT_OLIVE, TFT_WHITE},
    {DeviceMode::BleEdit, "BLE EDIT", TFT_ORANGE, TFT_BLACK},
    {DeviceMode::UsbWrite, "USB RW", TFT_NAVY, TFT_WHITE},
    {DeviceMode::SdFault, "SD FAULT", TFT_RED, TFT_WHITE},
};

const ModeStyle& lookupModeStyle(DeviceMode mode) {
  for (const ModeStyle& entry : kModeStyles) {
    if (entry.mode == mode) {
      return entry;
    }
  }
  return kModeStyles[4];
}

std::string toLowerAscii(const std::string& s) {
  std::string out = s;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool containsIgnoreCase(const std::string& haystack, const char* needle) {
  const std::string lowerHay = toLowerAscii(haystack);
  return lowerHay.find(needle) != std::string::npos;
}

std::string truncateCols(const std::string& text, size_t maxCols) {
  if (text.size() <= maxCols) {
    return text;
  }
  if (maxCols <= 3) {
    return text.substr(0, maxCols);
  }
  return text.substr(0, maxCols - 3) + "...";
}

enum class StageKind : uint8_t {
  Active,
  Completed,
  Aborted,
  Error,
};

StageKind classifyStage(const std::string& stageLabel) {
  if (containsIgnoreCase(stageLabel, "abort") ||
      containsIgnoreCase(stageLabel, "timed out") ||
      containsIgnoreCase(stageLabel, "timeout") ||
      containsIgnoreCase(stageLabel, "cancel") ||
      containsIgnoreCase(stageLabel, "disconnect")) {
    return StageKind::Aborted;
  }
  if (containsIgnoreCase(stageLabel, "error") || containsIgnoreCase(stageLabel, "fail")) {
    return StageKind::Error;
  }
  if (containsIgnoreCase(stageLabel, "hid reports sent") ||
      containsIgnoreCase(stageLabel, "hid_reports_sent") ||
      containsIgnoreCase(stageLabel, "complete")) {
    return StageKind::Completed;
  }
  return StageKind::Active;
}

uint16_t statusHighlightColor(const std::string& lastStatus) {
  if (containsIgnoreCase(lastStatus, "safely eject") ||
      containsIgnoreCase(lastStatus, "eject on pc")) {
    return TFT_YELLOW;
  }
  if (containsIgnoreCase(lastStatus, "ready to reclaim")) {
    return TFT_GREEN;
  }
  const StageKind kind = classifyStage(lastStatus);
  switch (kind) {
    case StageKind::Completed:
      return TFT_GREEN;
    case StageKind::Aborted:
    case StageKind::Error:
      return TFT_RED;
    case StageKind::Active:
      return TFT_LIGHTGREY;
  }
  return TFT_LIGHTGREY;
}

}  // namespace

void DisplayUi::begin() {
  pinMode(PIN_TFT_BL, OUTPUT);
  digitalWrite(PIN_TFT_BL, HIGH);  // Keep active-LOW backlight off while clearing GRAM

  tft_.init();
  tft_.setRotation(1);  // 160x80 landscape
  tft_.setTextWrap(false, false);
  tft_.fillScreen(TFT_BLACK);

  // Explicit active-LOW backlight ON (board_pins.h: PIN_TFT_BL = 38, LOW = ON).
  digitalWrite(PIN_TFT_BL, LOW);

  initialized_ = true;
  last_ = RenderState{};
}

void DisplayUi::cycleIdlePage() {
  idlePage_ = static_cast<uint8_t>((idlePage_ + 1U) & 1U);
}

void DisplayUi::drawHeaderBar(uint16_t bgColor,
                              uint16_t fgColor,
                              const std::string& leftText,
                              const std::string& rightText) {
  tft_.fillRect(0, 0, kScreenWidth, kHeaderHeight, bgColor);
  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextColor(fgColor, bgColor);

  tft_.setTextDatum(ML_DATUM);
  tft_.drawString(leftText.c_str(), 4, kHeaderHeight / 2);

  if (!rightText.empty()) {
    tft_.setTextDatum(MR_DATUM);
    tft_.drawString(rightText.c_str(), kScreenWidth - 4, kHeaderHeight / 2);
  }
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::showStatus(DeviceMode mode,
                           bool bleConnected,
                           const std::string& bleName,
                           bool sdHealthy,
                           const std::string& sdStatus,
                           size_t scriptCount,
                           const std::string& lastStatus) {
  if (!initialized_) {
    return;
  }

  if (last_.kind == ScreenKind::Status &&
      last_.mode == mode &&
      last_.bleConnected == bleConnected &&
      last_.bleName == bleName &&
      last_.sdHealthy == sdHealthy &&
      last_.sdStatus == sdStatus &&
      last_.scriptCount == scriptCount &&
      last_.lastStatus == lastStatus) {
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::Status;
  last_.mode = mode;
  last_.bleConnected = bleConnected;
  last_.bleName = bleName;
  last_.sdHealthy = sdHealthy;
  last_.sdStatus = sdStatus;
  last_.scriptCount = scriptCount;
  last_.lastStatus = lastStatus;

  const ModeStyle& style = lookupModeStyle(mode);
  const std::string bleBadge = bleConnected ? "BLE:CONN" : "BLE:ADV";

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(style.headerBg, style.headerFg, style.label, bleBadge);

  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextDatum(TL_DATUM);

  // Line 1: BLE advertised / configured device name
  tft_.setTextColor(TFT_CYAN, TFT_BLACK);
  tft_.drawString(truncateCols(bleName, kMaxColsFont1).c_str(), 4, 20);

  // Line 2: SD card health + script count (explicit NO SD CARD / SD UNREADABLE)
  if (sdHealthy) {
    char sdLine[32]{};
    std::snprintf(sdLine, sizeof(sdLine), "SD:OK  Scripts:%u",
                  static_cast<unsigned>(scriptCount));
    tft_.setTextColor(TFT_GREEN, TFT_BLACK);
    tft_.drawString(sdLine, 4, 33);
  } else {
    const std::string faultLabel = sdStatus.empty() ? "NO SD CARD" : sdStatus;
    tft_.setTextColor(TFT_RED, TFT_BLACK);
    tft_.drawString(truncateCols("SD:" + faultLabel, kMaxColsFont1).c_str(), 4, 33);
  }

  // Line 3: Last action / status message (supports clean 2-line wrap up to 52 chars)
  const std::string statusLine = lastStatus.empty() ? "Ready" : lastStatus;
  tft_.setTextColor(statusHighlightColor(statusLine), TFT_BLACK);
  if (statusLine.size() <= kMaxColsFont1) {
    tft_.drawString(statusLine.c_str(), 4, 48);
  } else {
    size_t splitPos = statusLine.rfind(' ', kMaxColsFont1);
    if (splitPos == std::string::npos || splitPos == 0U) {
      splitPos = kMaxColsFont1;
    }
    const std::string line1 = statusLine.substr(0, splitPos);
    size_t line2Start = splitPos;
    while (line2Start < statusLine.size() && statusLine[line2Start] == ' ') {
      ++line2Start;
    }
    const std::string line2 =
        truncateCols(statusLine.substr(line2Start), kMaxColsFont1);
    tft_.drawString(line1.c_str(), 4, 45);
    if (!line2.empty()) {
      tft_.drawString(line2.c_str(), 4, 54);
    }
  }

  // Bottom hint bar
  tft_.drawFastHLine(0, 64, kScreenWidth, TFT_DARKGREY);
  tft_.setTextColor(TFT_SILVER, TFT_BLACK);
  tft_.drawString("BTN:Page  2.5s:Pair", 4, 68);
}

void DisplayUi::showInfo(const std::string& volumeLabel, size_t bondCount) {
  if (!initialized_) {
    return;
  }

  if (last_.kind == ScreenKind::Info &&
      last_.volumeLabel == volumeLabel &&
      last_.bondCount == bondCount) {
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::Info;
  last_.volumeLabel = volumeLabel;
  last_.bondCount = bondCount;

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(TFT_NAVY, TFT_WHITE, "DEVICE INFO", "2/2");

  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextDatum(TL_DATUM);

  tft_.setTextColor(TFT_WHITE, TFT_BLACK);
  tft_.drawString(truncateCols("Vol: " + volumeLabel, kMaxColsFont1).c_str(), 4, 20);

  char bondBuf[32]{};
  std::snprintf(bondBuf, sizeof(bondBuf), "Bonds: %u", static_cast<unsigned>(bondCount));
  tft_.setTextColor(TFT_CYAN, TFT_BLACK);
  tft_.drawString(bondBuf, 4, 31);

  tft_.drawFastHLine(0, 43, kScreenWidth, TFT_DARKGREY);
  tft_.setTextColor(TFT_SILVER, TFT_BLACK);
  tft_.drawString("<1s: Cycle Page", 4, 47);
  tft_.drawString("2.5-4.5s: Pair (60s)", 4, 57);
  tft_.drawString(">=8s: Clear All Bonds", 4, 67);
}

void DisplayUi::drawPairingCountdownBadge(uint8_t secsLeft) {
  char secBuf[12]{};
  std::snprintf(secBuf, sizeof(secBuf), "%us", static_cast<unsigned>(secsLeft));
  tft_.fillRect(122, 0, 38, kHeaderHeight, TFT_PURPLE);
  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextColor(TFT_WHITE, TFT_PURPLE);
  tft_.setTextDatum(MR_DATUM);
  tft_.drawString(secBuf, kScreenWidth - 4, kHeaderHeight / 2);
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::showPairingWindow(uint8_t secsLeft, uint32_t passkeyOrZero) {
  if (!initialized_) {
    return;
  }

  if (last_.kind == ScreenKind::PairingWindow &&
      last_.passkeyOrZero == passkeyOrZero) {
    if (last_.secsLeft == secsLeft) {
      return;
    }
    last_.secsLeft = secsLeft;
    drawPairingCountdownBadge(secsLeft);
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::PairingWindow;
  last_.secsLeft = secsLeft;
  last_.passkeyOrZero = passkeyOrZero;

  char secBuf[12]{};
  std::snprintf(secBuf, sizeof(secBuf), "%us", static_cast<unsigned>(secsLeft));

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(TFT_PURPLE, TFT_WHITE, "PAIR WINDOW 60s", secBuf);

  if (passkeyOrZero != 0) {
    char pinBuf[16]{};
    std::snprintf(pinBuf, sizeof(pinBuf), "%06lu",
                  static_cast<unsigned long>(passkeyOrZero % 1000000UL));
    tft_.setTextFont(4);
    tft_.setTextSize(1);
    tft_.setTextColor(TFT_YELLOW, TFT_BLACK);
    tft_.setTextDatum(MC_DATUM);
    tft_.drawString(pinBuf, kScreenWidth / 2, 41);

    tft_.setTextFont(1);
    tft_.setTextColor(TFT_SILVER, TFT_BLACK);
    tft_.setTextDatum(BC_DATUM);
    tft_.drawString("Enter PIN on phone", kScreenWidth / 2, 76);
  } else {
    tft_.setTextFont(2);
    tft_.setTextSize(1);
    tft_.setTextColor(TFT_CYAN, TFT_BLACK);
    tft_.setTextDatum(MC_DATUM);
    tft_.drawString("Waiting to pair...", kScreenWidth / 2, 38);

    tft_.setTextFont(1);
    tft_.setTextColor(TFT_SILVER, TFT_BLACK);
    tft_.setTextDatum(BC_DATUM);
    tft_.drawString("Connect from PWA", kScreenWidth / 2, 74);
  }
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::drawConfirmFooter(uint8_t secsLeft) {
  char btnBuf[28]{};
  std::snprintf(btnBuf, sizeof(btnBuf), "BTN=CONFIRM (%us)",
                static_cast<unsigned>(secsLeft));
  tft_.fillRect(0, 64, kScreenWidth, 16, TFT_DARKGREEN);
  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextColor(TFT_WHITE, TFT_DARKGREEN);
  tft_.setTextDatum(MC_DATUM);
  tft_.drawString(btnBuf, kScreenWidth / 2, 72);
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::showConfirmAction(const std::string& actionId,
                                  const std::string& preview,
                                  bool includesAutoUac,
                                  uint8_t secsLeft) {
  if (!initialized_) {
    return;
  }

  if (last_.kind == ScreenKind::ConfirmAction &&
      last_.actionId == actionId &&
      last_.preview == preview &&
      last_.includesAutoUac == includesAutoUac) {
    if (last_.secsLeft == secsLeft) {
      return;
    }
    last_.secsLeft = secsLeft;
    drawConfirmFooter(secsLeft);
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::ConfirmAction;
  last_.actionId = actionId;
  last_.preview = preview;
  last_.includesAutoUac = includesAutoUac;
  last_.secsLeft = secsLeft;

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(TFT_YELLOW, TFT_BLACK,
                truncateCols("RUN:" + actionId, kMaxColsFont1), "");

  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextDatum(TL_DATUM);
  tft_.setTextColor(TFT_WHITE, TFT_BLACK);

  // Wrap preview cleanly across 2 lines (or 3 lines when no UAC warning is shown).
  const std::string line1 = preview.substr(0, kMaxColsFont1);
  tft_.drawString(line1.c_str(), 4, 20);
  if (preview.size() > kMaxColsFont1) {
    if (!includesAutoUac && preview.size() > (kMaxColsFont1 * 2U)) {
      const std::string line2 = preview.substr(kMaxColsFont1, kMaxColsFont1);
      const std::string line3 =
          truncateCols(preview.substr(kMaxColsFont1 * 2U), kMaxColsFont1);
      tft_.drawString(line2.c_str(), 4, 30);
      tft_.drawString(line3.c_str(), 4, 40);
    } else {
      const std::string line2 = truncateCols(preview.substr(kMaxColsFont1), kMaxColsFont1);
      tft_.drawString(line2.c_str(), 4, 30);
    }
  }

  if (includesAutoUac) {
    // Wrap exact disclosure cleanly inside 160 px width.
    tft_.setTextColor(TFT_ORANGE, TFT_BLACK);
    tft_.drawString("Includes automatic UAC", 4, 43);
    tft_.drawString("approval", 4, 53);
  }

  drawConfirmFooter(secsLeft);
}

void DisplayUi::drawRunningProgress(uint8_t percent) {
  constexpr int16_t kBarX = 4;
  constexpr int16_t kBarY = 47;
  constexpr int16_t kBarW = 114;
  constexpr int16_t kBarH = 11;

  const uint8_t clamped = std::min<uint8_t>(percent, 100);
  tft_.drawRect(kBarX, kBarY, kBarW, kBarH, TFT_DARKGREY);
  const int16_t innerMaxW = kBarW - 2;
  const int16_t fillW = static_cast<int16_t>((static_cast<uint16_t>(innerMaxW) * clamped) / 100U);
  if (fillW > 0) {
    tft_.fillRect(kBarX + 1, kBarY + 1, fillW, kBarH - 2, TFT_CYAN);
  }
  if (fillW < innerMaxW) {
    tft_.fillRect(kBarX + 1 + fillW, kBarY + 1, innerMaxW - fillW, kBarH - 2, TFT_BLACK);
  }

  char pctBuf[8]{};
  std::snprintf(pctBuf, sizeof(pctBuf), "%3u%%", static_cast<unsigned>(clamped));
  tft_.fillRect(122, kBarY, 36, kBarH, TFT_BLACK);
  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextColor(TFT_WHITE, TFT_BLACK);
  tft_.setTextDatum(ML_DATUM);
  tft_.drawString(pctBuf, 124, kBarY + kBarH / 2);
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::showRunning(const std::string& actionId,
                            uint8_t percent,
                            const std::string& stageLabel) {
  if (!initialized_) {
    return;
  }

  const uint8_t clamped = std::min<uint8_t>(percent, 100);
  if (last_.kind == ScreenKind::Running &&
      last_.actionId == actionId &&
      last_.stageLabel == stageLabel) {
    if (last_.percent == clamped) {
      return;
    }
    last_.percent = clamped;
    drawRunningProgress(clamped);
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::Running;
  last_.actionId = actionId;
  last_.percent = clamped;
  last_.stageLabel = stageLabel;

  const StageKind stageKind = classifyStage(stageLabel);
  uint16_t headerBg = TFT_BLUE;
  uint16_t headerFg = TFT_WHITE;
  const char* headerText = "RUNNING";
  uint16_t stageColor = TFT_CYAN;

  if (stageKind == StageKind::Completed) {
    headerBg = TFT_DARKGREEN;
    headerText = "DONE";
    stageColor = TFT_GREEN;
  } else if (stageKind == StageKind::Aborted) {
    headerBg = TFT_RED;
    headerText = "ABORTED";
    stageColor = TFT_RED;
  } else if (stageKind == StageKind::Error) {
    headerBg = TFT_RED;
    headerText = "ERROR";
    stageColor = TFT_RED;
  }

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(headerBg, headerFg, headerText, "");

  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextDatum(TL_DATUM);
  tft_.setTextColor(TFT_WHITE, TFT_BLACK);
  tft_.drawString(truncateCols(actionId, kMaxColsFont1).c_str(), 4, 20);

  tft_.setTextColor(stageColor, TFT_BLACK);
  tft_.drawString(truncateCols(stageLabel, kMaxColsFont1).c_str(), 4, 33);

  drawRunningProgress(clamped);

  if (stageKind == StageKind::Active) {
    tft_.fillRect(0, 64, kScreenWidth, 16, TFT_RED);
    tft_.setTextColor(TFT_WHITE, TFT_RED);
    tft_.setTextDatum(MC_DATUM);
    tft_.drawString("BTN=ABORT", kScreenWidth / 2, 72);
  } else {
    tft_.drawFastHLine(0, 64, kScreenWidth, TFT_DARKGREY);
    tft_.setTextColor(TFT_SILVER, TFT_BLACK);
    tft_.setTextDatum(MC_DATUM);
    tft_.drawString("All keys released", kScreenWidth / 2, 72);
  }
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::drawBondResetDigit(uint8_t secsLeft) {
  char buf[8]{};
  std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(secsLeft));
  tft_.fillRect(50, 33, 60, 28, TFT_BLACK);
  tft_.setTextFont(4);
  tft_.setTextSize(1);
  tft_.setTextColor(TFT_YELLOW, TFT_BLACK);
  tft_.setTextDatum(MC_DATUM);
  tft_.drawString(buf, kScreenWidth / 2, 47);
  tft_.setTextDatum(TL_DATUM);
}

void DisplayUi::showBondResetCountdown(uint8_t secsLeft) {
  if (!initialized_) {
    return;
  }

  if (last_.kind == ScreenKind::BondResetCountdown) {
    if (last_.secsLeft == secsLeft) {
      return;
    }
    last_.secsLeft = secsLeft;
    drawBondResetDigit(secsLeft);
    return;
  }

  last_ = RenderState{};
  last_.kind = ScreenKind::BondResetCountdown;
  last_.secsLeft = secsLeft;

  tft_.fillScreen(TFT_BLACK);
  drawHeaderBar(TFT_RED, TFT_WHITE, "CLEAR ALL BONDS?", "");

  tft_.setTextFont(1);
  tft_.setTextSize(1);
  tft_.setTextColor(TFT_WHITE, TFT_BLACK);
  tft_.setTextDatum(TC_DATUM);
  tft_.drawString("Keep holding to reset", kScreenWidth / 2, 20);

  drawBondResetDigit(secsLeft);

  tft_.setTextFont(1);
  tft_.setTextColor(TFT_SILVER, TFT_BLACK);
  tft_.setTextDatum(BC_DATUM);
  tft_.drawString("Release to cancel", kScreenWidth / 2, 76);
  tft_.setTextDatum(TL_DATUM);
}
