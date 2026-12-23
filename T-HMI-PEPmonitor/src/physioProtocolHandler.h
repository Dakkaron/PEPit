#ifndef __PHYSIO_PROTOCOL_HANDLER_H__
#define __PHYSIO_PROTOCOL_HANDLER_H__
#include <Arduino.h>
#include "constants.h"

uint32_t runProfileSelection();
void runGameSelection(uint32_t requiredTaskTypes, bool showGameDescription);
void handlePhysioTask();
void displayPhysioRotateScreen();

void manometerAutoDirectionUpdate(float devMbar);
bool manometerAutoDirectionIsPep();
void manometerAutoDirectionReset();
float manometerDialMbar(const BlowData& blowData);

void drawManometerModeDisplay();

// Physio task displays — exposed so the host suite can drive them (they read
// the session state below directly) without a game loop.
void drawInhalationDisplay();
void drawPEPDisplay();
void drawTrampolineDisplay();

// Physio session state — exposed so the host suite can drive the display
// functions (they read it directly) without a game loop.
extern ProfileData profileData;
extern uint32_t currentTask;
extern BlowData blowData;
extern JumpData jumpData;

#endif