#include "gfx_backend.h"

#if defined(ESP32) || defined(ESP_PLATFORM)

#include <TFT_eSPI.h>

extern TFT_eSPI tft;  // defined in gfxHandler.cpp (extern in gfxHandler.hpp)

namespace gfx2d {

bool gfxBackendInit() { return true; }

bool gfxBackendPresentStrip(int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint16_t* pixels) {
  if (!pixels || w <= 0 || h <= 0) return false;
  return tft.pushRectI80(x, y, w, h, const_cast<uint16_t*>(pixels));
}

bool gfxBackendOverlayRect(int32_t x, int32_t y, int32_t w, int32_t h,
                           const uint16_t* pixels) {
  if (!pixels || w <= 0 || h <= 0) return false;
  return tft.pushRectI80(x, y, w, h, const_cast<uint16_t*>(pixels));
}

}  // namespace gfx2d

#elif defined(GFX_BACKEND_SDL)

#include <cstring>

// Host shim (Processors/TFT_eSDL.cpp): pixel buffer + dirty-rect present.
extern uint16_t* sdl_tft_buffer;
extern "C" void sdlPresentRect(int32_t x, int32_t y, int32_t w, int32_t h);

namespace gfx2d {

bool gfxBackendInit() { return true; }

static bool presentRect(int32_t x, int32_t y, int32_t w, int32_t h,
                        const uint16_t* pixels) {
  if (!sdl_tft_buffer || !pixels || w <= 0 || h <= 0) return false;
  if (x < 0 || y < 0 || x + w > 320 || y + h > 240) return false;
  for (int32_t row = 0; row < h; row++) {
    memcpy(sdl_tft_buffer + (size_t)(y + row) * 320 + x, pixels + (size_t)row * w,
           (size_t)w * sizeof(uint16_t));
  }
  sdlPresentRect(x, y, w, h);
  return true;
}

bool gfxBackendPresentStrip(int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint16_t* pixels) {
  return presentRect(x, y, w, h, pixels);
}

bool gfxBackendOverlayRect(int32_t x, int32_t y, int32_t w, int32_t h,
                           const uint16_t* pixels) {
  return presentRect(x, y, w, h, pixels);
}

}  // namespace gfx2d

#else
#error "gfx_backend: define GFX_BACKEND_SDL (host) or build for ESP32"
#endif
