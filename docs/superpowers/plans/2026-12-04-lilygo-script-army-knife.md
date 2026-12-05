# LilyGO Script Army Knife Implementation Plan (Rev 2)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a standalone LILYGO T-Dongle-S3 firmware, offline Web Bluetooth PWA, and microSD script kit staged across four hardware-gated milestones — starting with a read-only end-to-end hardware smoke test (`type_test_label`) before adding BLE editing, attended Windows/Linux scripts, and gated writable USB storage.

**Architecture:** All pure C++ logic lives in a hardware-independent PlatformIO library (`firmware/lib/sak_core/`) linked directly into both the host native Unity test runner (`[env:native]`) and the ESP32-S3 firmware (`[env:lilygo-t-dongle-s3]`). BLE (`NimBLE-Arduino@1.4.2`, 20-byte baseline framing, non-blocking bounded TX pacer, local 60 s pairing window, single controlling session) calls a transport-agnostic `ActionDispatcher` (ready for a future MQTT adapter without duplicating confirmation, abort, or the single-run lock). A zero-build static PWA (`pwa/`) communicates via Web Bluetooth, installs from a trusted HTTPS origin on Android for offline use, and shares binary framing vectors with the C++ test suite.

**Tech Stack:** PlatformIO Core 6.2.0 (`espressif32 @ ^6.9.0` + `platform = native`), Arduino-ESP32, `h2zero/NimBLE-Arduino@1.4.2`, `bblanchon/ArduinoJson@^7.1.0`, `bodmer/TFT_eSPI@^2.5.43`, TinyUSB (`USBHIDKeyboard`, `USBMSC`), Vanilla ES Modules + Web Bluetooth + Service Worker PWA, Unity (`pio test -e native`), Node test runner (`node --test`), Python `unittest` + PowerShell AST parser.

**Spec:** [2026-12-04-lilygo-script-army-knife-design.md](file:///c:/Users/Colli/Documents/ESP32-Projects/lilygo-script-army-knife/docs/superpowers/specs/2026-12-04-lilygo-script-army-knife-design.md)

---

## Global Constraints

- Standalone project root: `C:\Users\Colli\Documents\ESP32-Projects\lilygo-script-army-knife\` (zero shared code, configs, or artifacts with other projects in `ESP32-Projects`).
- Hardware: LILYGO T-Dongle-S3 (`ESP32-S3`, 16 MB Flash, 512 KB SRAM, **no external PSRAM**, `ARDUINO_USB_MODE=0`, `ARDUINO_USB_CDC_ON_BOOT=0`).
- Target GPIO pinout (verify on physical board in Gate 1): ST7735S (`ST7735_GREENTAB160x80`, 80×160) MOSI=3, SCLK=5, CS=4, DC=2, RST=1, BL=38 (**active-LOW**: `LOW` = ON); SD_MMC 4-bit CLK=12, CMD=16, D0=14, D1=17, D2=21, D3=18; APA102 DI=40, CI=39; Button=GPIO0 (active-LOW).
- BLE Security & UUIDs: Service `4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00`, `CTRL_TX` `4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00` (`WRITE | WRITE_ENC | WRITE_AUTHEN`), `CTRL_RX` `4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00` (`NOTIFY | READ_ENC | READ_AUTHEN`), `BLE_HS_IO_DISPLAY_ONLY`, `setSecurityAuth(true, true, true)`, `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`. Pairing window is **closed by default** and opens for 60 s via local GPIO0 hold (`2.5–4.5 s`).
- Separated limits: `BLE_BASELINE_CHUNK_BYTES = 20` (4-byte header + 16-byte payload), `MAX_WIRE_MESSAGE_BYTES = 4096` (M1) / `24576` (M2+), `MAX_EDITABLE_FILE_BYTES = 12288`, `MAX_HID_B64_SCRIPT_BYTES = 4096`, `MAX_TEST_LABEL_BYTES = 64`, `BLE_REASSEMBLY_TIMEOUT_MS = 5000`, `BLE_TX_QUEUE_MAX_EVENTS = 4`.
- HID & elevation rules: Elevation defaults to manual operator approval; **opt-in automatic UAC approval (`autoApproveUac`, default OFF)** is allowed in **Milestone 3 only** for explicitly allowlisted Windows admin catalog scripts (`run_catalog_script`), never for standalone commands (`send_uac_yes` / remote UI button remain excluded), `type_test_label`, `quick_type`, or MQTT group runs. Opt-in runs must show the action name + `"Includes automatic UAC approval"` in PWA & LCD, require a fresh physical button press, perform at most **one** approval attempt (`Alt+Y` after `uacDelayMs`, never retry blindly), cancel any unsent approval keystroke on abort/disconnect, and report `approval_keystroke_sent` separately from `hid_reports_sent` and host-confirmed results. `appendEnter` is explicit and independent of `keepOpen`. Multiline input rejected in M1 and opt-in (`allowMultiline: true`) in M3+ with trailing `\n` stripped unless `appendEnter: true`.
- Disconnect, queueing & button safety invariant: Keep all HID and `ActionDispatcher` state changes strictly on the main loop. Tag every queued main-loop command with its `sessionId`, discard queued commands on disconnect, and recheck `sessionId` before dispatch. Always call `Keyboard.releaseAll()` on completion, abort, timeout, and disconnect; never resume or replay cancelled runs on reconnect. A GPIO0 button already held when `awaiting_button` starts must be released before a fresh press can confirm.
- Storage invariants: No concurrent host+ESP32 writes. Publish new mode only **after** storage transition succeeds. Block & drain in-flight MSC callbacks before transitions. `USB_WRITE` requires verified host safe-eject handoff (`onStartStop`) and remains unavailable on any OS where safe handoff cannot be verified.
- Hardened script rules (M3+): Windows drive actions require both matching `volumeLabel` AND `/.scriptknife-media.json` marker, fail on 0 or >1 matching volumes, and **never** inject default `-ExecutionPolicy Bypass`. Linux `hid_b64` uses `mktemp` + `trap 'rm -f "$f"' EXIT` + `chmod 700` (no fixed `/tmp` path).

## Verification Layers & Host Prerequisites

Every task explicitly labels which verification layer it runs:
1. **Executed Native C++ Unit Tests (`pio test -d firmware -e native`)** — Compiles and executes real production code from `firmware/lib/sak_core/src/*.cpp` on the host CPU.
2. **Executed JS Behavioral Tests (`node --test tests/js/ble_protocol.test.mjs`)** — Executes real `pwa/ble-protocol.js` ES module against shared vectors (`tests/vectors/ble_framing_vectors.json`).
3. **Executed Artifact / PowerShell AST Tests (`python -m unittest tests/test_project_artifacts.py`)** — Validates JSON schemas, Service Worker asset cache completeness, and PowerShell AST syntax/param parity.
4. **Compile-Only Cross-Build (`pio run -d firmware -e lilygo-t-dongle-s3`)** — Cross-compiles the ESP32-S3 ELF and reports Flash/SRAM usage (**does not execute code**).
5. **Hardware Acceptance Matrix (Gates 1–4)** — Physical checks on T-Dongle-S3 + Android Chrome + Windows/Linux PCs (**all marked `PENDING` until physically observed**).

> **Host Test Prerequisites (Observed on Current Windows Machine):** PlatformIO Core 6.2.0 (`C:\Users\Colli\AppData\Local\uv\cache\archive-v0\7vFWOFrEkmDdZvX3\Scripts\pio.exe`) and Python 3.12 are installed, while native Windows `gcc`/`g++` and `node` are not yet installed. Before executing Task 1's `[env:native]` tests and Task 5's `node --test` suite on Windows, install both via:
> `winget install -e --id BrechtSanders.WinLibs.POSIX.UCRT` and `winget install -e --id OpenJS.NodeJS.LTS` (or run the native/Node commands inside WSL if `g++` and `node` are installed there).

## Review Focus

1. **20-byte baseline fragmentation, exact wire/file limits, escaped JSON, missing/out-of-order chunks, timeout & disconnect recovery:** Both C++ (`sak_core`) and JS (`pwa/ble-protocol.js`) must pass the exact same shared vector suite — pinned in **Task 1** (`[env:native]`), **Task 5** (`node --test`), and **Task 7** (`node --test`).
2. **BLE disconnect (including queued commands before dispatch) + already-held GPIO0 button on confirmation:** Disconnecting must discard queued `submit_action` commands tagged with that `sessionId`, cancel active/awaiting runs, call `releaseAll()`, and never replay on reconnect; an already-held GPIO0 button when `awaiting_button` starts must be released before a fresh press can confirm — pinned in **Task 2** (`[env:native]`), **Task 4**, and **Gate 1** (hardware).
3. **Default multiline / Enter safety & opt-in M3 auto-UAC guardrails:** Default actions reject `\r`/`\n` and never emit `KEY_RETURN`; M3 opt-in multiline strips trailing newlines; M3 opt-in auto-UAC defaults OFF, requires allowlisted Windows admin catalog script + fresh physical button confirm + PWA/LCD disclosure, allows at most one `Alt+Y` attempt (never retries), cancels unsent `Alt+Y` on abort/disconnect, and blocks Quick Type / MQTT group runs — pinned in **Task 2** (`[env:native]`), **Task 8** (`[env:native]`), and **Gate 3** (attended Windows test).
4. **Windows media marker ambiguity & PowerShell/cmd/POSIX sanitization:** Zero or >1 volumes matching `/.scriptknife-media.json` + label must fail clearly; no default `-ExecutionPolicy Bypass`; quotes/spaces escape cleanly in `.ps1`, metacharacters fail in `.bat`, and Linux uses `mktemp` — pinned in **Task 8** (`[env:native]`).
5. **Storage mode transition failure & interrupted writes:** Publishing a mode before transition succeeds, leaving `.tmp` artifacts on BLE edit disconnect, or reclaiming `USB_WRITE` without host safe-eject must all be blocked or cleanly recovered into `RUN` / `SD_FAULT` — pinned in **Task 2**, **Task 6**, and **Task 10** (`[env:native]`) plus **Gates 2 & 4** (spare SD card).

---

## Milestone Order

| Milestone | Scope | Tasks | Acceptance Gate |
| :--- | :--- | :--- | :--- |
| **Milestone 1** | Read-only hardware smoke test: T-Dongle-S3 + Android Chrome offline PWA (HTTPS) + Windows test PC (`type_test_label`, physical confirm/abort, disconnect cancel/no-replay, absent/unreadable SD) | Tasks 1–5 | **Gate 1** *(Hardware — PENDING)* |
| **Milestone 2** | Safe `BLE_EDIT` (atomic `.tmp` writes, MSC detach/drain, disconnect cleanup, 12 KB file / 24 KB wire limits) + hardware-gated >20-byte MTU upgrade | Tasks 6–7 | **Gate 2** *(Spare SD Card — PENDING)* |
| **Milestone 3** | Attended Windows & Linux script execution: **3a** read-only diagnostics + hardened launchers (marker file, no `ExecutionPolicy Bypass`, `mktemp`), then **3b** state-changing NIC/SMB scripts with preview & preservation | Tasks 8–9 | **Gate 3** *(Attended Win/Linux Hosts — PENDING)* |
| **Milestone 4** | Writable USB Mass Storage (`USB_WRITE`) behind pre-implementation raw-sector & safe-eject hardware spike | Task 10 | **Gate 4** *(Spare SD Card — PENDING)* |

---

## File Structure

```text
lilygo-script-army-knife/
├── .gitignore
├── README.md
├── Flash-TDongleS3.cmd
├── Serve-PWA-Local.cmd
├── firmware/
│   ├── platformio.ini                       # [env:native] + [env:lilygo-t-dongle-s3]
│   ├── lib/
│   │   └── sak_core/                        # Pure C++ (zero Arduino headers) — linked into BOTH native & ESP32-S3!
│   │       ├── library.json
│   │       ├── include/
│   │       │   ├── sak_constants.h          # UUIDs, limits, mode/stage enums
│   │       │   ├── app_config.h             # AppConfig parse/serialize/clamp (incl. M3 uacDelayMs)
│   │       │   ├── ble_framing.h            # 4-byte framing decoder (timeout/errors) + bounded TX pacer
│   │       │   ├── script_catalog.h         # Extension defaults, sidecar parser, path sanitizer
│   │       │   ├── mode_controller.h        # Storage ownership FSM (RUN/TRANSITIONING/BLE_EDIT/USB_WRITE/SD_FAULT)
│   │       │   ├── hid_executor.h           # Non-blocking HidExecutor + mockable HidSink + releaseAll()
│   │       │   ├── action_dispatcher.h      # Transport-agnostic Action Interface (BLE & future MQTT)
│   │       │   └── command_builder.h        # M3: marker-checked Win/PS1, .bat env, Linux mktemp, opt-in multiline
│   │       └── src/
│   │           ├── app_config.cpp
│   │           ├── ble_framing.cpp
│   │           ├── script_catalog.cpp
│   │           ├── mode_controller.cpp
│   │           ├── hid_executor.cpp
│   │           ├── action_dispatcher.cpp
│   │           └── command_builder.cpp
│   ├── include/
│   │   ├── board_pins.h                     # Verified T-Dongle-S3 GPIO pins
│   │   ├── storage_manager.h                # SD_MMC 4-bit + USBMSC + inFlight callback drain + atomic writes
│   │   ├── display_ui.h                     # ST7735S 160x80 pages + passkey/confirm/run/fault overlays
│   │   ├── status_io.h                      # APA102 RGB LED + GPIO0 confirm/abort/pair-window/unbond
│   │   └── ble_service.h                    # NimBLE 1.4.2 server, 60s pairing window, single session, bounded TX
│   ├── src/
│   │   ├── storage_manager.cpp
│   │   ├── display_ui.cpp
│   │   ├── status_io.cpp
│   │   ├── ble_service.cpp
│   │   └── main.cpp
│   └── test/
│       └── test_native_core/
│           └── test_main.cpp                # Executed native Unity tests reading shared JSON vectors
├── pwa/
│   ├── index.html
│   ├── styles.css
│   ├── ble-protocol.js                      # 20-byte baseline framing + Web Bluetooth GATT client
│   ├── app.js                               # Catalog, type_test_label, STOP, M2 Edit Drawer, M3 script forms
│   ├── manifest.webmanifest
│   ├── sw.js                                # Cache-first offline Service Worker
│   └── icon.svg
├── sd-template/
│   ├── .scriptknife-media.json              # Project-specific media marker (M1+)
│   ├── config.example.json
│   └── scripts/
│       ├── sample-readme.txt / .json        # M1 read-only catalog sample
│       ├── win-net-diag.ps1 / .json         # M3a read-only diagnostics
│       ├── linux-net-diag.sh / .json        # M3a read-only diagnostics
│       ├── snippet-sysinfo.txt / .json      # M3a snippet
│       ├── win-set-static-nic.ps1 / .json   # M3b state-changing with preview & preservation
│       └── win-setup-smb-share.ps1 / .json  # M3b state-changing with preview & preservation
└── tests/
    ├── vectors/
    │   └── ble_framing_vectors.json         # Shared C++ & JS framing test vectors
    ├── js/
    │   └── ble_protocol.test.mjs            # Executed Node behavioral tests for pwa/ble-protocol.js
    └── test_project_artifacts.py            # Python unittest: SW/manifest, JSON schemas, PowerShell AST
```

---

## Milestone 1: Hardware Smoke Test & Core Safety Path

### Task 1: Project Scaffold, `sak_core` Native Link Setup, `AppConfig`, `BleFraming` & Shared Vectors

**Files:**
- Create: `.gitignore`
- Create: `firmware/platformio.ini`
- Create: `firmware/include/board_pins.h`
- Create: `firmware/lib/sak_core/library.json`
- Create: `firmware/lib/sak_core/include/sak_constants.h`
- Create: `firmware/lib/sak_core/include/app_config.h`
- Create: `firmware/lib/sak_core/src/app_config.cpp`
- Create: `firmware/lib/sak_core/include/ble_framing.h`
- Create: `firmware/lib/sak_core/src/ble_framing.cpp`
- Create: `firmware/src/main.cpp` (minimal compiling stub until Task 4)
- Create: `tests/vectors/ble_framing_vectors.json`
- Create: `firmware/test/test_native_core/test_main.cpp`

**Interfaces:**
- Consumes: `bblanchon/ArduinoJson@^7.1.0`
- Produces:
  - `sak_constants.h`: `BLE_SERVICE_UUID`, `BLE_CHAR_TX_UUID`, `BLE_CHAR_RX_UUID`, `BLE_BASELINE_CHUNK_BYTES = 20`, `MAX_WIRE_MESSAGE_BYTES_M1 = 4096`, `MAX_WIRE_MESSAGE_BYTES_M2 = 24576`, `MAX_EDITABLE_FILE_BYTES = 12288`, `MAX_HID_B64_SCRIPT_BYTES = 4096`, `MAX_TEST_LABEL_BYTES = 64`, `BLE_REASSEMBLY_TIMEOUT_MS = 5000`, `BLE_TX_QUEUE_MAX_EVENTS = 4`, `MEDIA_MARKER_PATH = "/.scriptknife-media.json"`, `MEDIA_MARKER_VALUE = "lilygo-script-army-knife"`.
  - `struct AppConfig { std::string deviceName; std::string volumeLabel; uint16_t keyDelayMs; uint16_t shellDelayMs; uint16_t uacDelayMs; uint16_t cmdReadyDelayMs; uint16_t lineDelayMs; bool requireConfirmTap; };` *(Note: `uacDelayMs` is unused in Milestone 1 and used only by opt-in M3 auto-UAC.)*
  - `AppConfig defaultAppConfig();`, `bool parseAppConfigJson(const std::string& json, AppConfig& out, std::string& err);`, `std::string serializeAppConfigJson(const AppConfig& cfg);`
  - `enum class FrameFeedStatus { Incomplete, Complete, Error };`
  - `enum class FrameErrorCode { None, Malformed, SeqError, TooLarge, Timeout };`
  - `class BleFrameDecoder`: `explicit BleFrameDecoder(size_t maxWireBytes, uint32_t timeoutMs = BLE_REASSEMBLY_TIMEOUT_MS);`, `void reset();`, `FrameFeedStatus feed(const uint8_t* data, size_t len, uint32_t nowMs, std::string& outMsg, FrameErrorCode& outErr);`, `bool checkTimeout(uint32_t nowMs, FrameErrorCode& outErr);`
  - `std::vector<std::vector<uint8_t>> encodeBleFrames(uint8_t msgId, const std::string& payload, size_t chunkMaxBytes, size_t maxWireBytes);`
  - `class BleTxPacer`: bounded non-blocking sender (`enqueueResponse(msg)`, `enqueueEvent(msg)` with max 4 queued events dropping oldest coalescable event, `bool popNextChunk(uint32_t nowMs, std::vector<uint8_t>& outChunk)`, `void clearOnDisconnect()`).

- [ ] **Step 1: Initialize standalone git repo, `platformio.ini`, `sak_core` library metadata, and `board_pins.h`**

Initialize git in `C:\Users\Colli\Documents\ESP32-Projects\lilygo-script-army-knife`. Configure `firmware/platformio.ini` with:
- `[env:native]`: `platform = native`, `test_framework = unity`, `lib_deps = bblanchon/ArduinoJson@^7.1.0`, `build_flags = -std=gnu++17 -DSAK_NATIVE_TEST=1` (PlatformIO automatically discovers and compiles `firmware/lib/sak_core/src/*.cpp` and links them into the native test binary!).
- `[env:lilygo-t-dongle-s3]`: `platform = espressif32 @ ^6.9.0`, `board = esp32-s3-devkitc-1`, `framework = arduino`, `monitor_speed = 115200`, `lib_deps = h2zero/NimBLE-Arduino@1.4.2`, `bblanchon/ArduinoJson@^7.1.0`, `bodmer/TFT_eSPI@^2.5.43`, plus verified ST7735S `USER_SETUP_LOADED=1`, `TFT_BL=38`, `TFT_BACKLIGHT_ON=LOW`, `ARDUINO_USB_MODE=0`, `ARDUINO_USB_CDC_ON_BOOT=0`, `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`.
Create `firmware/lib/sak_core/library.json` (`"build": { "includeDir": "include", "srcDir": "src" }`), `sak_constants.h`, `board_pins.h`, and stub `firmware/src/main.cpp`.

- [ ] **Step 2: Author shared framing vectors in `tests/vectors/ble_framing_vectors.json` and failing native Unity tests**

Create `tests/vectors/ble_framing_vectors.json` containing concrete test cases consumed by BOTH C++ (`test_main.cpp`) and JS (`ble_protocol.test.mjs`):
1. `single_chunk_20b`: 12-byte JSON fits in 1 frame (`flags = 0x03`, `seq = 0`).
2. `multi_chunk_20b_escaped_json`: JSON containing quotes, backslashes, and Unicode escaped strings split across 20-byte chunks (16-byte payload/chunk).
3. `exact_wire_limit_ok`: payload of exactly `4096` bytes succeeds at `maxWireBytes = 4096`.
4. `wire_limit_exceeded`: payload of `4097` bytes fails with `FRAME_TOO_LARGE`.
5. `missing_chunk_seq_gap`: `seq = 0` followed by `seq = 2` fails with `FRAME_SEQ_ERROR`.
6. `out_of_order_chunk`: `seq = 0`, `seq = 2`, `seq = 1` fails with `FRAME_SEQ_ERROR`.
7. `malformed_short_frame`: 3-byte packet fails with `FRAME_MALFORMED`.
8. `timeout_after_5000ms`: partial frame at `t=1000`, `checkTimeout(6000)` returns `true` (`FRAME_TIMEOUT`) and resets decoder so a subsequent fresh `START` frame succeeds.
9. `disconnect_resets_state`: partial frame followed by `reset()` allows next clean message with `seq = 0`.

Write failing Unity tests in `firmware/test/test_native_core/test_main.cpp` loading `tests/vectors/ble_framing_vectors.json`, plus `test_app_config_defaults_and_clamping` (verifying defaults & clamping including `uacDelayMs` 500..10000 default `1500`) and `test_ble_tx_pacer_bounds_and_pacing` (verifying 1 chunk per pacing interval, max 4 queued events, and `clearOnDisconnect()`).

- [ ] **Step 3: Run native test suite to verify it fails before implementation**

Run (**Executed Native Test**): `pio test -d firmware -e native`
Expected: FAIL with missing `app_config.h` / `ble_framing.h`.

- [ ] **Step 4: Implement `app_config.h/.cpp` and `ble_framing.h/.cpp` inside `firmware/lib/sak_core/`**

Implement config parsing/serialization/clamping (`keyDelayMs` 2..100 default `8`, `shellDelayMs` 100..5000 default `600`, `uacDelayMs` 500..10000 default `1500`, `cmdReadyDelayMs` 100..10000 default `800`, `lineDelayMs` 0..500 default `30`), `BleFrameDecoder` with exact error codes & 5000 ms timeout, `encodeBleFrames`, and `BleTxPacer` (strictly non-blocking, bounded 1 active response + 4 coalescable events, 12 ms chunk pacing).

- [ ] **Step 5: Verify native tests EXECUTE and PASS, and ESP32-S3 compiles**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS (`0 failed`).
- **Compile-Only Cross-Build:** `pio run -d firmware -e lilygo-t-dongle-s3` → Expected: `SUCCESS` (compile-only check).

- [ ] **Step 6: Commit**

```powershell
git add .gitignore firmware/ tests/vectors/ble_framing_vectors.json
git commit -m "feat: scaffold sak_core native library, config, 20B BLE framing, and shared vectors"
```

---

### Task 2: Transport-Agnostic `ActionDispatcher`, `HidExecutor`, Read-Only `ScriptCatalog` & `ModeController`

**Files:**
- Create: `firmware/lib/sak_core/include/script_catalog.h`
- Create: `firmware/lib/sak_core/src/script_catalog.cpp`
- Create: `firmware/lib/sak_core/include/mode_controller.h`
- Create: `firmware/lib/sak_core/src/mode_controller.cpp`
- Create: `firmware/lib/sak_core/include/hid_executor.h`
- Create: `firmware/lib/sak_core/src/hid_executor.cpp`
- Create: `firmware/lib/sak_core/include/action_dispatcher.h`
- Create: `firmware/lib/sak_core/src/action_dispatcher.cpp`
- Modify: `firmware/test/test_native_core/test_main.cpp`

**Interfaces:**
- Consumes: `sak_constants.h`, `AppConfig`
- Produces:
  - `ScriptCatalog`: `isSafeScriptFilename()`, `isSafeEditablePath()` (rejects `..`, backslashes, outside `/config.json` or `/scripts/`), `makeDefaultScriptEntry()`, `applySidecarJson()`, `serializeCatalogJson()`.
  - `enum class DeviceMode { Run, Transitioning, BleEdit, UsbWrite, SdFault };`
  - `class ModeController`: tracks `publishedMode()`, `targetMode()`, `inFlightMscCallbacks()`, `hostSafeEjected()`, `beginTransition(target, isRunActive, err)`, `canCompleteDrain()` (`inFlightMscCallbacks == 0`), `commitTransition(success)` (publishes new mode ONLY on `success == true`; falls back to `SdFault` on remount failure), `onBleDisconnectedDuringEdit()`.
  - `enum class ActionStage { Idle, AwaitingButton, DeliveringShell, ApprovalKeystrokeSent, Typing, HidReportsSent, Aborted, Error };`
  - `enum class TransportOrigin { BleSingleSession, MqttSingle, MqttGroup };`
  - `struct QueuedCommand { uint32_t sessionId; std::string json; };`
  - `class SessionCommandQueue`: main-loop inbound command queue tagged with `sessionId` (`enqueue(sessionId, json)`, `discardSession(sessionId)`, `bool popIfActive(uint32_t activeSessionId, QueuedCommand& out)` — discards stale/mismatched sessions before dispatch).
  - `struct HidSink { virtual void writeChar(char c)=0; virtual void sendEnter()=0; virtual void sendCombo(uint8_t m1, uint8_t m2, uint8_t key)=0; virtual void releaseAll()=0; };`
  - `class HidExecutor`: non-blocking `startSingleLine(text, appendEnter, keyDelayMs, nowMs)`, `startScriptDelivery(...)` (extensible in M3), `abort()`, `tick(nowMs)`, always calling `sink.releaseAll()` on completion, abort, or error.
  - `struct ActionRequest { std::string actionId; uint32_t sessionId; TransportOrigin origin; std::vector<std::pair<std::string, std::string>> params; bool appendEnter; bool allowMultiline; };`
  - `struct ActionEvent { std::string runId; std::string actionId; ActionStage stage; uint8_t percent; bool includesAutoUac; std::string detail; };`
  - `class ActionDispatcher` *(shared by BLE now and future MQTT adapter; called strictly on main loop)*:
    - `bool submitAction(const ActionRequest& req, uint32_t nowMs, bool buttonCurrentlyHeld, std::string& outRunId, std::string& outErr);` (enforces single-run lock, allowlisted `type_test_label` in M1 rejecting `\r`/`\n` and forcing `appendEnter=false`, enters `AwaitingButton` with 15 s timeout and sets `requireReleaseBeforeConfirm = buttonCurrentlyHeld`)
    - `bool updateConfirmButton(bool buttonCurrentlyHeld, uint32_t nowMs);` (if `requireReleaseBeforeConfirm` is true, waits for `buttonCurrentlyHeld == false` first; only a subsequent fresh `false -> true` transition confirms!)
    - `bool abortRun(const std::string& runIdOrEmpty, const std::string& reason);`
    - `void onSessionDisconnected(uint32_t sessionId);` (cancels pending/active run owned by `sessionId`, calls `releaseAll()`, never replays on reconnect)
    - `bool tick(uint32_t nowMs, ActionEvent& outEvent);` (emits `ApprovalKeystrokeSent` [M3], `HidReportsSent`, `Aborted`, progress)

- [ ] **Step 1: Write failing native Unity tests in `firmware/test/test_native_core/test_main.cpp`**

Add executed tests covering:
- `test_type_test_label_happy_path_no_enter`: submits `type_test_label` with `"Hello-Dongle-01"` (`buttonCurrentlyHeld = false`), asserts unique `runId`, stage `AwaitingButton`, zero keystrokes before confirm; triggers fresh press via `updateConfirmButton(true, t)`, ticks to completion, asserts exact chars typed, **`enterCount == 0`**, `releaseAllCount >= 1`, terminal stage **`ActionStage::HidReportsSent`**.
- `test_held_button_must_release_before_confirming`: submits `type_test_label` while `buttonCurrentlyHeld == true` (simulating GPIO0 already held for pairing/bond gesture); ticks with button held (`updateConfirmButton(true, t)`) → asserts still `AwaitingButton` and 0 chars typed; releases button (`updateConfirmButton(false, t)`) → asserts still `AwaitingButton` and 0 chars typed; presses button freshly (`updateConfirmButton(true, t)`) → asserts confirms and types label.
- `test_queued_submit_action_discarded_on_disconnect_before_dispatch`: enqueues `submit_action` (`type_test_label`) into `SessionCommandQueue` tagged with `sessionId = 1`, disconnects `sessionId = 1` (`discardSession(1)` + `onSessionDisconnected(1)`) **before** main-loop dispatch runs, reconnects with `sessionId = 2`, runs main-loop pop (`popIfActive(2, ...)`), and asserts **nothing is dispatched, nothing enters `AwaitingButton`, and nothing types** (also tests stale `sessionId = 1` left in queue is rejected by `popIfActive(2, ...)`).
- `test_type_test_label_rejects_multiline_and_oversize`: rejects `"a\nb"`, `"a\rb"`, `""`, and 65-char label; rejects `appendEnter = true` in M1 `type_test_label`.
- `test_disconnect_during_confirm_and_typing_cancels_no_replay`: disconnects session while `AwaitingButton` → asserts `Aborted`, subsequent fresh button press does nothing, new session never replays old run. Repeats disconnect mid-`Typing` → asserts immediate `releaseAll()`, stops typing remaining chars, no replay on reconnect.
- `test_single_run_lock_and_physical_abort`: rejects second concurrent `submitAction` while busy; pressing abort mid-typing stops remaining chars and calls `releaseAll()`.
- `test_mode_controller_commit_before_publish_and_drain`: asserts `publishedMode()` stays `Run` during `Transitioning`, blocks completion while `inFlightMscCallbacks > 0`, publishes `BleEdit` only after `commitTransition(true)`, and enters `SdFault` on `commitTransition(false)`.
- `test_script_catalog_defaults_and_path_traversal`: verifies defaults (`autoApproveUac == false`) and rejects `../config.json`, `/scripts/../../x.ps1`, backslashes.

- [ ] **Step 2: Run native tests to verify failure**

Run (**Executed Native Test**): `pio test -d firmware -e native`
Expected: FAIL with missing headers.

- [ ] **Step 3: Implement `script_catalog`, `mode_controller`, `hid_executor`, and `action_dispatcher` in `firmware/lib/sak_core/`**

Implement all four pure C++ modules with zero Arduino dependencies. Guarantee `releaseAll()` on every terminal transition in `HidExecutor` and `ActionDispatcher`.

- [ ] **Step 4: Run native tests and verify ALL PASS**

Run (**Executed Native Test**): `pio test -d firmware -e native`
Expected: ALL PASS (`0 failed`).

- [ ] **Step 5: Commit**

```powershell
git add firmware/lib/sak_core/ firmware/test/test_native_core/test_main.cpp
git commit -m "feat: add transport-agnostic ActionDispatcher, HidExecutor, catalog, and mode FSM"
```

---

### Task 3: Read-Only `StorageManager`, LCD UI (`DisplayUi`) & APA102/GPIO0 (`StatusIo`)

**Files:**
- Create: `firmware/include/storage_manager.h`
- Create: `firmware/src/storage_manager.cpp`
- Create: `firmware/include/display_ui.h`
- Create: `firmware/src/display_ui.cpp`
- Create: `firmware/include/status_io.h`
- Create: `firmware/src/status_io.cpp`

**Interfaces:**
- Consumes: `board_pins.h`, `sak_constants.h`, `AppConfig`, `ScriptCatalog`, `ModeController`, `ActionStage`, Arduino `SD_MMC.h`, `USBMSC.h`, `TFT_eSPI.h`
- Produces:
  - `class StorageManager`: `bool begin(ModeController& modeCtrl);` (4-bit `SD_MMC`, loads `/config.json` & `/scripts/`, attaches **read-only** `USBMSC` with atomic `inFlightMscCallbacks` increment/decrement guard around `onRead`, `onWrite` unconditionally returns `-1` in M1; if SD absent or unreadable, sets `ModeController` to `SdFault` without crashing and keeps boot alive), `bool sdHealthy() const;`, `const std::string& sdStatusText() const;`, `const AppConfig& config() const;`, `const std::vector<ScriptEntry>& catalog() const;`.
  - `class DisplayUi`: `begin()` (`GPIO38` active-LOW backlight ON, 160×80 landscape, dirty-flag redraw), `showStatus(...)`, `showInfo(...)`, `showPairingWindow(uint8_t secsLeft, uint32_t passkeyOrZero)`, `showConfirmAction(actionId, preview, includesAutoUac, secsLeft)` (displays `"Includes automatic UAC approval"` when `includesAutoUac == true`), `showRunning(actionId, percent)`, `showSdStatus(statusText)`, `showBondResetCountdown(secsLeft)`, `cycleIdlePage()`.
  - `enum class ButtonEvent { None, ImmediatePress, ShortPress, OpenPairingWindow, BondReset };`
  - `class StatusIo`: bit-banged APA102 on GPIO40/39 (`Advertising`, `PairingWindow`, `Ready`, `AwaitingConfirm`, `Typing`, `EditMode`, `Fault`), debounced GPIO0 handler exposing `bool isButtonHeld() const;` (so `ActionDispatcher` knows whether GPIO0 is already held when `awaiting_button` begins and requires release → fresh press) plus `pollButton(...)` (`ImmediatePress` for abort during active execution; idle `<1s` → `ShortPress`; idle `2.5–4.5s` → `OpenPairingWindow`; idle `>=8s` with 3s countdown → `BondReset`).

- [ ] **Step 1: Implement `storage_manager.h/.cpp` (Milestone 1 read-only path)**

Initialize `SD_MMC` 4-bit on pins 12/16/14/17/21/18. Wrap `USBMSC::onRead` with an atomic RAII counter (`inFlightMscCallbacks`) so later mode transitions can block & drain cleanly. Reject all `onWrite` calls in M1. On absent/unreadable SD, populate `"NO SD CARD"` / `"SD UNREADABLE"`, load `defaultAppConfig()`, leave MSC detached, and return cleanly so BLE + LCD + `type_test_label` stay fully operational.

- [ ] **Step 2: Implement `display_ui.h/.cpp` and `status_io.h/.cpp`**

Ensure `DisplayUi` clearly distinguishes `"HID reports sent"`, `"ABORTED"`, `"NO SD CARD"`, `"PAIR WINDOW 60s"`, the 6-digit passkey, and `"BTN=CONFIRM"` / `"BTN=ABORT"`. Ensure `StatusIo::pollButton` responds within `<15 ms` during typing for immediate physical abort.

- [ ] **Step 3: Compile-only cross-build verification**

Run (**Compile-Only Cross-Build**): `pio run -d firmware -e lilygo-t-dongle-s3`
Expected: `SUCCESS` (compile-only check; does not execute hardware code).

- [ ] **Step 4: Commit**

```powershell
git add firmware/include/storage_manager.h firmware/src/storage_manager.cpp firmware/include/display_ui.h firmware/src/display_ui.cpp firmware/include/status_io.h firmware/src/status_io.cpp
git commit -m "feat: add read-only SD/USBMSC storage manager, ST7735S display UI, and APA102/button IO"
```

---

### Task 4: Non-Blocking `BleService`, Milestone 1 `main.cpp`, Flash Helper & Smoke-Test SD Template

**Files:**
- Create: `firmware/include/ble_service.h`
- Create: `firmware/src/ble_service.cpp`
- Modify: `firmware/src/main.cpp`
- Create: `Flash-TDongleS3.cmd`
- Create: `sd-template/.scriptknife-media.json`
- Create: `sd-template/config.example.json`
- Create: `sd-template/scripts/sample-readme.txt`
- Create: `sd-template/scripts/sample-readme.json`

**Interfaces:**
- Consumes: `BleFrameDecoder`, `BleTxPacer`, `ActionDispatcher`, `StorageManager`, `ModeController`, `DisplayUi`, `StatusIo`, `NimBLE-Arduino@1.4.2`, `USBHIDKeyboard`, `USB`
- Produces:
  - `class BleService`:
    - `void begin(const std::string& deviceName, Callbacks cbs);`
    - `void openPairingWindow(uint32_t nowMs, uint32_t durationMs = 60000);`
    - `bool isPairingWindowOpen(uint32_t nowMs, uint8_t& outSecsLeft) const;`
    - `void queueResponseJson(const std::string& json);`
    - `void queueEventJson(const std::string& json);`
    - `void clearAllBonds();`
    - `void tick(uint32_t nowMs);` (checks RX reassembly timeout, pops at most 1 chunk per pacing interval from `BleTxPacer`, expires 60 s pairing window)

- [ ] **Step 1: Implement `ble_service.h/.cpp`**

Configure `NimBLE-Arduino@1.4.2` with `BLE_HS_IO_DISPLAY_ONLY`, `setSecurityAuth(true, true, true)`, `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1`, and **20-byte baseline chunk size** (`BLE_BASELINE_CHUNK_BYTES`).
- On `onConnect`: store single `activeConnHandle` and bump `sessionId`.
- On `onPassKeyRequest`: if `!pairingWindowOpen`, disconnect client and return 0; otherwise generate 6-digit `esp_random() % 1000000`, invoke LCD passkey callback, and return passkey.
- On `onAuthenticationComplete`: verify `desc->sec_state.encrypted && desc->sec_state.authenticated && desc->sec_state.bonded`; if false, disconnect client immediately; if true and pairing window was open, close pairing window cleanly.
- On `CTRL_TX::onWrite`: reject immediately unless `connAuthenticatedAndBonded == true`; feed `BleFrameDecoder`; push `{ activeSessionId, json }` into the mutex-protected `SessionCommandQueue` (never mutate `ActionDispatcher` or `HidExecutor` inside a NimBLE callback!).
- On `onDisconnect`: reset RX decoder, immediately call `cmdQueue.discardSession(disconnectedSessionId)`, call `txPacer.clearOnDisconnect()`, mark `activeSessionId = 0`, and set an atomic pending-disconnect flag with `disconnectedSessionId` so the **main loop** executes `ActionDispatcher::onSessionDisconnected(disconnectedSessionId)` and `HidExecutor` cleanup on the main loop.
- In `tick(nowMs)` (called on main loop): first process any pending disconnect event; then pop queued commands via `cmdQueue.popIfActive(activeSessionId, cmd)` (rechecking `cmd.sessionId == activeSessionId` before dispatch); check `decoder.checkTimeout(nowMs)` (emit `FRAME_TIMEOUT` if expired); expire pairing window after 60 s; transmit at most 1 chunk from `BleTxPacer` per 12 ms pacing interval via `pRxChar->notify()` (zero blocking `delay()` loops!).

- [ ] **Step 2: Implement Milestone 1 `firmware/src/main.cpp`, `Flash-TDongleS3.cmd`, and smoke-test `sd-template/`**

Wire `StorageManager`, `UsbHidKeyboardSink`, `USB.begin()`, `ActionDispatcher`, `BleService`, `DisplayUi`, and `StatusIo` in `main.cpp`. Keep all `ActionDispatcher` and `HidExecutor` calls strictly on `loop()`. Pass `statusIo.isButtonHeld()` into `ActionDispatcher::submitAction(...)` and feed `statusIo.isButtonHeld()` into `ActionDispatcher::updateConfirmButton(...)` during `awaiting_button` so an already-held GPIO0 button must be released before confirming. Handle Milestone 1 commands (`get_status`, `list_scripts`, `submit_action` for `type_test_label`, `abort_run`, `get_config`) — explicitly omitting any standalone `send_uac_yes` command. Create `Flash-TDongleS3.cmd` (supporting `pio` on PATH or uv path, with GPIO0 Boot-button recovery instructions) and minimal `sd-template/` smoke-test files.

- [ ] **Step 3: Run executed native tests + compile-only ESP32-S3 build and record SRAM/Flash usage**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Compile-Only Cross-Build:** `pio run -d firmware -e lilygo-t-dongle-s3` → Expected: `SUCCESS`; record RAM % and Flash % output (confirm comfortable margin in 512 KB SRAM).

- [ ] **Step 4: Commit**

```powershell
git add firmware/ Flash-TDongleS3.cmd sd-template/
git commit -m "feat: add Milestone 1 NimBLE service, non-blocking TX pacer, main loop, and flash script"
```

---

### Task 5: Offline Web Bluetooth PWA (Milestone 1) & Shared JS Behavioral Tests

**Files:**
- Create: `pwa/ble-protocol.js`
- Create: `pwa/app.js`
- Create: `pwa/index.html`
- Create: `pwa/styles.css`
- Create: `pwa/manifest.webmanifest`
- Create: `pwa/sw.js`
- Create: `pwa/icon.svg`
- Create: `Serve-PWA-Local.cmd`
- Create: `README.md`
- Create: `tests/js/ble_protocol.test.mjs`
- Create: `tests/test_project_artifacts.py`

**Interfaces:**
- Consumes: `tests/vectors/ble_framing_vectors.json`, Milestone 1 BLE UUIDs (`4f9a0001/0002/0003-...`), 20-byte baseline framing, and M1 commands (`get_status`, `list_scripts`, `submit_action`, `abort_run`, `get_config`).
- Produces:
  - `pwa/ble-protocol.js`: exports `BLE_UUIDS`, `BLE_BASELINE_CHUNK_BYTES = 20`, `encodeFrames(msgId, payloadStr, chunkMaxBytes, maxWireBytes)`, `FrameDecoder` (with timeout & error codes), `ScriptKnifeBleClient` (Web Bluetooth transport with clean disconnect cancellation, zero auto-replay on reconnect).
  - Installable offline PWA (`pwa/`) + desktop localhost helper (`Serve-PWA-Local.cmd`) + `README.md` clearly separating **Android HTTPS offline installation** from **desktop `http://localhost`**.

- [ ] **Step 1: Write failing JS behavioral tests (`tests/js/ble_protocol.test.mjs`) and Python artifact tests (`tests/test_project_artifacts.py`)**

- `tests/js/ble_protocol.test.mjs`: imports `encodeFrames`, `FrameDecoder`, and `ScriptKnifeBleClient` directly from `../../pwa/ble-protocol.js` and runs **every vector** in `tests/vectors/ble_framing_vectors.json` (20-byte fragmentation, escaped JSON, exact 4096-byte boundary, 4097-byte rejection, missing chunk seq gap, out-of-order chunk, 5000 ms timeout, disconnect state reset), PLUS a mock GATT test proving an in-flight `submit_action` promise rejects on disconnect and **is never replayed** on reconnect.
- `tests/test_project_artifacts.py`: validates `manifest.webmanifest`, verifies `sw.js` caches every asset in `pwa/`, verifies no standalone `send_uac_yes` command or remote `"Send Alt+Y"` button exists in `pwa/`, and validates `sd-template/` JSON schemas.

- [ ] **Step 2: Run JS and Python tests to verify they fail**

Run:
- **Executed JS Behavioral Tests:** `node --test tests/js/ble_protocol.test.mjs` → Expected: FAIL (module missing).
- **Executed Artifact Tests:** `python -m unittest tests/test_project_artifacts.py -v` → Expected: FAIL (files missing).

- [ ] **Step 3: Implement `pwa/` files, `Serve-PWA-Local.cmd`, and `README.md`**

- `ble-protocol.js`: pure ES module with 20-byte default `chunkMaxBytes`, sequential `writeValueWithResponse` per chunk, exact 4-byte framing, `5000 ms` reassembly timeout, and explicit disconnect cleanup (rejects pending requests; never replays).
- `app.js` / `index.html` / `styles.css`:
  - Connect screen (detects missing `navigator.bluetooth` / insecure origin).
  - Status header (BLE state, Mode badge, SD health banner including `"NO SD CARD"` / `"SD UNREADABLE"`, prominent **STOP** button while active).
  - Read-only MicroSD Catalog list.
  - **`type_test_label` Smoke Test Card:** single-line text input (rejects `\r`/`\n`, max 64 chars), displays `"Will require physical button press on dongle; will NOT press Enter"`, submits `submit_action`, shows `awaiting_button` → `typing` → **`HID reports sent`** (with clear note that STOP halts further dongle typing only). **Zero UAC/Alt+Y UI.**
- `sw.js`: Cache-first Service Worker pre-caching `./`, `./index.html`, `./styles.css`, `./ble-protocol.js`, `./app.js`, `./manifest.webmanifest`, `./icon.svg`.
- `README.md`: Dedicated section for **Android Offline PWA Setup** (hosting `pwa/` on a trusted HTTPS origin such as GitHub Pages or homelab TLS reverse proxy, installing to Home Screen, testing with internet OFF + Bluetooth ON) and a clearly separated section for **Desktop `http://localhost` Development** (`Serve-PWA-Local.cmd`).

- [ ] **Step 4: Run ALL executed host tests (Native C++, Node JS, Python)**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Executed JS Behavioral Tests:** `node --test tests/js/ble_protocol.test.mjs` → Expected: ALL PASS.
- **Executed Artifact Tests:** `python -m unittest tests/test_project_artifacts.py -v` → Expected: ALL PASS.

- [ ] **Step 5: Commit**

```powershell
git add pwa/ Serve-PWA-Local.cmd README.md tests/
git commit -m "feat: add Milestone 1 offline Web Bluetooth PWA, JS framing tests, and docs"
```

---

### Gate 1: Milestone 1 Hardware Acceptance Matrix (REQUIRED BEFORE MILESTONE 2)

> All items below require physical hardware (1× T-Dongle-S3, 1× Android phone with Chrome, 1× Windows test PC, 1× microSD card) and remain **`PENDING`** until physically observed and checked off.

- [ ] **HW-1.1 Board Flash & Hardware Verify (`PENDING`):** Flash via `Flash-TDongleS3.cmd`; confirm ST7735S LCD renders crisp 160×80 text with active-LOW backlight ON (`GPIO38`), APA102 LED shows Dim Cyan advertising, and GPIO0 short-press cycles Idle Page 1 ↔ Page 2.
- [ ] **HW-1.2 Local Pairing Window & Passkey (`PENDING`):** Confirm unbonded phone cannot pair while window is closed; hold GPIO0 (`2.5–4.5 s`) to open 60 s window; pair from Android Chrome using the 6-digit passkey shown on LCD; verify LED turns Solid Green and window closes.
- [ ] **HW-1.3 Unbonded Client Rejection & Single Session (`PENDING`):** Using a second unbonded BLE device/scanner (or after clearing pairing on a test device while window is closed), attempt to write `CTRL_TX` or subscribe to `CTRL_RX` → confirm rejected/disconnected with zero protected responses or HID actions; confirm a second client cannot attach while the controlling session is connected.
- [ ] **HW-1.4 Read-Only SD Catalog & RO USB MSC (`PENDING`):** Copy `sd-template/` to FAT32 microSD; plug into Windows PC; verify drive enumerates **read-only** (file creation attempt on Windows fails cleanly); confirm PWA displays the microSD catalog over the 20-byte BLE baseline.
- [ ] **HW-1.5 `type_test_label` Confirm & No-Enter (`PENDING`):** Manually open Notepad on Windows test PC; trigger `type_test_label` from PWA; verify LCD displays action + `"BTN=CONFIRM"`; confirm zero chars typed before pressing GPIO0; press GPIO0; verify exact single line typed with **no Enter** and PWA reports **`HID reports sent`**.
- [ ] **HW-1.6 Physical Abort Responsiveness (`PENDING`):** Trigger `type_test_label` (60-char label); test (a) remote STOP during `awaiting_button`, (b) physical GPIO0 abort mid-typing → verify typing halts immediately, all keys released (no stuck Shift/modifiers), and PWA shows `aborted`.
- [ ] **HW-1.7 Disconnect Cancel & No Replay (`PENDING`):** Disable Bluetooth on Android phone (a) during `awaiting_button` and (b) mid-typing → verify dongle immediately cancels run, releases all keys, and re-enabling Bluetooth + reconnecting **never resumes or replays** the cancelled action.
- [ ] **HW-1.8 Offline Android HTTPS PWA (`PENDING`):** Load `pwa/` from a trusted HTTPS origin on Android Chrome, tap **Install App**, enable Airplane Mode (Wi-Fi & mobile data OFF) + re-enable **Bluetooth ON**, launch installed PWA from Home Screen, connect to dongle, view catalog, and complete `type_test_label`.
- [ ] **HW-1.9 Absent / Unreadable MicroSD Resilience (`PENDING`):** Boot dongle with no microSD card (and with an unformatted/corrupt spare card); verify LCD displays `"NO SD CARD"` / `"SD UNREADABLE"`, BLE connects normally, and `type_test_label` still works without crashing.

---

## Milestone 2: Safe BLE Editing (`BLE_EDIT`) & Negotiated Frame Size

> **Entry Condition:** All Gate 1 hardware acceptance checks must pass before starting Task 6.

### Task 6: Atomic `BLE_EDIT` Transitions, Separate Wire/File Limits & Disconnect Recovery

**Files:**
- Modify: `firmware/lib/sak_core/include/sak_constants.h` (raise active wire limit to `MAX_WIRE_MESSAGE_BYTES_M2 = 24576`)
- Modify: `firmware/include/storage_manager.h`
- Modify: `firmware/src/storage_manager.cpp`
- Modify: `firmware/src/ble_service.cpp`
- Modify: `firmware/src/main.cpp`
- Modify: `firmware/test/test_native_core/test_main.cpp`

**Interfaces:**
- Consumes: `ModeController`, `ScriptCatalog::isSafeEditablePath`, `AppConfig`
- Produces:
  - `StorageManager`: `bool enterBleEdit(ModeController& modeCtrl, std::string& err);` (sets `Transitioning`, blocks new MSC requests, detaches `mediaPresent(false)`, drains `inFlightMscCallbacks` to 0, opens RW VFS, calls `commitTransition(true)` so `BleEdit` is published only after success), `bool exitBleEditToRun(ModeController& modeCtrl, std::string& err);` (cleans stale `.tmp`, flushes VFS, rescans config/catalog, re-attaches RO MSC, enters `SdFault` on remount failure), `bool writeFileAtomic(path, rawBytes, err)` (enforces `<= MAX_EDITABLE_FILE_BYTES = 12288`, writes `<path>.tmp`, flushes, verifies byte count, renames), `bool deleteFileSafe(path, err)` (blocks deleting `/config.json` and `/.scriptknife-media.json`), `bool saveConfigAtomic(cfg, err)`.
  - BLE commands added: `set_mode` (`RUN` | `BLE_EDIT`), `read_file`, `write_file` (Base64 file payload inside JSON envelope), `delete_file`, `set_config`.

- [ ] **Step 1: Write failing native Unity tests in `firmware/test/test_native_core/test_main.cpp`**

Add tests for:
- `test_ble_edit_limits_separated`: asserts raw file of `12288` bytes Base64-encodes (~16384 bytes) + JSON metadata fits inside `MAX_WIRE_MESSAGE_BYTES_M2 = 24576`, while a `12289`-byte raw file is rejected with `FILE_TOO_LARGE`.
- `test_ble_edit_disconnect_cleanup_and_commit_before_publish`: verifies BLE disconnect during `BLE_EDIT` triggers transition back to `RUN`, refuses to publish `RUN` until remount succeeds, and enters `SdFault` if remount fails.

- [ ] **Step 2: Run native tests to verify failure**

Run (**Executed Native Test**): `pio test -d firmware -e native` → Expected: FAIL.

- [ ] **Step 3: Implement `BLE_EDIT` atomic writes, block-and-drain transitions, and BLE handlers**

Implement `enterBleEdit`, `exitBleEditToRun`, `writeFileAtomic` (`.tmp` + verify + rename, deleting `.tmp` on any failure or disconnect), `deleteFileSafe`, and `saveConfigAtomic`. Wire `set_mode`, `read_file`, `write_file`, `delete_file`, and `set_config` in `main.cpp` (only publishing `mode_changed` after `StorageManager` transition succeeds!).

- [ ] **Step 4: Run native tests + compile-only ESP32-S3 build**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Compile-Only Cross-Build:** `pio run -d firmware -e lilygo-t-dongle-s3` → Expected: `SUCCESS`.

- [ ] **Step 5: Commit**

```powershell
git add firmware/
git commit -m "feat: add Milestone 2 atomic BLE_EDIT mode with callback drain and disconnect recovery"
```

---

### Task 7: PWA Edit Drawer & Hardware-Gated Negotiated Frame Size (>20 Bytes)

**Files:**
- Modify: `pwa/ble-protocol.js`
- Modify: `pwa/app.js`
- Modify: `pwa/index.html`
- Modify: `pwa/styles.css`
- Modify: `tests/vectors/ble_framing_vectors.json`
- Modify: `tests/js/ble_protocol.test.mjs`

**Interfaces:**
- Consumes: Milestone 2 BLE commands (`set_mode`, `read_file`, `write_file`, `delete_file`, `set_config`) and `MAX_EDITABLE_FILE_BYTES = 12288` / `MAX_WIRE_MESSAGE_BYTES_M2 = 24576`.
- Produces: PWA Edit Drawer (create/edit/upload/delete scripts & config in `BLE_EDIT`, clear MSC-detached banner) + opt-in negotiated frame size (`chunkMaxBytes` queried from firmware `get_status`, defaulting safely to `20` unless larger frame mode is verified/enabled).

- [ ] **Step 1: Add failing JS behavioral tests in `tests/js/ble_protocol.test.mjs`**

Add vectors & tests for:
- Exact `12288`-byte file Base64-wrapped inside `24576`-byte wire limit (succeeds) vs `12289`-byte raw file (rejected client-side before sending).
- Larger negotiated `chunkMaxBytes = 180` round-trip and automatic fallback to `20` when negotiated MTU is unknown.
- Edit-mode BLE disconnect cleans up UI state and never replays pending `write_file`.

- [ ] **Step 2: Run JS tests to verify failure**

Run (**Executed JS Behavioral Tests**): `node --test tests/js/ble_protocol.test.mjs` → Expected: FAIL.

- [ ] **Step 3: Implement PWA Edit Drawer & negotiated chunk size support**

Update `ble-protocol.js` and `app.js`/`index.html`/`styles.css` to support entering/exiting `BLE_EDIT`, inline script + sidecar JSON editing, file upload with 12 KB raw check, safe delete (blocking `/config.json` & marker file), and config timing editor.

- [ ] **Step 4: Run ALL host tests**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Executed JS Behavioral Tests:** `node --test tests/js/ble_protocol.test.mjs` → Expected: ALL PASS.
- **Executed Artifact Tests:** `python -m unittest tests/test_project_artifacts.py -v` → Expected: ALL PASS.

- [ ] **Step 5: Commit**

```powershell
git add pwa/ tests/
git commit -m "feat: add Milestone 2 PWA BLE_EDIT drawer and negotiated frame size tests"
```

---

### Gate 2: Milestone 2 Hardware Acceptance Matrix (SPARE MICROSD CARD — REQUIRED BEFORE MILESTONE 3)

- [ ] **HW-2.1 `BLE_EDIT` Round-Trip (`PENDING` — Spare Card):** Enter `BLE_EDIT` from Android PWA; verify Windows cleanly detaches USB drive; create/edit/delete a script over BLE; exit `BLE_EDIT`; verify catalog updates and Windows sees the updated file on the read-only USB drive with zero FAT errors (`chkdsk /f` clean).
- [ ] **HW-2.2 Interrupted Write & Disconnect Recovery (`PENDING` — Spare Card):** Drop Bluetooth mid-`BLE_EDIT` and mid-`write_file`; verify no `.tmp` files remain, original script is intact, dongle automatically returns to `RUN` (re-attaching read-only MSC), and reconnecting shows consistent state.
- [ ] **HW-2.3 Larger Frame Interop Verification (`PENDING`):** Test negotiated >20-byte chunks on Android Chrome + Windows Chrome/Edge against T-Dongle-S3 with a 12 KB file transfer; verify zero dropped chunks and physical abort stays responsive during transfer (keep 20-byte fallback if any target drops frames).

---

## Milestone 3: Attended Windows & Linux Script Execution

> **Entry Condition:** Gate 2 must pass. Always validate on **one attended test machine with a known foreground window** first.

### Task 8: Hardened `CommandBuilder`, Opt-In Multiline Rules & Read-Only Diagnostic Scripts (Milestone 3a)

**Files:**
- Create: `firmware/lib/sak_core/include/command_builder.h`
- Create: `firmware/lib/sak_core/src/command_builder.cpp`
- Modify: `firmware/lib/sak_core/include/action_dispatcher.h`
- Modify: `firmware/lib/sak_core/src/action_dispatcher.cpp`
- Modify: `firmware/lib/sak_core/include/hid_executor.h`
- Modify: `firmware/lib/sak_core/src/hid_executor.cpp`
- Modify: `firmware/src/main.cpp`
- Modify: `pwa/app.js`
- Create: `sd-template/scripts/win-net-diag.ps1` + `.json`
- Create: `sd-template/scripts/linux-net-diag.sh` + `.json`
- Create: `sd-template/scripts/snippet-sysinfo.txt` + `.json`
- Modify: `firmware/test/test_native_core/test_main.cpp`
- Modify: `tests/test_project_artifacts.py`

**Interfaces:**
- Consumes: `AppConfig`, `ScriptEntry`, `sak_constants.h` (`MEDIA_MARKER_PATH`, `MEDIA_MARKER_VALUE`, `MAX_HID_B64_SCRIPT_BYTES = 4096`)
- Produces:
  - `struct BuiltCommand { ShellOpenMode openShell; bool windowsTwoStageCmd; bool requestElevationPrompt; bool autoApproveUac; std::string payloadToType; bool appendEnter; bool allowMultiline; };` *(Note: `autoApproveUac` defaults `false`; allowed ONLY when `entry.os == TargetOs::Windows && entry.admin && entry.autoApproveUac` on an allowlisted `run_catalog_script` and never for `quick_type`, `type_test_label`, or `TransportOrigin::MqttGroup`. When `true`, forces fresh physical button confirmation, displays action name + `"Includes automatic UAC approval"` in PWA & LCD, sends at most one `Alt+Y` after `cfg.uacDelayMs` without retrying, emits `ApprovalKeystrokeSent`, and cancels any unsent `Alt+Y` on abort or disconnect.)*
  - `buildExecutionCommand(entry, cfg, params, scriptContent, out, err)`:
    - Windows `.ps1`: UTF-16LE `-EncodedCommand` locating drive by **both** `VolumeLabel` AND `/.scriptknife-media.json` marker; fails clearly when `matches.Count -eq 0` OR `matches.Count -gt 1`; **no `-ExecutionPolicy Bypass`**; escapes `'` → `''`; omits empty optional params.
    - Windows `.bat`/`.cmd`: `set "NAME=value"` (rejects `" % ! ^ & | < > \r \n`) + PowerShell drive-and-marker lookup failing on 0 or >1 matches.
    - Linux `hid_b64`: enforces `<= 4096` bytes; uses `f=$(mktemp) && trap 'rm -f "$f"' EXIT && chmod 700 "$f" && printf '%s' '<b64>' | base64 -d > "$f" && <ENV_EXPORTS>[sudo ]"$f"` (POSIX `'` → `'\''`, zero fixed `/tmp` path).
    - Explicit `appendEnter` independent of `keepOpen`; explicit opt-in `allowMultiline` (default `false`; when `true`, normalizes `\r\n` → `\n` and strips trailing `\n` so trailing line breaks never unexpectedly submit a command unless `appendEnter: true`).

- [ ] **Step 1: Write failing native Unity tests and PowerShell AST tests**

In `test_main.cpp`, add tests verifying:
- Windows `.ps1` UTF-16LE payload checks `/.scriptknife-media.json`, checks `$m.Count -ne 1` (0 or >1 fail), does **not** contain `ExecutionPolicy` or `Bypass`, escapes `C:\Corp's Share`, and defaults `autoApproveUac == false` (emitting **zero** `Alt+Y` keystrokes even when `admin: true`).
- Opt-in auto-UAC tests:
  - Allowlisted Windows admin catalog script with `autoApproveUac: true` unconditionally enters `AwaitingButton` (requiring a fresh physical button press and setting `event.includesAutoUac == true`), sends **exactly one** `Alt+Y` after `uacDelayMs`, emits `ActionStage::ApprovalKeystrokeSent` separately before `ActionStage::HidReportsSent`, and never retries.
  - Aborting or disconnecting during `uacDelayMs` (before the approval step) cancels the unsent `Alt+Y` (`altYCount == 0`), emits `Aborted`, and calls `releaseAll()`.
  - `quick_type`, `type_test_label`, non-admin scripts, Linux scripts, and `TransportOrigin::MqttGroup` runs unconditionally reject/disallow `autoApproveUac`.
- `.bat` rejects `foo&calc` and `%PATH%`.
- Linux `hid_b64` uses `mktemp` + `trap`, never `/tmp/sak_run.sh`, and rejects `4097`-byte scripts.
- Multiline test: default (`allowMultiline=false, appendEnter=false`) rejects `"echo hi\n"`; `allowMultiline=true, appendEnter=false` with `"line1\nline2\n"` emits exactly ONE `KEY_RETURN` (between `line1` and `line2`) and strips trailing `\n` so `line2` is **not** submitted!
In `tests/test_project_artifacts.py`, add PowerShell AST parsing check (`[System.Management.Automation.Language.Parser]::ParseFile`) for all `.ps1` scripts and sidecar param parity.

- [ ] **Step 2: Run native & Python tests to verify failure**

Run:
- `pio test -d firmware -e native` → Expected: FAIL.
- `python -m unittest tests/test_project_artifacts.py -v` → Expected: FAIL.

- [ ] **Step 3: Implement `command_builder`, opt-in auto-UAC in `ActionDispatcher`/`HidExecutor`, PWA disclosures, and M3a read-only diagnostic scripts**

Ensure `ActionDispatcher` preserves single-run lock, fresh physical button confirmation (mandatory whenever `autoApproveUac: true`), abort/disconnect cancellation of unsent `Alt+Y` + `releaseAll()`, separate `approval_keystroke_sent` and `hid_reports_sent` reporting, and no standalone `send_uac_yes` command. Ensure PWA shows the action name + **`"Includes automatic UAC approval"`** before confirming any opt-in script, renders `appendEnter` explicitly, displays `"Approval keystroke sent"` separately from `"HID reports sent"`, and documents both the UAC limitations (cannot identify dialog/program/elevation success; credential prompts require operator at PC) and the STOP limitation warning.

- [ ] **Step 4: Run ALL host tests + compile-only ESP32-S3 build**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Executed JS Behavioral Tests:** `node --test tests/js/ble_protocol.test.mjs` → Expected: ALL PASS.
- **Executed Artifact / PS1 AST Tests:** `python -m unittest tests/test_project_artifacts.py -v` → Expected: ALL PASS.
- **Compile-Only Cross-Build:** `pio run -d firmware -e lilygo-t-dongle-s3` → Expected: `SUCCESS`.

- [ ] **Step 5: Commit**

```powershell
git add firmware/ pwa/ sd-template/ tests/
git commit -m "feat: add Milestone 3a hardened command builder, opt-in multiline, and read-only diagnostics"
```

---

### Task 9: State-Changing Windows Scripts with Preview & Setting Preservation (Milestone 3b)

**Files:**
- Create: `sd-template/scripts/win-set-static-nic.ps1` + `.json`
- Create: `sd-template/scripts/win-setup-smb-share.ps1` + `.json`
- Modify: `tests/test_project_artifacts.py`
- Modify: `README.md`

**Interfaces:**
- Consumes: Milestone 3a `.ps1` parameter contract (`-ParamName 'value'`).
- Produces: State-changing admin scripts with explicit `-Apply` / interactive preview-before-apply behavior and preservation of unrelated host configuration.

- [ ] **Step 1: Add failing PowerShell AST & contract tests in `tests/test_project_artifacts.py`**

Verify `win-set-static-nic.ps1` and `win-setup-smb-share.ps1` parse cleanly via PowerShell AST, match every `.json` sidecar parameter name, include a `Preview` mode / explicit pre-change summary prompt, and do **not** contain blanket destructive patterns (e.g., removing all IP addresses across interfaces or wiping unrelated shares/DNS servers).

- [ ] **Step 2: Run Python test suite to verify failure**

Run: `python -m unittest tests/test_project_artifacts.py -v` → Expected: FAIL.

- [ ] **Step 3: Implement `win-set-static-nic.ps1`, `win-setup-smb-share.ps1`, sidecars, and README documentation**

- `win-set-static-nic.ps1`: inspects target `InterfaceAlias`, captures current IPv4/gateway/DNS state, prints a **before/after preview table** of the exact change, asks operator to confirm (`Y/N`) unless `-Apply` is passed (default preview-first!), and updates only the specified setting while preserving unrelated interfaces, IPv6 config, and any unspecified DNS/gateway entries.
- `win-setup-smb-share.ps1`: inspects folder & existing shares, prints a **preview** of folder creation / share creation / access grant without altering unrelated shares or existing NTFS ACLs, and prompts before applying.
- Document PowerShell script signing / operator-managed execution policy in `README.md` (since firmware never injects `-ExecutionPolicy Bypass`).

- [ ] **Step 4: Run ALL host verification checks**

Run:
- **Executed Artifact / PS1 AST Tests:** `python -m unittest tests/test_project_artifacts.py -v` → Expected: ALL PASS.
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.

- [ ] **Step 5: Commit**

```powershell
git add sd-template/ tests/test_project_artifacts.py README.md
git commit -m "feat: add Milestone 3b previewed static NIC and SMB share scripts"
```

---

### Gate 3: Milestone 3 Hardware Acceptance Matrix (ATTENDED TEST HOSTS — REQUIRED BEFORE MILESTONE 4)

- [ ] **HW-3.1 Read-Only Windows Diagnostics (`PENDING`):** On one attended Windows test PC with a known foreground window, run `win-net-diag.ps1`; verify drive+marker lookup succeeds, verify removing `.scriptknife-media.json` or attaching a second matching drive fails clearly, and verify no `ExecutionPolicy Bypass` is injected.
- [ ] **HW-3.2 Read-Only Linux Diagnostics (`PENDING`):** On an attended Linux host with a focused terminal, run `linux-net-diag.sh`; verify `mktemp` file is created with `700` permissions, runs, and is removed on exit; verify no fixed `/tmp/sak_run.sh` is used.
- [ ] **HW-3.3 Manual Elevation & Previewed State Changes (`PENDING`):** Run `win-set-static-nic.ps1` and `win-setup-smb-share.ps1` (with default `autoApproveUac: false`) on a test Windows VM/PC; verify zero `Alt+Y` is sent and operator manually approves UAC at the PC, verify preview displays before any modification, verify declining leaves system untouched, and verify applying preserves unrelated NIC/DNS/SMB settings.
- [ ] **HW-3.4 Attended Opt-In Automatic UAC Evaluation (`PENDING` — One Known Windows Test PC):** Test an explicitly allowlisted Windows admin catalog action on one known attended Windows test PC across all four cases, and use the observed results to decide whether automatic UAC approval is reliable enough to keep enabled for that provisioning workflow:
  1. *Expected consent flow (`autoApproveUac: true`):* Confirm PWA and dongle LCD both display the action name and `"Includes automatic UAC approval"`, require a fresh physical button press after the prompt appears, send exactly one `Alt+Y` attempt, and report `"Approval keystroke sent"` separately from `"HID reports sent"`.
  2. *Automatic approval disabled (`autoApproveUac: false`, default):* Confirm no `Alt+Y` is sent and UAC waits for operator approval at the PC.
  3. *Delayed or missing UAC prompt:* Verify the dongle performs at most one attempt (never retries blindly) and document the observed host behavior cleanly.
  4. *Abort or BLE disconnect before approval step:* Trigger physical GPIO0 abort, remote STOP, and BLE disconnect during `uacDelayMs` before `Alt+Y` is sent; verify the pending approval keystroke is cancelled (never sent), all keys are released, and reconnect never replays it.

---

## Milestone 4: Writable USB Mass Storage (`USB_WRITE`) Behind Hardware Gate

> **Entry Condition:** Gate 3 passed AND a **spare microSD card** is used for all spike/acceptance tests.

### Task 10: Pre-Implementation Raw-Sector & Safe-Eject Spike + Gated `USB_WRITE`

**Files:**
- Create: `docs/superpowers/specs/usb-write-hardware-spike.md` (recorded physical spike findings before enabling `USB_WRITE`)
- Modify: `firmware/platformio.ini` (feature flag `-DENABLE_USB_WRITE=0` by default until spike passes)
- Modify: `firmware/lib/sak_core/include/mode_controller.h` + `src/mode_controller.cpp`
- Modify: `firmware/include/storage_manager.h` + `src/storage_manager.cpp`
- Modify: `firmware/src/main.cpp`
- Modify: `pwa/app.js`
- Modify: `firmware/test/test_native_core/test_main.cpp`

**Interfaces:**
- Consumes: `ModeController`, `StorageManager` (`inFlightMscCallbacks` drain), TinyUSB `USBMSC::onStartStop(uint8_t power_condition, bool start, bool load_eject)`
- Produces:
  - Gated `enterUsbWrite` / `exitUsbWriteToRun`: requires verified `hostSafeEjected == true` (observed via `onStartStop(..., start=false, load_eject=true)`) before reclaiming media; refuses reclaim with `"Safely eject drive on PC first"` otherwise; enters `SdFault` on failed remount.

- [ ] **Step 1: Execute Pre-Implementation Hardware Spike (Spare MicroSD Card — REQUIRED BEFORE CODING `USB_WRITE`)**

Verify on physical T-Dongle-S3 running pinned `espressif32 @ ^6.9.0` and record findings in `docs/superpowers/specs/usb-write-hardware-spike.md`:
1. Confirm exact raw sector read/write API when FAT VFS is unmounted (verify whether `SD_MMC.end()` tears down the SDMMC bus vs. using `esp_vfs_fat_sdcard_unmount` + direct `sdmmc_read_sectors`/`sdmmc_write_sectors` on the preserved `sdmmc_card_t*`).
2. Instrument TinyUSB `USBMSC::onStartStop(power_condition, start, load_eject)` and test clicking **"Safely Remove Hardware"** on Windows and `eject`/`udisksctl power-off` on Linux. Record exact callback parameters observed on each OS.
3. **Go / No-Go Rule:** If safe-eject handoff cannot be verified on an OS, keep `USB_WRITE` disabled/unavailable for that OS (do NOT fall back to a fixed-delay flush!).

- [ ] **Step 2: Write failing native Unity tests for `USB_WRITE` safe-eject & recovery in `firmware/test/test_native_core/test_main.cpp`**

Add tests proving:
- `exitUsbWriteToRun` is **refused** while `hostSafeEjected == false` (published mode stays `UsbWrite`).
- Once `onHostSafeEject()` is observed and `inFlightMscCallbacks == 0`, transition drains, remounts, and publishes `Run` only after `commitTransition(true)`.
- Failed remount transitions to `SdFault` (MSC remains detached).

- [ ] **Step 3: Run native tests to verify failure**

Run (**Executed Native Test**): `pio test -d firmware -e native` → Expected: FAIL.

- [ ] **Step 4: Implement gated `USB_WRITE` in `ModeController`, `StorageManager`, `main.cpp`, and `pwa/app.js`**

Implement using the verified raw-sector unmount path from Step 1, guarded by `ENABLE_USB_WRITE`, surfacing clear `"Safely eject drive on PC first"` status in LCD and PWA if reclaimed early.

- [ ] **Step 5: Run ALL host tests + compile-only ESP32-S3 build**

Run:
- **Executed Native C++ Tests:** `pio test -d firmware -e native` → Expected: ALL PASS.
- **Executed JS Behavioral Tests:** `node --test tests/js/ble_protocol.test.mjs` → Expected: ALL PASS.
- **Compile-Only Cross-Build:** `pio run -d firmware -e lilygo-t-dongle-s3` → Expected: `SUCCESS`.

- [ ] **Step 6: Commit**

```powershell
git add docs/superpowers/specs/usb-write-hardware-spike.md firmware/ pwa/
git commit -m "feat: add hardware-gated USB_WRITE mode with verified safe-eject handoff"
```

---

### Gate 4: Milestone 4 Hardware Acceptance Matrix (SPARE MICROSD CARD — `PENDING`)

- [ ] **HW-4.1 Host Safe-Eject Enforcement (`PENDING` — Spare Card):** Enter `USB_WRITE`, write a new script from Windows Explorer; attempt to exit `USB_WRITE` **without** safely ejecting → confirm firmware refuses and warns `"Safely eject drive on PC first"`.
- [ ] **HW-4.2 Clean Handoff & Rescan (`PENDING` — Spare Card):** Click Windows "Safely Remove Hardware"; confirm `onStartStop` triggers clean reclaim, catalog rescans and shows the new script in PWA, and read-only `RUN` mode resumes with zero FAT errors (`chkdsk /f` clean).
- [ ] **HW-4.3 Fault Recovery (`PENDING` — Spare Card):** Simulate unreadable/removed card on remount → confirm firmware enters `SD_FAULT`, keeps MSC detached, stays responsive over BLE/LCD, and does not crash-loop.
