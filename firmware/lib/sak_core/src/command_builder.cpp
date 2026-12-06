#include "command_builder.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

#include "file_codec.h"
#include "sak_constants.h"

namespace {

std::string toUpperAscii(const std::string& input) {
  std::string out = input;
  for (char& ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string trimAscii(const std::string& input) {
  size_t start = 0;
  while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start])) != 0) {
    ++start;
  }
  size_t end = input.size();
  while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1])) != 0) {
    --end;
  }
  return input.substr(start, end - start);
}

bool parseUnsignedBounded(const std::string& raw,
                          uint32_t minVal,
                          uint32_t maxVal,
                          uint32_t& outVal) {
  const std::string trimmed = trimAscii(raw);
  if (trimmed.empty() || trimmed.size() > 10U) {
    return false;
  }
  uint64_t acc = 0;
  for (char ch : trimmed) {
    if (ch < '0' || ch > '9') {
      return false;
    }
    acc = acc * 10ULL + static_cast<uint64_t>(ch - '0');
    if (acc > static_cast<uint64_t>(maxVal)) {
      return false;
    }
  }
  if (acc < static_cast<uint64_t>(minVal)) {
    return false;
  }
  outVal = static_cast<uint32_t>(acc);
  return true;
}

bool lookupModifierToken(const std::string& upper, uint8_t& outMod) {
  if (upper == "CTRL" || upper == "CONTROL") {
    outMod = SAK_KEY_LEFT_CTRL;
    return true;
  }
  if (upper == "SHIFT") {
    outMod = SAK_KEY_LEFT_SHIFT;
    return true;
  }
  if (upper == "ALT" || upper == "OPTION") {
    outMod = SAK_KEY_LEFT_ALT;
    return true;
  }
  if (upper == "GUI" || upper == "WIN" || upper == "WINDOWS" ||
      upper == "SUPER" || upper == "COMMAND" || upper == "META") {
    outMod = SAK_KEY_LEFT_GUI;
    return true;
  }
  return false;
}

bool lookupNamedKeyToken(const std::string& upper, uint8_t& outKey) {
  if (upper == "ENTER" || upper == "RETURN") {
    outKey = SAK_KEY_RETURN;
    return true;
  }
  if (upper == "ESC" || upper == "ESCAPE") {
    outKey = SAK_KEY_ESC;
    return true;
  }
  if (upper == "TAB") {
    outKey = SAK_KEY_TAB;
    return true;
  }
  if (upper == "SPACE") {
    outKey = static_cast<uint8_t>(' ');
    return true;
  }
  if (upper == "BACKSPACE" || upper == "BKSP") {
    outKey = SAK_KEY_BACKSPACE;
    return true;
  }
  if (upper == "DELETE" || upper == "DEL") {
    outKey = SAK_KEY_DELETE;
    return true;
  }
  if (upper == "INSERT" || upper == "INS") {
    outKey = SAK_KEY_INSERT;
    return true;
  }
  if (upper == "HOME") {
    outKey = SAK_KEY_HOME;
    return true;
  }
  if (upper == "END") {
    outKey = SAK_KEY_END;
    return true;
  }
  if (upper == "PAGEUP" || upper == "PAGE_UP" || upper == "PGUP") {
    outKey = SAK_KEY_PAGE_UP;
    return true;
  }
  if (upper == "PAGEDOWN" || upper == "PAGE_DOWN" || upper == "PGDN") {
    outKey = SAK_KEY_PAGE_DOWN;
    return true;
  }
  if (upper == "UP" || upper == "UPARROW" || upper == "UP_ARROW") {
    outKey = SAK_KEY_UP_ARROW;
    return true;
  }
  if (upper == "DOWN" || upper == "DOWNARROW" || upper == "DOWN_ARROW") {
    outKey = SAK_KEY_DOWN_ARROW;
    return true;
  }
  if (upper == "LEFT" || upper == "LEFTARROW" || upper == "LEFT_ARROW") {
    outKey = SAK_KEY_LEFT_ARROW;
    return true;
  }
  if (upper == "RIGHT" || upper == "RIGHTARROW" || upper == "RIGHT_ARROW") {
    outKey = SAK_KEY_RIGHT_ARROW;
    return true;
  }
  if (upper == "CAPSLOCK" || upper == "CAPS_LOCK") {
    outKey = SAK_KEY_CAPS_LOCK;
    return true;
  }
  if (upper.size() >= 2U && upper.size() <= 3U && upper[0] == 'F') {
    uint32_t fNum = 0;
    if (parseUnsignedBounded(upper.substr(1), 1U, 12U, fNum)) {
      outKey = static_cast<uint8_t>(SAK_KEY_F1 + (fNum - 1U));
      return true;
    }
  }
  return false;
}

bool tokenizeComboSpec(const std::string& spec, std::vector<std::string>& outTokens) {
  outTokens.clear();
  const std::string trimmed = trimAscii(spec);
  if (trimmed.empty() || trimmed.size() > 64U) {
    return false;
  }

  // First split on whitespace and '+' (treating standalone '+' after space as literal '+').
  std::vector<std::string> coarse;
  size_t i = 0;
  while (i < trimmed.size()) {
    while (i < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[i])) != 0) {
      ++i;
    }
    if (i >= trimmed.size()) {
      break;
    }
    size_t start = i;
    while (i < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[i])) == 0) {
      ++i;
    }
    const std::string word = trimmed.substr(start, i - start);
    if (word == "+" || word == "-") {
      coarse.push_back(word);
      continue;
    }
    // Split on '+' inside compound words like CTRL+ALT+DELETE.
    size_t pos = 0;
    while (pos < word.size()) {
      const size_t plus = word.find('+', pos);
      if (plus == std::string::npos) {
        coarse.push_back(word.substr(pos));
        break;
      }
      if (plus > pos) {
        coarse.push_back(word.substr(pos, plus - pos));
      } else {
        return false;
      }
      pos = plus + 1U;
      if (pos >= word.size()) {
        return false;
      }
    }
  }

  // Expand hyphenated modifier prefixes like CTRL-ALT, CTRL-SHIFT, ALT-SHIFT, GUI-SHIFT.
  for (const std::string& tok : coarse) {
    if (tok.size() > 1U && tok.find('-') != std::string::npos) {
      std::vector<std::string> parts;
      size_t p = 0;
      bool validParts = true;
      while (p < tok.size()) {
        const size_t dash = tok.find('-', p);
        if (dash == std::string::npos) {
          parts.push_back(tok.substr(p));
          break;
        }
        if (dash == p || dash + 1U >= tok.size()) {
          validParts = false;
          break;
        }
        parts.push_back(tok.substr(p, dash - p));
        p = dash + 1U;
      }
      uint8_t dummyMod = 0;
      if (validParts && parts.size() >= 2U && lookupModifierToken(toUpperAscii(parts[0]), dummyMod)) {
        for (std::string& part : parts) {
          outTokens.push_back(std::move(part));
        }
        continue;
      }
    }
    outTokens.push_back(tok);
  }

  return !outTokens.empty();
}

std::string toLowerAscii(const std::string& input) {
  std::string out = input;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string toWindowsBackslashes(const std::string& relPath) {
  std::string out = relPath;
  for (char& ch : out) {
    if (ch == '/') {
      ch = '\\';
    }
  }
  return out;
}

std::string extractLowerExtension(const std::string& filename) {
  const size_t slash = filename.find_last_of('/');
  const size_t baseStart = (slash == std::string::npos) ? 0U : (slash + 1U);
  const size_t dot = filename.find_last_of('.');
  if (dot == std::string::npos || dot <= baseStart || dot + 1 >= filename.size()) {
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

bool parseKeyComboSpec(const std::string& spec,
                       HidMacroStep& outStep,
                       std::string& outErr) {
  outStep = HidMacroStep{};
  outErr.clear();

  std::vector<std::string> tokens;
  if (!tokenizeComboSpec(spec, tokens)) {
    outErr = "Empty or malformed key combo";
    return false;
  }

  uint8_t mods[3] = {0, 0, 0};
  size_t modCount = 0;
  uint8_t key = 0;

  for (const std::string& tok : tokens) {
    const std::string upper = toUpperAscii(tok);
    uint8_t modCode = 0;
    if (lookupModifierToken(upper, modCode)) {
      bool duplicate = false;
      for (size_t m = 0; m < modCount; ++m) {
        if (mods[m] == modCode) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) {
        if (modCount >= 3U) {
          outErr = "Too many modifiers in key combo (max 3)";
          return false;
        }
        mods[modCount++] = modCode;
      }
      continue;
    }

    if (key != 0U) {
      outErr = "Key combo may contain at most one non-modifier key: " + spec;
      return false;
    }

    uint8_t namedKey = 0;
    if (lookupNamedKeyToken(upper, namedKey)) {
      key = namedKey;
      continue;
    }

    if (tok.size() == 1U) {
      const unsigned char uch = static_cast<unsigned char>(tok[0]);
      if (uch >= 0x21U && uch <= 0x7EU) {
        key = static_cast<uint8_t>(std::tolower(uch));
        continue;
      }
    }

    outErr = "Unsupported key token in combo: " + tok;
    return false;
  }

  if (modCount == 0U && key == 0U) {
    outErr = "Empty key combo";
    return false;
  }

  outStep.kind = MacroOpKind::KeyCombo;
  outStep.mod1 = mods[0];
  outStep.mod2 = mods[1];
  outStep.mod3 = mods[2];
  outStep.key = key;
  return true;
}

bool buildKeyComboCommand(const std::string& comboSpec,
                          BuiltCommand& out,
                          std::string& outErr) {
  out = BuiltCommand{};
  outErr.clear();

  HidMacroStep step{};
  if (!parseKeyComboSpec(comboSpec, step, outErr)) {
    return false;
  }

  // Enforce spec safety invariant: never allow standalone remote UAC approval combo.
  if (step.mod1 == SAK_KEY_LEFT_ALT && step.mod2 == 0U && step.mod3 == 0U &&
      step.key == static_cast<uint8_t>('y')) {
    outErr = "Standalone UAC approval is not supported";
    return false;
  }

  out.openShell = ShellOpenMode::ActiveWindow;
  out.windowsTwoStageCmd = false;
  out.requestElevationPrompt = false;
  out.autoApproveUac = false;
  out.isMacro = true;
  out.macroSteps.push_back(std::move(step));
  return true;
}

bool parseDuckyScript(const std::string& scriptContent,
                      std::vector<HidMacroStep>& outSteps,
                      std::string& outErr) {
  outSteps.clear();
  outErr.clear();

  if (scriptContent.empty()) {
    outErr = "Macro script must not be empty";
    return false;
  }
  if (scriptContent.size() > MAX_DUCKY_SCRIPT_BYTES) {
    outErr = "Macro script exceeds 12288-byte maximum";
    return false;
  }
  for (char ch : scriptContent) {
    if (ch == '\0') {
      outErr = "Macro script must not contain NUL bytes";
      return false;
    }
  }

  uint32_t defaultDelayMs = 0;
  std::vector<HidMacroStep> lastCmdSteps;
  size_t lineNo = 0;
  size_t pos = 0;

  while (pos < scriptContent.size()) {
    ++lineNo;
    size_t eol = scriptContent.find('\n', pos);
    std::string rawLine =
        (eol == std::string::npos) ? scriptContent.substr(pos)
                                   : scriptContent.substr(pos, eol - pos);
    pos = (eol == std::string::npos) ? scriptContent.size() : (eol + 1U);
    if (!rawLine.empty() && rawLine.back() == '\r') {
      rawLine.pop_back();
    }

    const std::string trimmed = trimAscii(rawLine);
    if (trimmed.empty()) {
      continue;
    }
    if (trimmed[0] == '#' ||
        (trimmed.size() >= 2U && trimmed[0] == '/' && trimmed[1] == '/')) {
      continue;
    }

    // Split first directive keyword from remainder.
    size_t sp = 0;
    while (sp < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[sp])) == 0) {
      ++sp;
    }
    const std::string cmdUpper = toUpperAscii(trimmed.substr(0, sp));
    const std::string restRaw = (sp < trimmed.size()) ? trimmed.substr(sp + 1U) : std::string();

    if (cmdUpper == "REM") {
      continue;
    }

    if (cmdUpper == "DEFAULT_DELAY" || cmdUpper == "DEFAULTDELAY") {
      uint32_t ms = 0;
      if (!parseUnsignedBounded(restRaw, 0U, 10000U, ms)) {
        outErr = "Line " + std::to_string(lineNo) + ": DEFAULT_DELAY must be 0..10000 ms";
        outSteps.clear();
        return false;
      }
      defaultDelayMs = ms;
      continue;
    }

    if (cmdUpper == "REPEAT") {
      uint32_t count = 0;
      if (!parseUnsignedBounded(restRaw, 1U, 50U, count)) {
        outErr = "Line " + std::to_string(lineNo) + ": REPEAT count must be 1..50";
        outSteps.clear();
        return false;
      }
      if (lastCmdSteps.empty()) {
        outErr = "Line " + std::to_string(lineNo) + ": REPEAT has no preceding command";
        outSteps.clear();
        return false;
      }
      for (uint32_t r = 0; r < count; ++r) {
        if (defaultDelayMs > 0U) {
          if (outSteps.size() >= MAX_MACRO_STEPS) {
            outErr = "Macro exceeds maximum step limit (" + std::to_string(MAX_MACRO_STEPS) + ")";
            outSteps.clear();
            return false;
          }
          HidMacroStep dStep{};
          dStep.kind = MacroOpKind::DelayMs;
          dStep.delayMs = defaultDelayMs;
          outSteps.push_back(dStep);
        }
        for (const HidMacroStep& s : lastCmdSteps) {
          if (outSteps.size() >= MAX_MACRO_STEPS) {
            outErr = "Macro exceeds maximum step limit (" + std::to_string(MAX_MACRO_STEPS) + ")";
            outSteps.clear();
            return false;
          }
          outSteps.push_back(s);
        }
      }
      continue;
    }

    std::vector<HidMacroStep> cmdSteps;
    bool isExplicitDelay = false;

    if (cmdUpper == "DELAY") {
      uint32_t ms = 0;
      if (!parseUnsignedBounded(restRaw, 1U, 60000U, ms)) {
        outErr = "Line " + std::to_string(lineNo) + ": DELAY must be 1..60000 ms";
        outSteps.clear();
        return false;
      }
      HidMacroStep dStep{};
      dStep.kind = MacroOpKind::DelayMs;
      dStep.delayMs = ms;
      cmdSteps.push_back(dStep);
      isExplicitDelay = true;
    } else if (cmdUpper == "STRING" || cmdUpper == "STRINGLN") {
      if (sp >= trimmed.size() || restRaw.empty()) {
        outErr = "Line " + std::to_string(lineNo) + ": " + cmdUpper + " requires text";
        outSteps.clear();
        return false;
      }
      if (!isPrintableAsciiSingleLine(restRaw)) {
        outErr = "Line " + std::to_string(lineNo) + ": " + cmdUpper +
                 " must contain printable ASCII (0x20..0x7E) only";
        outSteps.clear();
        return false;
      }
      HidMacroStep tStep{};
      tStep.kind = MacroOpKind::TypeString;
      tStep.text = restRaw;
      cmdSteps.push_back(std::move(tStep));
      if (cmdUpper == "STRINGLN") {
        HidMacroStep enterStep{};
        enterStep.kind = MacroOpKind::KeyCombo;
        enterStep.key = SAK_KEY_RETURN;
        cmdSteps.push_back(enterStep);
      }
    } else {
      HidMacroStep kStep{};
      std::string comboErr;
      if (!parseKeyComboSpec(trimmed, kStep, comboErr)) {
        outErr = "Line " + std::to_string(lineNo) + ": " + comboErr;
        outSteps.clear();
        return false;
      }
      cmdSteps.push_back(kStep);
    }

    if (defaultDelayMs > 0U && !outSteps.empty() && !isExplicitDelay) {
      if (outSteps.size() >= MAX_MACRO_STEPS) {
        outErr = "Macro exceeds maximum step limit (" + std::to_string(MAX_MACRO_STEPS) + ")";
        outSteps.clear();
        return false;
      }
      HidMacroStep dStep{};
      dStep.kind = MacroOpKind::DelayMs;
      dStep.delayMs = defaultDelayMs;
      outSteps.push_back(dStep);
    }

    for (const HidMacroStep& s : cmdSteps) {
      if (outSteps.size() >= MAX_MACRO_STEPS) {
        outErr = "Macro exceeds maximum step limit (" + std::to_string(MAX_MACRO_STEPS) + ")";
        outSteps.clear();
        return false;
      }
      outSteps.push_back(s);
    }
    lastCmdSteps = std::move(cmdSteps);
  }

  if (outSteps.empty()) {
    outErr = "Macro script contains no executable commands";
    return false;
  }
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
      const std::string winRelPath = toWindowsBackslashes(entry.filename);
      std::string psScript = "Clear-Host; " + buildPsDriveLocatorPrefix(cfg.volumeLabel);
      psScript += "& (Join-Path $m[0].RootDirectory.FullName 'scripts\\";
      psScript += winRelPath;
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

      const std::string winRelPath = toWindowsBackslashes(entry.filename);
      std::string cmd = "cls & ";
      cmd += envPrefix;
      cmd += "for /f \"usebackq delims=\" %D in (`powershell -NoLogo -NoProfile -EncodedCommand \"";
      cmd += locatorB64;
      cmd += "\"`) do @if exist \"%Dscripts\\";
      cmd += winRelPath;
      cmd += "\" call \"%Dscripts\\";
      cmd += winRelPath;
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

  if (entry.mode == ExecMode::HidMacro) {
    if (!parseDuckyScript(scriptContent, out.macroSteps, outErr)) {
      out = BuiltCommand{};
      return false;
    }
    out.openShell = ShellOpenMode::ActiveWindow;
    out.windowsTwoStageCmd = false;
    out.requestElevationPrompt = false;
    out.autoApproveUac = false;
    out.isMacro = true;
    out.appendEnter = false;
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
