#pragma once

#include <cstdint>

// LILYGO T-Dongle-S3 hardware pin mapping (verify on physical unit in Gate 1).

// 0.96" ST7735S IPS TFT Display (80x160, ST7735_GREENTAB160x80)
inline constexpr int PIN_TFT_MOSI = 3;
inline constexpr int PIN_TFT_SCLK = 5;
inline constexpr int PIN_TFT_CS = 4;
inline constexpr int PIN_TFT_DC = 2;
inline constexpr int PIN_TFT_RST = 1;
inline constexpr int PIN_TFT_BL = 38;  // Active-LOW: LOW = ON

// Hidden microSD slot (4-bit SD_MMC)
inline constexpr int PIN_SD_CLK = 12;
inline constexpr int PIN_SD_CMD = 16;
inline constexpr int PIN_SD_D0 = 14;
inline constexpr int PIN_SD_D1 = 17;
inline constexpr int PIN_SD_D2 = 21;
inline constexpr int PIN_SD_D3 = 18;

// APA102 RGB LED
inline constexpr int PIN_LED_DI = 40;
inline constexpr int PIN_LED_CI = 39;

// User / Boot button (active-LOW)
inline constexpr int PIN_BUTTON = 0;

// Native USB OTG
inline constexpr int PIN_USB_DM = 19;
inline constexpr int PIN_USB_DP = 20;
