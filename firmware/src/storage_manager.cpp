#include "storage_manager.h"

#include <Arduino.h>
#include <SD_MMC.h>
#include <ff.h>
#include <diskio.h>
#include <driver/sdmmc_host.h>
#include <sdmmc_cmd.h>
#include <tusb.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "board_pins.h"
#include "file_codec.h"
#include "sak_constants.h"

namespace {

constexpr const char* kSdMountPoint = "/sdcard";
constexpr const char* kConfigPath = "/config.json";
constexpr const char* kScriptsDir = "/scripts";
constexpr const char* kScriptsPrefix = "/scripts/";
constexpr size_t kScriptsPrefixLen = 9;
constexpr const char* kWriteProbePath = "/.ble_edit_probe.tmp";
constexpr size_t kMaxCatalogEntries = 200;
constexpr size_t kMaxScriptSubdirDepth = 4;
constexpr uint16_t kExpectedSectorBytes = 512;
constexpr uint32_t kMscDrainTimeoutMs = 2000;
constexpr uint32_t kUsbReenumDisconnectMs = 250;

void notifyHostMediaRemoved() {
  if (tud_inited()) {
    // Arduino-ESP32 USBMSC::mediaPresent(false) returns false from
    // tud_msc_test_unit_ready_cb without setting SCSI sense; signal
    // NOT READY / MEDIUM NOT PRESENT so Windows cleanly detaches the volume.
    tud_msc_set_sense(0, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
  }
}

void triggerHostUsbReattach() {
  if (tud_inited()) {
    // Signal UNIT ATTENTION (medium may have changed) and pulse DWC2 soft
    // disconnect so Windows/Linux cleanly re-enumerate and flush FAT caches.
    tud_msc_set_sense(0, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00);
    tud_disconnect();
    delay(kUsbReenumDisconnectMs);
    tud_connect();
  }
}

bool endsWith(const std::string& text, const char* suffix) {
  const size_t suffixLen = std::strlen(suffix);
  return text.size() >= suffixLen &&
         text.compare(text.size() - suffixLen, suffixLen, suffix) == 0;
}

bool waitForMscDrain(const ModeController& modeCtrl, uint32_t timeoutMs) {
  const uint32_t startMs = static_cast<uint32_t>(millis());
  while (!modeCtrl.canCompleteDrain()) {
    if (static_cast<uint32_t>(millis() - startMs) >= timeoutMs) {
      return false;
    }
    delay(1);
  }
  return true;
}

std::string joinDirPath(const char* dirPath, const std::string& name) {
  if (std::strcmp(dirPath, "/") == 0) {
    return "/" + name;
  }
  return std::string(dirPath) + "/" + name;
}

void cleanDirTempAndBackupFiles(const char* dirPath, size_t depth = 0) {
  if (dirPath == nullptr || !SD_MMC.exists(dirPath)) {
    return;
  }
  File dir = SD_MMC.open(dirPath, FILE_READ);
  if (!dir || !dir.isDirectory()) {
    if (dir) {
      dir.close();
    }
    return;
  }

  std::vector<std::string> tmpFiles;
  std::vector<std::string> bakFiles;
  std::vector<std::string> subDirs;
  while (true) {
    File entry = dir.openNextFile(FILE_READ);
    if (!entry) {
      break;
    }
    const bool isDir = entry.isDirectory();
    const char* rawName = entry.name();
    std::string base;
    if (rawName != nullptr) {
      const std::string full(rawName);
      const size_t slash = full.find_last_of('/');
      base = (slash != std::string::npos) ? full.substr(slash + 1U) : full;
    }
    entry.close();

    if (base.empty()) {
      continue;
    }
    if (isDir) {
      if (depth < kMaxScriptSubdirDepth &&
          std::strcmp(dirPath, "/") != 0 &&
          base.front() != '.' &&
          base.front() != '-') {
        subDirs.push_back(joinDirPath(dirPath, base));
      }
      continue;
    }
    if (endsWith(base, ".tmp")) {
      tmpFiles.push_back(base);
    } else if (endsWith(base, ".bak")) {
      bakFiles.push_back(base);
    }
  }
  dir.close();

  for (const std::string& name : tmpFiles) {
    const std::string fullPath = joinDirPath(dirPath, name);
    (void)SD_MMC.remove(fullPath.c_str());
  }

  for (const std::string& name : bakFiles) {
    const std::string origName = name.substr(0, name.size() - 4U);
    if (origName.empty()) {
      continue;
    }
    const std::string origPath = joinDirPath(dirPath, origName);
    if (!isSafeEditablePath(origPath)) {
      continue;
    }
    const std::string bakPath = joinDirPath(dirPath, name);
    if (!SD_MMC.exists(origPath.c_str())) {
      if (SD_MMC.rename(bakPath.c_str(), origPath.c_str())) {
        continue;
      }
    }
    (void)SD_MMC.remove(bakPath.c_str());
  }

  for (const std::string& sub : subDirs) {
    cleanDirTempAndBackupFiles(sub.c_str(), depth + 1U);
  }
}

bool ensureParentDirsExist(const std::string& fullPath) {
  size_t pos = 1U;
  while (true) {
    const size_t slash = fullPath.find('/', pos);
    if (slash == std::string::npos) {
      return true;
    }
    const std::string dirPath = fullPath.substr(0, slash);
    if (!dirPath.empty() && !SD_MMC.exists(dirPath.c_str())) {
      if (!SD_MMC.mkdir(dirPath.c_str())) {
        return false;
      }
    }
    pos = slash + 1U;
  }
}

// RAII guard ensuring every USBMSC read callback checks ModeController admission
// and releases inFlightMscCallbacks on every return path.
class MscCallbackGuard {
 public:
  explicit MscCallbackGuard(ModeController* ctrl)
      : ctrl_(ctrl),
        entered_(ctrl != nullptr && ctrl->tryEnterMscCallback()) {}

  ~MscCallbackGuard() {
    if (entered_ && ctrl_ != nullptr) {
      ctrl_->exitMscCallback();
    }
  }

  MscCallbackGuard(const MscCallbackGuard&) = delete;
  MscCallbackGuard& operator=(const MscCallbackGuard&) = delete;

  bool entered() const { return entered_; }

 private:
  ModeController* ctrl_;
  bool entered_;
};

bool probePhysicalSdCardPresent() {
  sdmmc_host_t host = SDMMC_HOST_DEFAULT();
  host.flags = SDMMC_HOST_FLAG_4BIT;
  host.slot = SDMMC_HOST_SLOT_1;
  host.max_freq_khz = SDMMC_FREQ_PROBING;

  sdmmc_slot_config_t slotConfig = SDMMC_SLOT_CONFIG_DEFAULT();
#ifdef SOC_SDMMC_USE_GPIO_MATRIX
  slotConfig.clk = static_cast<gpio_num_t>(PIN_SD_CLK);
  slotConfig.cmd = static_cast<gpio_num_t>(PIN_SD_CMD);
  slotConfig.d0 = static_cast<gpio_num_t>(PIN_SD_D0);
  slotConfig.d1 = static_cast<gpio_num_t>(PIN_SD_D1);
  slotConfig.d2 = static_cast<gpio_num_t>(PIN_SD_D2);
  slotConfig.d3 = static_cast<gpio_num_t>(PIN_SD_D3);
  slotConfig.width = 4;
#endif

  if (sdmmc_host_init() != ESP_OK) {
    return false;
  }

  bool cardPresent = false;
  if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slotConfig) == ESP_OK) {
    sdmmc_card_t probeCard{};
    if (sdmmc_card_init(&host, &probeCard) == ESP_OK) {
      cardPresent = true;
    }
  }
  sdmmc_host_deinit();
  return cardPresent;
}

bool readBoundedFile(const char* path, size_t maxBytes, std::string& out) {
  out.clear();
  if (path == nullptr || !SD_MMC.exists(path)) {
    return false;
  }

  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    if (file) {
      file.close();
    }
    return false;
  }

  const size_t size = file.size();
  if (size > maxBytes) {
    file.close();
    return false;
  }

  out.resize(size);
  size_t totalRead = 0;
  while (totalRead < size) {
    const size_t chunk =
        file.read(reinterpret_cast<uint8_t*>(out.data() + totalRead), size - totalRead);
    if (chunk == 0) {
      file.close();
      out.clear();
      return false;
    }
    totalRead += chunk;
  }
  file.close();
  return true;
}

std::string extractBasename(const char* rawPath) {
  if (rawPath == nullptr) {
    return "";
  }
  const std::string path(rawPath);
  const size_t slash = path.find_last_of('/');
  return (slash != std::string::npos) ? path.substr(slash + 1) : path;
}

// Keep the 512-byte DMA bounce buffer off onMscRead's stack on the aligned fast path.
__attribute__((noinline))
int32_t readUnalignedSectors(uint8_t pdrv,
                             uint16_t sectorSize,
                             uint64_t startByte,
                             void* buffer,
                             uint32_t bufsize) {
  if (sectorSize > kExpectedSectorBytes) {
    return -1;
  }

  alignas(4) uint8_t sectorBuf[kExpectedSectorBytes];
  uint8_t* dst = static_cast<uint8_t*>(buffer);
  uint32_t remaining = bufsize;
  uint64_t curByte = startByte;

  while (remaining > 0) {
    const uint32_t curLba = static_cast<uint32_t>(curByte / sectorSize);
    const uint32_t inSectorOffset = static_cast<uint32_t>(curByte % sectorSize);
    const uint32_t chunk = std::min<uint32_t>(
        remaining, static_cast<uint32_t>(sectorSize) - inSectorOffset);
    if (disk_read(pdrv, sectorBuf, static_cast<DWORD>(curLba), 1) != RES_OK) {
      return -1;
    }
    std::memcpy(dst, sectorBuf + inSectorOffset, chunk);
    dst += chunk;
    curByte += chunk;
    remaining -= chunk;
  }

  return static_cast<int32_t>(bufsize);
}

__attribute__((noinline))
int32_t readUnalignedRawSectors(sdmmc_card_t* card,
                                uint16_t sectorSize,
                                uint64_t startByte,
                                void* buffer,
                                uint32_t bufsize) {
  if (card == nullptr || sectorSize > kExpectedSectorBytes) {
    return -1;
  }

  alignas(4) uint8_t sectorBuf[kExpectedSectorBytes];
  uint8_t* dst = static_cast<uint8_t*>(buffer);
  uint32_t remaining = bufsize;
  uint64_t curByte = startByte;

  while (remaining > 0) {
    const size_t curLba = static_cast<size_t>(curByte / sectorSize);
    const uint32_t inSectorOffset = static_cast<uint32_t>(curByte % sectorSize);
    const uint32_t chunk = std::min<uint32_t>(
        remaining, static_cast<uint32_t>(sectorSize) - inSectorOffset);
    if (sdmmc_read_sectors(card, sectorBuf, curLba, 1) != ESP_OK) {
      return -1;
    }
    std::memcpy(dst, sectorBuf + inSectorOffset, chunk);
    dst += chunk;
    curByte += chunk;
    remaining -= chunk;
  }

  return static_cast<int32_t>(bufsize);
}

__attribute__((noinline))
int32_t writeUnalignedRawSectors(sdmmc_card_t* card,
                                 uint16_t sectorSize,
                                 uint64_t startByte,
                                 const uint8_t* buffer,
                                 uint32_t bufsize) {
  if (card == nullptr || sectorSize > kExpectedSectorBytes) {
    return -1;
  }

  alignas(4) uint8_t sectorBuf[kExpectedSectorBytes];
  const uint8_t* src = buffer;
  uint32_t remaining = bufsize;
  uint64_t curByte = startByte;

  while (remaining > 0) {
    const size_t curLba = static_cast<size_t>(curByte / sectorSize);
    const uint32_t inSectorOffset = static_cast<uint32_t>(curByte % sectorSize);
    const uint32_t chunk = std::min<uint32_t>(
        remaining, static_cast<uint32_t>(sectorSize) - inSectorOffset);
    if (inSectorOffset != 0U || chunk != sectorSize) {
      if (sdmmc_read_sectors(card, sectorBuf, curLba, 1) != ESP_OK) {
        return -1;
      }
    }
    std::memcpy(sectorBuf + inSectorOffset, src, chunk);
    if (sdmmc_write_sectors(card, sectorBuf, curLba, 1) != ESP_OK) {
      return -1;
    }
    src += chunk;
    curByte += chunk;
    remaining -= chunk;
  }

  return static_cast<int32_t>(bufsize);
}

}  // namespace

StorageManager* StorageManager::s_instance_ = nullptr;

bool StorageManager::isMscWritableStatic() {
  const StorageManager* self = s_instance_;
  return self != nullptr && self->mscWritable_.load(std::memory_order_acquire);
}

MscStartStopSnapshot StorageManager::startStopSnapshot() const {
  MscStartStopSnapshot snap{};
  snap.count = startStopCount_.load(std::memory_order_acquire);
  snap.lastPowerCondition = lastStartStopPower_.load(std::memory_order_acquire);
  snap.lastStart = lastStartStopStart_.load(std::memory_order_acquire);
  snap.lastLoadEject = lastStartStopLoadEject_.load(std::memory_order_acquire);
  return snap;
}

extern "C" bool tud_msc_is_writable_cb(uint8_t /*lun*/) {
  return StorageManager::isMscWritableStatic();
}

bool StorageManager::mountSdAndVerifyGeometryLocked(const char*& outFaultLabel) {
  outFaultLabel = "SD UNREADABLE";
  sectorSize_ = 0;
  sectorCount_ = 0;
  pdrv_ = 0;

  if (!SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_D1, PIN_SD_D2, PIN_SD_D3)) {
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  if (!SD_MMC.begin(kSdMountPoint, false /* mode1bit */, false /* format_if_mount_failed */)) {
    const bool cardPresent = probePhysicalSdCardPresent();
    outFaultLabel = cardPresent ? "SD UNREADABLE" : "NO SD CARD";
    return false;
  }

  const sdcard_type_t cardType = SD_MMC.cardType();
  if (cardType == CARD_NONE) {
    SD_MMC.end();
    outFaultLabel = "NO SD CARD";
    return false;
  }

  const uint64_t cardBytes = SD_MMC.cardSize();
  if (cardBytes == 0) {
    SD_MMC.end();
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  File root = SD_MMC.open("/", FILE_READ);
  if (!root || !root.isDirectory()) {
    if (root) {
      root.close();
    }
    SD_MMC.end();
    outFaultLabel = "SD UNREADABLE";
    return false;
  }
  root.close();

  // SD_MMC mounts its FatFs drive onto pdrv 0 ("0:"); verify diskio geometry matches.
  pdrv_ = 0;
  const DSTATUS dstat = disk_status(pdrv_);
  WORD probedSectorSize = 0;
  DWORD probedSectorCount = 0;
  if ((dstat & (STA_NOINIT | STA_NODISK)) != 0 ||
      disk_ioctl(pdrv_, GET_SECTOR_SIZE, &probedSectorSize) != RES_OK ||
      disk_ioctl(pdrv_, GET_SECTOR_COUNT, &probedSectorCount) != RES_OK ||
      probedSectorSize != kExpectedSectorBytes ||
      probedSectorCount == 0 ||
      (static_cast<uint64_t>(probedSectorCount) * probedSectorSize) != cardBytes) {
    SD_MMC.end();
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  sectorSize_ = static_cast<uint16_t>(probedSectorSize);
  sectorCount_ = static_cast<uint32_t>(probedSectorCount);
  return true;
}

bool StorageManager::mountRawSdLocked(const char*& outFaultLabel) {
  outFaultLabel = "SD UNREADABLE";
  unmountRawSdLocked();
  sectorSize_ = 0;
  sectorCount_ = 0;

  sdmmc_host_t host = SDMMC_HOST_DEFAULT();
  host.flags = SDMMC_HOST_FLAG_4BIT;
  host.slot = SDMMC_HOST_SLOT_1;
  host.max_freq_khz = SDMMC_FREQ_DEFAULT;

  sdmmc_slot_config_t slotConfig = SDMMC_SLOT_CONFIG_DEFAULT();
#ifdef SOC_SDMMC_USE_GPIO_MATRIX
  slotConfig.clk = static_cast<gpio_num_t>(PIN_SD_CLK);
  slotConfig.cmd = static_cast<gpio_num_t>(PIN_SD_CMD);
  slotConfig.d0 = static_cast<gpio_num_t>(PIN_SD_D0);
  slotConfig.d1 = static_cast<gpio_num_t>(PIN_SD_D1);
  slotConfig.d2 = static_cast<gpio_num_t>(PIN_SD_D2);
  slotConfig.d3 = static_cast<gpio_num_t>(PIN_SD_D3);
  slotConfig.width = 4;
#endif

  if (sdmmc_host_init() != ESP_OK) {
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slotConfig) != ESP_OK) {
    sdmmc_host_deinit();
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  rawCard_ = sdmmc_card_t{};
  if (sdmmc_card_init(&host, &rawCard_) != ESP_OK) {
    sdmmc_host_deinit();
    outFaultLabel = "NO SD CARD";
    return false;
  }

  if (rawCard_.csd.sector_size != static_cast<int>(kExpectedSectorBytes) ||
      rawCard_.csd.capacity <= 0) {
    sdmmc_host_deinit();
    rawCard_ = sdmmc_card_t{};
    outFaultLabel = "SD UNREADABLE";
    return false;
  }

  sectorSize_ = static_cast<uint16_t>(rawCard_.csd.sector_size);
  sectorCount_ = static_cast<uint32_t>(rawCard_.csd.capacity);
  rawSdActive_ = true;
  return true;
}

void StorageManager::unmountRawSdLocked() {
  if (rawSdActive_) {
    sdmmc_host_deinit();
    rawCard_ = sdmmc_card_t{};
    rawSdActive_ = false;
  }
}

void StorageManager::cleanStaleTempAndBackupFilesLocked() {
  cleanDirTempAndBackupFiles("/");
  cleanDirTempAndBackupFiles(kScriptsDir);
}

bool StorageManager::begin(ModeController& modeCtrl) {
  s_instance_ = this;
  modeCtrl_ = &modeCtrl;
  sdHealthy_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  mscWritable_.store(false, std::memory_order_release);
  sectorSize_ = 0;
  sectorCount_ = 0;
  pdrv_ = 0;
  config_ = defaultAppConfig();
  catalog_.clear();
  msc_.vendorID("LILYGO  ");
  msc_.productID("ScriptKnife RO  ");
  msc_.productRevision("1.0 ");
  msc_.mediaPresent(false);

  const char* faultLabel = "SD UNREADABLE";
  bool mounted = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    unmountRawSdLocked();
    mounted = mountSdAndVerifyGeometryLocked(faultLabel);
    if (mounted) {
      loadConfigLocked();
      scanCatalogLocked();
    }
  }
  if (!mounted) {
    enterSdFault(faultLabel);
    return false;
  }

  if (!prepareMsc(false)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    enterSdFault("SD UNREADABLE");
    return false;
  }

  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  mscAttached_.store(true, std::memory_order_release);
  msc_.mediaPresent(true);
  return true;
}

bool StorageManager::enterBleEdit(ModeController& modeCtrl,
                                  bool isRunActive,
                                  std::string& err) {
  err.clear();
  modeCtrl_ = &modeCtrl;

  if (!sdHealthy()) {
    err = "microSD unavailable";
    return false;
  }

  if (!modeCtrl.beginTransition(DeviceMode::BleEdit, isRunActive, err)) {
    return false;
  }

  // Block and detach host USB MSC, then drain any in-flight callbacks to 0.
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();

  if (!waitForMscDrain(modeCtrl, kMscDrainTimeoutMs)) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("MSC DRAIN TIMEOUT");
    err = "Timed out draining USB MSC callbacks";
    return false;
  }

  bool scriptsDirOk = true;
  bool writable = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    if (!SD_MMC.exists(kScriptsDir)) {
      scriptsDirOk = SD_MMC.mkdir(kScriptsDir);
    }

    if (scriptsDirOk) {
      cleanStaleTempAndBackupFilesLocked();

      // Verify SD card is still present, readable, and writable.
      if (SD_MMC.cardType() != CARD_NONE) {
        File root = SD_MMC.open("/", FILE_READ);
        const bool rootOk = static_cast<bool>(root) && root.isDirectory();
        if (root) {
          root.close();
        }
        if (rootOk) {
          if (SD_MMC.exists(kWriteProbePath)) {
            (void)SD_MMC.remove(kWriteProbePath);
          }
          File probe = SD_MMC.open(kWriteProbePath, FILE_WRITE);
          if (probe) {
            const uint8_t b = 0x5A;
            const size_t wrote = probe.write(&b, 1);
            probe.flush();
            probe.close();
            (void)SD_MMC.remove(kWriteProbePath);
            writable = (wrote == 1U);
          }
        }
      }
    }
  }

  if (!scriptsDirOk) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "Failed to create /scripts directory";
    return false;
  }

  if (!writable) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "microSD card is unreadable or write-protected";
    return false;
  }

  if (!modeCtrl.commitTransition(true)) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "Failed to commit BLE_EDIT transition";
    return false;
  }

  return true;
}

bool StorageManager::exitBleEditToRun(ModeController& modeCtrl,
                                      bool isRunActive,
                                      std::string& err) {
  err.clear();
  modeCtrl_ = &modeCtrl;

  if (!modeCtrl.isTransitioning()) {
    if (!modeCtrl.beginTransition(DeviceMode::Run, isRunActive, err)) {
      return false;
    }
  } else if (modeCtrl.targetMode() != DeviceMode::Run) {
    err = "Mode transition already in progress";
    return false;
  }

  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();

  if (!waitForMscDrain(modeCtrl, kMscDrainTimeoutMs)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("MSC DRAIN TIMEOUT");
    err = "Timed out draining USB MSC callbacks";
    return false;
  }

  // Flush and cleanly remount SD_MMC so host USB MSC sees committed FAT sectors.
  sdHealthy_.store(false, std::memory_order_release);
  bool remounted = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    if (SD_MMC.cardType() != CARD_NONE) {
      cleanStaleTempAndBackupFilesLocked();
    }
    SD_MMC.end();

    const char* faultLabel = "SD REMOUNT FAILED";
    remounted = mountSdAndVerifyGeometryLocked(faultLabel);
    if (remounted) {
      loadConfigLocked();
      scanCatalogLocked();
    }
  }

  if (!remounted) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to remount microSD card";
    return false;
  }

  // Prepare USB MSC geometry/callbacks with mediaPresent(false) first so the host
  // cannot issue READ10 before sdHealthy_ is true and RUN mode is committed.
  if (!prepareMsc(false)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to re-attach read-only USB MSC";
    return false;
  }

  mscWritable_.store(false, std::memory_order_release);
  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  mscAttached_.store(true, std::memory_order_release);

  if (!modeCtrl.commitTransition(true)) {
    mscAttached_.store(false, std::memory_order_release);
    sdHealthy_.store(false, std::memory_order_release);
    msc_.mediaPresent(false);
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to publish RUN mode";
    return false;
  }

  // Publish media presence to host ONLY after RUN mode and sdHealthy_ are live,
  // then bounce USB soft-connect so Windows remounts TDONGLE with fresh FAT state.
  msc_.mediaPresent(true);
  triggerHostUsbReattach();
  return true;
}

bool StorageManager::enterUsbWrite(ModeController& modeCtrl,
                                   bool isRunActive,
                                   std::string& err) {
  err.clear();
  modeCtrl_ = &modeCtrl;

  if (!sdHealthy()) {
    err = "microSD unavailable";
    return false;
  }

  if (!modeCtrl.beginTransition(DeviceMode::UsbWrite, isRunActive, err)) {
    return false;
  }

  // Block and detach read-only MSC, then drain all in-flight MSC callbacks to 0.
  mscWritable_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();

  if (!waitForMscDrain(modeCtrl, kMscDrainTimeoutMs)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("MSC DRAIN TIMEOUT");
    err = "Timed out draining USB MSC callbacks";
    return false;
  }

  // Unmount FAT VFS completely (zero open VFS handles) and switch to raw 4-bit SDMMC.
  sdHealthy_.store(false, std::memory_order_release);
  const char* faultLabel = "SD UNREADABLE";
  bool rawMounted = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    if (SD_MMC.cardType() != CARD_NONE) {
      cleanStaleTempAndBackupFilesLocked();
    }
    SD_MMC.end();
    rawMounted = mountRawSdLocked(faultLabel);
  }

  if (!rawMounted) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault(faultLabel);
    err = "Failed to initialize raw microSD card for USB_WRITE";
    return false;
  }

  if (!prepareMsc(true)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      unmountRawSdLocked();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "Failed to configure writable USB MSC";
    return false;
  }

  mscWritable_.store(true, std::memory_order_release);
  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  mscAttached_.store(true, std::memory_order_release);

  if (!modeCtrl.commitTransition(true)) {
    mscWritable_.store(false, std::memory_order_release);
    mscAttached_.store(false, std::memory_order_release);
    sdHealthy_.store(false, std::memory_order_release);
    msc_.mediaPresent(false);
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      unmountRawSdLocked();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "Failed to publish USB_WRITE mode";
    return false;
  }

  // Expose media and pulse DWC2 soft-reattach so Windows re-queries SCSI MODE_SENSE6
  // with write_protected=false and mounts TDONGLE Read-Write.
  msc_.mediaPresent(true);
  triggerHostUsbReattach();
  return true;
}

bool StorageManager::exitUsbWriteToRun(ModeController& modeCtrl,
                                       bool isRunActive,
                                       std::string& err) {
  err.clear();
  modeCtrl_ = &modeCtrl;

  // Enforces hostSafeEjected() == true inside ModeController::beginTransition().
  if (!modeCtrl.beginTransition(DeviceMode::Run, isRunActive, err)) {
    return false;
  }

  mscWritable_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();

  if (!waitForMscDrain(modeCtrl, kMscDrainTimeoutMs)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      unmountRawSdLocked();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("MSC DRAIN TIMEOUT");
    err = "Timed out draining USB MSC callbacks";
    return false;
  }

  sdHealthy_.store(false, std::memory_order_release);
  bool remounted = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    unmountRawSdLocked();
    const char* faultLabel = "SD REMOUNT FAILED";
    remounted = mountSdAndVerifyGeometryLocked(faultLabel);
    if (remounted) {
      cleanStaleTempAndBackupFilesLocked();
      loadConfigLocked();
      scanCatalogLocked();
    }
  }

  if (!remounted) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to remount microSD card";
    return false;
  }

  if (!prepareMsc(false)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to re-attach read-only USB MSC";
    return false;
  }

  mscWritable_.store(false, std::memory_order_release);
  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  mscAttached_.store(true, std::memory_order_release);

  if (!modeCtrl.commitTransition(true)) {
    mscAttached_.store(false, std::memory_order_release);
    sdHealthy_.store(false, std::memory_order_release);
    msc_.mediaPresent(false);
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to publish RUN mode";
    return false;
  }

  msc_.mediaPresent(true);
  triggerHostUsbReattach();
  return true;
}

bool StorageManager::recoverSdFaultToRun(ModeController& modeCtrl,
                                         bool isRunActive,
                                         std::string& err) {
  err.clear();
  modeCtrl_ = &modeCtrl;

  if (!modeCtrl.beginTransition(DeviceMode::Run, isRunActive, err)) {
    return false;
  }

  mscWritable_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();

  if (!waitForMscDrain(modeCtrl, kMscDrainTimeoutMs)) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault("MSC DRAIN TIMEOUT");
    err = "Timed out draining USB MSC callbacks";
    return false;
  }

  const char* faultLabel = "NO SD CARD";
  bool mounted = false;
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    unmountRawSdLocked();
    SD_MMC.end();
    mounted = mountSdAndVerifyGeometryLocked(faultLabel);
    if (mounted) {
      cleanStaleTempAndBackupFilesLocked();
      loadConfigLocked();
      scanCatalogLocked();
    }
  }

  if (!mounted) {
    (void)modeCtrl.commitTransition(false);
    enterSdFault(faultLabel);
    err = std::string("microSD unavailable (") + faultLabel + ")";
    return false;
  }

  if (!prepareMsc(false)) {
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD UNREADABLE");
    err = "Failed to re-attach read-only USB MSC";
    return false;
  }

  mscWritable_.store(false, std::memory_order_release);
  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  mscAttached_.store(true, std::memory_order_release);

  if (!modeCtrl.commitTransition(true)) {
    mscAttached_.store(false, std::memory_order_release);
    sdHealthy_.store(false, std::memory_order_release);
    msc_.mediaPresent(false);
    {
      std::lock_guard<std::mutex> busLock(sdBusMu_);
      SD_MMC.end();
    }
    (void)modeCtrl.commitTransition(false);
    enterSdFault("SD REMOUNT FAILED");
    err = "Failed to publish RUN mode";
    return false;
  }

  msc_.mediaPresent(true);
  triggerHostUsbReattach();
  return true;
}

bool StorageManager::readEditableFile(const std::string& path,
                                      std::string& outRaw,
                                      std::string& outErrCode,
                                      std::string& outErrMsg) const {
  outRaw.clear();
  outErrCode.clear();
  outErrMsg.clear();

  if (!sdHealthy()) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }
  if (!isSafeEditablePath(path)) {
    outErrCode = "INVALID_PATH";
    outErrMsg = "Path is not editable";
    return false;
  }

  std::lock_guard<std::mutex> busLock(sdBusMu_);
  if (!sdHealthy() || rawSdActive_) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }
  if (!SD_MMC.exists(path.c_str())) {
    outErrCode = "FILE_NOT_FOUND";
    outErrMsg = "File not found: " + path;
    return false;
  }

  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file || file.isDirectory()) {
    if (file) {
      file.close();
    }
    outErrCode = "FILE_NOT_FOUND";
    outErrMsg = "File not found: " + path;
    return false;
  }

  const size_t size = file.size();
  if (size > MAX_EDITABLE_FILE_BYTES) {
    file.close();
    outErrCode = "FILE_TOO_LARGE";
    outErrMsg = "File exceeds 12288-byte editable limit";
    return false;
  }

  outRaw.resize(size);
  size_t totalRead = 0;
  while (totalRead < size) {
    const size_t chunk = file.read(
        reinterpret_cast<uint8_t*>(outRaw.data() + totalRead), size - totalRead);
    if (chunk == 0U) {
      file.close();
      outRaw.clear();
      outErrCode = "IO_ERROR";
      outErrMsg = "Failed to read file from microSD";
      return false;
    }
    totalRead += chunk;
  }
  file.close();
  return true;
}

bool StorageManager::writeFileAtomic(const std::string& path,
                                     const std::string& rawBytes,
                                     std::string& outErrCode,
                                     std::string& outErrMsg) {
  outErrCode.clear();
  outErrMsg.clear();

  if (!sdHealthy()) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }
  if (!isSafeEditablePath(path)) {
    outErrCode = "INVALID_PATH";
    outErrMsg = "Path is not editable";
    return false;
  }
  if (rawBytes.size() > MAX_EDITABLE_FILE_BYTES) {
    outErrCode = "FILE_TOO_LARGE";
    outErrMsg = "File exceeds 12288-byte editable limit";
    return false;
  }

  if (path == kConfigPath) {
    AppConfig parsedCfg{};
    std::string parseErr;
    if (!parseAppConfigJson(rawBytes, parsedCfg, parseErr)) {
      outErrCode = "INVALID_CONFIG";
      outErrMsg = parseErr.empty() ? "Invalid config JSON" : parseErr;
      return false;
    }
  }

  std::lock_guard<std::mutex> busLock(sdBusMu_);
  if (!sdHealthy() || rawSdActive_) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }

  if (path.size() > kScriptsPrefixLen &&
      path.compare(0, kScriptsPrefixLen, kScriptsPrefix) == 0) {
    if (!ensureParentDirsExist(path)) {
      outErrCode = "IO_ERROR";
      outErrMsg = "Failed to create parent directory under /scripts";
      return false;
    }
  }

  const std::string tmpPath = path + ".tmp";
  const std::string bakPath = path + ".bak";

  // 1. Remove any stale temporary file.
  if (SD_MMC.exists(tmpPath.c_str())) {
    (void)SD_MMC.remove(tmpPath.c_str());
  }

  // 2. Write complete payload to <path>.tmp, flush, and close.
  {
    File tmpFile = SD_MMC.open(tmpPath.c_str(), FILE_WRITE);
    if (!tmpFile) {
      outErrCode = "IO_ERROR";
      outErrMsg = "Failed to create temporary file";
      return false;
    }

    size_t totalWritten = 0;
    while (totalWritten < rawBytes.size()) {
      const size_t written = tmpFile.write(
          reinterpret_cast<const uint8_t*>(rawBytes.data() + totalWritten),
          rawBytes.size() - totalWritten);
      if (written == 0U) {
        tmpFile.close();
        (void)SD_MMC.remove(tmpPath.c_str());
        outErrCode = "IO_ERROR";
        outErrMsg = "Short write to temporary file";
        return false;
      }
      totalWritten += written;
    }
    tmpFile.flush();
    tmpFile.close();
  }

  // 3. Re-open <path>.tmp and verify byte count matches.
  {
    File verifyFile = SD_MMC.open(tmpPath.c_str(), FILE_READ);
    const bool sizeOk = static_cast<bool>(verifyFile) &&
                        !verifyFile.isDirectory() &&
                        verifyFile.size() == rawBytes.size();
    if (verifyFile) {
      verifyFile.close();
    }
    if (!sizeOk) {
      (void)SD_MMC.remove(tmpPath.c_str());
      outErrCode = "IO_ERROR";
      outErrMsg = "Temporary file size verification failed";
      return false;
    }
  }

  // 4. Stage existing target to <path>.bak (FatFs rename fails if destination exists).
  bool movedOriginalToBak = false;
  if (SD_MMC.exists(path.c_str())) {
    if (SD_MMC.exists(bakPath.c_str())) {
      (void)SD_MMC.remove(bakPath.c_str());
    }
    if (!SD_MMC.rename(path.c_str(), bakPath.c_str())) {
      (void)SD_MMC.remove(tmpPath.c_str());
      outErrCode = "IO_ERROR";
      outErrMsg = "Failed to stage backup file";
      return false;
    }
    movedOriginalToBak = true;
  }

  // 5. Atomically rename <path>.tmp -> <path>, rolling back <path>.bak on failure.
  if (!SD_MMC.rename(tmpPath.c_str(), path.c_str())) {
    if (movedOriginalToBak) {
      (void)SD_MMC.rename(bakPath.c_str(), path.c_str());
    }
    (void)SD_MMC.remove(tmpPath.c_str());
    outErrCode = "IO_ERROR";
    outErrMsg = "Failed to commit temporary file";
    return false;
  }

  // 6. Clean up <path>.bak after successful commit.
  if (movedOriginalToBak && SD_MMC.exists(bakPath.c_str())) {
    (void)SD_MMC.remove(bakPath.c_str());
  }

  if (path == kConfigPath) {
    loadConfigLocked();
  } else {
    scanCatalogLocked();
  }
  return true;
}

bool StorageManager::deleteFileSafe(const std::string& path,
                                    std::string& outErrCode,
                                    std::string& outErrMsg) {
  outErrCode.clear();
  outErrMsg.clear();

  if (!sdHealthy()) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }
  if (path == kConfigPath || path == MEDIA_MARKER_PATH) {
    outErrCode = "PROTECTED_PATH";
    outErrMsg = "Protected system file cannot be deleted";
    return false;
  }
  if (!isDeletablePath(path)) {
    outErrCode = "INVALID_PATH";
    outErrMsg = "Path is not deletable";
    return false;
  }

  std::lock_guard<std::mutex> busLock(sdBusMu_);
  if (!sdHealthy() || rawSdActive_) {
    outErrCode = "SD_UNAVAILABLE";
    outErrMsg = "microSD unavailable";
    return false;
  }
  if (!SD_MMC.exists(path.c_str())) {
    outErrCode = "FILE_NOT_FOUND";
    outErrMsg = "File not found: " + path;
    return false;
  }
  if (!SD_MMC.remove(path.c_str())) {
    outErrCode = "IO_ERROR";
    outErrMsg = "Failed to delete file";
    return false;
  }

  scanCatalogLocked();
  return true;
}

bool StorageManager::saveConfigAtomic(const AppConfig& cfg,
                                      std::string& outErrCode,
                                      std::string& outErrMsg) {
  const std::string json = serializeAppConfigJson(cfg);
  return writeFileAtomic(kConfigPath, json, outErrCode, outErrMsg);
}

void StorageManager::setRequireConfirmTapRuntime(bool enabled) {
  config_.requireConfirmTap = enabled;
}

void StorageManager::enterSdFault(const char* statusText) {
  mscWritable_.store(false, std::memory_order_release);
  sdHealthy_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  notifyHostMediaRemoved();
  {
    std::lock_guard<std::mutex> busLock(sdBusMu_);
    unmountRawSdLocked();
  }
  sdStatusText_ = statusText;
  config_ = defaultAppConfig();
  catalog_.clear();
  if (modeCtrl_ != nullptr) {
    modeCtrl_->setSdFault();
  }
}

void StorageManager::loadConfigLocked() {
  config_ = defaultAppConfig();
  std::string json;
  if (!readBoundedFile(kConfigPath, MAX_EDITABLE_FILE_BYTES, json)) {
    return;
  }
  AppConfig parsed{};
  std::string err;
  if (parseAppConfigJson(json, parsed, err)) {
    config_ = parsed;
  }
}

void StorageManager::scanCatalogDirLocked(const std::string& absDir,
                                          const std::string& relPrefix,
                                          size_t depth) {
  if (catalog_.size() >= kMaxCatalogEntries || depth > kMaxScriptSubdirDepth) {
    return;
  }

  File dir = SD_MMC.open(absDir.c_str(), FILE_READ);
  if (!dir || !dir.isDirectory()) {
    if (dir) {
      dir.close();
    }
    return;
  }

  std::vector<std::string> childDirs;
  while (catalog_.size() < kMaxCatalogEntries) {
    File entry = dir.openNextFile(FILE_READ);
    if (!entry) {
      break;
    }
    const bool isDir = entry.isDirectory();
    const std::string base = extractBasename(entry.name());
    const uint32_t sizeBytes = static_cast<uint32_t>(entry.size());
    entry.close();

    if (base.empty()) {
      continue;
    }

    if (isDir) {
      if (depth < kMaxScriptSubdirDepth && base.front() != '.' && base.front() != '-') {
        childDirs.push_back(base);
      }
      continue;
    }

    const std::string relPath = relPrefix.empty() ? base : (relPrefix + "/" + base);
    if (!isSupportedScriptFile(relPath)) {
      continue;
    }

    ScriptEntry item = makeDefaultScriptEntry(relPath, sizeBytes);
    const size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
      const std::string sidecarPath = absDir + "/" + base.substr(0, dot) + ".json";
      std::string sidecarJson;
      if (readBoundedFile(sidecarPath.c_str(), MAX_EDITABLE_FILE_BYTES, sidecarJson)) {
        std::string err;
        (void)applySidecarJson(item, sidecarJson, err);
      }
    }

    catalog_.push_back(std::move(item));
  }
  dir.close();

  std::sort(childDirs.begin(), childDirs.end());
  for (const std::string& subName : childDirs) {
    if (catalog_.size() >= kMaxCatalogEntries) {
      break;
    }
    const std::string childAbs = absDir + "/" + subName;
    const std::string childRel = relPrefix.empty() ? subName : (relPrefix + "/" + subName);
    scanCatalogDirLocked(childAbs, childRel, depth + 1U);
  }
}

void StorageManager::scanCatalogLocked() {
  catalog_.clear();
  if (!SD_MMC.exists(kScriptsDir)) {
    return;
  }

  scanCatalogDirLocked(kScriptsDir, "", 0U);

  std::sort(catalog_.begin(), catalog_.end(),
            [](const ScriptEntry& a, const ScriptEntry& b) {
              return a.filename < b.filename;
            });
}

bool StorageManager::prepareMsc(bool writable) {
  msc_.mediaPresent(false);
  mscAttached_.store(false, std::memory_order_release);
  mscWritable_.store(false, std::memory_order_release);
  msc_.vendorID("LILYGO  ");
  msc_.productID(writable ? "ScriptKnife RW  " : "ScriptKnife RO  ");
  msc_.productRevision("1.0 ");
  msc_.onStartStop(&StorageManager::onMscStartStop);
  msc_.onRead(&StorageManager::onMscRead);
  msc_.onWrite(&StorageManager::onMscWrite);

  if (!msc_.begin(sectorCount_, sectorSize_)) {
    msc_.mediaPresent(false);
    mscAttached_.store(false, std::memory_order_release);
    return false;
  }

  // Keep media hidden until caller marks sdHealthy_ and commits target mode.
  msc_.mediaPresent(false);
  return true;
}

int32_t StorageManager::onMscRead(uint32_t lba,
                                  uint32_t offset,
                                  void* buffer,
                                  uint32_t bufsize) {
  StorageManager* self = s_instance_;
  MscCallbackGuard guard(self != nullptr ? self->modeCtrl_ : nullptr);
  if (!guard.entered() ||
      self == nullptr ||
      !self->sdHealthy_.load(std::memory_order_acquire) ||
      !self->mscAttached_.load(std::memory_order_acquire)) {
    return -1;
  }
  if (bufsize == 0) {
    return 0;
  }
  if (buffer == nullptr || self->sectorSize_ == 0) {
    return -1;
  }

  const uint64_t totalBytes =
      static_cast<uint64_t>(self->sectorCount_) * self->sectorSize_;
  const uint64_t startByte =
      static_cast<uint64_t>(lba) * self->sectorSize_ + offset;
  if (startByte >= totalBytes || bufsize > totalBytes - startByte) {
    return -1;
  }

  // Serialize SDMMC transactions against main-loop SD_MMC reads (never acquire
  // ModeController::mu_ while holding sdBusMu_).
  std::lock_guard<std::mutex> busLock(self->sdBusMu_);
  if (!self->sdHealthy_.load(std::memory_order_acquire) ||
      !self->mscAttached_.load(std::memory_order_acquire)) {
    return -1;
  }

  if (self->rawSdActive_) {
    const bool bufAligned = (reinterpret_cast<uintptr_t>(buffer) & 0x3U) == 0U;
    if (offset == 0U && (bufsize % self->sectorSize_) == 0U && bufAligned) {
      const size_t count = static_cast<size_t>(bufsize / self->sectorSize_);
      const esp_err_t res =
          sdmmc_read_sectors(&self->rawCard_, buffer, static_cast<size_t>(lba), count);
      return (res == ESP_OK) ? static_cast<int32_t>(bufsize) : -1;
    }
    return readUnalignedRawSectors(
        &self->rawCard_, self->sectorSize_, startByte, buffer, bufsize);
  }

  if (offset == 0 && (bufsize % self->sectorSize_) == 0) {
    const UINT count = static_cast<UINT>(bufsize / self->sectorSize_);
    const DRESULT res = disk_read(self->pdrv_,
                                  static_cast<BYTE*>(buffer),
                                  static_cast<DWORD>(lba),
                                  count);
    return (res == RES_OK) ? static_cast<int32_t>(bufsize) : -1;
  }

  return readUnalignedSectors(self->pdrv_, self->sectorSize_, startByte, buffer, bufsize);
}

int32_t StorageManager::onMscWrite(uint32_t lba,
                                   uint32_t offset,
                                   uint8_t* buffer,
                                   uint32_t bufsize) {
  StorageManager* self = s_instance_;
  MscCallbackGuard guard(self != nullptr ? self->modeCtrl_ : nullptr);
  if (!guard.entered() ||
      self == nullptr ||
      !self->sdHealthy_.load(std::memory_order_acquire) ||
      !self->mscAttached_.load(std::memory_order_acquire)) {
    return -1;
  }
  if (!self->mscWritable_.load(std::memory_order_acquire)) {
    if (tud_inited()) {
      tud_msc_set_sense(0, SCSI_SENSE_DATA_PROTECT, 0x27, 0x00);
    }
    return -1;
  }
  if (bufsize == 0) {
    return 0;
  }
  if (buffer == nullptr || self->sectorSize_ == 0) {
    return -1;
  }

  const uint64_t totalBytes =
      static_cast<uint64_t>(self->sectorCount_) * self->sectorSize_;
  const uint64_t startByte =
      static_cast<uint64_t>(lba) * self->sectorSize_ + offset;
  if (startByte >= totalBytes || bufsize > totalBytes - startByte) {
    return -1;
  }

  // Clear any prior safe-eject state before acquiring sdBusMu_ (preserving lock order).
  if (self->modeCtrl_ != nullptr) {
    self->modeCtrl_->clearHostSafeEject();
  }

  std::lock_guard<std::mutex> busLock(self->sdBusMu_);
  if (!self->sdHealthy_.load(std::memory_order_acquire) ||
      !self->mscAttached_.load(std::memory_order_acquire) ||
      !self->mscWritable_.load(std::memory_order_acquire) ||
      !self->rawSdActive_) {
    return -1;
  }

  const bool bufAligned = (reinterpret_cast<uintptr_t>(buffer) & 0x3U) == 0U;
  if (offset == 0U && (bufsize % self->sectorSize_) == 0U && bufAligned) {
    const size_t count = static_cast<size_t>(bufsize / self->sectorSize_);
    const esp_err_t res =
        sdmmc_write_sectors(&self->rawCard_, buffer, static_cast<size_t>(lba), count);
    return (res == ESP_OK) ? static_cast<int32_t>(bufsize) : -1;
  }

  return writeUnalignedRawSectors(
      &self->rawCard_, self->sectorSize_, startByte, buffer, bufsize);
}

bool StorageManager::onMscStartStop(uint8_t powerCondition,
                                    bool start,
                                    bool loadEject) {
  StorageManager* self = s_instance_;
  if (self != nullptr) {
    self->lastStartStopPower_.store(powerCondition, std::memory_order_release);
    self->lastStartStopStart_.store(start, std::memory_order_release);
    self->lastStartStopLoadEject_.store(loadEject, std::memory_order_release);
    self->startStopCount_.fetch_add(1U, std::memory_order_acq_rel);

    if (self->modeCtrl_ != nullptr) {
      if (!start && loadEject) {
        self->modeCtrl_->onHostSafeEject();
        if (self->mscWritable_.load(std::memory_order_acquire)) {
          // Unload writable LUN immediately upon host safe-eject so no stray
          // post-eject sector writes can occur before the user reclaims to RUN.
          self->mscWritable_.store(false, std::memory_order_release);
          self->mscAttached_.store(false, std::memory_order_release);
          self->msc_.mediaPresent(false);
          notifyHostMediaRemoved();
        }
      } else if (start && self->mscAttached_.load(std::memory_order_acquire)) {
        self->modeCtrl_->clearHostSafeEject();
      }
    }
  }
  return true;
}
