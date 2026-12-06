#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "app_config.h"
#include "script_catalog.h"

// Pure C++ hardened command builder for Windows Drive, Linux hid_b64, hid_raw,
// and Quick Type payloads. Zero Arduino or ESP-IDF headers allowed.

enum class TransportOrigin {
  BleSingleSession,
  MqttSingle,
  MqttGroup,
};

enum class MacroOpKind : uint8_t {
  TypeString,
  KeyCombo,
  DelayMs,
};

struct HidMacroStep {
  MacroOpKind kind = MacroOpKind::DelayMs;
  uint8_t mod1 = 0;
  uint8_t mod2 = 0;
  uint8_t mod3 = 0;
  uint8_t key = 0;
  uint32_t delayMs = 0;
  std::string text;
};

struct BuiltCommand {
  ShellOpenMode openShell = ShellOpenMode::ActiveWindow;
  bool windowsTwoStageCmd = false;
  bool requestElevationPrompt = false;
  bool autoApproveUac = false;
  std::string payloadToType;
  bool appendEnter = false;
  bool allowMultiline = false;
  bool isMacro = false;
  std::vector<HidMacroStep> macroSteps;
};

std::string encodeUtf16LeBase64(const std::string& utf8OrAscii);

bool normalizeHidText(const std::string& raw,
                      bool allowMultiline,
                      size_t maxBytes,
                      std::string& outNormalized,
                      std::string& outErr);

bool parseKeyComboSpec(const std::string& spec,
                       HidMacroStep& outStep,
                       std::string& outErr);

bool parseDuckyScript(const std::string& scriptContent,
                      std::vector<HidMacroStep>& outSteps,
                      std::string& outErr);

bool buildKeyComboCommand(const std::string& comboSpec,
                          BuiltCommand& out,
                          std::string& outErr);

bool buildQuickTypeCommand(const std::string& text,
                           bool appendEnter,
                           bool allowMultiline,
                           BuiltCommand& out,
                           std::string& outErr);

bool buildExecutionCommand(const ScriptEntry& entry,
                           const AppConfig& cfg,
                           const std::vector<std::pair<std::string, std::string>>& params,
                           const std::string& scriptContent,
                           bool appendEnter,
                           bool allowMultiline,
                           TransportOrigin origin,
                           BuiltCommand& out,
                           std::string& outErr);
