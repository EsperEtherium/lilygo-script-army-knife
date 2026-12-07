#include <Arduino.h>
#include <ArduinoJson.h>
#include <USB.h>
#include <USBHIDKeyboard.h>
#include <esp_mac.h>
#include <esp_system.h>

#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

#include "action_dispatcher.h"
#include "app_config.h"
#include "ble_framing.h"
#include "ble_service.h"
#include "board_pins.h"
#include "command_builder.h"
#include "display_ui.h"
#include "file_codec.h"
#include "hid_executor.h"
#include "mode_controller.h"
#include "sak_constants.h"
#include "script_catalog.h"
#include "status_io.h"
#include "storage_manager.h"

#if !defined(ARDUINO_USB_MODE) || (ARDUINO_USB_MODE != 0)
#error "LILYGO T-Dongle-S3 TinyUSB HID/MSC requires ARDUINO_USB_MODE=0"
#endif

#if !defined(ARDUINO_USB_CDC_ON_BOOT) || (ARDUINO_USB_CDC_ON_BOOT != 0)
#error "LILYGO T-Dongle-S3 TinyUSB requires ARDUINO_USB_CDC_ON_BOOT=0"
#endif

#ifndef ENABLE_USB_WRITE
#define ENABLE_USB_WRITE 0
#endif

namespace {

constexpr uint32_t kTerminalOverlayDurationMs = 2500;
constexpr uint32_t kPairingWindowDurationMs = 60000;
constexpr size_t kMaxBleDeviceNameLen = 29;

static_assert(SAK_KEY_LEFT_CTRL == KEY_LEFT_CTRL, "SAK_KEY_LEFT_CTRL mismatch");
static_assert(SAK_KEY_LEFT_SHIFT == KEY_LEFT_SHIFT, "SAK_KEY_LEFT_SHIFT mismatch");
static_assert(SAK_KEY_LEFT_ALT == KEY_LEFT_ALT, "SAK_KEY_LEFT_ALT mismatch");
static_assert(SAK_KEY_LEFT_GUI == KEY_LEFT_GUI, "SAK_KEY_LEFT_GUI mismatch");
static_assert(SAK_KEY_RETURN == KEY_RETURN, "SAK_KEY_RETURN mismatch");
static_assert(SAK_KEY_ESC == KEY_ESC, "SAK_KEY_ESC mismatch");
static_assert(SAK_KEY_BACKSPACE == KEY_BACKSPACE, "SAK_KEY_BACKSPACE mismatch");
static_assert(SAK_KEY_TAB == KEY_TAB, "SAK_KEY_TAB mismatch");
static_assert(SAK_KEY_CAPS_LOCK == KEY_CAPS_LOCK, "SAK_KEY_CAPS_LOCK mismatch");
static_assert(SAK_KEY_F1 == KEY_F1, "SAK_KEY_F1 mismatch");
static_assert(SAK_KEY_F12 == KEY_F12, "SAK_KEY_F12 mismatch");
static_assert(SAK_KEY_INSERT == KEY_INSERT, "SAK_KEY_INSERT mismatch");
static_assert(SAK_KEY_HOME == KEY_HOME, "SAK_KEY_HOME mismatch");
static_assert(SAK_KEY_PAGE_UP == KEY_PAGE_UP, "SAK_KEY_PAGE_UP mismatch");
static_assert(SAK_KEY_DELETE == KEY_DELETE, "SAK_KEY_DELETE mismatch");
static_assert(SAK_KEY_END == KEY_END, "SAK_KEY_END mismatch");
static_assert(SAK_KEY_PAGE_DOWN == KEY_PAGE_DOWN, "SAK_KEY_PAGE_DOWN mismatch");
static_assert(SAK_KEY_RIGHT_ARROW == KEY_RIGHT_ARROW, "SAK_KEY_RIGHT_ARROW mismatch");
static_assert(SAK_KEY_LEFT_ARROW == KEY_LEFT_ARROW, "SAK_KEY_LEFT_ARROW mismatch");
static_assert(SAK_KEY_DOWN_ARROW == KEY_DOWN_ARROW, "SAK_KEY_DOWN_ARROW mismatch");
static_assert(SAK_KEY_UP_ARROW == KEY_UP_ARROW, "SAK_KEY_UP_ARROW mismatch");

class UsbHidKeyboardSink : public HidSink {
 public:
  void begin() { keyboard_.begin(); }

  bool isReady() const override {
    return static_cast<bool>(USB) && tud_hid_n_ready(0);
  }

  void writeChar(char c) override {
    const unsigned char uch = static_cast<unsigned char>(c);
    if (uch < 0x20U || uch > 0x7EU) {
      return;
    }
    keyboard_.write(static_cast<uint8_t>(uch));
  }

  void sendEnter() override { keyboard_.write(KEY_RETURN); }

  void sendCombo(uint8_t m1, uint8_t m2, uint8_t key, uint8_t m3 = 0) override {
    if (m1 != 0U) {
      keyboard_.press(m1);
    }
    if (m2 != 0U) {
      keyboard_.press(m2);
    }
    if (m3 != 0U) {
      keyboard_.press(m3);
    }
    if (key != 0U) {
      keyboard_.press(key);
    }
    delay(15);
    keyboard_.releaseAll();
  }

  void releaseAll() override { keyboard_.releaseAll(); }

 private:
  USBHIDKeyboard keyboard_;
};

StatusIo gStatusIo;
DisplayUi gDisplayUi;
ModeController gModeController;
StorageManager gStorageManager;
UsbHidKeyboardSink gUsbHidSink;
HidExecutor gHidExecutor(gUsbHidSink);
std::unique_ptr<ActionDispatcher> gDispatcher;
BleService gBleService;

std::string gBleDeviceName = "MultiTool";
std::string gLastStatusText = "Ready";
uint32_t gAwaitingButtonStartedMs = 0;
bool gReportedSafeEject = false;

bool gHasTerminalOverlay = false;
uint32_t gTerminalOverlayUntilMs = 0;
ActionEvent gTerminalEvent{};

std::string resolveBleDeviceName(const AppConfig& cfg) {
  uint8_t mac[6]{};
  char macSuffix[8]{};
  if (esp_read_mac(mac, ESP_MAC_BT) == ESP_OK) {
    std::snprintf(macSuffix, sizeof(macSuffix), "%02X%02X", mac[4], mac[5]);
  } else {
    std::snprintf(macSuffix, sizeof(macSuffix), "0000");
  }

  std::string resolved;
  if (cfg.deviceName.empty() ||
      cfg.deviceName == "MultiTool" ||
      cfg.deviceName == "ScriptKnife") {
    resolved = std::string("MultiTool-") + macSuffix;
  } else {
    resolved = cfg.deviceName;
  }

  if (resolved.size() > kMaxBleDeviceNameLen) {
    resolved.resize(kMaxBleDeviceNameLen);
  }
  return resolved;
}

std::string makeErrorResponseJson(uint32_t id,
                                  const char* code,
                                  const std::string& message) {
  JsonDocument doc;
  doc["id"] = id;
  doc["ok"] = false;
  JsonObject errObj = doc["error"].to<JsonObject>();
  errObj["code"] = code;
  errObj["message"] = message;
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string serializeActionProgressJson(const ActionEvent& evt) {
  JsonDocument doc;
  doc["event"] = "action_progress";
  doc["runId"] = evt.runId;
  doc["actionId"] = evt.actionId;
  doc["stage"] = actionStageToString(evt.stage);
  doc["percent"] = evt.percent;
  doc["includesAutoUac"] = evt.includesAutoUac;
  doc["detail"] = evt.detail;
  std::string out;
  serializeJson(doc, out);
  return out;
}

void populateMscTelemetryFields(JsonObject obj) {
  obj["usbWriteEnabled"] = (ENABLE_USB_WRITE != 0);
  obj["hostSafeEjected"] = gModeController.hostSafeEjected();
  const MscStartStopSnapshot snap = gStorageManager.startStopSnapshot();
  JsonObject ss = obj["mscStartStop"].to<JsonObject>();
  ss["count"] = snap.count;
  ss["powerCondition"] = snap.lastPowerCondition;
  ss["start"] = snap.lastStart;
  ss["loadEject"] = snap.lastLoadEject;
}

std::string serializeModeChangedJson() {
  JsonDocument doc;
  doc["event"] = "mode_changed";
  doc["mode"] = deviceModeToString(gModeController.currentState());
  doc["sdHealthy"] = gStorageManager.sdHealthy();
  doc["sdStatus"] = gStorageManager.sdStatusText();
  populateMscTelemetryFields(doc.as<JsonObject>());
  std::string out;
  serializeJson(doc, out);
  return out;
}

JsonObjectConst extractCommandParams(JsonObjectConst reqObj) {
  const JsonVariantConst paramsVar = reqObj["params"];
  if (paramsVar.is<JsonObjectConst>()) {
    return paramsVar.as<JsonObjectConst>();
  }
  return reqObj;
}

std::string handleGetStatus(uint32_t cmdId) {
  const DeviceMode mode = gModeController.currentState();
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["mode"] = deviceModeToString(mode);
  data["sdHealthy"] = gStorageManager.sdHealthy();
  data["sdStatus"] = gStorageManager.sdStatusText();
  data["bleName"] = gBleDeviceName;
  data["chunkMaxBytes"] = gBleService.activeChunkMaxBytes();
  data["maxWireBytes"] = MAX_WIRE_MESSAGE_BYTES_M2;
  data["maxFileBytes"] = MAX_EDITABLE_FILE_BYTES;
  data["negotiatedMtu"] = gBleService.negotiatedMtu();
  data["maxSupportedChunkBytes"] = gBleService.maxSupportedChunkBytes();
  data["editable"] = (mode == DeviceMode::BleEdit);
  data["requireConfirmTap"] = gStorageManager.config().requireConfirmTap;
  data["scriptCount"] = gStorageManager.catalog().size();
  populateMscTelemetryFields(data);

  if (gDispatcher && gDispatcher->hasActiveRun()) {
    const ActionEvent st = gDispatcher->currentStatus();
    JsonObject active = data["activeRun"].to<JsonObject>();
    active["runId"] = st.runId;
    active["actionId"] = st.actionId;
    active["stage"] = actionStageToString(st.stage);
    active["percent"] = st.percent;
    active["includesAutoUac"] = st.includesAutoUac;
    active["detail"] = st.detail;
  } else {
    data["activeRun"] = nullptr;
  }

  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleListScripts(uint32_t cmdId, JsonObjectConst reqObj) {
  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const std::vector<ScriptEntry>& all = gStorageManager.catalog();
  const size_t total = all.size();

  size_t offset = 0;
  if (!paramsObj["offset"].isNull() && paramsObj["offset"].is<uint32_t>()) {
    offset = static_cast<size_t>(paramsObj["offset"].as<uint32_t>());
  }
  if (offset > total) {
    offset = total;
  }

  size_t limit = 30U;
  if (!paramsObj["limit"].isNull() && paramsObj["limit"].is<uint32_t>()) {
    const size_t reqLimit = static_cast<size_t>(paramsObj["limit"].as<uint32_t>());
    if (reqLimit >= 1U && reqLimit <= 60U) {
      limit = reqLimit;
    }
  }

  size_t count = std::min(limit, total - offset);
  std::string out;

  // Shrink page dynamically if entries have large sidecars so we never exceed
  // MAX_WIRE_MESSAGE_BYTES_M2 even on deep/large catalogs.
  while (true) {
    std::vector<ScriptEntry> page;
    page.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      page.push_back(all[offset + i]);
    }
    const std::string catalogJson = serializeCatalogJson(page);
    JsonDocument doc;
    doc["id"] = cmdId;
    doc["ok"] = true;
    JsonObject data = doc["data"].to<JsonObject>();
    data["scripts"] = serialized(catalogJson);
    data["total"] = total;
    data["offset"] = offset;
    data["hasMore"] = (offset + count) < total;

    out.clear();
    serializeJson(doc, out);
    if (out.size() <= MAX_WIRE_MESSAGE_BYTES_M2) {
      return out;
    }
    if (count <= 1U) {
      return makeErrorResponseJson(
          cmdId, "RESPONSE_TOO_LARGE", "Single script entry exceeds wire limit");
    }
    count /= 2U;
  }
}

std::string handleGetConfig(uint32_t cmdId) {
  const std::string cfgJson = serializeAppConfigJson(gStorageManager.config());
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  doc["data"] = serialized(cfgJson);

  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleSetMode(uint32_t cmdId, JsonObjectConst reqObj) {
  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst modeVar = paramsObj["mode"];
  if (!modeVar.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'mode'");
  }

  const std::string requestedMode = modeVar.as<std::string>();
  if (requestedMode == "USB_WRITE") {
#if !ENABLE_USB_WRITE
    return makeErrorResponseJson(
        cmdId, "MODE_UNSUPPORTED", "USB_WRITE is disabled in this firmware build");
#endif
  } else if (requestedMode != "RUN" && requestedMode != "BLE_EDIT") {
    return makeErrorResponseJson(
        cmdId, "INVALID_PARAMS", "Unsupported mode; expected 'RUN', 'BLE_EDIT', or 'USB_WRITE'");
  }

  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(
        cmdId, "BUSY_TRANSITION", "Mode transition already in progress");
  }

  const bool isRunActive = (gDispatcher && gDispatcher->hasActiveRun());
  if (isRunActive) {
    return makeErrorResponseJson(
        cmdId, "BUSY", "Cannot change mode while an action is active");
  }

  DeviceMode target = DeviceMode::Run;
  if (requestedMode == "BLE_EDIT") {
    target = DeviceMode::BleEdit;
  } else if (requestedMode == "USB_WRITE") {
    target = DeviceMode::UsbWrite;
  }

  if (curState == target) {
    JsonDocument doc;
    doc["id"] = cmdId;
    doc["ok"] = true;
    JsonObject data = doc["data"].to<JsonObject>();
    data["mode"] = deviceModeToString(curState);
    data["sdHealthy"] = gStorageManager.sdHealthy();
    data["sdStatus"] = gStorageManager.sdStatusText();
    populateMscTelemetryFields(data);
    std::string out;
    serializeJson(doc, out);
    return out;
  }

  if ((curState == DeviceMode::SdFault || !gStorageManager.sdHealthy()) &&
      target != DeviceMode::Run) {
    return makeErrorResponseJson(
        cmdId, "SD_UNAVAILABLE", "microSD unavailable (" + gStorageManager.sdStatusText() + ")");
  }

  if ((curState == DeviceMode::BleEdit && target == DeviceMode::UsbWrite) ||
      (curState == DeviceMode::UsbWrite && target == DeviceMode::BleEdit)) {
    return makeErrorResponseJson(
        cmdId, "WRONG_MODE", "Return to RUN mode before switching between BLE_EDIT and USB_WRITE");
  }

  std::string err;
  bool ok = false;
  if (curState == DeviceMode::SdFault && target == DeviceMode::Run) {
    ok = gStorageManager.recoverSdFaultToRun(gModeController, isRunActive, err);
  } else if (target == DeviceMode::BleEdit) {
    ok = gStorageManager.enterBleEdit(gModeController, isRunActive, err);
  } else if (target == DeviceMode::UsbWrite) {
    ok = gStorageManager.enterUsbWrite(gModeController, isRunActive, err);
  } else if (curState == DeviceMode::UsbWrite) {
    ok = gStorageManager.exitUsbWriteToRun(gModeController, isRunActive, err);
    if (!ok && gModeController.currentState() == DeviceMode::UsbWrite &&
        !gModeController.hostSafeEjected()) {
      gLastStatusText = "Safely eject drive on PC first";
      return makeErrorResponseJson(
          cmdId, "SAFE_EJECT_REQUIRED", "Safely eject drive on PC first");
    }
  } else {
    ok = gStorageManager.exitBleEditToRun(gModeController, isRunActive, err);
  }

  if (!ok) {
    if (gModeController.currentState() == DeviceMode::SdFault) {
      gLastStatusText = gStorageManager.sdStatusText();
      gBleService.queueEventJson(serializeModeChangedJson());
      return makeErrorResponseJson(
          cmdId, "SD_UNAVAILABLE", err.empty() ? "microSD transition failed" : err);
    }
    return makeErrorResponseJson(
        cmdId, "MODE_CHANGE_FAILED", err.empty() ? "Mode transition failed" : err);
  }

  gReportedSafeEject = false;
  if (target == DeviceMode::Run && gDispatcher) {
    gDispatcher->updateConfig(gStorageManager.config());
  }
  if (target == DeviceMode::BleEdit) {
    gLastStatusText = "BLE edit mode";
  } else if (target == DeviceMode::UsbWrite) {
    gLastStatusText = "USB RW - Eject on PC first";
  } else {
    gLastStatusText = "Ready";
  }
  gBleService.queueEventJson(serializeModeChangedJson());

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["mode"] = deviceModeToString(gModeController.currentState());
  data["sdHealthy"] = gStorageManager.sdHealthy();
  data["sdStatus"] = gStorageManager.sdStatusText();
  populateMscTelemetryFields(data);
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleReadFile(uint32_t cmdId, JsonObjectConst reqObj) {
  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState == DeviceMode::SdFault || !gStorageManager.sdHealthy()) {
    return makeErrorResponseJson(
        cmdId, "SD_UNAVAILABLE", "microSD unavailable (" + gStorageManager.sdStatusText() + ")");
  }
  if (curState != DeviceMode::Run && curState != DeviceMode::BleEdit) {
    return makeErrorResponseJson(cmdId, "WRONG_MODE", "read_file requires RUN or BLE_EDIT mode");
  }

  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst pathVar = paramsObj["path"];
  if (!pathVar.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'path'");
  }
  const std::string path = pathVar.as<std::string>();

  std::string raw;
  std::string errCode;
  std::string errMsg;
  if (!gStorageManager.readEditableFile(path, raw, errCode, errMsg)) {
    return makeErrorResponseJson(cmdId, errCode.c_str(), errMsg);
  }

  const size_t rawSize = raw.size();
  std::string encoded = base64Encode(raw);
  raw.clear();
  raw.shrink_to_fit();

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["path"] = path;
  data["sizeBytes"] = rawSize;
  // Pass const char* so ArduinoJson references encoded without duplicating the buffer.
  data["contentBase64"] = encoded.c_str();

  std::string out;
  out.reserve(encoded.size() + path.size() + 128U);
  serializeJson(doc, out);
  encoded.clear();
  encoded.shrink_to_fit();
  if (out.size() > MAX_WIRE_MESSAGE_BYTES_M2) {
    return makeErrorResponseJson(
        cmdId, "RESPONSE_TOO_LARGE", "Encoded file exceeds wire message limit");
  }
  return out;
}

std::string handleWriteFile(uint32_t cmdId, JsonObjectConst reqObj) {
  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState != DeviceMode::BleEdit) {
    return makeErrorResponseJson(cmdId, "WRONG_MODE", "write_file requires BLE_EDIT mode");
  }
  if (!gStorageManager.sdHealthy()) {
    return makeErrorResponseJson(cmdId, "SD_UNAVAILABLE", "microSD unavailable");
  }

  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst pathVar = paramsObj["path"];
  const JsonVariantConst b64Var = paramsObj["contentBase64"];
  if (!pathVar.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'path'");
  }
  if (!b64Var.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'contentBase64'");
  }

  const std::string path = pathVar.as<std::string>();
  const char* b64Ptr = b64Var.as<const char*>();
  const std::string_view b64View(b64Ptr != nullptr ? b64Ptr : "");

  std::string raw;
  std::string errCode;
  std::string errMsg;
  if (!base64DecodeBounded(b64View, MAX_EDITABLE_FILE_BYTES, raw, errCode, errMsg)) {
    return makeErrorResponseJson(cmdId, errCode.c_str(), errMsg);
  }

  if (!gStorageManager.writeFileAtomic(path, raw, errCode, errMsg)) {
    return makeErrorResponseJson(cmdId, errCode.c_str(), errMsg);
  }

  if (path == "/config.json" && gDispatcher) {
    gDispatcher->updateConfig(gStorageManager.config());
  }
  gLastStatusText = "Saved " + path;

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["path"] = path;
  data["sizeBytes"] = raw.size();
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleDeleteFile(uint32_t cmdId, JsonObjectConst reqObj) {
  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState != DeviceMode::BleEdit) {
    return makeErrorResponseJson(cmdId, "WRONG_MODE", "delete_file requires BLE_EDIT mode");
  }
  if (!gStorageManager.sdHealthy()) {
    return makeErrorResponseJson(cmdId, "SD_UNAVAILABLE", "microSD unavailable");
  }

  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst pathVar = paramsObj["path"];
  if (!pathVar.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'path'");
  }
  const std::string path = pathVar.as<std::string>();

  std::string errCode;
  std::string errMsg;
  if (!gStorageManager.deleteFileSafe(path, errCode, errMsg)) {
    return makeErrorResponseJson(cmdId, errCode.c_str(), errMsg);
  }

  gLastStatusText = "Deleted " + path;

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["path"] = path;
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleSetConfig(uint32_t cmdId, JsonObjectConst reqObj) {
  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState != DeviceMode::BleEdit) {
    return makeErrorResponseJson(cmdId, "WRONG_MODE", "set_config requires BLE_EDIT mode");
  }
  if (!gStorageManager.sdHealthy()) {
    return makeErrorResponseJson(cmdId, "SD_UNAVAILABLE", "microSD unavailable");
  }

  JsonVariantConst cfgVar;
  const JsonVariantConst paramsVar = reqObj["params"];
  if (paramsVar.is<JsonObjectConst>()) {
    const JsonObjectConst paramsObj = paramsVar.as<JsonObjectConst>();
    if (!paramsObj["config"].isNull()) {
      if (!paramsObj["config"].is<JsonObjectConst>()) {
        return makeErrorResponseJson(
            cmdId, "INVALID_PARAMS", "Field 'config' must be a JSON object");
      }
      cfgVar = paramsObj["config"];
    } else {
      cfgVar = paramsVar;
    }
  } else if (!reqObj["config"].isNull()) {
    if (!reqObj["config"].is<JsonObjectConst>()) {
      return makeErrorResponseJson(
          cmdId, "INVALID_PARAMS", "Field 'config' must be a JSON object");
    }
    cfgVar = reqObj["config"];
  } else {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing JSON object 'config'");
  }

  std::string cfgInputJson;
  serializeJson(cfgVar, cfgInputJson);

  AppConfig parsedCfg{};
  std::string parseErr;
  if (!parseAppConfigJson(cfgInputJson, parsedCfg, parseErr)) {
    return makeErrorResponseJson(
        cmdId, "INVALID_CONFIG", parseErr.empty() ? "Invalid configuration" : parseErr);
  }

  std::string errCode;
  std::string errMsg;
  if (!gStorageManager.saveConfigAtomic(parsedCfg, errCode, errMsg)) {
    return makeErrorResponseJson(cmdId, errCode.c_str(), errMsg);
  }

  if (gDispatcher) {
    gDispatcher->updateConfig(gStorageManager.config());
  }
  gLastStatusText = "Config saved";

  const std::string savedCfgJson = serializeAppConfigJson(gStorageManager.config());
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["config"] = serialized(savedCfgJson);
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleSetChunkSize(uint32_t cmdId, JsonObjectConst reqObj) {
  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst chunkVar = paramsObj["chunkMaxBytes"];
  if (!chunkVar.is<int64_t>()) {
    return makeErrorResponseJson(
        cmdId, "INVALID_PARAMS", "Missing integer 'chunkMaxBytes'");
  }
  const int64_t requestedRaw = chunkVar.as<int64_t>();
  if (requestedRaw < static_cast<int64_t>(BLE_BASELINE_CHUNK_BYTES) ||
      requestedRaw > static_cast<int64_t>(BLE_MAX_NEGOTIATED_CHUNK_BYTES)) {
    return makeErrorResponseJson(
        cmdId,
        "INVALID_PARAMS",
        "Field 'chunkMaxBytes' out of supported range [" +
            std::to_string(BLE_BASELINE_CHUNK_BYTES) + ", " +
            std::to_string(BLE_MAX_NEGOTIATED_CHUNK_BYTES) + "]");
  }

  size_t appliedBytes = BLE_BASELINE_CHUNK_BYTES;
  std::string err;
  if (!gBleService.setActiveChunkMaxBytes(
          static_cast<size_t>(requestedRaw), appliedBytes, err)) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", err);
  }

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["chunkMaxBytes"] = appliedBytes;
  data["negotiatedMtu"] = gBleService.negotiatedMtu();
  data["maxSupportedChunkBytes"] = gBleService.maxSupportedChunkBytes();
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleSetConfirmTap(uint32_t cmdId, JsonObjectConst reqObj) {
  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (gDispatcher && gDispatcher->hasActiveRun()) {
    return makeErrorResponseJson(
        cmdId, "BUSY", "Cannot change confirmation requirement while an action is active");
  }

  const JsonObjectConst paramsObj = extractCommandParams(reqObj);
  const JsonVariantConst valVar = paramsObj["requireConfirmTap"];
  if (!valVar.is<bool>()) {
    return makeErrorResponseJson(
        cmdId, "INVALID_PARAMS", "Missing boolean 'requireConfirmTap'");
  }
  const bool enabled = valVar.as<bool>();

  gStorageManager.setRequireConfirmTapRuntime(enabled);
  if (gDispatcher) {
    gDispatcher->updateConfig(gStorageManager.config());
  }

  bool persisted = false;
  if (curState == DeviceMode::BleEdit && gStorageManager.sdHealthy()) {
    std::string errCode;
    std::string errMsg;
    persisted = gStorageManager.saveConfigAtomic(gStorageManager.config(), errCode, errMsg);
  }

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["requireConfirmTap"] = gStorageManager.config().requireConfirmTap;
  data["persisted"] = persisted;
  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleSubmitAction(uint32_t cmdId,
                               uint32_t sessionId,
                               JsonObjectConst reqObj,
                               uint32_t nowMs) {
  if (!gDispatcher) {
    return makeErrorResponseJson(cmdId, "INTERNAL_ERROR", "Dispatcher not initialized");
  }

  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState != DeviceMode::Run && curState != DeviceMode::SdFault) {
    return makeErrorResponseJson(
        cmdId, "WRONG_MODE", "HID actions are blocked outside RUN/SD_FAULT mode");
  }

  const JsonVariantConst paramsVar = reqObj["params"];
  if (!paramsVar.is<JsonObjectConst>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Field 'params' must be a JSON object");
  }
  const JsonObjectConst paramsObj = paramsVar.as<JsonObjectConst>();

  const JsonVariantConst actionIdVar = paramsObj["actionId"];
  if (!actionIdVar.is<const char*>()) {
    return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'actionId'");
  }
  const std::string actionId = actionIdVar.as<std::string>();
  if (actionId == "send_uac_yes") {
    return makeErrorResponseJson(
        cmdId, "ACTION_DISABLED", "Standalone UAC approval is not supported");
  }

  bool appendEnter = false;
  if (!paramsObj["appendEnter"].isNull()) {
    if (!paramsObj["appendEnter"].is<bool>()) {
      return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Field 'appendEnter' must be boolean");
    }
    appendEnter = paramsObj["appendEnter"].as<bool>();
  }

  bool allowMultiline = false;
  if (!paramsObj["allowMultiline"].isNull()) {
    if (!paramsObj["allowMultiline"].is<bool>()) {
      return makeErrorResponseJson(
          cmdId, "INVALID_PARAMS", "Field 'allowMultiline' must be boolean");
    }
    allowMultiline = paramsObj["allowMultiline"].as<bool>();
  }

  ActionRequest actionReq{};
  actionReq.actionId = actionId;
  actionReq.sessionId = sessionId;
  actionReq.origin = TransportOrigin::BleSingleSession;
  actionReq.appendEnter = appendEnter;
  actionReq.allowMultiline = allowMultiline;

  const JsonVariantConst innerParamsVar = paramsObj["params"];
  if (!innerParamsVar.isNull()) {
    if (!innerParamsVar.is<JsonObjectConst>()) {
      return makeErrorResponseJson(
          cmdId, "INVALID_PARAMS", "Field 'params.params' must be a JSON object");
    }
    for (JsonPairConst kv : innerParamsVar.as<JsonObjectConst>()) {
      if (!kv.value().is<const char*>()) {
        return makeErrorResponseJson(
            cmdId, "INVALID_PARAMS", "Action parameter values must be strings");
      }
      actionReq.params.emplace_back(kv.key().c_str(), kv.value().as<std::string>());
    }
  }

  if (actionId != "type_test_label" &&
      actionId != "quick_type" &&
      actionId != "send_key_combo" &&
      actionId != "run_catalog_script") {
    return makeErrorResponseJson(
        cmdId, "UNSUPPORTED_ACTION", "Action not allowlisted: " + actionId);
  }

  if (gDispatcher->hasActiveRun()) {
    return makeErrorResponseJson(cmdId, "BUSY", "Another action is already in progress");
  }

  std::string runId;
  std::string err;
  bool submitted = false;

  if (actionId == "run_catalog_script") {
    if (curState != DeviceMode::Run || !gStorageManager.sdHealthy()) {
      return makeErrorResponseJson(
          cmdId, "SD_UNAVAILABLE", "microSD unavailable (" + gStorageManager.sdStatusText() + ")");
    }

    std::string filename;
    const JsonVariantConst filenameVar = paramsObj["filename"];
    if (!filenameVar.isNull()) {
      if (!filenameVar.is<const char*>()) {
        return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Field 'filename' must be a string");
      }
      filename = filenameVar.as<std::string>();
    } else {
      for (auto it = actionReq.params.begin(); it != actionReq.params.end(); ++it) {
        if (it->first == "filename") {
          filename = it->second;
          actionReq.params.erase(it);
          break;
        }
      }
    }

    if (filename.empty()) {
      return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Missing string 'filename'");
    }

    const ScriptEntry* matchedEntry = nullptr;
    for (const ScriptEntry& entry : gStorageManager.catalog()) {
      if (entry.filename == filename) {
        matchedEntry = &entry;
        break;
      }
    }
    if (matchedEntry == nullptr) {
      return makeErrorResponseJson(
          cmdId, "FILE_NOT_FOUND", "Script not found in catalog: " + filename);
    }

    std::string scriptContent;
    if (matchedEntry->mode == ExecMode::HidRaw ||
        matchedEntry->mode == ExecMode::HidB64 ||
        matchedEntry->mode == ExecMode::HidMacro) {
      std::string readErrCode;
      std::string readErrMsg;
      if (!gStorageManager.readEditableFile(
              "/scripts/" + matchedEntry->filename, scriptContent, readErrCode, readErrMsg)) {
        return makeErrorResponseJson(cmdId, readErrCode.c_str(), readErrMsg);
      }
    }

    submitted = gDispatcher->submitCatalogScript(
        *matchedEntry, scriptContent, actionReq, nowMs, gStatusIo.isButtonHeld(), runId, err);
  } else {
    if (actionId == "quick_type" && actionReq.params.empty() && paramsObj["text"].is<const char*>()) {
      actionReq.params.emplace_back("text", paramsObj["text"].as<std::string>());
    } else if (actionId == "send_key_combo" &&
               actionReq.params.empty() &&
               paramsObj["combo"].is<const char*>()) {
      actionReq.params.emplace_back("combo", paramsObj["combo"].as<std::string>());
    }
    submitted = gDispatcher->submitAction(
        actionReq, nowMs, gStatusIo.isButtonHeld(), runId, err);
  }

  if (!submitted) {
    const char* errCode =
        (err == "USB HID not ready") ? "HID_NOT_READY" : "INVALID_PARAMS";
    return makeErrorResponseJson(cmdId, errCode, err);
  }

  const ActionEvent cur = gDispatcher->currentStatus();
  gStatusIo.resetIdleGesture();
  if (cur.stage == ActionStage::AwaitingButton) {
    gAwaitingButtonStartedMs = nowMs;
  }
  gHasTerminalOverlay = false;

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["runId"] = runId;
  data["actionId"] = actionId;
  data["stage"] = actionStageToString(cur.stage);
  data["includesAutoUac"] = cur.includesAutoUac;

  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleAbortRun(uint32_t cmdId, JsonObjectConst reqObj) {
  if (!gDispatcher) {
    return makeErrorResponseJson(cmdId, "INTERNAL_ERROR", "Dispatcher not initialized");
  }

  const DeviceMode curState = gModeController.currentState();
  if (curState == DeviceMode::Transitioning) {
    return makeErrorResponseJson(cmdId, "BUSY_TRANSITION", "Mode transition in progress");
  }
  if (curState != DeviceMode::Run && curState != DeviceMode::SdFault) {
    return makeErrorResponseJson(
        cmdId, "WRONG_MODE", "HID actions are blocked outside RUN/SD_FAULT mode");
  }

  std::string targetRunId;
  const JsonVariantConst paramsVar = reqObj["params"];
  if (!paramsVar.isNull()) {
    if (!paramsVar.is<JsonObjectConst>()) {
      return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Field 'params' must be a JSON object");
    }
    const JsonVariantConst runIdVar = paramsVar.as<JsonObjectConst>()["runId"];
    if (!runIdVar.isNull()) {
      if (!runIdVar.is<const char*>()) {
        return makeErrorResponseJson(cmdId, "INVALID_PARAMS", "Field 'runId' must be a string");
      }
      targetRunId = runIdVar.as<std::string>();
    }
  }

  const bool aborted = gDispatcher->abortRun(targetRunId, "Aborted by remote STOP");
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["aborted"] = aborted;

  std::string out;
  serializeJson(doc, out);
  return out;
}

void handleBleCommand(uint32_t sessionId, const std::string& rawJson) {
  const uint32_t nowMs = static_cast<uint32_t>(millis());

  JsonDocument reqDoc;
  const DeserializationError parseErr = deserializeJson(reqDoc, rawJson);
  if (parseErr || !reqDoc.is<JsonObjectConst>()) {
    gBleService.queueResponseJson(
        makeErrorResponseJson(0, "BAD_REQUEST", "Malformed JSON command"));
    return;
  }

  const JsonObjectConst reqObj = reqDoc.as<JsonObjectConst>();
  const JsonVariantConst idVar = reqObj["id"];
  if (!idVar.is<uint32_t>()) {
    gBleService.queueResponseJson(
        makeErrorResponseJson(0, "BAD_REQUEST", "Missing unsigned integer 'id'"));
    return;
  }
  const uint32_t cmdId = idVar.as<uint32_t>();

  const JsonVariantConst cmdVar = reqObj["cmd"];
  if (!cmdVar.is<const char*>()) {
    gBleService.queueResponseJson(
        makeErrorResponseJson(cmdId, "BAD_REQUEST", "Missing string 'cmd'"));
    return;
  }
  const std::string cmd = cmdVar.as<std::string>();

  if (cmd == "get_status") {
    gBleService.queueResponseJson(handleGetStatus(cmdId));
  } else if (cmd == "list_scripts") {
    gBleService.queueResponseJson(handleListScripts(cmdId, reqObj));
  } else if (cmd == "submit_action") {
    gBleService.queueResponseJson(handleSubmitAction(cmdId, sessionId, reqObj, nowMs));
  } else if (cmd == "abort_run") {
    gBleService.queueResponseJson(handleAbortRun(cmdId, reqObj));
  } else if (cmd == "get_config") {
    gBleService.queueResponseJson(handleGetConfig(cmdId));
  } else if (cmd == "set_mode") {
    gBleService.queueResponseJson(handleSetMode(cmdId, reqObj));
  } else if (cmd == "read_file") {
    gBleService.queueResponseJson(handleReadFile(cmdId, reqObj));
  } else if (cmd == "write_file") {
    gBleService.queueResponseJson(handleWriteFile(cmdId, reqObj));
  } else if (cmd == "delete_file") {
    gBleService.queueResponseJson(handleDeleteFile(cmdId, reqObj));
  } else if (cmd == "set_config") {
    gBleService.queueResponseJson(handleSetConfig(cmdId, reqObj));
  } else if (cmd == "set_chunk_size") {
    gBleService.queueResponseJson(handleSetChunkSize(cmdId, reqObj));
  } else if (cmd == "set_confirm_tap") {
    gBleService.queueResponseJson(handleSetConfirmTap(cmdId, reqObj));
  } else {
    gBleService.queueResponseJson(makeErrorResponseJson(
        cmdId, "UNKNOWN_COMMAND", "Unsupported command: " + cmd));
  }
}

uint8_t computeConfirmSecondsLeft(uint32_t nowMs) {
  const int32_t signedDelta = static_cast<int32_t>(nowMs - gAwaitingButtonStartedMs);
  const uint32_t elapsed = (signedDelta < 0) ? 0U : static_cast<uint32_t>(signedDelta);
  if (elapsed >= ActionDispatcher::kConfirmTimeoutMs) {
    return 0;
  }
  const uint32_t remaining = ActionDispatcher::kConfirmTimeoutMs - elapsed;
  return static_cast<uint8_t>((remaining + 999U) / 1000U);
}

void updateLedAndDisplay(uint32_t nowMs, uint8_t bondResetCountdown) {
  const ActionEvent curStatus = gDispatcher ? gDispatcher->currentStatus() : ActionEvent{};
  const bool hasActive = gDispatcher && gDispatcher->hasActiveRun();

  uint8_t pairSecsLeft = 0;
  const bool pairingOpen = gBleService.isPairingWindowOpen(nowMs, pairSecsLeft);
  const DeviceMode mode = gModeController.currentState();
  const bool bleConnected = gBleService.isConnectedAndAuthenticated();

  // LED state selection
  if (hasActive && curStatus.stage == ActionStage::AwaitingButton) {
    gStatusIo.setLedState(LedState::AwaitingConfirm);
  } else if (hasActive) {
    gStatusIo.setLedState(LedState::Typing);
  } else if (pairingOpen) {
    gStatusIo.setLedState(LedState::PairingWindow);
  } else if (mode == DeviceMode::SdFault ||
             (gHasTerminalOverlay &&
              (gTerminalEvent.stage == ActionStage::Aborted ||
               gTerminalEvent.stage == ActionStage::Error))) {
    gStatusIo.setLedState(LedState::Fault);
  } else if (mode == DeviceMode::BleEdit || mode == DeviceMode::UsbWrite) {
    gStatusIo.setLedState(LedState::EditMode);
  } else if (bleConnected) {
    gStatusIo.setLedState(LedState::Ready);
  } else {
    gStatusIo.setLedState(LedState::Advertising);
  }
  gStatusIo.tickLed(nowMs);

  // LCD screen selection (DisplayUi caches RenderState to prevent SPI flicker)
  if (bondResetCountdown > 0U) {
    gDisplayUi.showBondResetCountdown(bondResetCountdown);
    return;
  }

  if (hasActive && curStatus.stage == ActionStage::AwaitingButton) {
    gDisplayUi.showConfirmAction(curStatus.actionId,
                                 gDispatcher->pendingPreview(),
                                 curStatus.includesAutoUac,
                                 computeConfirmSecondsLeft(nowMs));
    return;
  }

  if (hasActive) {
    gDisplayUi.showRunning(curStatus.actionId, curStatus.percent, curStatus.detail);
    return;
  }

  if (pairingOpen) {
    gDisplayUi.showPairingWindow(pairSecsLeft, gBleService.currentPasskey());
    return;
  }

  if (gHasTerminalOverlay) {
    gDisplayUi.showRunning(
        gTerminalEvent.actionId, gTerminalEvent.percent, gTerminalEvent.detail);
    return;
  }

  if (gDisplayUi.idlePage() == 1U) {
    gDisplayUi.showInfo(gStorageManager.config().volumeLabel, gBleService.bondCount());
  } else {
    gDisplayUi.showStatus(mode,
                          bleConnected,
                          gBleDeviceName,
                          gStorageManager.sdHealthy(),
                          gStorageManager.sdStatusText(),
                          gStorageManager.catalog().size(),
                          gLastStatusText);
  }
}

}  // namespace

void setup() {
  gStatusIo.begin();
  gDisplayUi.begin();

  const bool sdHealthy = gStorageManager.begin(gModeController);

  gUsbHidSink.begin();
  // Use a dedicated PID distinct from Espressif's 0x1001 ROM JTAG/CDC composite
  // device so Windows cleanly enumerates both USBMSC (RO) and USBHIDKeyboard.
  USB.VID(0x303A);
  USB.PID(0x8153);
  USB.firmwareVersion(0x0100);
  USB.manufacturerName("LILYGO");
  USB.productName("MultiTool");
  USB.begin();

  uint32_t bootNonce = esp_random();
  if (bootNonce == 0U) {
    bootNonce = 1U;
  }
  gDispatcher = std::make_unique<ActionDispatcher>(
      gHidExecutor, gStorageManager.config(), bootNonce);
  gLastStatusText = sdHealthy ? "Ready" : "Ready (no SD)";
  gBleDeviceName = resolveBleDeviceName(gStorageManager.config());

  BleService::Callbacks cbs{};
  cbs.onCommand = [](uint32_t sessionId, const std::string& json) {
    handleBleCommand(sessionId, json);
  };
  cbs.onSessionDisconnected = [](uint32_t disconnectedSessionId) {
    if (gDispatcher) {
      gDispatcher->onSessionDisconnected(disconnectedSessionId);
    }
    if (gModeController.onBleDisconnectedDuringEdit()) {
      std::string err;
      (void)gStorageManager.exitBleEditToRun(gModeController, false, err);
      if (gDispatcher) {
        gDispatcher->updateConfig(gStorageManager.config());
      }
      gLastStatusText = gStorageManager.sdHealthy()
                            ? "Edit ended (BLE lost)"
                            : "SD remount failed";
    }
  };
  cbs.onPasskeyGenerated = [](uint32_t /*passkey*/) {
    gHasTerminalOverlay = false;
  };
  gBleService.begin(gBleDeviceName, std::move(cbs));

  updateLedAndDisplay(static_cast<uint32_t>(millis()), 0U);
}

void loop() {
  const uint32_t bleTickMs = static_cast<uint32_t>(millis());

  // 1. Drain pending disconnects FIRST, then dispatch active-session commands,
  //    check RX timeout, expire pairing window, and pace at most 1 TX chunk.
  gBleService.tick(bleTickMs);
  gBleService.drainPendingDisconnects();

  // Re-sample millis() after tick() so any ActionDispatcher::submitAction()
  // executed during command dispatch never holds an awaitingStartedMs_ ahead
  // of loop()'s nowMs.
  uint32_t nowMs = static_cast<uint32_t>(millis());
  if (static_cast<int32_t>(bleTickMs - nowMs) > 0) {
    nowMs = bleTickMs;
  }
  if (gDispatcher &&
      gDispatcher->currentStatus().stage == ActionStage::AwaitingButton &&
      static_cast<int32_t>(nowMs - gAwaitingButtonStartedMs) < 0) {
    nowMs = gAwaitingButtonStartedMs;
  }

  uint8_t bondResetCountdown = 0;

  if (gDispatcher) {
    // 2. Physical GPIO0 confirmation, execution abort, or idle gesture polling.
    const bool wasActiveBeforeButton = gDispatcher->hasActiveRun();
    if (gDispatcher->currentStatus().stage == ActionStage::AwaitingButton) {
      (void)gDispatcher->updateConfirmButton(gStatusIo.isButtonHeld(), nowMs);
      if (gDispatcher->currentStatus().stage != ActionStage::AwaitingButton) {
        gStatusIo.resetIdleGesture();
      }
    }

    if (gDispatcher->hasActiveRun() &&
        gDispatcher->currentStatus().stage != ActionStage::AwaitingButton) {
      const ButtonEvent btn = gStatusIo.pollButton(nowMs, true, bondResetCountdown);
      if (btn == ButtonEvent::ImmediatePress) {
        gDispatcher->abortRun("", "Aborted by physical button");
      }
    } else if (!wasActiveBeforeButton && !gDispatcher->hasActiveRun()) {
      const ButtonEvent btn = gStatusIo.pollButton(nowMs, false, bondResetCountdown);
      if (btn == ButtonEvent::ShortPress) {
        if (gHasTerminalOverlay) {
          gHasTerminalOverlay = false;
        } else {
          gDisplayUi.cycleIdlePage();
        }
      } else if (btn == ButtonEvent::OpenPairingWindow) {
        gHasTerminalOverlay = false;
        gBleService.openPairingWindow(nowMs, kPairingWindowDurationMs);
      } else if (btn == ButtonEvent::BondReset) {
        gHasTerminalOverlay = false;
        gBleService.clearAllBonds();
        gLastStatusText = "Bonds cleared";
      }
    }

    gBleService.drainPendingDisconnects();

    // 3. Advance HID executor / confirmation timeout and stream action_progress.
    ActionEvent evt{};
    if (gDispatcher->tick(nowMs, evt)) {
      if (evt.stage != ActionStage::Idle) {
        gLastStatusText = evt.detail;
        gBleService.queueEventJson(serializeActionProgressJson(evt));
      }
      if (evt.stage == ActionStage::HidReportsSent ||
          evt.stage == ActionStage::Aborted ||
          evt.stage == ActionStage::Error) {
        gStatusIo.resetIdleGesture();
        gHasTerminalOverlay = true;
        gTerminalOverlayUntilMs = nowMs + kTerminalOverlayDurationMs;
        gTerminalEvent = evt;
      }
    }
  }

  if (gHasTerminalOverlay &&
      static_cast<int32_t>(nowMs - gTerminalOverlayUntilMs) >= 0) {
    gHasTerminalOverlay = false;
  }

  // Surface host safe-eject handoff live on LCD and BLE while in USB_WRITE.
  const DeviceMode postTickMode = gModeController.currentState();
  const bool safeEjectedNow = gModeController.hostSafeEjected();
  if (postTickMode == DeviceMode::UsbWrite && safeEjectedNow) {
    if (!gReportedSafeEject) {
      gReportedSafeEject = true;
      gLastStatusText = "Ejected - Ready to reclaim";
      gBleService.queueEventJson(serializeModeChangedJson());
    }
  } else {
    gReportedSafeEject = false;
  }

  // 4. Update APA102 LED and ST7735S LCD.
  updateLedAndDisplay(nowMs, bondResetCountdown);

  delay(1);
}
