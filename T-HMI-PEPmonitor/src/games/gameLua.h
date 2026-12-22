#ifndef __GAME_LUA_H__
#define __GAME_LUA_H__

#define LUA_USE_C89
#include "lua-5.4.7/src/lua.hpp"

#include "constants.h"
#include "hardware/gfxHandler.hpp"
#include "hardware/sdHandler.h"
#include "hardware/touchHandler.h"
#include "hardware/prefsHandler.h"

void initLua();
// Phase 4 recorder mode: route game Lua 2D draws through the gfx2d app
// recorder (frame-reset at each drawXxxGame_lua entry; engine3d replays
// UNDER per strip, blitWorld3DFrame3D re-presents OVER bands). Default off.
void luaGfxRecorderEnable(bool on);
void initGames_lua(String gamePath, GameConfig* gameConfig, String* errorMessage);
void drawShortBlowGame_lua(DISPLAY_T* display, BlowData* blowData, String* errorMessage);
void drawEqualBlowGame_lua(DISPLAY_T* display, BlowData* blowData, String* errorMessage);
void drawLongBlowGame_lua(DISPLAY_T* display, BlowData* blowData, String* errorMessage);
void drawTrampolineGame_lua(DISPLAY_T* display, JumpData* jumpData, String* errorMessage);
void drawInhalationGame_lua(DISPLAY_T* display, BlowData* blowData, String* errorMessage);
void drawInhalationBlowGame_lua(DISPLAY_T* display, BlowData* blowData, String* errorMessage);
bool displayProgressionMenu_lua(DISPLAY_T *display, String *errorMessage);
void endGame_lua(String* errorMessage);
bool displayWinScreen_lua(DISPLAY_T *display, String *errorMessage);
String lua_dofile(const String path);
String lua_dostring(const char* script, String marker);
String lua_dostring(const char* script, String marker, bool strictMode);

extern bool luaProgressionMenuRunning;
extern DISPLAY_T* luaDisplay;
extern lua_State* luaState;

#endif /* __GAME_LUA_H__ */
