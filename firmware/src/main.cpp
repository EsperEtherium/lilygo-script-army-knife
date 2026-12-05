#include <Arduino.h>
#include <ArduinoJson.h>
#include <USB.h>
#include <USBHIDKeyboard.h>
#include <esp_mac.h>
#include <esp_system.h>

#include <cstdio>
#include <memory>
#include <string>

#include "action_dispatcher.h"
#include "app_config.h"
#include "ble_framing.h"
#include "ble_service.h"
#include "board_pins.h"
#include "display_ui.h"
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

namespace {

constexpr uint32_t kTerminalOverlayDurationMs = 2500;
constexpr uint32_t kPairingWindowDurationMs = 60000;
constexpr size_t kMaxBleDeviceNameLen = 29;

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

  void sendCombo(uint8_t m1, uint8_t m2, uint8_t key) override {
    if (m1 != 0U) {
      keyboard_.press(m1);
    }
    if (m2 != 0U) {
      keyboard_.press(m2);
    }
    if (key != 0U) {
      keyboard_.press(key);
    }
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

std::string gBleDeviceName = "ScriptKnife";
std::string gLastStatusText = "Ready";
uint32_t gAwaitingButtonStartedMs = 0;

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
  if (cfg.deviceName.empty() || cfg.deviceName == "ScriptKnife") {
    resolved = std::string("ScriptKnife-") + macSuffix;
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

std::string handleGetStatus(uint32_t cmdId) {
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["mode"] = deviceModeToString(gModeController.currentState());
  data["sdHealthy"] = gStorageManager.sdHealthy();
  data["sdStatus"] = gStorageManager.sdStatusText();
  data["bleName"] = gBleDeviceName;
  data["chunkMaxBytes"] = BLE_BASELINE_CHUNK_BYTES;
  data["maxWireBytes"] = MAX_WIRE_MESSAGE_BYTES_M1;
  data["scriptCount"] = gStorageManager.catalog().size();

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

std::string handleListScripts(uint32_t cmdId) {
  const std::string catalogJson = serializeCatalogJson(gStorageManager.catalog());
  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["scripts"] = serialized(catalogJson);

  std::string out;
  serializeJson(doc, out);
  if (out.size() > MAX_WIRE_MESSAGE_BYTES_M1) {
    return makeErrorResponseJson(
        cmdId, "RESPONSE_TOO_LARGE", "Script catalog exceeds Milestone 1 4096-byte wire limit");
  }
  return out;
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

std::string handleSubmitAction(uint32_t cmdId,
                               uint32_t sessionId,
                               JsonObjectConst reqObj,
                               uint32_t nowMs) {
  if (!gDispatcher) {
    return makeErrorResponseJson(cmdId, "INTERNAL_ERROR", "Dispatcher not initialized");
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

  const bool wasBusy = gDispatcher->hasActiveRun();
  std::string runId;
  std::string err;
  if (!gDispatcher->submitAction(actionReq, nowMs, gStatusIo.isButtonHeld(), runId, err)) {
    const char* errCode =
        wasBusy ? "BUSY"
                : (actionId != "type_test_label" ? "UNSUPPORTED_ACTION" : "INVALID_PARAMS");
    return makeErrorResponseJson(cmdId, errCode, err);
  }

  gStatusIo.resetIdleGesture();
  gAwaitingButtonStartedMs = nowMs;
  gHasTerminalOverlay = false;

  JsonDocument doc;
  doc["id"] = cmdId;
  doc["ok"] = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["runId"] = runId;
  data["actionId"] = actionId;
  data["stage"] = actionStageToString(ActionStage::AwaitingButton);
  data["includesAutoUac"] = false;

  std::string out;
  serializeJson(doc, out);
  return out;
}

std::string handleAbortRun(uint32_t cmdId, JsonObjectConst reqObj) {
  if (!gDispatcher) {
    return makeErrorResponseJson(cmdId, "INTERNAL_ERROR", "Dispatcher not initialized");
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
    gBleService.queueResponseJson(handleListScripts(cmdId));
  } else if (cmd == "submit_action") {
    gBleService.queueResponseJson(handleSubmitAction(cmdId, sessionId, reqObj, nowMs));
  } else if (cmd == "abort_run") {
    gBleService.queueResponseJson(handleAbortRun(cmdId, reqObj));
  } else if (cmd == "get_config") {
    gBleService.queueResponseJson(handleGetConfig(cmdId));
  } else {
    gBleService.queueResponseJson(makeErrorResponseJson(
        cmdId, "UNKNOWN_COMMAND", "Unsupported command in Milestone 1: " + cmd));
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
  USB.productName("ScriptKnife");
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

  // 4. Update APA102 LED and ST7735S LCD.
  updateLedAndDisplay(nowMs, bondResetCountdown);

  delay(1);
}
