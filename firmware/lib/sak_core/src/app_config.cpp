#include "app_config.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>

namespace {

constexpr const char* kDefaultDeviceName = "ScriptKnife";
constexpr const char* kDefaultVolumeLabel = "TDONGLE";

constexpr int64_t kKeyDelayMinMs = 2;
constexpr int64_t kKeyDelayMaxMs = 100;
constexpr uint16_t kKeyDelayDefaultMs = 8;

constexpr int64_t kShellDelayMinMs = 100;
constexpr int64_t kShellDelayMaxMs = 5000;
constexpr uint16_t kShellDelayDefaultMs = 600;

constexpr int64_t kUacDelayMinMs = 500;
constexpr int64_t kUacDelayMaxMs = 10000;
constexpr uint16_t kUacDelayDefaultMs = 1500;

constexpr int64_t kCmdReadyDelayMinMs = 100;
constexpr int64_t kCmdReadyDelayMaxMs = 10000;
constexpr uint16_t kCmdReadyDelayDefaultMs = 800;

constexpr int64_t kLineDelayMinMs = 0;
constexpr int64_t kLineDelayMaxMs = 500;
constexpr uint16_t kLineDelayDefaultMs = 30;

std::string trimNonEmptyOrDefault(const std::string& value, const char* fallback) {
  size_t start = 0;
  while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start])) != 0) {
    ++start;
  }
  size_t end = value.size();
  while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
    --end;
  }
  if (start >= end) {
    return std::string(fallback);
  }
  return value.substr(start, end - start);
}

bool parseClampedUint16(JsonObjectConst obj,
                        const char* key,
                        int64_t minVal,
                        int64_t maxVal,
                        uint16_t& target,
                        std::string& err) {
  const JsonVariantConst field = obj[key];
  if (field.isNull()) {
    return true;
  }
  if (!field.is<int64_t>()) {
    err = std::string("Invalid integer field: ") + key;
    return false;
  }
  const int64_t raw = field.as<int64_t>();
  const int64_t clamped = std::max(minVal, std::min(maxVal, raw));
  target = static_cast<uint16_t>(clamped);
  return true;
}

bool parseNonEmptyStringField(JsonObjectConst obj,
                              const char* key,
                              const char* fallback,
                              std::string& target,
                              std::string& err) {
  const JsonVariantConst field = obj[key];
  if (field.isNull()) {
    return true;
  }
  if (!field.is<const char*>()) {
    err = std::string("Invalid string field: ") + key;
    return false;
  }
  target = trimNonEmptyOrDefault(field.as<std::string>(), fallback);
  return true;
}

}  // namespace

AppConfig defaultAppConfig() {
  AppConfig cfg{};
  cfg.deviceName = kDefaultDeviceName;
  cfg.volumeLabel = kDefaultVolumeLabel;
  cfg.keyDelayMs = kKeyDelayDefaultMs;
  cfg.shellDelayMs = kShellDelayDefaultMs;
  cfg.uacDelayMs = kUacDelayDefaultMs;
  cfg.cmdReadyDelayMs = kCmdReadyDelayDefaultMs;
  cfg.lineDelayMs = kLineDelayDefaultMs;
  cfg.requireConfirmTap = true;
  return cfg;
}

bool parseAppConfigJson(const std::string& json, AppConfig& out, std::string& err) {
  err.clear();
  out = defaultAppConfig();

  JsonDocument doc;
  const DeserializationError parseErr = deserializeJson(doc, json);
  if (parseErr) {
    err = parseErr.c_str();
    return false;
  }
  if (!doc.is<JsonObjectConst>()) {
    err = "Config root must be a JSON object";
    return false;
  }

  const JsonObjectConst obj = doc.as<JsonObjectConst>();
  AppConfig parsed = defaultAppConfig();

  if (!parseNonEmptyStringField(obj, "deviceName", kDefaultDeviceName, parsed.deviceName, err) ||
      !parseNonEmptyStringField(obj, "volumeLabel", kDefaultVolumeLabel, parsed.volumeLabel, err) ||
      !parseClampedUint16(obj, "keyDelayMs", kKeyDelayMinMs, kKeyDelayMaxMs, parsed.keyDelayMs, err) ||
      !parseClampedUint16(obj, "shellDelayMs", kShellDelayMinMs, kShellDelayMaxMs, parsed.shellDelayMs, err) ||
      !parseClampedUint16(obj, "uacDelayMs", kUacDelayMinMs, kUacDelayMaxMs, parsed.uacDelayMs, err) ||
      !parseClampedUint16(obj, "cmdReadyDelayMs", kCmdReadyDelayMinMs, kCmdReadyDelayMaxMs, parsed.cmdReadyDelayMs, err) ||
      !parseClampedUint16(obj, "lineDelayMs", kLineDelayMinMs, kLineDelayMaxMs, parsed.lineDelayMs, err)) {
    return false;
  }

  const JsonVariantConst confirmField = obj["requireConfirmTap"];
  if (!confirmField.isNull()) {
    if (!confirmField.is<bool>()) {
      err = "Invalid boolean field: requireConfirmTap";
      return false;
    }
    parsed.requireConfirmTap = confirmField.as<bool>();
  }

  out = parsed;
  return true;
}

std::string serializeAppConfigJson(const AppConfig& cfg) {
  JsonDocument doc;
  doc["deviceName"] = trimNonEmptyOrDefault(cfg.deviceName, kDefaultDeviceName);
  doc["volumeLabel"] = trimNonEmptyOrDefault(cfg.volumeLabel, kDefaultVolumeLabel);
  doc["keyDelayMs"] = cfg.keyDelayMs;
  doc["shellDelayMs"] = cfg.shellDelayMs;
  doc["uacDelayMs"] = cfg.uacDelayMs;
  doc["cmdReadyDelayMs"] = cfg.cmdReadyDelayMs;
  doc["lineDelayMs"] = cfg.lineDelayMs;
  doc["requireConfirmTap"] = cfg.requireConfirmTap;

  std::string out;
  serializeJson(doc, out);
  return out;
}
