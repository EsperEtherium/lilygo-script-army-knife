#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Pure C++ read-only script catalog, sidecar metadata parser, and path sanitizer.
// Zero Arduino or ESP-IDF headers allowed.

enum class TargetOs {
  Windows,
  Linux,
  Any,
};

enum class ExecMode {
  Drive,
  HidRaw,
  HidB64,
  HidMacro,
};

enum class ShellOpenMode {
  RunDialog,
  TerminalShortcut,
  ActiveWindow,
};

struct ScriptParam {
  std::string name;
  std::string label;
  std::string type;
  std::string defaultValue;
  std::string placeholder;
  bool required = false;
};

struct ScriptEntry {
  std::string filename;
  std::string name;
  std::string description;
  TargetOs os = TargetOs::Any;
  ExecMode mode = ExecMode::HidRaw;
  bool admin = false;
  bool autoApproveUac = false;
  ShellOpenMode openShell = ShellOpenMode::ActiveWindow;
  bool keepOpen = false;
  bool confirmButton = true;
  uint32_t sizeBytes = 0;
  std::vector<ScriptParam> params;
};

const char* targetOsToString(TargetOs os);
const char* execModeToString(ExecMode mode);
const char* shellOpenModeToString(ShellOpenMode mode);

bool isSafeScriptFilename(const std::string& filename);
bool isSafeEditablePath(const std::string& path);
bool isSupportedScriptFile(const std::string& filename);

ScriptEntry makeDefaultScriptEntry(const std::string& filename, uint32_t sizeBytes);
bool applySidecarJson(ScriptEntry& entry, const std::string& json, std::string& err);
std::string serializeCatalogJson(const std::vector<ScriptEntry>& entries);
