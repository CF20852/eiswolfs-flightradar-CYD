// Eiswolfs Flightradar (CYD) - Arduino IDE entry point
//
// setup() and loop() live in src/main.cpp. The Arduino IDE compiles every
// file in the src/ folder automatically, so this file only holds notes.
//
// Build settings (see README.md, "Building with the Arduino IDE"):
//   - Board package: "esp32 by Espressif Systems", version 2.0.17
//     (the 3.x core is NOT supported - this code uses the 2.x APIs)
//   - Board: "ESP32 Dev Module"
//   - Partition Scheme: "Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)"
//   - Libraries (Library Manager): TFT_eSPI, XPT2046_Touchscreen,
//     ArduinoJson (7.x), TinyGPSPlus, PubSubClient
//
// The display settings for TFT_eSPI come from build_opt.h in this folder
// (same values as the build_flags in platformio.ini) - no need to edit the
// TFT_eSPI library's User_Setup.h.

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR != 2
#error "This sketch needs the ESP32 Arduino core 2.0.x. In Boards Manager, install 'esp32 by Espressif Systems' version 2.0.17."
#endif
