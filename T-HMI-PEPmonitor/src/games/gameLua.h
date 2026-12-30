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
void initGames_lua(String gamePath, GameConfig* gameConfig, String* errorMessage);
void drawShortBlowGame_lua(ForkTextState* display, BlowData* blowData, String* errorMessage);
void drawEqualBlowGame_lua(ForkTextState* display, BlowData* blowData, String* errorMessage);
void drawLongBlowGame_lua(ForkTextState* display, BlowData* blowData, String* errorMessage);
void drawTrampolineGame_lua(ForkTextState* display, JumpData* jumpData, String* errorMessage);
void drawInhalationGame_lua(ForkTextState* display, BlowData* blowData, String* errorMessage);
void drawInhalationBlowGame_lua(ForkTextState* display, BlowData* blowData, String* errorMessage);
bool displayProgressionMenu_lua(ForkTextState* display, String *errorMessage);
void endGame_lua(String* errorMessage);
bool displayWinScreen_lua(ForkTextState* display, String *errorMessage);
// Test-only: zeroes the updateBlowData/updateJumpData frame-delta statics so
// host tests aren't order-fragile. Production never calls this.
void luaResetBlowJumpTiming();
// Test-only: clears the game dir initGames_lua sets, so root-relative test
// scripts can't inherit a previous case's luaGamePath. Production never calls this.
void luaResetLuaGamePath();
String lua_dofile(const String path);
String lua_dostring(const char* script, String marker);
String lua_dostring(const char* script, String marker, bool strictMode);

extern bool luaProgressionMenuRunning;
extern ForkTextState* luaDisplay;
extern lua_State* luaState;

#endif /* __GAME_LUA_H__ */
