#pragma once

#include <atomic>
#include <cstdint>
#include <string>

// Pure C++ storage ownership FSM with block-and-drain MSC callback tracking.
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
  DeviceMode publishedMode() const { return publishedMode_; }
  DeviceMode targetMode() const { return targetMode_; }
  bool isTransitioning() const { return transitioning_; }
  DeviceMode currentState() const {
    return transitioning_ ? DeviceMode::Transitioning : publishedMode_;
  }

  uint32_t inFlightMscCallbacks() const {
    return inFlightMscCallbacks_.load(std::memory_order_acquire);
  }
  bool hostSafeEjected() const {
    return hostSafeEjected_.load(std::memory_order_acquire);
  }

  void setSdFault();
  void enterMscCallback();
  void exitMscCallback();
  bool canAcceptMscIo() const;

  void onHostSafeEject();
  void clearHostSafeEject();

  bool beginTransition(DeviceMode target, bool isRunActive, std::string& err);
  bool canCompleteDrain() const;
  bool commitTransition(bool success);
  bool onBleDisconnectedDuringEdit();

 private:
  DeviceMode publishedMode_ = DeviceMode::Run;
  DeviceMode targetMode_ = DeviceMode::Run;
  bool transitioning_ = false;
  std::atomic<uint32_t> inFlightMscCallbacks_{0};
  std::atomic<bool> hostSafeEjected_{false};
};
