#include "storage_manager.h"

#include <SD_MMC.h>
#include <ff.h>
#include <diskio.h>
#include <driver/sdmmc_host.h>
#include <sdmmc_cmd.h>

#include <algorithm>
#include <cstring>

#include "board_pins.h"
#include "sak_constants.h"

namespace {

constexpr const char* kSdMountPoint = "/sdcard";
constexpr const char* kConfigPath = "/config.json";
constexpr const char* kScriptsDir = "/scripts";
constexpr size_t kMaxCatalogEntries = 128;
constexpr uint16_t kExpectedSectorBytes = 512;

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

}  // namespace

StorageManager* StorageManager::s_instance_ = nullptr;

extern "C" bool tud_msc_is_writable_cb(uint8_t /*lun*/) {
  // Milestone 1 USB Mass Storage is strictly read-only.
  return false;
}

bool StorageManager::begin(ModeController& modeCtrl) {
  s_instance_ = this;
  modeCtrl_ = &modeCtrl;
  sdHealthy_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  sectorSize_ = 0;
  sectorCount_ = 0;
  pdrv_ = 0;
  config_ = defaultAppConfig();
  catalog_.clear();
  msc_.vendorID("LILYGO");
  msc_.productID("ScriptKnife RO");
  msc_.productRevision("1.0");
  msc_.mediaPresent(false);

  if (!SD_MMC.setPins(PIN_SD_CLK, PIN_SD_CMD, PIN_SD_D0, PIN_SD_D1, PIN_SD_D2, PIN_SD_D3)) {
    enterSdFault("SD UNREADABLE");
    return false;
  }

  if (!SD_MMC.begin(kSdMountPoint, false /* mode1bit */, false /* format_if_mount_failed */)) {
    const bool cardPresent = probePhysicalSdCardPresent();
    enterSdFault(cardPresent ? "SD UNREADABLE" : "NO SD CARD");
    return false;
  }

  const sdcard_type_t cardType = SD_MMC.cardType();
  if (cardType == CARD_NONE) {
    SD_MMC.end();
    enterSdFault("NO SD CARD");
    return false;
  }

  const uint64_t cardBytes = SD_MMC.cardSize();
  if (cardBytes == 0) {
    SD_MMC.end();
    enterSdFault("SD UNREADABLE");
    return false;
  }

  File root = SD_MMC.open("/", FILE_READ);
  if (!root || !root.isDirectory()) {
    if (root) {
      root.close();
    }
    SD_MMC.end();
    enterSdFault("SD UNREADABLE");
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
    enterSdFault("SD UNREADABLE");
    return false;
  }

  sectorSize_ = static_cast<uint16_t>(probedSectorSize);
  sectorCount_ = static_cast<uint32_t>(probedSectorCount);

  loadConfig();
  scanCatalog();

  if (!attachReadOnlyMsc()) {
    SD_MMC.end();
    enterSdFault("SD UNREADABLE");
    return false;
  }

  sdHealthy_.store(true, std::memory_order_release);
  sdStatusText_ = "OK";
  return true;
}

void StorageManager::enterSdFault(const char* statusText) {
  sdHealthy_.store(false, std::memory_order_release);
  mscAttached_.store(false, std::memory_order_release);
  msc_.mediaPresent(false);
  sdStatusText_ = statusText;
  config_ = defaultAppConfig();
  catalog_.clear();
  if (modeCtrl_ != nullptr) {
    modeCtrl_->setSdFault();
  }
}

void StorageManager::loadConfig() {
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

void StorageManager::scanCatalog() {
  catalog_.clear();
  if (!SD_MMC.exists(kScriptsDir)) {
    return;
  }

  File dir = SD_MMC.open(kScriptsDir, FILE_READ);
  if (!dir || !dir.isDirectory()) {
    if (dir) {
      dir.close();
    }
    return;
  }

  while (catalog_.size() < kMaxCatalogEntries) {
    File entry = dir.openNextFile(FILE_READ);
    if (!entry) {
      break;
    }
    const bool isDir = entry.isDirectory();
    const std::string filename = extractBasename(entry.name());
    const uint32_t sizeBytes = static_cast<uint32_t>(entry.size());
    entry.close();

    if (isDir || !isSupportedScriptFile(filename)) {
      continue;
    }

    ScriptEntry item = makeDefaultScriptEntry(filename, sizeBytes);
    const size_t dot = filename.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
      const std::string sidecarPath =
          std::string(kScriptsDir) + "/" + filename.substr(0, dot) + ".json";
      std::string sidecarJson;
      if (readBoundedFile(sidecarPath.c_str(), MAX_EDITABLE_FILE_BYTES, sidecarJson)) {
        std::string err;
        (void)applySidecarJson(item, sidecarJson, err);
      }
    }

    catalog_.push_back(std::move(item));
  }
  dir.close();

  std::sort(catalog_.begin(), catalog_.end(),
            [](const ScriptEntry& a, const ScriptEntry& b) {
              return a.filename < b.filename;
            });
}

bool StorageManager::attachReadOnlyMsc() {
  msc_.vendorID("LILYGO");
  msc_.productID("ScriptKnife RO");
  msc_.productRevision("1.0");
  msc_.onStartStop(&StorageManager::onMscStartStop);
  msc_.onRead(&StorageManager::onMscRead);
  msc_.onWrite(&StorageManager::onMscWrite);

  if (!msc_.begin(sectorCount_, sectorSize_)) {
    msc_.mediaPresent(false);
    mscAttached_.store(false, std::memory_order_release);
    return false;
  }

  mscAttached_.store(true, std::memory_order_release);
  msc_.mediaPresent(true);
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

int32_t StorageManager::onMscWrite(uint32_t /*lba*/,
                                   uint32_t /*offset*/,
                                   uint8_t* /*buffer*/,
                                   uint32_t /*bufsize*/) {
  // Strictly read-only in Milestone 1.
  return -1;
}

bool StorageManager::onMscStartStop(uint8_t /*powerCondition*/,
                                    bool start,
                                    bool loadEject) {
  StorageManager* self = s_instance_;
  if (self != nullptr && self->modeCtrl_ != nullptr) {
    if (!start && loadEject) {
      self->modeCtrl_->onHostSafeEject();
    } else if (start) {
      self->modeCtrl_->clearHostSafeEject();
    }
  }
  return true;
}
