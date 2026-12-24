/*
 * PEPitCompat — host panel driver (SDL2 backend) implementation
 *
 * Host counterpart of src/hardware/panel.cpp (see sdl_panel.hpp). Owns the
 * 320x240 pixel buffer, the INVON staging buffer and the SDL texture/window;
 * flushSDL presents the whole buffer (panel byte order -> native swap).
 */

#include "sdl_panel.hpp"

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <algorithm>
#include <mutex>
#include <thread>

// ============================================================
// Global pixel buffer and state
// ============================================================

uint16_t* sdl_tft_buffer = nullptr;       // 320x240 pixel buffer (RGB565, PANEL byte order)

// Panel inversion state (INVON/INVOFF)
bool sdl_invert = false;

// Staging buffer used to render an inverted frame without mutating the pixel buffer
static uint16_t* sdl_swap_staging = nullptr;

// SDL handles (set from display.cpp via setSDLWindow)
static SDL_Window*    g_sdl_window   = nullptr;
static SDL_Renderer*  g_sdl_renderer = nullptr;
static SDL_Texture*   g_sdl_texture  = nullptr;

// Bus lock: serializes flushSDL (present) against sdlBusLock()/sdlBusUnlock()
// snapshots (screenshot/recording) reading the same pixels.
static std::recursive_mutex s_busMutex;

// Thread that created the window and renderer. SDL's renderer is not
// thread-safe, so only this thread may call it: a blit task that writes pixels
// leaves them for the owner to present on its next flush.
static std::thread::id s_sdlOwner;

// ============================================================
// Buffer initialization
// ============================================================

void initSDLBuffer(void) {
    if (!sdl_tft_buffer) {
        sdl_tft_buffer = new uint16_t[320 * 240]();
    }
    if (!sdl_swap_staging) {
        sdl_swap_staging = new uint16_t[320 * 240]();
    }
    if (g_sdl_renderer && !g_sdl_texture) {
        g_sdl_texture = SDL_CreateTexture(
            g_sdl_renderer,
            SDL_PIXELFORMAT_RGB565,
            SDL_TEXTUREACCESS_STREAMING,
            320, 240
        );
    }
}

// ============================================================
// SDL window/renderer setup — extern "C" for display.cpp linkage
// ============================================================

extern "C" {

void setSDLWindow(SDL_Window* window, SDL_Renderer* renderer) {
    g_sdl_window = window;
    g_sdl_renderer = renderer;
    s_sdlOwner = std::this_thread::get_id();
    // The firmware init sequence used to allocate the buffer via the display
    // lib's init hook; the host panel driver owns that now, and the texture
    // can only be created once the renderer exists.
    initSDLBuffer();
}

void sdlBusLock(void) { s_busMutex.lock(); }
void sdlBusUnlock(void) { s_busMutex.unlock(); }

// Flush buffer to SDL window (full-texture present)
void flushSDL(void) {
    if (!sdl_tft_buffer) return;

    std::lock_guard<std::recursive_mutex> busLock(s_busMutex);

    // A push from another thread (engine3d's blit task) fills the buffer here
    // but must not present: SDL's renderer belongs to the thread that created
    // it. The owner presents on its next flush.
    if (s_sdlOwner != std::thread::id() && std::this_thread::get_id() != s_sdlOwner) return;

    if (!g_sdl_texture) return;

    // sdl_tft_buffer holds PANEL byte order (gfx2d kernels write it); SDL
    // wants native RGB565 — swap while staging (and apply INVON emulation).
    if (!sdl_swap_staging) return;
    for (int32_t i = 0; i < 320 * 240; i++) {
        uint16_t v = __builtin_bswap16(sdl_tft_buffer[i]);
        if (sdl_invert) {
            uint16_t r = 0x1F - (v >> 11);
            uint16_t g = 0x3F - ((v >> 5) & 0x3F);
            uint16_t b = 0x1F - (v & 0x1F);
            v = (r << 11) | (g << 5) | b;
        }
        sdl_swap_staging[i] = v;
    }

    SDL_UpdateTexture(g_sdl_texture, nullptr, sdl_swap_staging, 320 * sizeof(uint16_t));
    SDL_RenderClear(g_sdl_renderer);
    SDL_RenderCopy(g_sdl_renderer, g_sdl_texture, nullptr, nullptr);
    SDL_RenderPresent(g_sdl_renderer);
}

// Alias for display.cpp — same as flushSDL
void updateSDL(void) {
    flushSDL();
}

} // extern "C"