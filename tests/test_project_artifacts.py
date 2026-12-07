import json
import re
import subprocess
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
PWA_DIR = REPO_ROOT / "pwa"
SD_TEMPLATE_DIR = REPO_ROOT / "sd-template"
SAK_CONSTANTS_H = REPO_ROOT / "firmware" / "lib" / "sak_core" / "include" / "sak_constants.h"


class ProjectArtifactsTest(unittest.TestCase):
    def test_required_milestone1_files_exist(self) -> None:
        required_paths = [
            PWA_DIR / "index.html",
            PWA_DIR / "styles.css",
            PWA_DIR / "ble-protocol.js",
            PWA_DIR / "app.js",
            PWA_DIR / "manifest.webmanifest",
            PWA_DIR / "sw.js",
            PWA_DIR / "icon.svg",
            REPO_ROOT / "Serve-PWA-Local.cmd",
            REPO_ROOT / "README.md",
        ]
        for path in required_paths:
            self.assertTrue(path.is_file(), f"Missing required Milestone 1 file: {path}")

    def test_manifest_webmanifest_is_valid_and_icons_exist(self) -> None:
        manifest_path = PWA_DIR / "manifest.webmanifest"
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        self.assertIsInstance(data, dict)
        self.assertTrue(data.get("name"))
        self.assertTrue(data.get("short_name"))
        self.assertIn(data.get("display"), {"standalone", "minimal-ui", "fullscreen"})
        self.assertTrue(data.get("start_url"))

        icons = data.get("icons")
        self.assertIsInstance(icons, list)
        self.assertGreater(len(icons), 0)
        for icon in icons:
            src = icon.get("src", "")
            self.assertTrue(src)
            rel = src[2:] if src.startswith("./") else src.lstrip("/")
            self.assertTrue((PWA_DIR / rel).is_file(), f"Manifest icon missing: {src}")

    def test_icon_svg_is_valid_xml(self) -> None:
        svg_path = PWA_DIR / "icon.svg"
        root = ET.fromstring(svg_path.read_text(encoding="utf-8"))
        self.assertTrue(root.tag.endswith("svg"))

    def test_service_worker_precaches_every_pwa_static_file(self) -> None:
        sw_text = (PWA_DIR / "sw.js").read_text(encoding="utf-8")
        self.assertRegex(sw_text, r"caches\s*\.\s*open")
        self.assertRegex(sw_text, r"caches\s*\.\s*match")
        self.assertIn("addAll", sw_text)

        quoted_assets = set(re.findall(r"""['"](\./[^'"]*)['"]""", sw_text))
        self.assertIn("./", quoted_assets, "sw.js should pre-cache root './'")

        actual_pwa_files = {
            f"./{p.name}"
            for p in PWA_DIR.iterdir()
            if p.is_file() and p.name != "sw.js"
        }
        missing_from_sw = actual_pwa_files - quoted_assets
        self.assertEqual(
            missing_from_sw,
            set(),
            f"Files in pwa/ missing from sw.js precache list: {sorted(missing_from_sw)}",
        )

        for asset in quoted_assets:
            if asset == "./":
                continue
            rel = asset[2:]
            self.assertTrue((PWA_DIR / rel).is_file(), f"sw.js precache references missing file: {asset}")

    def test_index_html_offline_self_contained_and_type_test_label_disclosures(self) -> None:
        html = (PWA_DIR / "index.html").read_text(encoding="utf-8")
        app_js = (PWA_DIR / "app.js").read_text(encoding="utf-8")
        combined_ui = f"{html}\n{app_js}".lower()

        self.assertIn('rel="manifest"', html)
        self.assertIn('href="./manifest.webmanifest"', html)
        self.assertIn('type="module"', html)
        self.assertIn('src="./app.js"', html)

        # Must be zero-CDN / offline safe: no external script or stylesheet URLs
        self.assertIsNone(
            re.search(r"""<(?:script|link)\b[^>]*(?:src|href)\s*=\s*['"]https?://""", html, re.IGNORECASE),
            "pwa/index.html must not reference external http(s) scripts or stylesheets",
        )

        # Safety disclosures required by Milestone 1 spec
        self.assertIn("physical button", combined_ui)
        self.assertIn("will not press enter", combined_ui)
        self.assertIn("hid reports sent", combined_ui)
        self.assertIn("cannot stop a script already running", combined_ui)

    def test_no_standalone_uac_command_or_remote_alt_y_button_in_pwa(self) -> None:
        self.assertTrue(PWA_DIR.is_dir(), "pwa/ directory must exist")
        pwa_files = [p for p in sorted(PWA_DIR.rglob("*")) if p.is_file()]
        self.assertGreater(len(pwa_files), 0, "pwa/ directory must not be empty")
        forbidden_patterns = [
            re.compile(r"send_uac_yes", re.IGNORECASE),
            re.compile(r"send\s+alt\+y", re.IGNORECASE),
            re.compile(r"alt\+y", re.IGNORECASE),
        ]
        for path in pwa_files:
            text = path.read_text(encoding="utf-8")
            for pattern in forbidden_patterns:
                self.assertIsNone(
                    pattern.search(text),
                    f"Forbidden UAC reference {pattern.pattern!r} found in {path}",
                )

    def test_ble_constants_parity_between_firmware_and_js(self) -> None:
        cpp_text = SAK_CONSTANTS_H.read_text(encoding="utf-8")
        js_text = (PWA_DIR / "ble-protocol.js").read_text(encoding="utf-8")

        def extract_cpp_str(symbol: str) -> str:
            m = re.search(rf'\b{symbol}\s*=\s*"([^"]+)"', cpp_text)
            self.assertIsNotNone(m, f"Missing {symbol} in sak_constants.h")
            return m.group(1)

        def extract_cpp_int(symbol: str) -> int:
            m = re.search(rf'\b{symbol}\s*=\s*(\d+)\s*;', cpp_text)
            self.assertIsNotNone(m, f"Missing {symbol} in sak_constants.h")
            return int(m.group(1))

        service_uuid = extract_cpp_str("BLE_SERVICE_UUID")
        tx_uuid = extract_cpp_str("BLE_CHAR_TX_UUID")
        rx_uuid = extract_cpp_str("BLE_CHAR_RX_UUID")

        self.assertIn(service_uuid, js_text)
        self.assertIn(tx_uuid, js_text)
        self.assertIn(rx_uuid, js_text)

        for sym in (
            "BLE_BASELINE_CHUNK_BYTES",
            "BLE_MAX_NEGOTIATED_CHUNK_BYTES",
            "MAX_WIRE_MESSAGE_BYTES_M1",
            "MAX_WIRE_MESSAGE_BYTES_M2",
            "MAX_EDITABLE_FILE_BYTES",
            "BLE_REASSEMBLY_TIMEOUT_MS",
            "MAX_QUICK_TYPE_BYTES",
            "MAX_TEST_LABEL_BYTES",
        ):
            val = extract_cpp_int(sym)
            m = re.search(rf"\bexport\s+const\s+{sym}\s*=\s*{val}\b", js_text)
            self.assertIsNotNone(m, f"Expected export const {sym} = {val} in pwa/ble-protocol.js")

    def test_pwa_milestone3_disclosures_and_safe_dom_practices(self) -> None:
        html = (PWA_DIR / "index.html").read_text(encoding="utf-8")
        app_js = (PWA_DIR / "app.js").read_text(encoding="utf-8")
        sw_js = (PWA_DIR / "sw.js").read_text(encoding="utf-8")
        combined = f"{html}\n{app_js}"

        # Required Rev 2 opt-in auto-UAC and separated approval keystroke phrasing
        self.assertIn("Includes automatic UAC approval", combined)
        self.assertIn("Approval keystroke sent", combined)
        self.assertIn("HID reports sent", combined)
        self.assertIn("cannot identify the UAC", combined)
        self.assertIn("Safely eject drive on PC first", combined)
        self.assertRegex(html, r"Milestone [34]")
        self.assertRegex(sw_js, r"(?:scriptknife|multitool)-pwa-m4-v\d+")

        # Ensure zero innerHTML usage in app.js
        self.assertNotIn("innerHTML", app_js)

    def test_powershell_scripts_ast_and_sidecar_param_parity(self) -> None:
        scripts_dir = SD_TEMPLATE_DIR / "scripts"
        ps1_files = sorted(scripts_dir.glob("*.ps1"))
        self.assertGreater(len(ps1_files), 0, "Expected at least one .ps1 script in sd-template/scripts/")

        expected_sidecar_keys = {
            "name",
            "description",
            "os",
            "mode",
            "openShell",
            "admin",
            "autoApproveUac",
            "keepOpen",
            "confirmButton",
            "params",
        }

        for ps1_path in ps1_files:
            # Parse with real Windows PowerShell AST parser and extract declared param(...) names
            ps_cmd = (
                "$tokens = $null; $errors = $null; "
                f"$ast = [System.Management.Automation.Language.Parser]::ParseFile('{str(ps1_path)}', [ref]$tokens, [ref]$errors); "
                "$paramNames = @(); "
                "if ($ast.ParamBlock -ne $null) { "
                "  $paramNames = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath }) "
                "}; "
                "@{ errorCount = $errors.Count; errors = @($errors | ForEach-Object { $_.Message }); params = $paramNames } | ConvertTo-Json -Compress"
            )
            proc = subprocess.run(
                ["powershell", "-NoLogo", "-NoProfile", "-Command", ps_cmd],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(
                proc.returncode,
                0,
                f"PowerShell AST check command failed for {ps1_path.name}: {proc.stderr}",
            )
            parsed = json.loads(proc.stdout.strip())
            self.assertEqual(
                parsed["errorCount"],
                0,
                f"PowerShell syntax errors in {ps1_path.name}: {parsed.get('errors')}",
            )

            ast_params = parsed.get("params") or []
            if isinstance(ast_params, str):
                ast_params = [ast_params]

            sidecar_path = ps1_path.with_suffix(".json")
            self.assertTrue(sidecar_path.is_file(), f"Missing sidecar for {ps1_path.name}")
            sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
            self.assertEqual(set(sidecar.keys()), expected_sidecar_keys)
            sidecar_param_names = [p["name"] for p in sidecar["params"]]
            self.assertEqual(
                ast_params,
                sidecar_param_names,
                f"Param parity mismatch between {ps1_path.name} ({ast_params}) and {sidecar_path.name} ({sidecar_param_names})",
            )

    def test_milestone3a_diagnostic_starter_scripts_and_sh_limits(self) -> None:
        scripts_dir = SD_TEMPLATE_DIR / "scripts"
        expected_sidecar_keys = {
            "name",
            "description",
            "os",
            "mode",
            "openShell",
            "admin",
            "autoApproveUac",
            "keepOpen",
            "confirmButton",
            "params",
        }

        required_m3a = [
            ("win-net-diag.ps1", "windows", "drive", "run_dialog", True),
            ("linux-net-diag.sh", "linux", "hid_b64", "terminal_shortcut", True),
            ("snippet-sysinfo.txt", "any", "hid_raw", "active_window", False),
        ]
        for filename, exp_os, exp_mode, exp_shell, exp_keep_open in required_m3a:
            script_path = scripts_dir / filename
            sidecar_path = script_path.with_suffix(".json")
            self.assertTrue(script_path.is_file(), f"Missing M3a script: {filename}")
            self.assertTrue(sidecar_path.is_file(), f"Missing M3a sidecar: {sidecar_path.name}")

            sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
            self.assertEqual(set(sidecar.keys()), expected_sidecar_keys)
            self.assertEqual(sidecar["os"], exp_os)
            self.assertEqual(sidecar["mode"], exp_mode)
            self.assertEqual(sidecar["openShell"], exp_shell)
            self.assertIs(sidecar["admin"], False, f"M3a diagnostic {filename} must have admin=false")
            self.assertIs(
                sidecar["autoApproveUac"],
                False,
                f"M3a diagnostic {filename} must have autoApproveUac=false",
            )
            self.assertIs(sidecar["keepOpen"], exp_keep_open)
            self.assertIs(sidecar["confirmButton"], True)

        # Verify every .sh script in sd-template/scripts/ is <= 4096 bytes, LF-only, with valid sidecar
        sh_files = sorted(scripts_dir.glob("*.sh"))
        self.assertGreater(len(sh_files), 0, "Expected at least one .sh script in sd-template/scripts/")
        for sh_path in sh_files:
            raw = sh_path.read_bytes()
            self.assertGreater(len(raw), 0, f"{sh_path.name} must not be empty")
            self.assertLessEqual(
                len(raw),
                4096,
                f"{sh_path.name} ({len(raw)} B) exceeds 4096-byte hid_b64 limit",
            )
            self.assertNotIn(b"\r", raw, f"{sh_path.name} must use LF line endings")
            sidecar_path = sh_path.with_suffix(".json")
            self.assertTrue(sidecar_path.is_file(), f"Missing sidecar for {sh_path.name}")
            sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
            self.assertEqual(set(sidecar.keys()), expected_sidecar_keys)
            text = raw.decode("utf-8")
            for param in sidecar["params"]:
                self.assertIn(
                    param["name"],
                    text,
                    f"Declared parameter {param['name']} not referenced in {sh_path.name}",
                )

        # Verify snippet-sysinfo.txt is single-line printable ASCII (compatible with allowMultiline=false)
        snippet_raw = (scripts_dir / "snippet-sysinfo.txt").read_bytes()
        self.assertGreater(len(snippet_raw), 0)
        self.assertLessEqual(len(snippet_raw), 4096)
        for b in snippet_raw:
            self.assertGreaterEqual(b, 0x20, "snippet-sysinfo.txt must be single-line printable ASCII")
            self.assertLessEqual(b, 0x7E, "snippet-sysinfo.txt must be single-line printable ASCII")

    def test_sd_template_json_schemas(self) -> None:
        marker_path = SD_TEMPLATE_DIR / ".scriptknife-media.json"
        marker = json.loads(marker_path.read_text(encoding="utf-8"))
        self.assertEqual(marker, {"marker": "lilygo-script-army-knife", "schema": 1})

        cfg_path = SD_TEMPLATE_DIR / "config.example.json"
        cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
        self.assertEqual(
            set(cfg.keys()),
            {
                "deviceName",
                "volumeLabel",
                "keyDelayMs",
                "shellDelayMs",
                "uacDelayMs",
                "cmdReadyDelayMs",
                "lineDelayMs",
                "requireConfirmTap",
            },
        )
        self.assertIsInstance(cfg["deviceName"], str)
        self.assertTrue(cfg["deviceName"].strip())
        self.assertEqual(cfg["volumeLabel"], "TDONGLE")
        self.assertGreaterEqual(cfg["keyDelayMs"], 2)
        self.assertLessEqual(cfg["keyDelayMs"], 100)
        self.assertGreaterEqual(cfg["shellDelayMs"], 100)
        self.assertLessEqual(cfg["shellDelayMs"], 5000)
        self.assertGreaterEqual(cfg["uacDelayMs"], 500)
        self.assertLessEqual(cfg["uacDelayMs"], 10000)
        self.assertGreaterEqual(cfg["cmdReadyDelayMs"], 100)
        self.assertLessEqual(cfg["cmdReadyDelayMs"], 10000)
        self.assertGreaterEqual(cfg["lineDelayMs"], 0)
        self.assertLessEqual(cfg["lineDelayMs"], 500)
        self.assertIs(cfg["requireConfirmTap"], True)

        sidecar_path = SD_TEMPLATE_DIR / "scripts" / "sample-readme.json"
        script_path = SD_TEMPLATE_DIR / "scripts" / "sample-readme.txt"
        self.assertTrue(script_path.is_file())
        sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
        self.assertEqual(
            set(sidecar.keys()),
            {
                "name",
                "description",
                "os",
                "mode",
                "openShell",
                "admin",
                "autoApproveUac",
                "keepOpen",
                "confirmButton",
                "params",
            },
        )
        self.assertIn(sidecar["os"], {"windows", "linux", "any"})
        self.assertIn(sidecar["mode"], {"drive", "hid_raw", "hid_b64"})
        self.assertIn(sidecar["openShell"], {"run_dialog", "terminal_shortcut", "active_window"})
        self.assertIs(sidecar["admin"], False)
        self.assertIs(sidecar["autoApproveUac"], False)
        self.assertIs(sidecar["confirmButton"], True)
        self.assertIsInstance(sidecar["params"], list)

    def test_serve_script_and_readme_sections(self) -> None:
        serve_cmd = (REPO_ROOT / "Serve-PWA-Local.cmd").read_text(encoding="utf-8")
        self.assertIn("http.server", serve_cmd)
        self.assertIn("8080", serve_cmd)
        self.assertIn("pwa", serve_cmd)
        self.assertIn("localhost", serve_cmd.lower())

        readme = (REPO_ROOT / "README.md").read_text(encoding="utf-8")
        readme_lower = readme.lower()
        self.assertIn("android", readme_lower)
        self.assertIn("https", readme_lower)
        self.assertIn("airplane mode", readme_lower)
        self.assertIn("serve-pwa-local.cmd", readme_lower)
        self.assertIn("http://localhost:8080", readme_lower)
        self.assertIn("flash-tdongles3.cmd", readme_lower)
        self.assertIn("tdongle", readme_lower)
        self.assertIn("fat32", readme_lower)
        for idx in range(1, 10):
            self.assertIn(f"HW-1.{idx}", readme)
        self.assertIn("Gate 2 Hardware Acceptance Matrix", readme)
        for idx in range(1, 4):
            self.assertRegex(
                readme,
                rf"HW-2\.{idx}.*(PENDING|PASSED)",
                f"Expected HW-2.{idx} status in README.md",
            )
        self.assertIn("Gate 3 Hardware Acceptance Matrix", readme)
        for idx in range(1, 5):
            self.assertRegex(
                readme,
                rf"HW-3\.{idx}.*(PENDING|PASSED)",
                f"Expected HW-3.{idx} status in README.md",
            )
        self.assertRegex(readme, r"HW-3\.2.*PENDING", "HW-3.2 must remain PENDING until observed on Linux")
        self.assertIn("executionpolicy", readme_lower)
        self.assertIn("Gate 4 Hardware Acceptance Matrix", readme)
        for idx in range(1, 4):
            self.assertRegex(
                readme,
                rf"HW-4\.{idx}.*(PENDING|PASSED)",
                f"Expected HW-4.{idx} status in README.md",
            )

        spike_doc = REPO_ROOT / "docs" / "superpowers" / "specs" / "usb-write-hardware-spike.md"
        self.assertTrue(spike_doc.is_file(), "Missing docs/superpowers/specs/usb-write-hardware-spike.md")
        spike_text = spike_doc.read_text(encoding="utf-8")
        self.assertIn("sdmmc_read_sectors", spike_text)
        self.assertIn("sdmmc_write_sectors", spike_text)
        self.assertIn("onStartStop", spike_text)

    def test_milestone3b_state_changing_scripts_preview_and_safety(self) -> None:
        scripts_dir = SD_TEMPLATE_DIR / "scripts"
        required_m3b = [
            "win-set-static-nic.ps1",
            "win-setup-smb-share.ps1",
        ]
        forbidden_destructive_patterns = [
            re.compile(r"Get-NetIPAddress\s*\|\s*Remove-NetIPAddress", re.IGNORECASE),
            re.compile(r"Get-SmbShare\s*\|\s*Remove-SmbShare", re.IGNORECASE),
            re.compile(r"-ResetServerAddresses", re.IGNORECASE),
            re.compile(r"ExecutionPolicy\s+Bypass", re.IGNORECASE),
        ]

        for filename in required_m3b:
            ps1_path = scripts_dir / filename
            sidecar_path = ps1_path.with_suffix(".json")
            self.assertTrue(ps1_path.is_file(), f"Missing M3b script: {filename}")
            self.assertTrue(sidecar_path.is_file(), f"Missing M3b sidecar: {sidecar_path.name}")

            sidecar = json.loads(sidecar_path.read_text(encoding="utf-8"))
            self.assertEqual(sidecar["os"], "windows")
            self.assertEqual(sidecar["mode"], "drive")
            self.assertEqual(sidecar["openShell"], "run_dialog")
            self.assertIs(sidecar["admin"], True, f"{filename} must require admin=true")
            self.assertIs(
                sidecar["autoApproveUac"],
                False,
                f"{filename} must default autoApproveUac=false",
            )
            self.assertIs(sidecar["keepOpen"], True)
            self.assertIs(sidecar["confirmButton"], True)

            text = ps1_path.read_text(encoding="utf-8")
            self.assertIn("PREVIEW", text.upper(), f"{filename} must display a clear preview")
            self.assertIn("Read-Host", text, f"{filename} must prompt operator before applying by default")
            for pat in forbidden_destructive_patterns:
                self.assertIsNone(
                    pat.search(text),
                    f"Forbidden blanket destructive pattern {pat.pattern!r} in {filename}",
                )


if __name__ == "__main__":
    unittest.main()
