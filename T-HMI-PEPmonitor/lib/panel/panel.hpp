#ifndef PANEL_HPP
#define PANEL_HPP

#include <stdint.h>

/* Screen geometry the panel driver needs; mirrors src/constants.h (the lib
 * is self-contained — no app headers). */
#ifndef SCREEN_ROTATION
#define SCREEN_ROTATION 3
#endif

// Native ST7789-i80 panel driver (T-HMI: ESP32-S3, 320x240 landscape).
// Device: register-level port of the vendored fork begin/init +
// pushRectI80 (see panel.cpp). Host (PEPitCompat): minimal SDL-buffer seam
// mirroring gfx_backend.cpp. gfx2d reaches the panel only through
// panelPresentRectI80 (extern "C", declared in lib/gfx2d/gfx_backend.cpp).

extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels);
extern "C" bool panelPresentRectI80Async(int32_t x, int32_t y, int32_t w, int32_t h,
                                         const uint16_t* pixels);
extern "C" bool panelPresentRectI80Drain();

void panelInit();
void panelFillScreen(uint32_t color);
void panelSleepIn();   // 0x10
void panelSleepOut();  // 0x11
void panelInvert(bool invert);

#endif