#ifndef __GAMES_H__
#define __GAMES_H__

#include <Arduino.h>
#include "hardware/gfxHandler.hpp"
#include "hardware/sdHandler.h"

void initGames(String gamePath, String* errorMessage);
// The Lua-game template records its 2D frame into the gfx2d app recorder;
// the physio displays branch on this to take the recorder-only path.
bool isLuaGame();
void drawShortBlowGame(TextState* display, BlowData* blowData, String* errorMessage);
void drawEqualBlowGame(TextState* display, BlowData* blowData, String* errorMessage);
void drawLongBlowGame(TextState* display, BlowData* blowData, String* errorMessage);
void drawTrampolineGame(TextState* display, JumpData* jumpData, String* errorMessage);
void drawInhalationGame(TextState* display, BlowData* blowData, String* errorMessage);
void drawInhalationBlowGame(TextState* display, BlowData* blowData, String* errorMessage);
bool displayProgressionMenu(TextState* display, String* errorMessage);
bool displayExecutionList(TextState* display, char* executionLog, String* errorMessage);
void endGame(String* errorMessage);
bool displayWinScreen(TextState* display, String* errorMessage);
String getRandomWinScreenPathForCurrentGame(String* errorMessage);

#endif /* __GAMES_H__ */