#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <USBMSC.h>
#include <driver/sdmmc_types.h>

#include "app_config.h"
#include "mode_controller.h"
#include "script_catalog.h"

struct MscStartStopSnapshot {
  uint32_t count = 0;
  uint8_t lastPowerCondition = 0;
  bool lastStart = false;
  bool lastLoadEject = false;
};

// Milestone 1–4 microSD + USBMSC storage manager.
// Mounts 4-bit SD_MMC on verified T-Dongle-S3 pins, loads /config.json and
// /scripts/ catalog, exposes strictly read-only USB Mass Storage in RUN mode
// guarded by ModeController::tryEnterMscCallback() / exitMscCallback(),
// provides atomic BLE_EDIT transitions, writes, deletes, and disconnect recovery,
// and supports hardware-gated raw-sector USB_WRITE with host safe-eject handoff.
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

  bool enterBleEdit(ModeController& modeCtrl, bool isRunActive, std::string& err);
  bool exitBleEditToRun(ModeController& modeCtrl, bool isRunActive, std::string& err);

  bool enterUsbWrite(ModeController& modeCtrl, bool isRunActive, std::string& err);
  bool exitUsbWriteToRun(ModeController& modeCtrl, bool isRunActive, std::string& err);
  bool recoverSdFaultToRun(ModeController& modeCtrl, bool isRunActive, std::string& err);

  bool readEditableFile(const std::string& path,
                        std::string& outRaw,
                        std::string& outErrCode,
                        std::string& outErrMsg) const;

  bool writeFileAtomic(const std::string& path,
                       const std::string& rawBytes,
                       std::string& outErrCode,
                       std::string& outErrMsg);

  bool deleteFileSafe(const std::string& path,
                      std::string& outErrCode,
                      std::string& outErrMsg);

  bool saveConfigAtomic(const AppConfig& cfg,
                        std::string& outErrCode,
                        std::string& outErrMsg);

  void setRequireConfirmTapRuntime(bool enabled);

  bool sdHealthy() const { return sdHealthy_.load(std::memory_order_acquire); }
  const std::string& sdStatusText() const { return sdStatusText_; }
  const AppConfig& config() const { return config_; }
  const std::vector<ScriptEntry>& catalog() const { return catalog_; }
  bool isMscAttached() const { return mscAttached_.load(std::memory_order_acquire); }
  bool isMscWritable() const { return mscWritable_.load(std::memory_order_acquire); }
  MscStartStopSnapshot startStopSnapshot() const;

  static bool isMscWritableStatic();

 private:
  bool mountSdAndVerifyGeometryLocked(const char*& outFaultLabel);
  bool mountRawSdLocked(const char*& outFaultLabel);
  void unmountRawSdLocked();
  void cleanStaleTempAndBackupFilesLocked();
  void enterSdFault(const char* statusText);
  void loadConfigLocked();
  void scanCatalogLocked();
  void scanCatalogDirLocked(const std::string& absDir,
                            const std::string& relPrefix,
                            size_t depth);
  bool prepareMsc(bool writable);

  static int32_t onMscRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize);
  static int32_t onMscWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize);
  static bool onMscStartStop(uint8_t powerCondition, bool start, bool loadEject);

  mutable std::mutex sdBusMu_;
  ModeController* modeCtrl_ = nullptr;
  USBMSC msc_;
  std::atomic<bool> sdHealthy_{false};
  std::atomic<bool> mscAttached_{false};
  std::atomic<bool> mscWritable_{false};
  std::atomic<uint32_t> startStopCount_{0};
  std::atomic<uint8_t> lastStartStopPower_{0};
  std::atomic<bool> lastStartStopStart_{false};
  std::atomic<bool> lastStartStopLoadEject_{false};
  bool rawSdActive_ = false;
  sdmmc_card_t rawCard_{};
  std::string sdStatusText_ = "NO SD CARD";
  AppConfig config_ = defaultAppConfig();
  std::vector<ScriptEntry> catalog_;
  uint8_t pdrv_ = 0;
  uint16_t sectorSize_ = 0;
  uint32_t sectorCount_ = 0;

  static StorageManager* s_instance_;
};
