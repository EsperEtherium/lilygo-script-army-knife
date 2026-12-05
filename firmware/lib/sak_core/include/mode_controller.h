#pragma once

#include <cstdint>
#include <mutex>
#include <string>

// Pure C++ storage ownership FSM with mutex-synchronized block-and-drain MSC tracking.
// Zero Arduino or ESP-IDF headers allowed.

enum class DeviceMode {
  Run,
  Transitioning,
  BleEdit,
  UsbWrite,
  SdFault,
};

const char* deviceModeToString(DeviceMode mode);

class ModeController {
 public:
  DeviceMode publishedMode() const;
  DeviceMode targetMode() const;
  bool isTransitioning() const;
  DeviceMode currentState() const;

  uint32_t inFlightMscCallbacks() const;
  bool hostSafeEjected() const;

  void setSdFault();
  bool tryEnterMscCallback();
  void enterMscCallback();
  void exitMscCallback();

  void onHostSafeEject();
  void clearHostSafeEject();

  bool beginTransition(DeviceMode target, bool isRunActive, std::string& err);
  bool canCompleteDrain() const;
  bool commitTransition(bool success);
  bool onBleDisconnectedDuringEdit();

 private:
  mutable std::mutex mu_;
  DeviceMode publishedMode_ = DeviceMode::Run;
  DeviceMode targetMode_ = DeviceMode::Run;
  bool transitioning_ = false;
  uint32_t inFlightMscCallbacks_ = 0;
  bool hostSafeEjected_ = false;
};
