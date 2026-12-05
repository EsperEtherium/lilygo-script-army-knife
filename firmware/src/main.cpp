#include <Arduino.h>

#include "board_pins.h"
#include "sak_constants.h"

#if !defined(ARDUINO_USB_MODE) || (ARDUINO_USB_MODE != 0)
#error "LILYGO T-Dongle-S3 TinyUSB HID/MSC requires ARDUINO_USB_MODE=0"
#endif

#if !defined(ARDUINO_USB_CDC_ON_BOOT) || (ARDUINO_USB_CDC_ON_BOOT != 0)
#error "LILYGO T-Dongle-S3 TinyUSB requires ARDUINO_USB_CDC_ON_BOOT=0"
#endif

void setup() {
  pinMode(PIN_TFT_BL, OUTPUT);
  digitalWrite(PIN_TFT_BL, HIGH);  // Backlight OFF until DisplayUi initializes in Task 3
  pinMode(PIN_BUTTON, INPUT_PULLUP);
}

void loop() {
  delay(10);
}
