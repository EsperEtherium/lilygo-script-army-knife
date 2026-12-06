#include "script_catalog.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace {

constexpr size_t kMaxScriptFilenameBytes = 192;
constexpr size_t kMaxScriptPathSegments = 5;  // Up to 4 subfolders + filename
constexpr const char* kScriptsPrefix = "/scripts/";
constexpr size_t kScriptsPrefixLen = 9;

std::string toLowerAscii(const std::string& input) {
  std::string out = input;
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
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

std::string extractLowerExtension(const std::string& filename) {
  const size_t slash = filename.find_last_of('/');
  const size_t baseStart = (slash == std::string::npos) ? 0U : (slash + 1U);
  const size_t dot = filename.find_last_of('.');
  if (dot == std::string::npos || dot <= baseStart || dot + 1 >= filename.size()) {
    return "";
  }
  return toLowerAscii(filename.substr(dot));
}

bool isSafeFilenameChar(char ch) {
  const unsigned char uch = static_cast<unsigned char>(ch);
  return std::isalnum(uch) != 0 || ch == '.' || ch == '_' || ch == '-';
}

bool isSafePathSegment(const std::string& seg) {
  if (seg.empty() || seg.size() > 64U) {
    return false;
  }
  if (seg.front() == '.' || seg.front() == '-' || seg.back() == '.') {
    return false;
  }
  if (seg.find("..") != std::string::npos) {
    return false;
  }
  for (char ch : seg) {
    if (!isSafeFilenameChar(ch)) {
      return false;
    }
  }
  return true;
}

bool isSafeParamName(const std::string& name) {
  if (name.empty() || name.size() > 64) {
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

bool hasExtensionIn(const std::string& ext, const char* const* allowed, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (ext == allowed[i]) {
      return true;
    }
  }
  return false;
}

template <typename EnumT>
struct EnumMapping {
  const char* name;
  EnumT value;
};

template <typename EnumT, size_t N>
bool parseEnumField(JsonObjectConst obj,
                    const char* key,
                    const EnumMapping<EnumT> (&table)[N],
                    EnumT& target,
                    std::string& err) {
  const JsonVariantConst field = obj[key];
  if (field.isNull()) {
    return true;
  }
  if (!field.is<const char*>()) {
    err = std::string("Invalid string field: ") + key;
    return false;
  }
  const std::string lower = toLowerAscii(trimAscii(field.as<std::string>()));
  for (size_t i = 0; i < N; ++i) {
    if (lower == table[i].name) {
      target = table[i].value;
      return true;
    }
  }
  err = std::string("Unsupported enum value for ") + key + ": " + lower;
  return false;
}

bool parseBoolField(JsonObjectConst obj, const char* key, bool& target, std::string& err) {
  const JsonVariantConst field = obj[key];
  if (field.isNull()) {
    return true;
  }
  if (!field.is<bool>()) {
    err = std::string("Invalid boolean field: ") + key;
    return false;
  }
  target = field.as<bool>();
  return true;
}

bool parseStringField(JsonObjectConst obj,
                      const char* key,
                      bool allowEmpty,
                      std::string& target,
                      std::string& err) {
  const JsonVariantConst field = obj[key];
  if (field.isNull()) {
    return true;
  }
  if (!field.is<const char*>()) {
    err = std::string("Invalid string field: ") + key;
    return false;
  }
  const std::string value = field.as<std::string>();
  if (!allowEmpty) {
    const std::string trimmed = trimAscii(value);
    if (trimmed.empty()) {
      return true;
    }
    target = trimmed;
    return true;
  }
  target = value;
  return true;
}

bool parseParamsArray(JsonObjectConst obj, std::vector<ScriptParam>& target, std::string& err) {
  const JsonVariantConst paramsField = obj["params"];
  if (paramsField.isNull()) {
    return true;
  }
  if (!paramsField.is<JsonArrayConst>()) {
    err = "Field 'params' must be a JSON array";
    return false;
  }

  std::vector<ScriptParam> parsed;
  for (JsonVariantConst item : paramsField.as<JsonArrayConst>()) {
    if (!item.is<JsonObjectConst>()) {
      err = "Each entry in 'params' must be a JSON object";
      return false;
    }
    const JsonObjectConst pObj = item.as<JsonObjectConst>();
    ScriptParam param{};

    const JsonVariantConst nameField = pObj["name"];
    if (!nameField.is<const char*>()) {
      err = "Parameter missing string 'name'";
      return false;
    }
    param.name = trimAscii(nameField.as<std::string>());
    if (!isSafeParamName(param.name)) {
      err = "Invalid parameter name: " + param.name;
      return false;
    }

    param.label = param.name;
    param.type = "text";
    if (!parseStringField(pObj, "label", false, param.label, err) ||
        !parseStringField(pObj, "type", false, param.type, err) ||
        !parseStringField(pObj, "defaultValue", true, param.defaultValue, err) ||
        !parseStringField(pObj, "placeholder", true, param.placeholder, err) ||
        !parseBoolField(pObj, "required", param.required, err)) {
      return false;
    }

    parsed.push_back(std::move(param));
  }

  target = std::move(parsed);
  return true;
}

}  // namespace

const char* targetOsToString(TargetOs os) {
  switch (os) {
    case TargetOs::Windows:
      return "windows";
    case TargetOs::Linux:
      return "linux";
    case TargetOs::Any:
      return "any";
  }
  return "any";
}

const char* execModeToString(ExecMode mode) {
  switch (mode) {
    case ExecMode::Drive:
      return "drive";
    case ExecMode::HidRaw:
      return "hid_raw";
    case ExecMode::HidB64:
      return "hid_b64";
    case ExecMode::HidMacro:
      return "hid_macro";
  }
  return "hid_raw";
}

const char* shellOpenModeToString(ShellOpenMode mode) {
  switch (mode) {
    case ShellOpenMode::RunDialog:
      return "run_dialog";
    case ShellOpenMode::TerminalShortcut:
      return "terminal_shortcut";
    case ShellOpenMode::ActiveWindow:
      return "active_window";
  }
  return "active_window";
}

bool isSafeScriptFilename(const std::string& filename) {
  if (filename.empty() || filename.size() > kMaxScriptFilenameBytes) {
    return false;
  }
  if (filename.front() == '/' || filename.back() == '/') {
    return false;
  }
  if (filename.find('\\') != std::string::npos || filename.find("..") != std::string::npos) {
    return false;
  }

  size_t segmentCount = 0;
  size_t pos = 0;
  while (pos < filename.size()) {
    const size_t slash = filename.find('/', pos);
    const std::string seg =
        (slash == std::string::npos) ? filename.substr(pos)
                                     : filename.substr(pos, slash - pos);
    if (!isSafePathSegment(seg)) {
      return false;
    }
    ++segmentCount;
    if (segmentCount > kMaxScriptPathSegments) {
      return false;
    }
    if (slash == std::string::npos) {
      break;
    }
    pos = slash + 1U;
  }
  return segmentCount > 0U;
}

bool isSupportedScriptFile(const std::string& filename) {
  if (!isSafeScriptFilename(filename)) {
    return false;
  }
  static constexpr const char* kSupportedExts[] = {
      ".ps1", ".bat", ".cmd", ".sh", ".txt", ".ducky"};
  const std::string ext = extractLowerExtension(filename);
  return hasExtensionIn(ext, kSupportedExts, sizeof(kSupportedExts) / sizeof(kSupportedExts[0]));
}

bool isSafeEditablePath(const std::string& path) {
  if (path == "/config.json") {
    return true;
  }
  if (path.size() <= kScriptsPrefixLen || path.compare(0, kScriptsPrefixLen, kScriptsPrefix) != 0) {
    return false;
  }
  const std::string name = path.substr(kScriptsPrefixLen);
  if (!isSafeScriptFilename(name)) {
    return false;
  }
  static constexpr const char* kEditableExts[] = {
      ".ps1", ".bat", ".cmd", ".sh", ".txt", ".ducky", ".json"};
  const std::string ext = extractLowerExtension(name);
  return hasExtensionIn(ext, kEditableExts, sizeof(kEditableExts) / sizeof(kEditableExts[0]));
}

ScriptEntry makeDefaultScriptEntry(const std::string& filename, uint32_t sizeBytes) {
  ScriptEntry entry{};
  entry.filename = filename;
  const size_t slash = filename.find_last_of('/');
  const std::string base = (slash != std::string::npos) ? filename.substr(slash + 1U) : filename;
  const size_t dot = base.find_last_of('.');
  entry.name = (dot != std::string::npos && dot > 0) ? base.substr(0, dot) : base;
  entry.description.clear();
  entry.admin = false;
  entry.autoApproveUac = false;
  entry.confirmButton = true;
  entry.sizeBytes = sizeBytes;

  const std::string ext = extractLowerExtension(filename);
  if (ext == ".ps1" || ext == ".bat" || ext == ".cmd") {
    entry.os = TargetOs::Windows;
    entry.mode = ExecMode::Drive;
    entry.openShell = ShellOpenMode::RunDialog;
    entry.keepOpen = true;
  } else if (ext == ".sh") {
    entry.os = TargetOs::Linux;
    entry.mode = ExecMode::HidB64;
    entry.openShell = ShellOpenMode::TerminalShortcut;
    entry.keepOpen = true;
  } else if (ext == ".ducky") {
    entry.os = TargetOs::Any;
    entry.mode = ExecMode::HidMacro;
    entry.openShell = ShellOpenMode::ActiveWindow;
    entry.keepOpen = false;
  } else {
    entry.os = TargetOs::Any;
    entry.mode = ExecMode::HidRaw;
    entry.openShell = ShellOpenMode::ActiveWindow;
    entry.keepOpen = false;
  }

  return entry;
}

bool applySidecarJson(ScriptEntry& entry, const std::string& json, std::string& err) {
  err.clear();
  JsonDocument doc;
  const DeserializationError parseErr = deserializeJson(doc, json);
  if (parseErr) {
    err = parseErr.c_str();
    return false;
  }
  if (!doc.is<JsonObjectConst>()) {
    err = "Sidecar root must be a JSON object";
    return false;
  }

  static constexpr EnumMapping<TargetOs> kOsMap[] = {
      {"windows", TargetOs::Windows},
      {"linux", TargetOs::Linux},
      {"any", TargetOs::Any},
  };
  static constexpr EnumMapping<ExecMode> kModeMap[] = {
      {"drive", ExecMode::Drive},
      {"hid_raw", ExecMode::HidRaw},
      {"hid_b64", ExecMode::HidB64},
      {"hid_macro", ExecMode::HidMacro},
  };
  static constexpr EnumMapping<ShellOpenMode> kShellMap[] = {
      {"run_dialog", ShellOpenMode::RunDialog},
      {"terminal_shortcut", ShellOpenMode::TerminalShortcut},
      {"active_window", ShellOpenMode::ActiveWindow},
  };

  const JsonObjectConst obj = doc.as<JsonObjectConst>();
  ScriptEntry candidate = entry;

  if (!parseStringField(obj, "name", false, candidate.name, err) ||
      !parseStringField(obj, "description", true, candidate.description, err) ||
      !parseEnumField(obj, "os", kOsMap, candidate.os, err) ||
      !parseEnumField(obj, "mode", kModeMap, candidate.mode, err) ||
      !parseEnumField(obj, "openShell", kShellMap, candidate.openShell, err) ||
      !parseBoolField(obj, "admin", candidate.admin, err) ||
      !parseBoolField(obj, "autoApproveUac", candidate.autoApproveUac, err) ||
      !parseBoolField(obj, "keepOpen", candidate.keepOpen, err) ||
      !parseBoolField(obj, "confirmButton", candidate.confirmButton, err) ||
      !parseParamsArray(obj, candidate.params, err)) {
    return false;
  }

  // Auto-UAC may only remain enabled for Windows admin drive-mode run_dialog entries.
  if (!(candidate.admin &&
        candidate.os == TargetOs::Windows &&
        candidate.mode == ExecMode::Drive &&
        candidate.openShell == ShellOpenMode::RunDialog)) {
    candidate.autoApproveUac = false;
  }

  entry = std::move(candidate);
  return true;
}

std::string serializeCatalogJson(const std::vector<ScriptEntry>& entries) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();

  for (const ScriptEntry& entry : entries) {
    JsonObject obj = arr.add<JsonObject>();
    obj["filename"] = entry.filename;
    obj["name"] = entry.name;
    obj["description"] = entry.description;
    obj["os"] = targetOsToString(entry.os);
    obj["mode"] = execModeToString(entry.mode);
    obj["admin"] = entry.admin;
    obj["autoApproveUac"] = entry.autoApproveUac;
    obj["openShell"] = shellOpenModeToString(entry.openShell);
    obj["keepOpen"] = entry.keepOpen;
    obj["confirmButton"] = entry.confirmButton;
    obj["sizeBytes"] = entry.sizeBytes;

    JsonArray params = obj["params"].to<JsonArray>();
    for (const ScriptParam& param : entry.params) {
      JsonObject pObj = params.add<JsonObject>();
      pObj["name"] = param.name;
      pObj["label"] = param.label;
      pObj["type"] = param.type;
      pObj["defaultValue"] = param.defaultValue;
      pObj["placeholder"] = param.placeholder;
      pObj["required"] = param.required;
    }
  }

  std::string out;
  serializeJson(doc, out);
  return out;
}
