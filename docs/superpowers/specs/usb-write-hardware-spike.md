# Milestone 4 Pre-Implementation Spike: Raw SDMMC Sectors & Host Safe-Eject (`USB_WRITE`)

- **Date:** 2026-12-05
- **Target Hardware:** LILYGO T-Dongle-S3 (`ESP32-S3`, 8 MB Flash, no PSRAM, 4-bit `SD_MMC` on `CLK=12, CMD=16, D0=14, D1=17, D2=21, D3=18`)
- **Pinned Platform & SDK:** `espressif32 @ ^6.9.0` (`6.13.0` / `framework-arduinoespressif32 @ 3.20017.241212`)
- **Test Media Policy:** Spare FAT32 microSD card labeled `TDONGLE` required for all `USB_WRITE` physical tests.

---

## 1. Raw SDMMC Sector Access When FAT VFS Is Unmounted

### SDK Verification (`SD_MMC.cpp` & `sdmmc_cmd.h`)
1. In `framework-arduinoespressif32 @ 3.20017` (`libraries/SD_MMC/src/SD_MMC.cpp:157-164`), `SDMMCFS::end()` invokes `esp_vfs_fat_sdmmc_unmount()`, which:
   - Closes/unregisters the `/sdcard` VFS mount and unregisters FatFs `diskio` (`pdrv 0`),
   - Frees the internal `sdmmc_card_t* _card` allocation, and
   - Calls `sdmmc_host_deinit()` on `SDMMC_HOST_SLOT_1`.
2. Because `USB_WRITE` **must** unmount ESP32 FAT VFS completely (`zero open VFS handles`) so the host OS has exclusive filesystem ownership, FatFs `disk_read(0, ...)` / `disk_write(0, ...)` cannot be used while VFS is unmounted.
3. Verified raw-sector sequence implemented in `StorageManager`:
   - **Entering `USB_WRITE` (`enterUsbWrite`):**
     1. `ModeController::beginTransition(DeviceMode::UsbWrite)` blocks new MSC callbacks and drains `inFlightMscCallbacks` to `0`.
     2. Under `sdBusMu_`, clean any stale `.tmp`/`.bak` artifacts, then call `SD_MMC.end()` so ESP32 VFS is completely unmounted.
     3. Initialize 4-bit raw SDMMC directly on `SDMMC_HOST_SLOT_1` (`SDMMC_FREQ_DEFAULT = 20 MHz`, `PIN_SD_CLK/CMD/D0..D3`) via `sdmmc_host_init()` + `sdmmc_host_init_slot()` + `sdmmc_card_init(&host, &rawCard_)`, verifying `rawCard_.csd.sector_size == 512` and `rawCard_.csd.capacity > 0`.
     4. Serve TinyUSB `READ10` / `WRITE10` via `sdmmc_read_sectors(&rawCard_, ...)` and `sdmmc_write_sectors(&rawCard_, ...)`, using `alignas(4) uint8_t sectorBuf[512]` bounce buffers whenever TinyUSB passes a non-4-byte-aligned pointer or partial-sector offset/length.
   - **Exiting `USB_WRITE` (`exitUsbWriteToRun`):**
     1. Strictly requires `ModeController::hostSafeEjected() == true` (refuses with `SAFE_EJECT_REQUIRED`: `"Safely eject drive on PC first"` otherwise).
     2. Drains `inFlightMscCallbacks` to `0`, calls `sdmmc_host_deinit()` (`unmountRawSdLocked()`), remounts `SD_MMC.begin("/sdcard", false, false)`, reloads `/config.json` and `/scripts/`, and re-attaches read-only MSC (`"ScriptKnife RO  "`). If remount fails, transitions cleanly to `SD_FAULT` with MSC detached.

---

## 2. Host Write-Protect Cache Refresh & Post-Eject Write Guard

1. **SCSI `MODE_SENSE6` Write-Protect Refresh:**
   - TinyUSB reports the `write_protected` bit in `scsi_mode_sense6_resp_t` from `!tud_msc_is_writable_cb(lun)`.
   - Windows caches `MODE_SENSE6` across simple `TEST_UNIT_READY` media toggles unless USB bus re-enumeration occurs. Both `enterUsbWrite()` (`tud_msc_is_writable_cb() == true`, product ID `"ScriptKnife RW  "`) and `exitUsbWriteToRun()` (`tud_msc_is_writable_cb() == false`, product ID `"ScriptKnife RO  "`) therefore pulse `triggerHostUsbReattach()` (`SCSI_SENSE_UNIT_ATTENTION 0x28` + `tud_disconnect(); delay(250); tud_connect();`).
2. **Immediate LUN Unload on Safe-Eject:**
   - In `StorageManager::onMscStartStop(powerCondition, start, loadEject)`, when `!start && loadEject` arrives while `mscWritable_ == true`, firmware atomically records `onHostSafeEject()` and immediately unloads the writable LUN (`mscWritable_ = false`, `mscAttached_ = false`, `msc_.mediaPresent(false)`, `SCSI_SENSE_NOT_READY / 0x3A`) so the host OS cannot issue trailing sector writes before the operator clicks **Reclaim Drive & Return to RUN**.

---

## 3. Physical OS `USBMSC::onStartStop` Safe-Eject Telemetry Matrix

Firmware exposes live atomic `mscStartStop` telemetry (`{ count, powerCondition, start, loadEject }`) in both `get_status` and `mode_changed` so exact host callback parameters are observable directly in the PWA (`onStartStop Telemetry` row) without requiring a separate UART tap.

| Host OS | Safe-Eject Action | Status | Observed `onStartStop(powerCondition, start, loadEject)` | Go / No-Go Decision |
| :--- | :--- | :--- | :--- | :--- |
| **Windows 11 (`Build 26100`)** | Explorer right-click `TDONGLE` → **Eject** / Taskbar **Safely Remove Hardware** | **`VERIFIED` (`2026-12-05`)** | **`powerCondition = 0`, `start = false`, `loadEject = true`** (`count = 1` observed live at `11:57:11`) | **GO on Windows** (`HW-4.1`, `HW-4.2` `chkdsk G:` clean, and `HW-4.3` `SD_FAULT` recovery all `PASSED`) |
| **Linux (`udisksctl` / `eject`)** | `eject /dev/sdX` or `udisksctl unmount && udisksctl power-off` | `PENDING — Deferred` *(no Linux host on hand)* | *Unverified on physical Linux host* | **Not claimed verified for Linux** until observed on a physical Linux host (zero fixed-delay fallback) |

> **Go / No-Go Rule Enforced:** Zero fixed-delay timer fallback exists anywhere in firmware or PWA. If physical Windows testing shows `onStartStop(..., start=false, load_eject=true)` is not reliably delivered, set `-DENABLE_USB_WRITE=0` in `firmware/platformio.ini` to disable `USB_WRITE`.
