#pragma once

#include <cstdint>
#include <string>

// Pure C++ configuration model and JSON parser/serializer.
// Zero Arduino or ESP-IDF headers allowed.

struct AppConfig {
  std::string deviceName;
  std::string volumeLabel;
  uint16_t keyDelayMs;
  uint16_t shellDelayMs;
  uint16_t uacDelayMs;  // Unused in M1; used by opt-in M3 auto-UAC only.
  uint16_t cmdReadyDelayMs;
  uint16_t lineDelayMs;
  bool requireConfirmTap;
};

AppConfig defaultAppConfig();
bool parseAppConfigJson(const std::string& json, AppConfig& out, std::string& err);
std::string serializeAppConfigJson(const AppConfig& cfg);
