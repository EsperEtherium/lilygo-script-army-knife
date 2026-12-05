# LilyGO Script Army Knife — Design Document (Rev 2)

**Date:** 2026-12-04  
**Project Directory:** `C:\Users\Colli\Documents\ESP32-Projects\lilygo-script-army-knife`  
**Target Hardware:** LILYGO T-Dongle-S3 (ESP32-S3 with 0.96" ST7735S IPS LCD, hidden microSD slot, APA102 RGB LED, GPIO0 button)

---

## 1. Intent & Why

Build a standalone, pocketable USB dongle on the LILYGO T-Dongle-S3 that stores frequently used Windows and Linux admin scripts on its microSD card and lets an operator trigger actions from an Android phone (or desktop Chrome/Edge) over encrypted Bluetooth LE without switching Wi-Fi networks.

Because USB HID automation and shared microSD/USB Mass Storage carry real operational and filesystem risks, the design is staged into strict, hardware-gated milestones:

1. **Milestone 1 — Hardware Smoke Test (Read-Only Core):** Prove the full physical loop (T-Dongle-S3 + Android Chrome offline PWA + Windows test PC) using read-only microSD catalog browsing and one allowlisted, physically confirmed single-line action (`type_test_label`) without Enter.
2. **Milestone 2 — Safe BLE Editing (`BLE_EDIT`) & MTU Verification:** Add atomic BLE script editing only after read-only operation is verified on hardware; verify larger-than-20-byte BLE frames separately.
3. **Milestone 3 — Attended Windows & Linux Script Execution:** Add cross-platform script launching on attended hosts (read-only diagnostics first, then state-changing NIC/SMB scripts with previews and setting preservation).
4. **Milestone 4 — Writable USB Mass Storage (`USB_WRITE`):** Keep host-writable USB storage behind a separate pre-implementation hardware spike and verified safe-eject handoff gate.

---

## 2. Goals, Non-Goals, and Anti-Goals

### Goals
- **Completely standalone project** in `C:\Users\Colli\Documents\ESP32-Projects\lilygo-script-army-knife\` using PlatformIO + Arduino (`espressif32`), isolated from all other projects in `ESP32-Projects`.
- **Transport-agnostic firmware Action Interface:** Put BLE behind a clean internal action controller (`ActionId`, `RunId`, validated params, single-run lock, physical confirmation, abort, structured progress events) so a future MQTT adapter can call the exact same interface without duplicating execution logic. `type_test_label` is the first shared action.
- **BLE (`NimBLE-Arduino`) + Offline Web Bluetooth PWA:**
  - Time-limited local pairing window opened via GPIO0 button; 6-digit passkey shown on the 0.96" LCD; single controlling BLE session at a time; unbonded clients cannot submit actions or receive protected responses.
  - 20-byte ATT payload baseline for Milestone 1 interoperability; larger frames enabled only after hardware verification.
  - Zero-build static PWA (`pwa/`) installed on Android Chrome from a trusted HTTPS origin and verified to launch and connect with internet access disabled and Bluetooth enabled. Desktop `http://localhost` documented separately.
- **Explicit, truthful HID delivery:**
  - Elevation defaults to manual operator approval at the target PC; **automatic UAC approval is retained strictly as an opt-in Milestone 3 feature** for explicitly allowlisted Windows administrator catalog actions on attended provisioning runs (default OFF, single attempt, never for Quick Type or MQTT group runs, no standalone approval command).
  - `appendEnter` is an explicit boolean independent of `keepOpen`. Multiline input is rejected in Milestone 1 and opt-in with explicit line-break rules later.
  - Firmware reports `HID reports sent` (and `approval keystroke sent` when opt-in UAC is used) separately from any host-confirmed outcome, and documents that STOP cancels remaining keystrokes (including any unsent approval keystroke) but cannot stop a script already running on the host.
- **Safe staged storage ownership:** Read-only `RUN` first, then `BLE_EDIT` (atomic temp-file writes, MSC detached, disconnect recovery), and `USB_WRITE` only after raw-sector unmount verification and host safe-eject handoff verification.
- **Resilient no-SD behavior:** Absent or unreadable microSD media leaves BLE, LCD, button, and `type_test_label` responsive with a clear on-device and PWA status.

### Non-Goals
- **No standalone remote UAC approval command or button** (`send_uac_yes` and any remote `"Send Alt+Y"` UI control remain excluded), and **no automatic UAC approval** in Milestone 1, Quick Type, or future MQTT group runs.
- **No Wi-Fi AP or MQTT implementation** in these milestones (only the firmware Action Interface boundary is prepared for a future MQTT adapter).
- **No iOS Safari support** (Web Bluetooth is targeted at Android Chrome and desktop Chrome/Edge).
- **No stealth / offensive BadUSB behavior** or unattended blind script execution.
- **No shared code or build artifacts** with other projects in `ESP32-Projects`.

### Anti-Goals (Failure Conditions)
- **SD card FAT corruption** from concurrent host USB MSC + ESP32 VFS writes or forcibly reclaiming writable USB media without a verified host safe-eject handoff.
- **Accidental or replayed execution:** Plugging in the dongle never runs an action; holding GPIO0 when a confirmation prompt appears can never auto-confirm (a fresh release → press after the prompt appears is required); BLE disconnect cancels queued, awaiting, and active runs for that session and **never resumes or replays them** on reconnect.
- **Unauthenticated BLE access:** An unbonded device must never be able to submit actions or receive protected responses/notifications.
- **Stuck modifier keys:** Completion, physical abort, remote STOP, timeout, and BLE disconnect must always call `Keyboard.releaseAll()`.
- **Blocking BLE/HID loops:** Notification bursts or typing delays must never block the main loop or delay physical abort.
- **Default `ExecutionPolicy Bypass` or predictable `/tmp` launcher paths** in later script execution.

---

## 3. Hardware & Technical Constraints

### Target Pinout (LILYGO T-Dongle-S3 — Pending Verification on Physical Unit)
- **MCU:** ESP32-S3, 16 MB Flash, 512 KB internal SRAM, **no external PSRAM**, native USB OTG (`GPIO19` D-, `GPIO20` D+).
- **0.96" IPS TFT Display (ST7735S, 80×160, `ST7735_GREENTAB160x80`):**
  - `TFT_MOSI`: `GPIO 3`, `TFT_SCLK`: `GPIO 5`, `TFT_CS`: `GPIO 4`, `TFT_DC`: `GPIO 2`, `TFT_RST`: `GPIO 1`, `TFT_BL`: `GPIO 38` (**active-LOW**: `LOW` = ON).
- **Hidden microSD Card Slot (4-bit `SD_MMC`):**
  - `SD_CLK`: `GPIO 12`, `SD_CMD`: `GPIO 16`, `SD_D0`: `GPIO 14`, `SD_D1`: `GPIO 17`, `SD_D2`: `GPIO 21`, `SD_D3`: `GPIO 18`.
- **APA102 RGB LED:** `DATA (DI)`: `GPIO 40`, `CLOCK (CI)`: `GPIO 39`.
- **User / Boot Button:** `GPIO 0` (active-LOW; enters ROM download mode if held while plugging in).

### Memory, Wire, and File Limits (Explicitly Separated)
To prevent heap exhaustion on the 512 KB SRAM (no PSRAM) ESP32-S3 and account for JSON escaping, metadata, and Base64 overhead:

| Limit Constant | Value | Purpose |
| :--- | :--- | :--- |
| `BLE_BASELINE_CHUNK_BYTES` | `20` bytes (4-byte header + 16-byte payload) | Mandatory Milestone 1 interoperability baseline (fits minimum ATT MTU 23). |
| `MAX_WIRE_MESSAGE_BYTES` | `4096` bytes (M1) / `24576` bytes (M2+) | Maximum reassembled UTF-8 JSON envelope size over BLE (covers metadata + Base64/JSON escaping overhead). |
| `MAX_EDITABLE_FILE_BYTES` | `12288` bytes (M2+) | Maximum raw script/config file size editable over BLE (12 KB raw → ~16.4 KB Base64 + JSON envelope safely within `24576` wire limit). |
| `MAX_HID_B64_SCRIPT_BYTES` | `4096` bytes (M3+) | Maximum raw Linux `.sh` script size staged via Base64 over HID. |
| `MAX_TEST_LABEL_BYTES` | `64` bytes (M1) | Maximum single-line ASCII length for `type_test_label` (printable ASCII `0x20..0x7E`, zero `\r`/`\n`). |
| `BLE_REASSEMBLY_TIMEOUT_MS` | `5000` ms | Max inactivity time between chunks of a multi-frame message before aborting & resetting the RX decoder. |
| `BLE_TX_QUEUE_MAX_EVENTS` | `4` queued events + `1` active response | Bounded outbound queue; oldest coalescable status event dropped if full; never unbounded heap growth. |

---

## 4. Firmware Action Interface (BLE & Future MQTT Boundary)

All remote transports (BLE in this project; MQTT in a future milestone) interact with the firmware exclusively through a single transport-agnostic **Action Interface** (`ActionDispatcher`):

- **Single Source of Safety:** The single-run lock, physical button confirmation state machine, abort handling, parameter validation, and `Keyboard.releaseAll()` guarantee live inside `ActionDispatcher` + `HidExecutor` — never duplicated in BLE or PWA code.
- **Stable Action IDs:**
  - `type_test_label` *(Milestone 1 — first shared action)*: requires a single-line printable ASCII `label` (1..64 chars, no `\r`/`\n`), `appendEnter` forced `false` in M1, **always requires physical button confirmation** on the dongle, types the one line into the currently focused window without pressing Enter.
  - `run_catalog_script` *(Milestone 3)*: executes an allowlisted catalog script by `scriptId` + validated `params` + explicit `appendEnter` (where applicable).
  - `quick_type` *(Milestone 3)*: types validated text with explicit `appendEnter: false` default and opt-in `allowMultiline: false` default.
- **Run IDs & Lifecycle Events:**
  - Every accepted submission mints a unique `runId` (`"<bootNonce>-<seq>"`), returned synchronously in the submit response.
  - All progress notifications carry `{ runId, actionId, stage, percent, detail }`:
    - `awaiting_button` (LCD shows action summary — plus `"Includes automatic UAC approval"` if enabled in M3 — and `"BTN=CONFIRM (15s)"`; requires a **fresh press** after the prompt appears)
    - `delivering_shell` *(M3+ only — best-effort shell launch step)*
    - `approval_keystroke_sent` *(M3+ opt-in Windows auto-UAC only — emitted once when the single `Alt+Y` keystroke is sent; strictly distinct from host-confirmed elevation or execution)*
    - `typing` (progress %)
    - `hid_reports_sent` *(terminal delivery state — explicitly distinct from host execution outcome)*
    - `aborted` (physical button, remote STOP, timeout, or transport disconnect)
    - `error` (validation failure, SD error, etc.)
- **Disconnect, Queued Command & Main-Loop Safety Rule:**
  - All `ActionDispatcher` and `HidExecutor` state changes execute strictly on the **main loop** (never directly inside NimBLE callback threads).
  - Every inbound command placed in the main-loop command queue is tagged with its originating `sessionId`. When a transport session disconnects (BLE disconnect), the firmware **immediately discards any queued commands** tagged with that `sessionId`, rechecks `cmd.sessionId == activeSessionId` before dispatching on the main loop, cancels any `awaiting_button`, `delivering_shell`, or `typing` run (including any unsent UAC approval keystroke), calls `Keyboard.releaseAll()`, and marks the `runId` permanently terminal (`aborted`). Reconnecting starts a fresh `sessionId` and **never resumes or replays** cancelled or discarded runs.
- **Fresh Physical Button Confirmation Rule:**
  - Because GPIO0 is shared with idle page cycling, local pairing window opening, and bond reset, entering `awaiting_button` records whether GPIO0 is already held. If held when the prompt appears, it **must first be released** (debounced) before a subsequent **fresh press** can confirm and start typing.

---

## 5. BLE Contract & Security Model

### Pairing Window, Bonding & Single Controlling Session
- **Closed by default:** On boot, new BLE pairing is **disabled** (`pairingWindowOpen = false`). Already-bonded peers may reconnect and encrypt immediately.
- **Local Pairing Window:** A deliberate local button gesture on GPIO0 (press-and-hold `2.5–4.5 s` while idle) opens a **60-second pairing window** (LCD shows `"PAIR WINDOW 60s"`, LED flashes purple). When a client initiates pairing during this window, NimBLE (`BLE_HS_IO_DISPLAY_ONLY`, `setSecurityAuth(true, true, true)`) generates a fresh random 6-digit passkey via `esp_random() % 1000000` and displays it on the LCD. The window closes automatically upon successful bonding or after 60 s.
- **Unbonded Client Enforcement:**
  - `CTRL_TX` (`4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00`) requires `WRITE | WRITE_ENC | WRITE_AUTHEN`.
  - `CTRL_RX` (`4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00`) requires `NOTIFY | READ_ENC | READ_AUTHEN`.
  - In addition to NimBLE GATT permissions, the firmware verifies `connDesc.sec_state.encrypted && connDesc.sec_state.authenticated && connDesc.sec_state.bonded` before accepting any command or sending any notification, and disconnects unbonded clients if pairing fails or the pairing window is closed.
- **Single Controlling Session:** `CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1` plus an explicit `activeConnHandle` guard ensures only one controlling session exists at a time.
- **Bond Reset:** Holding GPIO0 for `>= 8 s` while idle (with 3-second LCD countdown) clears all stored bonds in NVS and restarts advertising.

### 20-Byte Baseline Chunked Framing & Non-Blocking Sender
- **Service UUID:** `4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00` (advertised as `ScriptKnife-<last4MAC>`).
- **4-Byte Frame Header:** `[msgId: u8][flags: u8 (bit0=START, bit1=END)][seq: u16 LE][payload: 0..(chunkMax-4) bytes]`.
- **Milestone 1 Baseline:** Both firmware and PWA default to **`chunkMax = 20` bytes** (16 payload bytes per frame). Larger chunk negotiation (`chunkMax = min(negotiatedMtu - 3, 244)`) is explicitly opt-in in Milestone 2 after hardware verification on Android Chrome + desktop Chrome/Edge.
- **Non-Blocking Bounded TX Pacer:** Outgoing frames are stored in a bounded TX buffer and transmitted **one chunk per `BleService::tick(nowMs)` pacing interval** (e.g., 12 ms minimum gap or TX-complete callback) inside `loop()` — **never** using blocking `delay()` loops inside callbacks or burst loops. Physical abort on GPIO0 stays responsive within `< 15 ms` even during multi-kilobyte catalog/file transfers.
- **Error & Recovery Semantics:**
  - `len < 4`, missing `START` on idle decoder, or `START` mid-message → discard buffer, emit `{ "event": "frame_error", "code": "FRAME_MALFORMED" }`.
  - Unexpected `seq` or mismatched `msgId` → discard buffer, emit `FRAME_SEQ_ERROR`.
  - Cumulative length `> MAX_WIRE_MESSAGE_BYTES` → discard buffer, emit `FRAME_TOO_LARGE`.
  - Inactivity `> 5000 ms` since last chunk → discard buffer, emit `FRAME_TIMEOUT`.
  - BLE disconnect → discard RX buffer, **discard any queued main-loop commands tagged with that `sessionId`**, flush TX queue, post disconnect event so the main loop runs `ActionDispatcher::onSessionDisconnected()`, and trigger `BLE_EDIT` cleanup if editing.

### BLE Command Surface (Staged by Milestone)
- **Milestone 1 (Read-Only Smoke Test):** `get_status`, `list_scripts`, `submit_action` (`actionId: "type_test_label"`), `abort_run`, `get_config`.
- **Milestone 2 (`BLE_EDIT`):** `set_mode` (`RUN` | `BLE_EDIT`), `read_file`, `write_file` (Base64 file payload inside JSON envelope, `<= MAX_EDITABLE_FILE_BYTES`), `delete_file`, `set_config`.
- **Milestone 3 (Scripts & Multiline):** `submit_action` extended for `run_catalog_script` and `quick_type`.
- **Milestone 4 (`USB_WRITE`, gated):** `set_mode` extended for `USB_WRITE` (only when supported/enabled on target OS).
- **Explicitly excluded:** Standalone `send_uac_yes` command and any remote UAC approval button (automatic UAC approval in Milestone 3 exists only inside an explicitly allowlisted, freshly button-confirmed Windows admin catalog run).

---

## 6. HID Delivery & Script Execution Semantics

### Milestone 1 (`type_test_label`)
- Accepts only printable ASCII (`0x20..0x7E`), length `1..64`, **rejects `\r`, `\n`, `\0`**, and forces `appendEnter = false`.
- Enters `awaiting_button` (15 s timeout), displays `"RUN: type_test_label"` + label preview + `"BTN=CONFIRM"` on the LCD.
- Requires a **fresh physical button press** on GPIO0 after the confirmation prompt appears (if GPIO0 was already held, it must be released first) to begin typing at `keyDelayMs` (default `8 ms`). Pressing GPIO0 again while typing immediately aborts and calls `Keyboard.releaseAll()`.
- Finishes by releasing all keys and emitting stage **`hid_reports_sent`**.

### Explicit Enter & Multiline Policy (Milestone 3+)
- `appendEnter` is an explicit boolean field (default `false`), completely independent of `keepOpen`.
- **Multiline input** is rejected by default (`allowMultiline: false`). Only when an action explicitly sets `allowMultiline: true` are line breaks permitted: `\r\n` is normalized to `\n`; interior `\n` emits `KEY_RETURN`; trailing `\n` characters are stripped so a trailing newline in a file **cannot** accidentally submit the final line unless `appendEnter: true` is explicitly set.

### Attended Shell & Script Launch Policy (Milestone 3+)
- Shell launch shortcuts (`Win+R`, `Ctrl+Alt+T`) and fixed delays (`shellDelayMs`, `cmdReadyDelayMs`) are explicitly modeled as **unverified best-effort delivery steps** — the dongle cannot see which window has focus on the host.
- Initial script-launch validation runs on **one attended test machine with a known foreground window** (e.g., an open terminal/PowerShell window or confirmed desktop).
- **Elevation & Opt-In Automatic UAC Approval (Milestone 3 Attended Windows Provisioning Only):**
  - **Default OFF:** Automatic UAC approval (`autoApproveUac`) defaults to `false`. By default, any elevation (Windows UAC or Linux `sudo`) is approved manually by the operator at the target PC.
  - **Strict Allowlist:** Automatic UAC approval is permitted **only** for explicitly allowlisted Windows catalog actions (`run_catalog_script`) whose sidecar metadata sets both `admin: true` and `autoApproveUac: true` (and `os: "windows"`). It is **never** exposed as a standalone BLE command or remote UI button, and is unconditionally forbidden for `type_test_label`, `quick_type`, and future **MQTT group/broadcast runs**.
  - **Pre-Run Disclosure & Fresh Physical Confirm:** Before typing anything, **both the PWA and the dongle LCD confirmation screen** must display the **action name** and **`"Includes automatic UAC approval"`**, and `ActionDispatcher` unconditionally requires a **fresh physical button press on the dongle** after the confirmation prompt appears.
  - **Single Attempt & Cancellation:** During that confirmed run, the firmware allows **at most one** approval keystroke (`Alt+Y`) at the expected point in the sequence (after configurable `uacDelayMs`, default `1500 ms`, clamped `500..10000 ms`). It **never retries blindly**. Physical abort, remote STOP (`abort_run`), or BLE disconnect cancels any approval keystroke that has not yet been sent and calls `Keyboard.releaseAll()`.
  - **Explicit Limitations & Separate Reporting:** The dongle **cannot identify the UAC dialog, cannot verify which program requested elevation, and cannot confirm that elevation succeeded**. Windows credential prompts (non-admin accounts or password-required UAC) still require the operator at the PC. When the single approval keystroke is sent, firmware emits **`approval_keystroke_sent`** (`"Approval keystroke sent"`) separately from **`hid_reports_sent`** and from any host-confirmed result.
  - **Attended Reliability Gate:** Milestone 3 requires an attended test on one known Windows test PC covering the consent flow, auto-approval disabled, a delayed/missing prompt, and abort/disconnect before the approval step; those observed results govern whether auto-UAC is reliable enough to keep enabled for that provisioning workflow.
- **STOP Semantics:** Both remote `abort_run` and physical GPIO0 cancel any queued remaining keystrokes (including any unsent UAC approval keystroke) and call `Keyboard.releaseAll()`, immediately transitioning to `aborted`. The PWA and README explicitly warn: *"STOP halts further typing from the dongle; it cannot stop a script that has already started running on the computer."*

### Hardened Windows & Linux Script Contracts (Milestone 3)
- **Windows Drive-Backed Actions:**
  - MicroSD root must contain a project-specific marker file `/.scriptknife-media.json` (`{ "marker": "lilygo-script-army-knife", "schema": 1 }`) in addition to the configured volume label.
  - The PowerShell locator scans all ready drives matching **both** the volume label and the `/.scriptknife-media.json` marker content. If **0 volumes** match → print error and abort; if **more than 1 volume** matches → print ambiguous-media error and abort (never blindly pick the first drive!).
  - **No default `-ExecutionPolicy Bypass`:** Firmware does **not** inject `-ExecutionPolicy Bypass`. Scripts run under the host's configured PowerShell execution policy (documented in README with signing / lab policy guidance for the operator).
  - Uses two-stage `cmd` launch (avoiding the 259-char `Win+R` limit) with PowerShell `-EncodedCommand` (UTF-16LE Base64) for `.ps1` and env-var passing (`set "NAME=value"`, rejecting `cmd` metacharacters `" % ! ^ & | < >`) for `.bat`/`.cmd`.
- **Linux Actions:**
  - **No fixed `/tmp/sak_run.sh` path.** `hid_b64` uses per-run `mktemp` with `chmod 700` and a shell `EXIT` trap:
    `f=$(mktemp) && trap 'rm -f "$f"' EXIT && chmod 700 "$f" && printf '%s' '<b64>' | base64 -d > "$f" && <ENV_EXPORTS>"$f"` (prefixing `sudo` only if `admin: true`, with operator typing password at target PC).
- **Staged Starter Scripts:**
  - **Milestone 3a (Read-only diagnostics first):** `win-net-diag.ps1`, `linux-net-diag.sh`, `snippet-sysinfo.txt`.
  - **Milestone 3b (State-changing with preview & preservation):** `win-set-static-nic.ps1` and `win-setup-smb-share.ps1` must first print a clear **preview of exact changes** (supporting `-Preview` / interactive confirmation before applying) and **preserve unrelated settings** (e.g., never delete unrelated IPv4/IPv6 addresses, secondary DNS servers, or unrelated SMB shares/ACLs).

---

## 7. Staged Storage Ownership & Recovery Model

### Storage Ownership Matrix

| State | ESP32 VFS | Host USB MSC | Allowed Operations |
| :--- | :--- | :--- | :--- |
| `RUN` *(M1+)* | Read-only (cached catalog + read-only reads; zero writes) | Attached **read-only** (`onWrite` rejected) | `list_scripts`, `read_file` (RO), `submit_action` |
| `TRANSITIONING` | Quiescing / remounting | Blocked (`mediaPresent(false)`), draining in-flight callbacks | Status queries only; all writes & runs rejected (`BUSY_TRANSITION`) |
| `BLE_EDIT` *(M2+)* | Mounted **read-write** (atomic `.tmp` + rename) | **Detached** (`mediaPresent(false)`) | `read_file`, `write_file`, `delete_file`, `set_config` |
| `USB_WRITE` *(M4, gated)* | **Unmounted** (zero VFS handles) | Attached **read-write** (`onWrite` enabled) | Host PC file management only; BLE writes & HID runs disabled |
| `SD_FAULT` *(M1+)* | Unmounted / unavailable | **Detached** | BLE stays alive, LCD shows `NO SD` / `SD FAULT`, `type_test_label` remains usable |

### Transition Discipline & Recovery Rules
1. **Block & Drain:** Every mode transition sets state to `TRANSITIONING`, rejects new MSC/VFS requests, waits until an atomic `inFlightMscCallbacks` counter reaches `0` (with bounded timeout), performs the unmount/mount/rescan, and **publishes the new mode (`mode_changed` event + LCD + `get_status`) only after the transition succeeds**.
2. **Atomic BLE Writes (`BLE_EDIT`):** `write_file` writes bytes to `<target>.tmp`, calls `fsync`/close, verifies byte count, and atomically renames over `<target>`. If interrupted by error, abort, or BLE disconnect, `.tmp` is deleted and the previous file remains intact.
3. **BLE Disconnect During `BLE_EDIT`:** Immediately aborts any in-flight temp write, deletes `.tmp`, closes handles, flushes VFS, rescans catalog, re-attaches read-only MSC, and transitions to `RUN` (or `SD_FAULT` if remount fails).
4. **Pre-Implementation Gate for `USB_WRITE` (Milestone 4):**
   - Before writing `USB_WRITE` production code, run a physical hardware spike on a **spare microSD card** to verify: (a) how `espressif32 @ ^6.9.0` accesses raw SDMMC sectors when FAT VFS is unmounted without tearing down the SDMMC card handle, and (b) whether TinyUSB `USBMSC::onStartStop(power_condition, start, load_eject)` reliably receives `start=false, load_eject=true` on Windows (and Linux) safe-eject.
   - **No fixed-delay flush assumption:** Returning from `USB_WRITE` → `RUN` requires observing the host safe-eject handoff (`hostEjected == true`). If the user tries to exit `USB_WRITE` before safely ejecting on the PC, the transition is **refused** with `"Safely eject drive on PC first"` (LCD + PWA). If safe-eject detection cannot be verified on a target OS, `USB_WRITE` remains unavailable for that OS.
   - **Failed Remount:** If remounting VFS after `BLE_EDIT` or `USB_WRITE` fails, enter `SD_FAULT` (MSC stays detached, LCD & PWA show clear recovery prompt).

---

## 8. Offline Web Bluetooth PWA & Hosting Story

- **Zero-build static PWA (`pwa/`):** Vanilla HTML, CSS, ES Modules, `manifest.webmanifest`, `sw.js` (cache-first offline Service Worker), `icon.svg`.
- **Android Offline Workflow (Primary):**
  1. Host `pwa/` on a trusted HTTPS origin (e.g., GitHub Pages or a local homelab TLS reverse proxy).
  2. Open once in Android Chrome while online and tap **Install App / Add to Home Screen**.
  3. **Milestone 1 Acceptance Check:** Enable Airplane Mode (Wi-Fi & mobile data OFF) + re-enable **Bluetooth ON**, launch the installed PWA from the Android home screen, connect to `ScriptKnife-XXXX`, view the microSD catalog, and run `type_test_label`.
- **Desktop `localhost` Workflow (Documented Separately):**
  - Chrome/Edge on Windows/Linux treat `http://localhost:8080` as a secure context for Web Bluetooth. `Serve-PWA-Local.cmd` provides a local Python static server strictly for desktop development/testing (distinct from the Android HTTPS offline installation path).

---

## 9. On-Device Hardware UX (LCD, LED, GPIO0 Button)

- **0.96" ST7735S LCD (160×80 landscape, `GPIO38` active-LOW backlight):**
  - *Idle Page 1 (Status):* Mode (`RUN` / `BLE EDIT` / `USB RW` / `SD FAULT`), BLE state (`Adv` / `Conn` / `Pair 45s`), device name, script count, last event (`HID sent` / `Aborted`).
  - *Idle Page 2 (Info):* Volume label, bonded count, button guide (`Short=Page, 2.5s=Pair, 8s=Unbond`).
  - *Pairing Overlay:* `"PAIR WINDOW 60s"` + large bold **6-digit Passkey**.
  - *Confirm Overlay (`awaiting_button`):* Action name + preview + `"Includes automatic UAC approval"` (when enabled in M3) + `"BTN=CONFIRM (15s)"`.
  - *Running Overlay:* Action name + progress bar + `"BTN=ABORT"`.
- **APA102 RGB LED:** Dim Cyan (Advertising), Flashing Purple (Pairing Window / Passkey), Solid Green (Connected & Ready in `RUN`), Pulsing Yellow (Awaiting Physical Confirm), Pulsing Blue (Typing), Solid Amber (`BLE_EDIT` / `USB_WRITE`), Solid Red (`SD_FAULT` / Error / Aborted).
- **GPIO0 Button:**
  - During `awaiting_button`: **Fresh press** (must be released first if already held when prompt appeared) **confirms & starts typing**.
  - During `typing` / `delivering_shell` (including wait before any unsent UAC approval keystroke): **Immediate Abort + `releaseAll()`**.
  - Idle short press (`< 1.0 s`): Cycle LCD info pages.
  - Idle medium-long press (`2.5–4.5 s`): Open **60-second BLE Pairing Window**.
  - Idle super-long press (`>= 8.0 s`, 3-second LCD countdown): Clear all BLE bonds & restart advertising.
  - *(No button shortcut forces `USB_WRITE` exit without host safe-eject.)*

---

## 10. Verification Architecture

Verification is explicitly divided into four non-overlapping layers:
1. **Executed Native C++ Unit Tests (`pio test -d firmware -e native`):** All pure logic lives in `firmware/lib/sak_core/` (zero Arduino dependencies) so the native test runner compiles, links, and **executes** the real production C++ sources against shared test vectors (`tests/vectors/ble_framing_vectors.json`).
2. **Executed JavaScript Behavioral Tests (`node --test tests/js/ble_protocol.test.mjs`):** Executes the real `pwa/ble-protocol.js` ES module against the exact same shared vectors (20-byte fragmentation, exact wire/file limits, JSON-escaped content, missing/out-of-order chunks, timeout, and disconnect recovery).
3. **Compile-Only Firmware Cross-Build (`pio run -d firmware -e lilygo-t-dongle-s3`):** Explicitly labeled as compile-only + Flash/SRAM budget check.
4. **Hardware Acceptance Matrix:** Physical tests on T-Dongle-S3 + Android Chrome (offline PWA) + Windows/Linux hosts (using a spare microSD card for Milestones 2 and 4), tracked as `PENDING` until physically observed.
