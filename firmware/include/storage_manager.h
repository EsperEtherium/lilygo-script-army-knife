#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <USBMSC.h>

#include "app_config.h"
#include "mode_controller.h"
#include "script_catalog.h"

// Milestone 1 read-only microSD + USBMSC storage manager.
// Mounts 4-bit SD_MMC on verified T-Dongle-S3 pins, loads /config.json and
// /scripts/ catalog, and exposes strictly read-only USB Mass Storage guarded
// by ModeController::tryEnterMscCallback() / exitMscCallback().
class StorageManager {
 public:
  StorageManager() = default;
  StorageManager(const StorageManager&) = delete;
  StorageManager& operator=(const StorageManager&) = delete;

  // Initializes 4-bit SD_MMC, loads config and script catalog, and attaches
  // read-only USBMSC when healthy. Does NOT call USB.begin().
  // On absent or unreadable SD media, sets modeCtrl to SdFault, leaves MSC
  // detached, retains defaultAppConfig(), and returns false without crashing.
  bool begin(ModeController& modeCtrl);

  bool sdHealthy() const { return sdHealthy_.load(std::memory_order_acquire); }
  const std::string& sdStatusText() const { return sdStatusText_; }
  const AppConfig& config() const { return config_; }
  const std::vector<ScriptEntry>& catalog() const { return catalog_; }
  bool isMscAttached() const { return mscAttached_.load(std::memory_order_acquire); }

 private:
  void enterSdFault(const char* statusText);
  void loadConfig();
  void scanCatalog();
  bool attachReadOnlyMsc();

  static int32_t onMscRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize);
  static int32_t onMscWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize);
  static bool onMscStartStop(uint8_t powerCondition, bool start, bool loadEject);

  ModeController* modeCtrl_ = nullptr;
  USBMSC msc_;
  std::atomic<bool> sdHealthy_{false};
  std::atomic<bool> mscAttached_{false};
  std::string sdStatusText_ = "NO SD CARD";
  AppConfig config_ = defaultAppConfig();
  std::vector<ScriptEntry> catalog_;
  uint8_t pdrv_ = 0;
  uint16_t sectorSize_ = 0;
  uint32_t sectorCount_ = 0;

  static StorageManager* s_instance_;
};
