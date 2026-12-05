#include "command_builder.h"

#include <cctype>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

#include "file_codec.h"
#include "sak_constants.h"

namespace {

std::string toLowerAscii(const std::string& input) {
  std::string out = input;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string extractLowerExtension(const std::string& filename) {
  const size_t dot = filename.find_last_of('.');
  if (dot == std::string::npos || dot == 0 || dot + 1 >= filename.size()) {
    return "";
  }
  return toLowerAscii(filename.substr(dot));
}

bool isPrintableAsciiSingleLine(const std::string& s) {
  for (char ch : s) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch < 0x20U || uch > 0x7EU) {
      return false;
    }
  }
  return true;
}

bool isSafePsParamName(const std::string& name) {
  if (name.empty() || name.size() > 64U) {
    return false;
  }
  const unsigned char first = static_cast<unsigned char>(name.front());
  if (std::isalpha(first) == 0 && name.front() != '_') {
    return false;
  }
  for (char ch : name) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (std::isalnum(uch) == 0 && ch != '_' && ch != '-') {
      return false;
    }
  }
  return true;
}

bool isSafeShellIdentifier(const std::string& name) {
  if (name.empty() || name.size() > 64U) {
    return false;
  }
  const unsigned char first = static_cast<unsigned char>(name.front());
  if (std::isalpha(first) == 0 && name.front() != '_') {
    return false;
  }
  for (char ch : name) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (std::isalnum(uch) == 0 && ch != '_') {
      return false;
    }
  }
  return true;
}

bool isSafeCmdEnvVarName(const std::string& name) {
  if (name.empty() || name.size() > 64U) {
    return false;
  }
  const unsigned char first = static_cast<unsigned char>(name.front());
  if (std::isalpha(first) == 0 && name.front() != '_') {
    return false;
  }
  for (char ch : name) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (std::isalnum(uch) == 0 && ch != '_' && ch != '-') {
      return false;
    }
  }
  return true;
}

bool hasDisallowedCmdMetachar(const std::string& value) {
  for (char ch : value) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch < 0x20U || uch > 0x7EU) {
      return true;
    }
    switch (ch) {
      case '"':
      case '%':
      case '!':
      case '^':
      case '&':
      case '|':
      case '<':
      case '>':
        return true;
      default:
        break;
    }
  }
  return false;
}

std::string escapePsSingleQuoted(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) {
    if (ch == '\'') {
      out += "''";
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

std::string escapePosixSingleQuoted(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) {
    if (ch == '\'') {
      out += "'\\''";
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

std::string buildPsDriveLocatorPrefix(const std::string& volumeLabel) {
  const std::string escapedLabel = escapePsSingleQuoted(volumeLabel);
  std::string ps;
  ps.reserve(512U);
  ps += "$m = @([System.IO.DriveInfo]::GetDrives() | Where-Object { "
        "$_.IsReady -and $_.VolumeLabel -eq '";
  ps += escapedLabel;
  ps += "' -and (Test-Path (Join-Path $_.RootDirectory.FullName '.scriptknife-media.json')) "
        "-and $(try { (Get-Content -Raw (Join-Path $_.RootDirectory.FullName '.scriptknife-media.json') "
        "| ConvertFrom-Json).marker -eq '";
  ps += MEDIA_MARKER_VALUE;
  ps += "' } catch { $false }) }); "
        "if ($m.Count -ne 1) { "
        "if ($m.Count -eq 0) { Write-Error 'ScriptKnife media not found' } "
        "else { Write-Error 'Ambiguous: multiple ScriptKnife volumes found' }; "
        "exit 2 }; ";
  return ps;
}

void appendUtf16LeCodeUnit(std::string& out, uint16_t cu) {
  out.push_back(static_cast<char>(cu & 0xFFU));
  out.push_back(static_cast<char>((cu >> 8) & 0xFFU));
}

}  // namespace

std::string encodeUtf16LeBase64(const std::string& utf8OrAscii) {
  std::string utf16le;
  utf16le.reserve(utf8OrAscii.size() * 2U);

  size_t i = 0;
  const size_t n = utf8OrAscii.size();
  while (i < n) {
    const uint8_t b0 = static_cast<uint8_t>(utf8OrAscii[i]);
    if (b0 < 0x80U) {
      appendUtf16LeCodeUnit(utf16le, static_cast<uint16_t>(b0));
      ++i;
      continue;
    }

    uint32_t cp = 0xFFFD;
    size_t consumed = 1;
    if ((b0 & 0xE0U) == 0xC0U && i + 1U < n) {
      const uint8_t b1 = static_cast<uint8_t>(utf8OrAscii[i + 1U]);
      if ((b1 & 0xC0U) == 0x80U) {
        const uint32_t v = ((static_cast<uint32_t>(b0 & 0x1FU) << 6) |
                            static_cast<uint32_t>(b1 & 0x3FU));
        if (v >= 0x80U) {
          cp = v;
          consumed = 2;
        }
      }
    } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < n) {
      const uint8_t b1 = static_cast<uint8_t>(utf8OrAscii[i + 1U]);
      const uint8_t b2 = static_cast<uint8_t>(utf8OrAscii[i + 2U]);
      if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
        const uint32_t v = ((static_cast<uint32_t>(b0 & 0x0FU) << 12) |
                            (static_cast<uint32_t>(b1 & 0x3FU) << 6) |
                            static_cast<uint32_t>(b2 & 0x3FU));
        if (v >= 0x800U && (v < 0xD800U || v > 0xDFFFU)) {
          cp = v;
          consumed = 3;
        }
      }
    } else if ((b0 & 0xF8U) == 0xF0U && i + 3U < n) {
      const uint8_t b1 = static_cast<uint8_t>(utf8OrAscii[i + 1U]);
      const uint8_t b2 = static_cast<uint8_t>(utf8OrAscii[i + 2U]);
      const uint8_t b3 = static_cast<uint8_t>(utf8OrAscii[i + 3U]);
      if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
        const uint32_t v = ((static_cast<uint32_t>(b0 & 0x07U) << 18) |
                            (static_cast<uint32_t>(b1 & 0x3FU) << 12) |
                            (static_cast<uint32_t>(b2 & 0x3FU) << 6) |
                            static_cast<uint32_t>(b3 & 0x3FU));
        if (v >= 0x10000U && v <= 0x10FFFFU) {
          cp = v;
          consumed = 4;
        }
      }
    }

    if (cp <= 0xFFFFU) {
      appendUtf16LeCodeUnit(utf16le, static_cast<uint16_t>(cp));
    } else {
      const uint32_t adjusted = cp - 0x10000U;
      const uint16_t high = static_cast<uint16_t>(0xD800U + (adjusted >> 10));
      const uint16_t low = static_cast<uint16_t>(0xDC00U + (adjusted & 0x3FFU));
      appendUtf16LeCodeUnit(utf16le, high);
      appendUtf16LeCodeUnit(utf16le, low);
    }
    i += consumed;
  }

  return base64Encode(utf16le);
}

bool normalizeHidText(const std::string& raw,
                      bool allowMultiline,
                      size_t maxBytes,
                      std::string& outNormalized,
                      std::string& outErr) {
  outNormalized.clear();
  outErr.clear();

  if (raw.empty()) {
    outErr = "Text must not be empty";
    return false;
  }
  if (raw.size() > maxBytes) {
    outErr = "Text exceeds maximum allowed length (" + std::to_string(maxBytes) + " bytes)";
    return false;
  }

  if (!allowMultiline) {
    for (char ch : raw) {
      if (ch == '\0') {
        outErr = "Text must not contain NUL bytes";
        return false;
      }
      if (ch == '\r' || ch == '\n') {
        outErr = "Multiline text requires explicit allowMultiline=true";
        return false;
      }
      const unsigned char uch = static_cast<unsigned char>(ch);
      if (uch < 0x20U || uch > 0x7EU) {
        outErr = "Text must contain printable ASCII (0x20..0x7E) only";
        return false;
      }
    }
    outNormalized = raw;
    return true;
  }

  std::string normalized;
  normalized.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    const char ch = raw[i];
    if (ch == '\0') {
      outErr = "Text must not contain NUL bytes";
      return false;
    }
    if (ch == '\r') {
      if (i + 1U < raw.size() && raw[i + 1U] == '\n') {
        ++i;
      }
      normalized.push_back('\n');
      continue;
    }
    if (ch == '\n') {
      normalized.push_back('\n');
      continue;
    }
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch < 0x20U || uch > 0x7EU) {
      outErr = "Text must contain printable ASCII (0x20..0x7E) and line breaks only";
      return false;
    }
    normalized.push_back(ch);
  }

  // Strip all trailing line breaks so trailing newlines never submit the last line
  // unless appendEnter == true.
  while (!normalized.empty() && normalized.back() == '\n') {
    normalized.pop_back();
  }

  if (normalized.empty()) {
    outErr = "Text must not be empty after stripping trailing line breaks";
    return false;
  }

  outNormalized = std::move(normalized);
  return true;
}

bool buildQuickTypeCommand(const std::string& text,
                           bool appendEnter,
                           bool allowMultiline,
                           BuiltCommand& out,
                           std::string& outErr) {
  out = BuiltCommand{};
  outErr.clear();

  out.openShell = ShellOpenMode::ActiveWindow;
  out.windowsTwoStageCmd = false;
  out.requestElevationPrompt = false;
  out.autoApproveUac = false;
  out.appendEnter = appendEnter;
  out.allowMultiline = allowMultiline;

  if (!normalizeHidText(text, allowMultiline, MAX_QUICK_TYPE_BYTES, out.payloadToType, outErr)) {
    out = BuiltCommand{};
    return false;
  }
  return true;
}

bool buildExecutionCommand(const ScriptEntry& entry,
                           const AppConfig& cfg,
                           const std::vector<std::pair<std::string, std::string>>& params,
                           const std::string& scriptContent,
                           bool appendEnter,
                           bool allowMultiline,
                           TransportOrigin origin,
                           BuiltCommand& out,
                           std::string& outErr) {
  out = BuiltCommand{};
  outErr.clear();

  if (!isSafeScriptFilename(entry.filename) || !isSupportedScriptFile(entry.filename)) {
    outErr = "Invalid or unsupported script filename: " + entry.filename;
    return false;
  }

  // Strict opt-in autoApproveUac guardrails.
  if (entry.autoApproveUac) {
    if (origin == TransportOrigin::MqttGroup) {
      outErr = "autoApproveUac is disallowed for MQTT group broadcasts";
      return false;
    }
    if (entry.os != TargetOs::Windows) {
      outErr = "autoApproveUac is only permitted for Windows scripts";
      return false;
    }
    if (!entry.admin) {
      outErr = "autoApproveUac requires admin=true";
      return false;
    }
    if (entry.mode != ExecMode::Drive) {
      outErr = "autoApproveUac is only permitted for Windows drive-mode scripts";
      return false;
    }
    if (entry.openShell != ShellOpenMode::RunDialog) {
      outErr = "autoApproveUac requires openShell=run_dialog";
      return false;
    }
  }

  // Reject duplicate incoming parameter keys.
  std::unordered_map<std::string, std::string> suppliedParams;
  suppliedParams.reserve(params.size());
  for (const auto& kv : params) {
    if (!suppliedParams.emplace(kv.first, kv.second).second) {
      outErr = "Duplicate parameter: " + kv.first;
      return false;
    }
  }

  // Collect declared parameter names and reject unknown keys for structured modes.
  std::unordered_set<std::string> declaredNames;
  declaredNames.reserve(entry.params.size());
  for (const ScriptParam& p : entry.params) {
    if (!declaredNames.insert(p.name).second) {
      outErr = "Duplicate declared parameter in sidecar: " + p.name;
      return false;
    }
  }

  if (entry.mode == ExecMode::Drive || entry.mode == ExecMode::HidB64) {
    for (const auto& kv : params) {
      if (declaredNames.find(kv.first) == declaredNames.end()) {
        outErr = "Unknown parameter not declared in script metadata: " + kv.first;
        return false;
      }
    }
  }

  // Resolve values and enforce required parameters.
  std::vector<std::pair<std::string, std::string>> resolvedParams;
  resolvedParams.reserve(entry.params.size());
  for (const ScriptParam& p : entry.params) {
    std::string val = p.defaultValue;
    const auto it = suppliedParams.find(p.name);
    if (it != suppliedParams.end()) {
      val = it->second;
    }
    if (p.required && val.empty()) {
      outErr = "Missing required parameter: " + p.name;
      return false;
    }
    resolvedParams.emplace_back(p.name, std::move(val));
  }

  const std::string ext = extractLowerExtension(entry.filename);

  if (entry.mode == ExecMode::Drive) {
    if (cfg.volumeLabel.empty() || !isPrintableAsciiSingleLine(cfg.volumeLabel)) {
      outErr = "Invalid configured volumeLabel";
      return false;
    }

    if (ext == ".ps1") {
      std::string psScript = "Clear-Host; " + buildPsDriveLocatorPrefix(cfg.volumeLabel);
      psScript += "& (Join-Path $m[0].RootDirectory.FullName 'scripts\\";
      psScript += entry.filename;
      psScript += "')";

      for (const auto& kv : resolvedParams) {
        if (!isSafePsParamName(kv.first)) {
          outErr = "Unsafe PowerShell parameter name: " + kv.first;
          return false;
        }
        if (kv.second.empty()) {
          continue;
        }
        if (!isPrintableAsciiSingleLine(kv.second)) {
          outErr = "Parameter '" + kv.first + "' must contain single-line printable ASCII only";
          return false;
        }
        psScript += " -";
        psScript += kv.first;
        psScript += " '";
        psScript += escapePsSingleQuoted(kv.second);
        psScript += "'";
      }

      std::string cmd = "cls & powershell -NoLogo -NoProfile ";
      if (entry.keepOpen) {
        cmd += "-NoExit ";
      }
      cmd += "-EncodedCommand ";
      cmd += encodeUtf16LeBase64(psScript);

      out.openShell = entry.openShell;
      out.windowsTwoStageCmd = (entry.openShell == ShellOpenMode::RunDialog);
      out.requestElevationPrompt = entry.admin;
      out.autoApproveUac = entry.autoApproveUac;
      out.payloadToType = std::move(cmd);
      out.appendEnter = appendEnter;
      out.allowMultiline = false;
      return true;
    }

    if (ext == ".bat" || ext == ".cmd") {
      std::string envPrefix;
      for (const auto& kv : resolvedParams) {
        if (!isSafeCmdEnvVarName(kv.first)) {
          outErr = "Unsafe cmd parameter name: " + kv.first;
          return false;
        }
        if (kv.second.empty()) {
          continue;
        }
        if (hasDisallowedCmdMetachar(kv.second)) {
          outErr = "Parameter '" + kv.first + "' contains disallowed cmd metacharacter";
          return false;
        }
        envPrefix += "set \"";
        envPrefix += kv.first;
        envPrefix += "=";
        envPrefix += kv.second;
        envPrefix += "\" & ";
      }

      std::string psLocator = buildPsDriveLocatorPrefix(cfg.volumeLabel);
      psLocator += "Write-Output $m[0].RootDirectory.FullName";
      const std::string locatorB64 = encodeUtf16LeBase64(psLocator);

      std::string cmd = "cls & ";
      cmd += envPrefix;
      cmd += "for /f \"usebackq delims=\" %D in (`powershell -NoLogo -NoProfile -EncodedCommand \"";
      cmd += locatorB64;
      cmd += "\"`) do @if exist \"%Dscripts\\";
      cmd += entry.filename;
      cmd += "\" call \"%Dscripts\\";
      cmd += entry.filename;
      cmd += "\"";

      out.openShell = entry.openShell;
      out.windowsTwoStageCmd = (entry.openShell == ShellOpenMode::RunDialog);
      out.requestElevationPrompt = entry.admin;
      out.autoApproveUac = entry.autoApproveUac;
      out.payloadToType = std::move(cmd);
      out.appendEnter = appendEnter;
      out.allowMultiline = false;
      return true;
    }

    outErr = "Drive execution mode only supports .ps1, .bat, or .cmd files";
    return false;
  }

  if (entry.mode == ExecMode::HidB64) {
    if (scriptContent.empty()) {
      outErr = "Script content must not be empty for hid_b64 mode";
      return false;
    }
    if (scriptContent.size() > MAX_HID_B64_SCRIPT_BYTES) {
      outErr = "Script content exceeds 4096-byte hid_b64 limit";
      return false;
    }

    std::string envExports;
    for (const auto& kv : resolvedParams) {
      if (!isSafeShellIdentifier(kv.first)) {
        outErr = "Unsafe POSIX environment variable name: " + kv.first;
        return false;
      }
      if (kv.second.empty()) {
        continue;
      }
      if (!isPrintableAsciiSingleLine(kv.second)) {
        outErr = "Parameter '" + kv.first + "' must contain single-line printable ASCII only";
        return false;
      }
      envExports += kv.first;
      envExports += "='";
      envExports += escapePosixSingleQuoted(kv.second);
      envExports += "' ";
    }

    const std::string b64 = base64Encode(scriptContent);
    std::string cmd =
        "f=$(mktemp) && trap 'rm -f \"$f\"' EXIT && chmod 700 \"$f\" && printf '%s' '";
    cmd += b64;
    cmd += "' | base64 -d > \"$f\" && ";
    if (entry.admin) {
      if (!envExports.empty()) {
        cmd += "sudo env ";
        cmd += envExports;
      } else {
        cmd += "sudo ";
      }
    } else {
      cmd += envExports;
    }
    cmd += "\"$f\"";

    out.openShell = entry.openShell;
    out.windowsTwoStageCmd = false;
    out.requestElevationPrompt = false;
    out.autoApproveUac = false;
    out.payloadToType = std::move(cmd);
    out.appendEnter = appendEnter;
    out.allowMultiline = false;
    return true;
  }

  // ExecMode::HidRaw
  if (!normalizeHidText(scriptContent, allowMultiline, MAX_QUICK_TYPE_BYTES, out.payloadToType, outErr)) {
    out = BuiltCommand{};
    return false;
  }

  out.openShell = entry.openShell;
  out.windowsTwoStageCmd = false;
  out.requestElevationPrompt = false;
  out.autoApproveUac = false;
  out.appendEnter = appendEnter;
  out.allowMultiline = allowMultiline;
  return true;
}
