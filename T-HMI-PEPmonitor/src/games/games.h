#ifndef __GAMES_H__
#define __GAMES_H__

#include <Arduino.h>
#include "hardware/gfxHandler.hpp"
#include "hardware/sdHandler.h"

void initGames(String gamePath, String* errorMessage);
bool isLuaGame();
void drawShortBlowGame(GfxContext* display, BlowData* blowData, String* errorMessage);
void drawEqualBlowGame(GfxContext* display, BlowData* blowData, String* errorMessage);
void drawLongBlowGame(GfxContext* display, BlowData* blowData, String* errorMessage);
void drawTrampolineGame(GfxContext* display, JumpData* jumpData, String* errorMessage);
void drawInhalationGame(GfxContext* display, BlowData* blowData, String* errorMessage);
void drawInhalationBlowGame(GfxContext* display, BlowData* blowData, String* errorMessage);
bool displayProgressionMenu(GfxContext* display, String* errorMessage);
bool displayExecutionList(GfxContext* display, char* executionLog, String* errorMessage);
void endGame(String* errorMessage);
bool displayWinScreen(GfxContext* display, String* errorMessage);
String getRandomWinScreenPathForCurrentGame(String* errorMessage);

#endif /* __GAMES_H__ */