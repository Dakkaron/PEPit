/*
 * PEPitCompat — host panel driver (SDL2 backend)
 *
 * The host counterpart of src/hardware/panel.cpp: a 320x240 RGB565 pixel
 * buffer plus a full-texture present into the SDL window. gfx_backend.cpp
 * (host branch), shim/display.cpp and the tests reach the buffer through
 * sdl_tft_buffer; flushSDL presents it (panel byte order -> native swap,
 * with INVON emulation staged at flush time).
 */

#ifndef SDL_PANEL_HPP
#define SDL_PANEL_HPP

#include <cstdint>

#include <SDL2/SDL.h>

// 320x240 pixel buffer (RGB565, PANEL byte order — flushSDL stages the
// swap to native). Allocated by initSDLBuffer().
extern uint16_t* sdl_tft_buffer;

// Panel inversion state (INVON/INVOFF), applied at flush time.
extern bool sdl_invert;

// Allocate the pixel buffer (+ present texture once the renderer exists).
void initSDLBuffer(void);

// extern "C" for linkage with display.cpp / gfx_backend.cpp.
extern "C" {
    void setSDLWindow(SDL_Window* window, SDL_Renderer* renderer);
    void flushSDL(void);
    void updateSDL(void);
    void sdlBusLock(void);
    void sdlBusUnlock(void);
}

#endif // SDL_PANEL_HPP