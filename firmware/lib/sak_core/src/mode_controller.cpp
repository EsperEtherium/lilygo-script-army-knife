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

DeviceMode ModeController::publishedMode() const {
  std::lock_guard<std::mutex> lock(mu_);
  return publishedMode_;
}

DeviceMode ModeController::targetMode() const {
  std::lock_guard<std::mutex> lock(mu_);
  return targetMode_;
}

bool ModeController::isTransitioning() const {
  std::lock_guard<std::mutex> lock(mu_);
  return transitioning_;
}

DeviceMode ModeController::currentState() const {
  std::lock_guard<std::mutex> lock(mu_);
  return transitioning_ ? DeviceMode::Transitioning : publishedMode_;
}

uint32_t ModeController::inFlightMscCallbacks() const {
  std::lock_guard<std::mutex> lock(mu_);
  return inFlightMscCallbacks_;
}

bool ModeController::hostSafeEjected() const {
  std::lock_guard<std::mutex> lock(mu_);
  return hostSafeEjected_;
}

void ModeController::setSdFault() {
  std::lock_guard<std::mutex> lock(mu_);
  publishedMode_ = DeviceMode::SdFault;
  targetMode_ = DeviceMode::SdFault;
  transitioning_ = false;
  hostSafeEjected_ = false;
}

bool ModeController::tryEnterMscCallback() {
  std::lock_guard<std::mutex> lock(mu_);
  if (transitioning_ ||
      (publishedMode_ != DeviceMode::Run && publishedMode_ != DeviceMode::UsbWrite)) {
    return false;
  }
  ++inFlightMscCallbacks_;
  return true;
}

void ModeController::enterMscCallback() {
  (void)tryEnterMscCallback();
}

void ModeController::exitMscCallback() {
  std::lock_guard<std::mutex> lock(mu_);
  if (inFlightMscCallbacks_ > 0) {
    --inFlightMscCallbacks_;
  }
}

void ModeController::onHostSafeEject() {
  std::lock_guard<std::mutex> lock(mu_);
  hostSafeEjected_ = true;
}

void ModeController::clearHostSafeEject() {
  std::lock_guard<std::mutex> lock(mu_);
  hostSafeEjected_ = false;
}

bool ModeController::beginTransition(DeviceMode target, bool isRunActive, std::string& err) {
  err.clear();
  std::lock_guard<std::mutex> lock(mu_);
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
  if (publishedMode_ == DeviceMode::SdFault && target != DeviceMode::Run) {
    err = "Recover to RUN mode before entering edit/write mode";
    return false;
  }
  if (publishedMode_ == DeviceMode::BleEdit && target == DeviceMode::UsbWrite) {
    err = "Return to RUN mode before entering USB_WRITE";
    return false;
  }
  if (publishedMode_ == DeviceMode::UsbWrite && target == DeviceMode::BleEdit) {
    err = "Return to RUN mode before entering BLE_EDIT";
    return false;
  }
  if (publishedMode_ == DeviceMode::UsbWrite &&
      target != DeviceMode::SdFault &&
      !hostSafeEjected_) {
    err = "Safely eject drive on PC first";
    return false;
  }
  if (target == DeviceMode::UsbWrite) {
    hostSafeEjected_ = false;
  }

  transitioning_ = true;
  targetMode_ = target;
  return true;
}

bool ModeController::canCompleteDrain() const {
  std::lock_guard<std::mutex> lock(mu_);
  return inFlightMscCallbacks_ == 0;
}

bool ModeController::commitTransition(bool success) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!transitioning_) {
    return false;
  }
  if (success) {
    if (inFlightMscCallbacks_ != 0) {
      return false;
    }
    publishedMode_ = targetMode_;
    transitioning_ = false;
    if (publishedMode_ != DeviceMode::UsbWrite) {
      hostSafeEjected_ = false;
    }
    return true;
  }

  publishedMode_ = DeviceMode::SdFault;
  targetMode_ = DeviceMode::SdFault;
  transitioning_ = false;
  hostSafeEjected_ = false;
  return true;
}

bool ModeController::onBleDisconnectedDuringEdit() {
  std::lock_guard<std::mutex> lock(mu_);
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
