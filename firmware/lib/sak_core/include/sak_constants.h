#pragma once

#include <cstddef>
#include <cstdint>

// Pure C++ constants shared by native tests and ESP32-S3 firmware.
// Zero Arduino or ESP-IDF headers allowed in sak_core.

inline constexpr const char* BLE_SERVICE_UUID = "4f9a0001-7c3b-4e82-9a1d-5b6c7d8e9f00";
inline constexpr const char* BLE_CHAR_TX_UUID = "4f9a0002-7c3b-4e82-9a1d-5b6c7d8e9f00";
inline constexpr const char* BLE_CHAR_RX_UUID = "4f9a0003-7c3b-4e82-9a1d-5b6c7d8e9f00";

inline constexpr size_t BLE_FRAME_HEADER_BYTES = 4;
inline constexpr size_t BLE_BASELINE_CHUNK_BYTES = 20;
inline constexpr size_t BLE_MAX_NEGOTIATED_CHUNK_BYTES = 180;
inline constexpr uint8_t BLE_FRAME_FLAG_START = 0x01;
inline constexpr uint8_t BLE_FRAME_FLAG_END = 0x02;

inline constexpr size_t MAX_WIRE_MESSAGE_BYTES_M1 = 4096;
inline constexpr size_t MAX_WIRE_MESSAGE_BYTES_M2 = 24576;
inline constexpr size_t MAX_EDITABLE_FILE_BYTES = 12288;
inline constexpr size_t MAX_HID_B64_SCRIPT_BYTES = 4096;
inline constexpr size_t MAX_QUICK_TYPE_BYTES = 4096;
inline constexpr size_t MAX_DUCKY_SCRIPT_BYTES = 12288;
inline constexpr size_t MAX_MACRO_STEPS = 512;
inline constexpr size_t MAX_TEST_LABEL_BYTES = 64;

inline constexpr uint8_t SAK_KEY_LEFT_CTRL = 0x80;
inline constexpr uint8_t SAK_KEY_LEFT_SHIFT = 0x81;
inline constexpr uint8_t SAK_KEY_LEFT_ALT = 0x82;
inline constexpr uint8_t SAK_KEY_LEFT_GUI = 0x83;
inline constexpr uint8_t SAK_KEY_RETURN = 0xB0;
inline constexpr uint8_t SAK_KEY_ESC = 0xB1;
inline constexpr uint8_t SAK_KEY_BACKSPACE = 0xB2;
inline constexpr uint8_t SAK_KEY_TAB = 0xB3;
inline constexpr uint8_t SAK_KEY_CAPS_LOCK = 0xC1;
inline constexpr uint8_t SAK_KEY_F1 = 0xC2;
inline constexpr uint8_t SAK_KEY_F2 = 0xC3;
inline constexpr uint8_t SAK_KEY_F3 = 0xC4;
inline constexpr uint8_t SAK_KEY_F4 = 0xC5;
inline constexpr uint8_t SAK_KEY_F5 = 0xC6;
inline constexpr uint8_t SAK_KEY_F6 = 0xC7;
inline constexpr uint8_t SAK_KEY_F7 = 0xC8;
inline constexpr uint8_t SAK_KEY_F8 = 0xC9;
inline constexpr uint8_t SAK_KEY_F9 = 0xCA;
inline constexpr uint8_t SAK_KEY_F10 = 0xCB;
inline constexpr uint8_t SAK_KEY_F11 = 0xCC;
inline constexpr uint8_t SAK_KEY_F12 = 0xCD;
inline constexpr uint8_t SAK_KEY_INSERT = 0xD1;
inline constexpr uint8_t SAK_KEY_HOME = 0xD2;
inline constexpr uint8_t SAK_KEY_PAGE_UP = 0xD3;
inline constexpr uint8_t SAK_KEY_DELETE = 0xD4;
inline constexpr uint8_t SAK_KEY_END = 0xD5;
inline constexpr uint8_t SAK_KEY_PAGE_DOWN = 0xD6;
inline constexpr uint8_t SAK_KEY_RIGHT_ARROW = 0xD7;
inline constexpr uint8_t SAK_KEY_LEFT_ARROW = 0xD8;
inline constexpr uint8_t SAK_KEY_DOWN_ARROW = 0xD9;
inline constexpr uint8_t SAK_KEY_UP_ARROW = 0xDA;

inline constexpr uint32_t BLE_REASSEMBLY_TIMEOUT_MS = 5000;
inline constexpr size_t BLE_TX_QUEUE_MAX_EVENTS = 4;
inline constexpr uint32_t BLE_TX_PACING_INTERVAL_MS = 12;

inline constexpr const char* MEDIA_MARKER_PATH = "/.scriptknife-media.json";
inline constexpr const char* MEDIA_MARKER_VALUE = "lilygo-script-army-knife";
