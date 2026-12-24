#include "gfx_backend.h"

#if defined(ESP32) || defined(ESP_PLATFORM)

// Panel-present seam: the firmware display layer (gfxHandler.cpp) provides
// this free function over the existing i80 panel DMA. gfx2d stays
// free of the vendored display lib — the engine never sees the panel
// driver, only this hook.
extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels);

namespace gfx2d {

bool gfxBackendInit() { return true; }

// The device presents every strip immediately (i80 DMA); nothing extra at
// frame end.
bool gfxBackendPresentFrame() { return true; }

bool gfxBackendPresentStrip(int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint16_t* pixels) {
  return panelPresentRectI80(x, y, w, h, pixels);
}

bool gfxBackendOverlayRect(int32_t x, int32_t y, int32_t w, int32_t h,
                           const uint16_t* pixels) {
  return panelPresentRectI80(x, y, w, h, pixels);
}

}  // namespace gfx2d

#elif defined(GFX_BACKEND_SDL)

#include <cstring>

// Host shim (Processors/TFT_eSDL.cpp): pixel buffer + full-frame present.
extern uint16_t* sdl_tft_buffer;
extern "C" void flushSDL(void);

namespace gfx2d {

bool gfxBackendInit() { return true; }

// Frame-end hook: strips only accumulate into sdl_tft_buffer during the
// frame; one full present (panel-order -> native swap + 2x stretch) keeps
// the window at one update per frame like the pre-strip host path.
bool gfxBackendPresentFrame() {
  flushSDL();
  return true;
}

static bool presentRect(int32_t x, int32_t y, int32_t w, int32_t h,
                        const uint16_t* pixels) {
  if (!sdl_tft_buffer || !pixels || w <= 0 || h <= 0) return false;
  if (x < 0 || y < 0 || x + w > 320 || y + h > 240) return false;
  for (int32_t row = 0; row < h; row++) {
    memcpy(sdl_tft_buffer + (size_t)(y + row) * 320 + x, pixels + (size_t)row * w,
           (size_t)w * sizeof(uint16_t));
  }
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
