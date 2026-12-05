#include "mode_controller.h"

const char* deviceModeToString(DeviceMode mode) {
  switch (mode) {
    case DeviceMode::Run:
      return "RUN";
    case DeviceMode::Transitioning:
      return "TRANSITIONING";
    case DeviceMode::BleEdit:
      return "BLE_EDIT";
    case DeviceMode::UsbWrite:
      return "USB_WRITE";
    case DeviceMode::SdFault:
      return "SD_FAULT";
  }
  return "SD_FAULT";
}

void ModeController::setSdFault() {
  publishedMode_ = DeviceMode::SdFault;
  targetMode_ = DeviceMode::SdFault;
  transitioning_ = false;
  hostSafeEjected_.store(false, std::memory_order_release);
}

void ModeController::enterMscCallback() {
  inFlightMscCallbacks_.fetch_add(1, std::memory_order_acq_rel);
}

void ModeController::exitMscCallback() {
  uint32_t cur = inFlightMscCallbacks_.load(std::memory_order_acquire);
  while (cur > 0 && !inFlightMscCallbacks_.compare_exchange_weak(cur, cur - 1, std::memory_order_acq_rel)) {
  }
}

bool ModeController::canAcceptMscIo() const {
  return !transitioning_ &&
         (publishedMode_ == DeviceMode::Run || publishedMode_ == DeviceMode::UsbWrite);
}

void ModeController::onHostSafeEject() {
  hostSafeEjected_.store(true, std::memory_order_release);
}

void ModeController::clearHostSafeEject() {
  hostSafeEjected_.store(false, std::memory_order_release);
}

bool ModeController::beginTransition(DeviceMode target, bool isRunActive, std::string& err) {
  err.clear();
  if (transitioning_) {
    err = "Mode transition already in progress";
    return false;
  }
  if (target == DeviceMode::Transitioning) {
    err = "Cannot transition directly to Transitioning";
    return false;
  }
  if (isRunActive) {
    err = "Cannot change mode while an action is active";
    return false;
  }
  if (target == publishedMode_) {
    err = "Already in requested mode";
    return false;
  }
  if (publishedMode_ == DeviceMode::UsbWrite &&
      target != DeviceMode::SdFault &&
      !hostSafeEjected()) {
    err = "Safely eject drive on PC first";
    return false;
  }
  if (target == DeviceMode::UsbWrite) {
    clearHostSafeEject();
  }

  transitioning_ = true;
  targetMode_ = target;
  return true;
}

bool ModeController::canCompleteDrain() const {
  return inFlightMscCallbacks() == 0;
}

bool ModeController::commitTransition(bool success) {
  if (!transitioning_) {
    return false;
  }
  if (success) {
    if (!canCompleteDrain()) {
      return false;
    }
    publishedMode_ = targetMode_;
    transitioning_ = false;
    if (publishedMode_ != DeviceMode::UsbWrite) {
      clearHostSafeEject();
    }
    return true;
  }

  publishedMode_ = DeviceMode::SdFault;
  targetMode_ = DeviceMode::SdFault;
  transitioning_ = false;
  clearHostSafeEject();
  return true;
}

bool ModeController::onBleDisconnectedDuringEdit() {
  if (transitioning_ && targetMode_ == DeviceMode::BleEdit) {
    targetMode_ = DeviceMode::Run;
    return true;
  }
  if (!transitioning_ && publishedMode_ == DeviceMode::BleEdit) {
    transitioning_ = true;
    targetMode_ = DeviceMode::Run;
    return true;
  }
  return false;
}
