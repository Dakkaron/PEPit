/*
 * PEPitCompat — Global Instance Definitions & Stub Functions
 *
 * Defines global instances declared as 'extern' in compat headers.
 * Also implements stub functions referenced by original source code.
 */

#include "Arduino.h"
#include "TFT_eSPI.h"
#include "WiFi.h"
#include "SPI.h"
#include "SD.h"
#include "NuSerial.hpp"
#include "Update.h"
#include "Wire.h"
#include "ESP32-targz.h"

// ============================================================
// Global instances (declared extern in compat headers)
// ============================================================

WiFiClass WiFi;
SPIClass SPI;
NuSerialClass NuSerial;
UpdateClass Update;
TwoWire Wire;
ESPClass ESP;
TFT_eSPI tft = TFT_eSPI();

// ESP32-targz FS stub instance
FS tarGzFS;

// ============================================================
// ESP32-targz callback stubs (referenced by updateHandler)
// ============================================================

size_t targzTotalBytesFn(FS& fs) {
    return 0; // No meaningful total on Linux
}

size_t targzFreeBytesFn(FS& fs) {
    return 999999999; // Pretend plenty of space so unpacking doesn't fail
}

// ============================================================
// ESP namespace (used by main.cpp: ESP.getFreeHeap(), ESP.restart())
// ============================================================

// ESP.restart() is already in arduino.cpp as esp_restart()
// ESP.getFreeHeap() needs to be available
