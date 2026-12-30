#ifndef GFX_BACKEND_HPP
#define GFX_BACKEND_HPP

#include <cstdint>

// Strip presentation backend (spec 4.7/5.2). Selected at compile time:
//   ESP32/ESP_PLATFORM -> LCD_CAM i80 push (panel pushRectI80)
//   otherwise GFX_BACKEND_SDL must be defined -> sdl_tft_buffer + dirty-rect
// SDL update (PEPitCompat host).
//
// The Phase 3 strip presenter and the chrome post-pass present through these
// entry points on both sides, so device and host share the whole strip path.

namespace gfx2d {

bool gfxBackendInit();

// Present one strip: w*h RGB565 pixels (panel byte order) from `pixels`
// (row stride w) to the panel at absolute (x,y). False if unavailable.
bool gfxBackendPresentStrip(int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint16_t* pixels);
void gfxBackendPresentStripAsync(int32_t x, int32_t y, int32_t w, int32_t h,
                                 const uint16_t* pixels);
void gfxBackendPresentDrain();

// Block until no strip transfer is in flight (device: the queued i80 GDMA
// chunks; host: trivially true — the SDL present is synchronous). Available
// for pool reclaim; the current engine pool relies on pair-mate staleness +
// the frame-end drain instead.
bool gfxBackendPresentWaitIdle();

// Immediate overlay (chrome/UI drawn after strips): same copy+present path,
// arbitrary rect.
bool gfxBackendOverlayRect(int32_t x, int32_t y, int32_t w, int32_t h,
                           const uint16_t* pixels);

// Frame-end hook after the strip loop: host presents the accumulated frame
// once. Device drains queued strip transfers.
bool gfxBackendPresentFrame();

}  // namespace gfx2d

#endif  // GFX_BACKEND_HPP
