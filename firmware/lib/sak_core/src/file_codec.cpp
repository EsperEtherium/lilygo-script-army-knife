#include "file_codec.h"

#include <algorithm>

#include "sak_constants.h"
#include "script_catalog.h"

namespace {

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

constexpr const char* kScriptsPrefix = "/scripts/";
constexpr size_t kScriptsPrefixLen = 9;

int decodeBase64Char(char ch) {
  if (ch >= 'A' && ch <= 'Z') {
    return ch - 'A';
  }
  if (ch >= 'a' && ch <= 'z') {
    return 26 + (ch - 'a');
  }
  if (ch >= '0' && ch <= '9') {
    return 52 + (ch - '0');
  }
  if (ch == '+') {
    return 62;
  }
  if (ch == '/') {
    return 63;
  }
  return -1;
}

}  // namespace

std::string base64Encode(const std::string& raw) {
  if (raw.empty()) {
    return "";
  }

  const size_t len = raw.size();
  std::string out;
  out.reserve(((len + 2U) / 3U) * 4U);

  size_t i = 0;
  while (i + 3U <= len) {
    const uint32_t b0 = static_cast<unsigned char>(raw[i]);
    const uint32_t b1 = static_cast<unsigned char>(raw[i + 1U]);
    const uint32_t b2 = static_cast<unsigned char>(raw[i + 2U]);
    const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

    out.push_back(kBase64Alphabet[(triple >> 18) & 0x3FU]);
    out.push_back(kBase64Alphabet[(triple >> 12) & 0x3FU]);
    out.push_back(kBase64Alphabet[(triple >> 6) & 0x3FU]);
    out.push_back(kBase64Alphabet[triple & 0x3FU]);
    i += 3U;
  }

  const size_t rem = len - i;
  if (rem == 1U) {
    const uint32_t b0 = static_cast<unsigned char>(raw[i]);
    out.push_back(kBase64Alphabet[(b0 >> 2) & 0x3FU]);
    out.push_back(kBase64Alphabet[(b0 << 4) & 0x3FU]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2U) {
    const uint32_t b0 = static_cast<unsigned char>(raw[i]);
    const uint32_t b1 = static_cast<unsigned char>(raw[i + 1U]);
    const uint32_t pair = (b0 << 8) | b1;
    out.push_back(kBase64Alphabet[(pair >> 10) & 0x3FU]);
    out.push_back(kBase64Alphabet[(pair >> 4) & 0x3FU]);
    out.push_back(kBase64Alphabet[(pair << 2) & 0x3FU]);
    out.push_back('=');
  }

  return out;
}

bool base64DecodeBounded(const std::string& b64,
                         size_t maxDecodedBytes,
                         std::string& outRaw,
                         std::string& outErrCode,
                         std::string& outErrMsg) {
  outRaw.clear();
  outErrCode.clear();
  outErrMsg.clear();

  if (b64.empty()) {
    return true;
  }

  const size_t len = b64.size();
  if ((len % 4U) != 0U) {
    outErrCode = "INVALID_BASE64";
    outErrMsg = "Base64 input length must be a multiple of 4";
    return false;
  }

  size_t padding = 0;
  if (b64[len - 1U] == '=') {
    ++padding;
    if (b64[len - 2U] == '=') {
      ++padding;
    }
  }

  // Bound check before allocating output buffer so oversized payloads cannot cause OOM.
  const size_t decodedLen = (len / 4U) * 3U - padding;
  if (decodedLen > maxDecodedBytes) {
    outErrCode = "FILE_TOO_LARGE";
    outErrMsg = "Decoded file exceeds maximum allowed size";
    return false;
  }

  std::string decoded;
  decoded.reserve(decodedLen);

  for (size_t i = 0; i < len; i += 4U) {
    const bool isLastQuantum = (i + 4U == len);
    const char c0 = b64[i];
    const char c1 = b64[i + 1U];
    const char c2 = b64[i + 2U];
    const char c3 = b64[i + 3U];

    const int v0 = decodeBase64Char(c0);
    const int v1 = decodeBase64Char(c1);
    if (v0 < 0 || v1 < 0) {
      outErrCode = "INVALID_BASE64";
      outErrMsg = "Malformed Base64 character";
      return false;
    }

    if (c2 == '=') {
      if (!isLastQuantum || c3 != '=') {
        outErrCode = "INVALID_BASE64";
        outErrMsg = "Invalid Base64 padding";
        return false;
      }
      if ((v1 & 0x0F) != 0) {
        outErrCode = "INVALID_BASE64";
        outErrMsg = "Non-canonical Base64 padding bits";
        return false;
      }
      if (decoded.size() + 1U > maxDecodedBytes) {
        outErrCode = "FILE_TOO_LARGE";
        outErrMsg = "Decoded file exceeds maximum allowed size";
        return false;
      }
      decoded.push_back(static_cast<char>((v0 << 2) | (v1 >> 4)));
      continue;
    }

    const int v2 = decodeBase64Char(c2);
    if (v2 < 0) {
      outErrCode = "INVALID_BASE64";
      outErrMsg = "Malformed Base64 character";
      return false;
    }

    if (c3 == '=') {
      if (!isLastQuantum) {
        outErrCode = "INVALID_BASE64";
        outErrMsg = "Invalid Base64 padding";
        return false;
      }
      if ((v2 & 0x03) != 0) {
        outErrCode = "INVALID_BASE64";
        outErrMsg = "Non-canonical Base64 padding bits";
        return false;
      }
      if (decoded.size() + 2U > maxDecodedBytes) {
        outErrCode = "FILE_TOO_LARGE";
        outErrMsg = "Decoded file exceeds maximum allowed size";
        return false;
      }
      decoded.push_back(static_cast<char>((v0 << 2) | (v1 >> 4)));
      decoded.push_back(static_cast<char>(((v1 & 0x0F) << 4) | (v2 >> 2)));
      continue;
    }

    const int v3 = decodeBase64Char(c3);
    if (v3 < 0) {
      outErrCode = "INVALID_BASE64";
      outErrMsg = "Malformed Base64 character";
      return false;
    }

    if (decoded.size() + 3U > maxDecodedBytes) {
      outErrCode = "FILE_TOO_LARGE";
      outErrMsg = "Decoded file exceeds maximum allowed size";
      return false;
    }
    decoded.push_back(static_cast<char>((v0 << 2) | (v1 >> 4)));
    decoded.push_back(static_cast<char>(((v1 & 0x0F) << 4) | (v2 >> 2)));
    decoded.push_back(static_cast<char>(((v2 & 0x03) << 6) | v3));
  }

  outRaw = std::move(decoded);
  return true;
}

bool isDeletablePath(const std::string& path) {
  if (!isSafeEditablePath(path)) {
    return false;
  }
  return path.size() > kScriptsPrefixLen &&
         path.compare(0, kScriptsPrefixLen, kScriptsPrefix) == 0;
}

size_t clampNegotiatedChunkBytes(uint16_t attMtu) {
  if (attMtu <= 23U) {
    return BLE_BASELINE_CHUNK_BYTES;
  }
  const size_t payloadCap = static_cast<size_t>(attMtu - 3U);
  return std::clamp<size_t>(payloadCap,
                            BLE_BASELINE_CHUNK_BYTES,
                            BLE_MAX_NEGOTIATED_CHUNK_BYTES);
}
