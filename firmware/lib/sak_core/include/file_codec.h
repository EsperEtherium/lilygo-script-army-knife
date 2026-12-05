#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Pure C++ Base64 codec, safe deletion path guard, and ATT MTU chunk clamping.
// Zero Arduino or ESP-IDF headers allowed in sak_core.

std::string base64Encode(const std::string& raw);

bool base64DecodeBounded(std::string_view b64,
                         size_t maxDecodedBytes,
                         std::string& outRaw,
                         std::string& outErrCode,
                         std::string& outErrMsg);

bool isDeletablePath(const std::string& path);

size_t clampNegotiatedChunkBytes(uint16_t attMtu);
