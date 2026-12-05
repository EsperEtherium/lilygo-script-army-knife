# LilyGO Script Army Knife

Standalone ESP32-S3 USB HID + Read-Only microSD firmware and zero-build Offline Web Bluetooth PWA for the **LILYGO T-Dongle-S3** (**Milestone 1: Hardware Smoke Test**).

> **Safety & Milestone 1 Scope:** Milestone 1 exposes read-only microSD catalog browsing (`list_scripts`), read-only USB Mass Storage, device status/config queries (`get_status`, `get_config`), remote `abort_run`, and one physically confirmed single-line smoke-test action (`type_test_label`, no Enter). There is **no** standalone `send_uac_yes` command or remote `"Send Alt+Y"` control anywhere in the firmware or PWA.

---

## 1. Hardware & Pin Mapping (LILYGO T-Dongle-S3)

*Target pinout pending Gate 1 verification on physical hardware (`firmware/include/board_pins.h`):*

| Subsystem | Pins | Notes |
| :--- | :--- | :--- |
| **MCU / USB** | ESP32-S3, `GPIO19` (`D-`), `GPIO20` (`D+`) | 16 MB Flash, 512 KB SRAM, no PSRAM, `ARDUINO_USB_MODE=0`, `ARDUINO_USB_CDC_ON_BOOT=0` |
| **0.96" ST7735S LCD** | `MOSI=3`, `SCLK=5`, `CS=4`, `DC=2`, `RST=1`, `BL=38` | `80x160` (`ST7735_GREENTAB160x80`), **active-LOW** backlight (`LOW` = ON) |
| **Hidden microSD (4-bit `SD_MMC`)** | `CLK=12`, `CMD=16`, `D0=14`, `D1=17`, `D2=21`, `D3=18` | Mounted read-only in Milestone 1 |
| **APA102 RGB LED** | `DI=40`, `CI=39` | Bit-banged status indicator |
| **User / Boot Button** | `GPIO0` (active-LOW) | Confirm, abort, page cycle, pairing window, bond reset |

---

## 2. MicroSD Card Preparation

1. Format a microSD card as **FAT32**.
2. Set the volume label to **`TDONGLE`** (matches `volumeLabel` in `sd-template/config.example.json`).
3. Copy the **contents** of `sd-template/` to the root of the microSD card:
   - `/.scriptknife-media.json` (`{"marker": "lilygo-script-army-knife", "schema": 1}`)
   - `/config.example.json` (optionally copy/rename to `/config.json` to customize settings)
   - `/scripts/sample-readme.txt` and `/scripts/sample-readme.json`
4. Insert the microSD card into the T-Dongle-S3 slot.

> **No-SD Resilience:** If no microSD card is inserted or the card is unreadable, the firmware enters `SD_FAULT` (`"NO SD CARD"` or `"SD UNREADABLE"` on the LCD and PWA), keeps USB MSC detached, and keeps BLE, LCD, GPIO0 controls, and `type_test_label` operational.

---

## 3. Flashing Firmware (`Flash-TDongleS3.cmd`)

Run from the repository root (optionally pass the COM port, e.g. `Flash-TDongleS3.cmd COM5`):

```cmd
Flash-TDongleS3.cmd
```

Because TinyUSB HID/MSC uses `ARDUINO_USB_MODE=0` and `ARDUINO_USB_CDC_ON_BOOT=0`, automatic serial DTR/RTS reset is inactive during normal operation. If upload cannot auto-sync:

1. Unplug the LILYGO T-Dongle-S3 from USB.
2. Press and **hold** the `GPIO0` (`BOOT`) button.
3. Plug the dongle into USB while still holding `GPIO0`.
4. Hold for ~1 second, then release `GPIO0` (the LCD remains dark in ROM bootloader mode).
5. Run `Flash-TDongleS3.cmd` (optionally with the COM port argument).
6. Unplug and replug the dongle after flashing succeeds.

---

## 4. On-Device Controls, Pairing Window & LED States

### Local `GPIO0` Button Controls
- **While idle:**
  - **Short press (`< 1.0 s`):** Cycles Idle Page 1 (Status) <-> Idle Page 2 (Device Info), or dismisses a completed/aborted overlay.
  - **Medium hold (`2.5–4.5 s`):** Opens a **60-second BLE pairing window** (new BLE pairing is **closed by default** on boot). When a phone or PC initiates pairing, the LCD displays `"PAIR WINDOW 60s"` and a random **6-digit passkey** to enter on your device.
  - **Super-long hold (`>= 8.0 s`, 3-second LCD countdown):** Clears all stored BLE bonds and restarts advertising.
- **During `awaiting_button`:**
  - Requires a **fresh physical button press** on `GPIO0` after the confirmation prompt appears (if `GPIO0` was already held when the prompt arrived, you must release it first before pressing again).
- **During `typing`:**
  - Any fresh press on `GPIO0` immediately **aborts** typing and calls `Keyboard.releaseAll()`.

### APA102 RGB LED States
- **Dim Cyan:** Advertising (waiting for bonded client or local pairing window)
- **Flashing Purple:** 60 s Pairing Window open / passkey active
- **Solid Green:** Authenticated & bonded BLE connection ready (`RUN`)
- **Pulsing Yellow:** `awaiting_button` (waiting for physical `GPIO0` confirmation)
- **Pulsing Blue:** Actively typing HID keystrokes
- **Solid Amber:** `BLE_EDIT` / `USB_WRITE` mode (later milestones)
- **Solid Red:** `SD_FAULT`, error, or aborted overlay

---

## 5. Offline PWA Setup & Usage

Web Bluetooth (`navigator.bluetooth`) and Service Workers (`sw.js`) require a **secure context**. Android devices and desktop development use two distinct hosting paths:

### A. Android Offline PWA Setup (Primary Workflow — Trusted HTTPS Origin)

1. Host the static `pwa/` directory on a **trusted HTTPS origin** (for example, **GitHub Pages** or a local homelab TLS reverse proxy with a trusted certificate). Plain `http://<lan-ip>` will **not** allow Web Bluetooth or offline Service Worker installation in Android Chrome.
2. Open the HTTPS URL in **Android Chrome** while online.
3. Tap Chrome's menu -> **Install app** / **Add to Home screen**. Wait a few seconds so `sw.js` pre-caches every file in `pwa/` (`Offline Cache: Ready` badge turns green).
4. **Verify Offline + BLE Operation:**
   - Enable **Airplane Mode** (Wi-Fi and mobile data **OFF**), then re-enable **Bluetooth ON**.
   - Launch **ScriptKnife** from the Android Home Screen.
   - Hold `GPIO0` on the dongle for `2.5–4.5 s` to open the 60 s pairing window.
   - Tap **Connect Dongle** in the PWA, select `ScriptKnife-XXXX`, and enter the 6-digit passkey displayed on the dongle LCD.
   - Verify status, read-only microSD catalog, and `type_test_label`.

### B. Desktop `http://localhost` Development (`Serve-PWA-Local.cmd`)

Desktop Chrome and Edge treat `http://localhost:8080` as a secure context for local testing without TLS:

```cmd
Serve-PWA-Local.cmd
```

Then open **`http://localhost:8080/`** in desktop Chrome or Edge (this script binds strictly to `127.0.0.1:8080` and is for desktop local testing only — use Section A above for Android).

> **Windows 10/11 Chrome Web Bluetooth Note:** Windows Chrome does not always pop up an OS passkey dialog when connecting to an unpaired MITM (`DISPLAY_ONLY`) BLE device directly from Web Bluetooth. For first-time pairing on Windows, hold `GPIO0` (`2.5–4.5 s`) on the dongle to open `PAIR WINDOW 60s`, pair `ScriptKnife-XXXX` once in **Windows Settings -> Bluetooth & devices -> Add device -> Bluetooth** using the 6-digit passkey shown on the dongle LCD, and then click **Connect Dongle** in Chrome.

---

## 6. `type_test_label`, Delivery Reporting & Abort Safety

- **Input constraints:** Single-line printable ASCII (`0x20..0x7E`), `1–64` bytes. Both the PWA and firmware reject `\r`, `\n`, `\0`, empty strings, non-ASCII UTF-8 characters, and labels over 64 bytes.
- **No Enter:** `type_test_label` always sets `appendEnter: false` and `allowMultiline: false`. It requires a fresh physical `GPIO0` press on the dongle and will **not** press Enter.
- **Truthful outcome reporting:** The PWA and LCD report **`"HID reports sent"`** when USB HID keystrokes have been transmitted — strictly separate from whatever application or host outcome happens on the target PC.
- **STOP & disconnect behavior:**
  - Remote **STOP** (`abort_run`) and physical `GPIO0` abort cancel further keystrokes from the dongle only and release all keys (`Keyboard.releaseAll()`); **STOP cannot stop a script or command already running on the host PC**.
  - On BLE disconnect, the dongle discards queued session commands, aborts any awaiting/active run, and releases all keys; the PWA rejects all in-flight commands, resets its frame decoder, clears active run UI state, and **never replays** cancelled actions upon reconnect.

---

## 7. Host Verification Commands

- **Executed Native C++ Unit Tests (`sak_core`):**
  ```powershell
  $env:PATH = "C:\Users\Colli\AppData\Local\Programs\winlibs\mingw64\bin;" + $env:PATH
  pio test -d firmware -e native
  ```
- **Executed JS Behavioral Tests (`pwa/ble-protocol.js` + `tests/vectors/ble_framing_vectors.json`):**
  ```powershell
  node --test tests/js/ble_protocol.test.mjs
  ```
- **Executed Artifact Tests (SW/manifest cache, UAC exclusions, UUID parity, `sd-template/` schemas):**
  ```powershell
  python -m unittest tests/test_project_artifacts.py -v
  ```
- **Compile-Only ESP32-S3 Cross-Build (does not execute on target hardware):**
  ```powershell
  pio run -d firmware -e lilygo-t-dongle-s3
  ```

---

## 8. Gate 1 Hardware Acceptance Matrix (`PASSED — 2026-12-04`)

> Verified on physical hardware (`1x LILYGO T-Dongle-S3`, `1x Android phone with Chrome + installed GitHub Pages PWA`, `1x Windows test PC`, `1x FAT32 microSD card labeled TDONGLE`). Live HTTPS PWA: `https://esperetherium.github.io/lilygo-script-army-knife/`.

- [x] **HW-1.1 Board Flash & Hardware Verify (`PASSED`):** Flashed via `Flash-TDongleS3.cmd`; ST7735S LCD renders crisp `160x80` text with active-LOW backlight ON (`GPIO38`), APA102 LED shows Dim Cyan advertising, and `GPIO0` responds cleanly.
- [x] **HW-1.2 Local Pairing Window & Passkey (`PASSED`):** Held `GPIO0` (`2.5–4.5 s`) to open 60 s flashing-purple pairing window; paired from Android Chrome and Windows; LED turns Solid Green on authenticated session.
- [x] **HW-1.3 Unbonded Client Rejection & Single Session (`PASSED`):** Confirmed single-session lock (a second client cannot attach while Android holds the controlling session) and pairing gated on the local window.
- [x] **HW-1.4 Read-Only SD Catalog & RO USB MSC (`PASSED`):** `TDONGLE` USB drive enumerates read-only on Windows (`VID_303A&PID_8153`); PWA displays `sample-readme.txt` from microSD over the 20-byte BLE baseline.
- [x] **HW-1.5 `type_test_label` Confirm & No-Enter (`PASSED`):** Manually focused Notepad on Windows test PC; triggered `type_test_label` from both desktop and Android PWA; confirmed via fresh `GPIO0` press; typed single line into Notepad with no Enter (and verified `USB HID not ready` guard when not connected to a USB data port).
- [x] **HW-1.6 Physical Abort Responsiveness (`PASSED`):** Verified remote **STOP** during pulsing-yellow `awaiting_button` cancels cleanly and pressing `GPIO0` mid-typing aborts immediately.
- [x] **HW-1.7 Disconnect Cancel & No Replay (`PASSED`):** Verified disabling Bluetooth mid-typing aborts immediately on the dongle with no replay on reconnect.
- [x] **HW-1.8 Offline Android HTTPS PWA (`PASSED`):** Installed PWA from `https://esperetherium.github.io/lilygo-script-army-knife/` on Android Chrome, enabled Airplane Mode (Wi-Fi & mobile data OFF) + Bluetooth ON, launched installed PWA offline, connected to dongle, and typed into Notepad.
- [x] **HW-1.9 Absent / Unreadable MicroSD Resilience (`PASSED`):** Booted dongle without microSD card; LCD displays `"NO SD CARD"` with solid red LED while remaining responsive.

---

## 9. Gate 2 Hardware Acceptance Matrix (`PENDING — Spare MicroSD Card`)

> Hardware-gated Milestone 2 verification (`BLE_EDIT` atomic file editing, disconnect recovery, and opt-in negotiated frame size `>20 B`). Run on a **spare FAT32 microSD card** formatted `TDONGLE` with `sd-template/` contents.

- [ ] **HW-2.1 Atomic `BLE_EDIT` Mode Transition, Callback Drain & 12 KB File Round-Trip (`PENDING`):** Enter `BLE_EDIT` from the PWA while connected to a Windows PC; verify USB Mass Storage cleanly detaches on the host and LED turns Solid Amber; create/edit/read/delete scripts under `/scripts/` (including a full `12288`-byte file over the `20 B` baseline) and update `/config.json`; exit `BLE_EDIT` back to `RUN` and confirm read-only USB Mass Storage remounts cleanly on Windows with all changes intact and zero FAT32 corruption.
- [ ] **HW-2.2 `BLE_EDIT` Mid-Transfer Disconnect Recovery & Zero Replay (`PENDING`):** Enter `BLE_EDIT`, start a multi-chunk `write_file`, and drop Bluetooth mid-transfer (disable Bluetooth on phone or close tab); verify the dongle discards any partial `.tmp` file, automatically returns to `RUN` mode with the prior file/config intact, the PWA resets to `20 B` baseline, and reconnecting never replays the aborted write.
- [ ] **HW-2.3 Hardware-Gated Negotiated Frame Size (`>20 B` Opt-In & Fallback) (`PENDING`):** Verify `get_status` reports `negotiatedMtu` and `maxSupportedChunkBytes` while every new session starts at `20 B`; enable **"Use Negotiated Larger Frames (>20 B)"** in the PWA (`set_chunk_size` up to `180 B`), confirm noticeably faster 12 KB `read_file`/`write_file` transfers on Android Chrome and desktop Chrome, and confirm disabling the toggle or reconnecting cleanly resets to the `20 B` baseline.
