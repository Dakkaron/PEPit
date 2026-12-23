#include "physioProtocolHandler.h"
#include "hardware/sdHandler.h"
#include "hardware/bluetoothHandler.h"
#include "hardware/wifiHandler.h"
#include "hardware/powerHandler.h"
#include "hardware/touchHandler.h"
#include "hardware/pressuresensor.h"
#include "hardware/engine3d.hpp"
#include "gfx2d.hpp"
#include <esp_timer.h>
#include "hardware/serialHandler.h"
#include "games/games.h"
#include "games/gameLua.h"
#include "constants.h"
#include "updateHandler.h"
#include "systemStateHandler.h"
#include "hardware/joystickHandler.h"

#define INHALE_ICON_PATH "/gfx/inhale.bmp"
#define EXHALE_ICON_PATH "/gfx/exhale.bmp"

static TFT_eSprite inhaleIcon(&tft);
static TFT_eSprite exhaleIcon(&tft);

ProfileData profileData{};
uint32_t currentTask;
uint32_t currentCycle;

BlowData blowData;
JumpData jumpData;

uint32_t lastMs = 0;

void runGameSelection(uint32_t requiredTaskTypes, bool showGameDescription) {
  spr.fillSprite(TFT_BLACK);
  spr.pushSpriteFast(0,0);
  spr.fillSprite(TFT_BLACK);
  tft.fillScreen(TFT_BLACK);
  String errorMessage;
  uint16_t numberOfGames = getNumberOfGames(&errorMessage, requiredTaskTypes);
  checkFailWithMessage(errorMessage);
  Serial.print("Number of games: ");
  Serial.println(numberOfGames);
  String gamePath;
  if (numberOfGames == 0) {
    checkFailWithMessage("No fitting game found!");
  } else {
    while (true) {
      int16_t gameId = displayGameSelection(&spr, numberOfGames, requiredTaskTypes, &errorMessage);
      gamePath = getGamePath(gameId, requiredTaskTypes, &errorMessage);
      checkFailWithMessage(errorMessage);
      if (gameId == HIDDEN_GAME_ID || !showGameDescription || displayGameDescription(&spr, gamePath)) {
        break;
      }
    }
    freeGameSelectionResources();
    releaseSelectionCaches();
  }
  checkFailWithMessage(errorMessage);
  Serial.print("Game path: ");
  Serial.println(gamePath);
  displayFullscreenMessage("Spiel wird geladen\nBitte warten...");
  initGames(gamePath, &errorMessage);
  checkFailWithMessage(errorMessage);
}

uint32_t runProfileSelection() {
  String errorMessage;
  bool profileSuccessfullyLoaded = false;
  uint32_t requiredTaskTypes = 0;
  while (!profileSuccessfullyLoaded) {
    spr.fillSprite(TFT_BLACK);
    spr.pushSpriteFast(0,0);
    spr.fillSprite(TFT_BLACK);
    tft.fillScreen(TFT_BLACK);
    uint32_t totalNumberOfProfiles = getNumberOfProfiles(&errorMessage);
    checkFailWithMessage(errorMessage);
    int32_t selectedProfileId = displayProfileSelection(&spr, totalNumberOfProfiles, &errorMessage);
    profileSuccessfullyLoaded = true;
    if (selectedProfileId == PROGRESS_MENU_SELECTION_ID) {
      runGameSelection(REQUIRED_TASK_TYPE_PROGRESSION_MENU, false);
      uint32_t ms = millis();
      // Recorder-only progression menu: the Lua script records its frame via
      // the Phase-4 wrappers (displayProgressionMenu_lua resets the recorder
      // per frame through luaFrameStart), chrome records OVER, and the frame
      // strip-presents. Recorder-pool OOM falls back to the legacy spr path.
      const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
      const bool savedChromeFlag = gfxChromeRecord3D;
      if (recordedFrame) {
        luaGfxRecorderEnable(true);
        gfxChromeRecord3D = true;
      }
      struct ProgMenuGuard {
        bool recorded;
        bool savedChrome;
        ~ProgMenuGuard() {
          gfxChromeRecord3D = savedChrome;
          if (recorded) luaGfxRecorderEnable(false);
        }
      } progMenuGuard{recordedFrame, savedChromeFlag};
      if (!recordedFrame) spr.fillSprite(TFT_BLACK);
      while (displayProgressionMenu(&spr, &errorMessage)) {
        checkFailWithMessage(errorMessage);
        lastMs = ms;
        ms = millis();
        doSystemTasks();
        if (recordedFrame) {
          presentRecordedFrame3D();
        } else {
          spr.pushSpriteFast(0,0);
          spr.fillSprite(TFT_BLACK);
        }
        handleSerial();
        vTaskDelay(1); // watchdog
      }
      tft.fillScreen(TFT_BLACK);
      deepSleepReset(); // Todo: don't restart, just go back to profile selection, but clear running game data
      
      profileSuccessfullyLoaded = false;
      continue;
    } else if (selectedProfileId == EXECUTION_LIST_SELECTION_ID) {
      // The execution list owns its whole frame (content + chrome + present) —
      // record it while the recorder attaches; OOM falls back to the fork path.
      const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
      const bool savedChromeFlag = gfxChromeRecord3D;
      if (recordedFrame) gfxChromeRecord3D = true;
      struct ExecListFlagGuard {
        bool saved;
        ~ExecListFlagGuard() { gfxChromeRecord3D = saved; }
      } execListFlagGuard{savedChromeFlag};
      spr.fillSprite(TFT_BLACK);
      spr.pushSpriteFast(0,0);
      tft.fillScreen(TFT_BLACK);
      char* executionLog;
      if (SD_MMC.exists(EXECUTION_LOG_PATH)) {
        executionLog = readFileToNewPSBuffer(EXECUTION_LOG_PATH);
      } else {
        executionLog = new char[1];
        executionLog[0] = '\0';
      }
      while (displayExecutionList(&spr, executionLog, &errorMessage)) {
        uint32_t ms = millis();
        checkFailWithMessage(errorMessage);
        lastMs = ms;
        ms = millis();
        doSystemTasks();
        if (gfxChromeRecord3D) {
          presentRecordedFrame3D();
        } else {
          spr.pushSpriteFast(0,0);
          spr.fillSprite(TFT_BLACK);
        }
        handleSerial();
        vTaskDelay(1); // watchdog
      }
      delete(executionLog);
    } else if (selectedProfileId == SYSTEM_UPDATE_SELECTION_ID) {
      spr.fillSprite(TFT_BLACK);
      spr.pushSpriteFast(0,0);
      tft.fillScreen(TFT_BLACK);
      downloadAndRunSystemUpdate(&errorMessage, false);
      checkFailWithMessage(errorMessage);
      profileSuccessfullyLoaded = false; // Should never happen
      continue;
    }
    checkFailWithMessage(errorMessage);
    readProfileData(selectedProfileId, &profileData, &errorMessage);
    releaseProfileIniCache();
    for (uint32_t i=0;i<profileData.tasks;i++) {
      if (profileData.taskType[i] == PROFILE_TASK_TYPE_SHORTBLOWS) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_SHORTBLOWS;
      } else if (profileData.taskType[i] == PROFILE_TASK_TYPE_LONGBLOWS) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_LONGBLOWS;
      } else if (profileData.taskType[i] == PROFILE_TASK_TYPE_EQUALBLOWS) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_EQUALBLOWS;
      } else if (profileData.taskType[i] == PROFILE_TASK_TYPE_INHALATION) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_INHALATION;
      } else if (profileData.taskType[i] == PROFILE_TASK_TYPE_INHALATIONPEP) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_INHALATIONPEP;
      } else if (profileData.taskType[i] == PROFILE_TASK_TYPE_TRAMPOLINE) {
        requiredTaskTypes |= REQUIRED_TASK_TYPE_TRAMPOLINE;
        spr.fillSprite(TFT_BLACK);
        spr.pushSpriteFast(0,0);
        spr.fillSprite(TFT_BLACK);
        tft.fillScreen(TFT_BLACK);
        if (!connectToTrampoline(false)) {
          displayFullscreenMessage("Verbinde mit Trampolin...\nTrampolinsensor einschalten!");
        }
        connectToTrampoline(true);
        break;
      }
    }
    vTaskDelay(1); // watchdog
  }
  for (uint32_t i=0;i<profileData.tasks;i++) {
    switch (profileData.taskType[i]) {
    case PROFILE_TASK_TYPE_LONGBLOWS:
      blowData.totalLongBlowRepetitions += profileData.taskRepetitions[i]*profileData.cycles;break;
    case PROFILE_TASK_TYPE_EQUALBLOWS:
      blowData.totalEqualBlowRepetitions += profileData.taskRepetitions[i]*profileData.cycles;break;
    case PROFILE_TASK_TYPE_SHORTBLOWS:
      blowData.totalShortBlowRepetitions += profileData.taskRepetitions[i]*profileData.cycles;break;
    }
  }
  blowData.totalCycleNumber = profileData.cycles;
  blowData.totalTaskNumber = profileData.tasks;
  jumpData.totalCycleNumber = profileData.cycles;
  jumpData.totalTaskNumber = profileData.tasks;
  while (touch.pressed()) {
    vTaskDelay(1);
  }
  return requiredTaskTypes;
}

inline static unsigned long getTaskDurationUntilLastAction() {
  return _max(1, (blowData.blowEndMs!=0 ? blowData.blowEndMs : blowData.taskStartMs) - blowData.taskStartMs);
}

inline static bool isTrampolineTask() {
  return profileData.taskType[currentTask] == PROFILE_TASK_TYPE_TRAMPOLINE;
}

inline static bool isInhalationPEPTask() {
  return profileData.taskType[currentTask] == PROFILE_TASK_TYPE_INHALATIONPEP;
}

inline static bool isInhalationPEPTaskActingLikePEP(BlowData* blowData) {
  return blowData->blowCount & 0x01;
}

inline static bool isInhalationTask() {
  return profileData.taskType[currentTask] == PROFILE_TASK_TYPE_INHALATION;
}

// Manometer practice mode, Inhalation+PEP: dial direction follows the actual
// breath sign (0.5 mbar deadband latch), not the counted-blow alternation.
static bool manometerAutoPepMode = false;

void manometerAutoDirectionUpdate(float devMbar) {
  if (devMbar > 0.5f) manometerAutoPepMode = true;
  else if (devMbar < -0.5f) manometerAutoPepMode = false;
}

bool manometerAutoDirectionIsPep() {
  return manometerAutoPepMode;
}

void manometerAutoDirectionReset() {
  manometerAutoPepMode = false;
}

// Dial value in calibrated mbar. Display-only sign: Inhalation+PEP inhalation
// phases read negative (suction left of zero); blowData.pressure is untouched.
float manometerDialMbar(const BlowData& b) {
  float dialMbar = b.pressure * b.targetPressure / (float)PRESSURE_MBAR_CALIBRATION;
  if (b.taskType == PROFILE_TASK_TYPE_INHALATIONPEP && b.negativePressure) dialMbar = -dialMbar;
  return dialMbar;
}

void drawManometerModeDisplay() {
  quiesceWorld3DBlit3D(); // pending 3D-frame pipeline work would race with these direct writes
  // Recorder-only whole frame: attach the recorder (dormant outside Lua games),
  // record the dial/cue UNDER + chrome OVER, strip-present, then restore state
  // so unmigrated contexts and the next frame start clean.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  const uint8_t under = gfx2d::GFX2D_LAYER_UNDER;
  gfx2d::gfxRecBG(rec, under, TFT_BLACK);
  const uint16_t textColor = spr.textcolor;
  if (isTrampolineTask()) {
    if (jumpData.msLeft > 0) {
      // One string at the cursor (L_BASELINE = raw-cursor placement, matching
      // the fork's sequential print()) is pixel-identical to printing the
      // pieces in turn.
      int32_t secondsLeft = _max(0, jumpData.msLeft/1000);
      String label = "Übrige Zeit: ";
      label += String(secondsLeft / 60);
      label += ":";
      if ((secondsLeft % 60) < 10) {
        label += "0";
      }
      label += String(secondsLeft % 60);
      gfx2d::gfxRecText(rec, under, label.c_str(), 45, 100, textColor, 3, L_BASELINE);
    }
  } else if (isInhalationTask()) {
    // Manometer practice for inhalation-only profiles: no dial, just the cue.
    gfx2d::gfxRecText(rec, under, "Bitte inhalieren.", SCREEN_WIDTH/2, SCREEN_HEIGHT/2, textColor, 3, CC_DATUM);
  } else {
    gfx2d::gfxRecCircle(rec, under, SCREEN_WIDTH/2, SCREEN_HEIGHT/2, 100, 0xffff);
    for (int32_t i=-30; i<=30; i+=1) {
      float angleInRadians = i*0.025*PI - PI*0.5;
      float cosI = cos(angleInRadians);
      float sinI = sin(angleInRadians);
      int32_t x100 = (int32_t)(SCREEN_WIDTH/2 + cosI*100);
      int32_t y100 = (int32_t)(SCREEN_HEIGHT/2 + sinI*100);
      if (i % 10 == 0) {
        gfx2d::gfxRecText(rec, under, String(i).c_str(), (int32_t)(SCREEN_WIDTH/2 + cosI*60), (int32_t)(SCREEN_HEIGHT/2 + sinI*60), textColor, 2, CC_DATUM);
        gfx2d::gfxRecLine(rec, under, x100, y100, (int32_t)(SCREEN_WIDTH/2 + cosI*80), (int32_t)(SCREEN_HEIGHT/2 + sinI*80), 0xffff);
      } else if (i % 5 == 0) {
        gfx2d::gfxRecLine(rec, under, x100, y100, (int32_t)(SCREEN_WIDTH/2 + cosI*80), (int32_t)(SCREEN_HEIGHT/2 + sinI*80), 0xffff);
      } else {
        gfx2d::gfxRecLine(rec, under, x100, y100, (int32_t)(SCREEN_WIDTH/2 + cosI*90), (int32_t)(SCREEN_HEIGHT/2 + sinI*90), 0xffff);
      }
    }
    float dialMbar = manometerDialMbar(blowData);
    float angleInRadians = dialMbar*0.025*PI - PI*0.5;
    float cosI = cos(angleInRadians);
    float sinI = sin(angleInRadians);
    if (cosI>-0.01 && cosI<0.01) {
      cosI = 0.0;
    }
    gfx2d::gfxRecLine(rec, under, (int32_t)(SCREEN_WIDTH*0.5), (int32_t)(SCREEN_HEIGHT*0.5), (int32_t)(SCREEN_WIDTH*0.5 + cosI*60.0), (int32_t)(SCREEN_HEIGHT*0.5 + sinI*60.0), 0xffff);
  }
  if (!isTrampolineTask()) {
    gfx2d::gfxRecFillRect(rec, under, 240, 210, 80, 30, TFT_BLUE);
    if (blowData.cycleNumber >= blowData.totalCycleNumber-1 && blowData.taskNumber >= blowData.totalTaskNumber-1) {
      gfx2d::gfxRecText(rec, under, "Fertig", 255, 220, textColor, 2, TL_DATUM);
    } else {
      gfx2d::gfxRecText(rec, under, "Weiter", 255, 220, textColor, 2, TL_DATUM);
    }
  }
  doSystemTasks();
  presentRecordedFrame3D();
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
  gfxChromeRecord3D = savedChromeFlag;
}

static void drawInhalationDisplayLegacy() {
  quiesceWorld3DBlit3D(); // pending 3D-frame pipeline work would race with these direct writes
  spr.fillSprite(TFT_BLACK);
  String errorMessage;
  drawInhalationGame(&spr, &blowData, &errorMessage);
  drawProgressBar(&spr, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y+25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  checkFailWithMessage(errorMessage);
  
  drawProgressBar(&spr, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  spr.setTextSize(2);
  spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(blowData.blowCount));
  
  spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  if (blowData.totalTaskNumber>1 && blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
  } else if (blowData.totalTaskNumber>1) {
    printShaded(&spr, String(blowData.taskNumber));
  } else if (blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.cycleNumber));
  }
  
  if (blowData.blowCount >= blowData.totalBlowCount) {
    spr.fillRect(240, 210, 80, 30, TFT_BLUE);
    spr.drawString("Fertig", 255, 220);
  }

  doSystemTasks();
  spr.pushSpriteFast(0, 0);
}

// Whole-frame recorder path: the game records its 2D ops (Lua games via the
// Phase-4 wrappers, C++ templates via their dual-mode renderers; RenderWorld
// defers the 3D strip loop), the HUD + chrome record OVER, and
// blitWorld3DFrame3D composites + presents every strip. The frame clear is
// the per-strip BG fill, so no spr fill happens here. The ...Legacy bodies
// below survive only as the recorder-pool OOM fallback.
static void drawInhalationDisplayRecorded() {
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    drawInhalationDisplayLegacy(); // pool OOM: legacy frame beats a HUD-less strip frame
    return;
  }
  luaGfxRecorderEnable(true);
  bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  String errorMessage;
  drawInhalationGame(&spr, &blowData, &errorMessage);
  drawProgressBar(&spr, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y+25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  checkFailWithMessage(errorMessage);

  drawProgressBar(&spr, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  spr.setTextSize(2);
  spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(blowData.blowCount));

  spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  if (blowData.totalTaskNumber>1 && blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
  } else if (blowData.totalTaskNumber>1) {
    printShaded(&spr, String(blowData.taskNumber));
  } else if (blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.cycleNumber));
  }

  if (blowData.blowCount >= blowData.totalBlowCount) {
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 240, 210, 80, 30, TFT_BLUE);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Fertig", 255, 220, spr.textcolor, spr.textsize, spr.textdatum);
  }

  doSystemTasks();
  blitWorld3DFrame3D(&spr);
  gfx2d::gfxRecorderReset(rec);
  gfxChromeRecord3D = savedChromeFlag;
  luaGfxRecorderEnable(false);
}

void drawInhalationDisplay() {
  drawInhalationDisplayRecorded();
}

static void drawInhaleExhaleIcons(BlowData* blowData) {
  if (!inhaleIcon.created()) {
    loadBmp(&inhaleIcon, INHALE_ICON_PATH);
    loadBmp(&exhaleIcon, EXHALE_ICON_PATH);
  }
  if (blowData->negativePressure) {
    claimFramebufferRect3D(&spr, PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 33, PRESSURE_BAR_Y - 33, 34, 34);
    inhaleIcon.pushToSprite(&spr, PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 32, PRESSURE_BAR_Y - 32, 0xf81f);
  } else {
    claimFramebufferRect3D(&spr, PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 33, PRESSURE_BAR_Y - 33, 34, 34);
    exhaleIcon.pushToSprite(&spr, PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 32, PRESSURE_BAR_Y - 32, 0xf81f);
  }
}

// gfx2d sprite mirror of drawInhaleExhaleIcons: raw-loaded (the fork's 2-arg
// loadBmp == options 0 / mask TFT_BLACK), the 0xf81f transparency key applied
// at blit time (== the fork's pushToSprite transp variant). The claim is
// skipped — the coverage mask is inert in strip mode.
static void drawInhaleExhaleIconsRecorded(BlowData* blowData) {
  static int32_t inhaleSlot = -1;
  static int32_t exhaleSlot = -1;
  static bool iconsLoaded = false;
  if (!iconsLoaded) {
    iconsLoaded = true;
    inhaleSlot = gfx2d::gfxSpriteFindFree();
    if (inhaleSlot >= 0) {
      gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(inhaleSlot), INHALE_ICON_PATH, 0, 0x0000);
    }
    exhaleSlot = gfx2d::gfxSpriteFindFree();
    if (exhaleSlot >= 0) {
      gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(exhaleSlot), EXHALE_ICON_PATH, 0, 0x0000);
    }
  }
  const int32_t slot = blowData->negativePressure ? inhaleSlot : exhaleSlot;
  if (slot < 0) return;
  gfx2d::gfxRecBlit(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_OVER, slot,
                    PRESSURE_BAR_X + PRESSURE_BAR_WIDTH - 32, PRESSURE_BAR_Y - 32,
                    0xf81f, 1.0f, 0, 0, -1, -1, TRANSP_MASK);
}

static void drawPEPDisplayLegacy() {
  beginWorld3DFill3D(&spr);
  String errorMessage;
  switch (blowData.taskType) {
    case PROFILE_TASK_TYPE_LONGBLOWS:
      drawLongBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_EQUALBLOWS:
      drawEqualBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_SHORTBLOWS:
      drawShortBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_INHALATIONPEP:
      drawInhalationBlowGame(&spr, &blowData, &errorMessage);break;
  }
  barrierWorld3DFill3D(); // HUD writes below target the same buffer
  drawProgressBar(&spr, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y+25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  checkFailWithMessage(errorMessage);
  
  drawProgressBar(&spr, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  spr.setTextSize(2);
  spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(blowData.blowCount));
  
  spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  if (blowData.totalTaskNumber>1 && blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
  } else if (blowData.totalTaskNumber>1) {
    printShaded(&spr, String(blowData.taskNumber));
  } else if (blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.cycleNumber));
  }
  
  if (blowData.taskType == PROFILE_TASK_TYPE_INHALATIONPEP) {
    drawInhaleExhaleIcons(&blowData);
    if (blowData.blowCount >= blowData.totalBlowCount) {
      claimFramebufferRect3D(&spr, 239, 209, 82, 32);
      spr.fillRect(240, 210, 80, 30, TFT_BLUE);
      spr.drawString("Fertig", 255, 220);
    }
  }

  doSystemTasks();
  blitWorld3DFrame3D(&spr);
}

// Whole-frame recorder path — see drawInhalationDisplayRecorded for the
// contract. The HUD text ops snapshot the live fork text state (size/color/
// datum): the display code's own setTextSize/setCursor/setTextColor calls run
// in both paths, and printShaded's recorded variant mutates no state, so the
// snapshots equal what the legacy drawString/print would have used.
static void drawPEPDisplayRecorded() {
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    drawPEPDisplayLegacy(); // pool OOM: legacy frame beats a HUD-less strip frame
    return;
  }
  luaGfxRecorderEnable(true);
  bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  beginWorld3DFill3D(&spr);
  String errorMessage;
  switch (blowData.taskType) {
    case PROFILE_TASK_TYPE_LONGBLOWS:
      drawLongBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_EQUALBLOWS:
      drawEqualBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_SHORTBLOWS:
      drawShortBlowGame(&spr, &blowData, &errorMessage);break;
    case PROFILE_TASK_TYPE_INHALATIONPEP:
      drawInhalationBlowGame(&spr, &blowData, &errorMessage);break;
  }
  barrierWorld3DFill3D();
  drawProgressBar(&spr, blowData.currentlyBlowing ? (100 * (blowData.ms - blowData.blowStartMs) / blowData.targetDurationMs) : 0, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y+25, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  checkFailWithMessage(errorMessage);

  drawProgressBar(&spr, blowData.pressure, 10, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
  spr.setTextSize(2);
  spr.setCursor(PRESSURE_BAR_X + 40, PRESSURE_BAR_Y - 14);
  printShaded(&spr, String(blowData.blowCount));

  spr.setCursor(PRESSURE_BAR_X + 80, PRESSURE_BAR_Y - 14);
  if (blowData.totalTaskNumber>1 && blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.taskNumber) + "/" + String(blowData.cycleNumber));
  } else if (blowData.totalTaskNumber>1) {
    printShaded(&spr, String(blowData.taskNumber));
  } else if (blowData.totalCycleNumber>1) {
    printShaded(&spr, String(blowData.cycleNumber));
  }

  if (blowData.taskType == PROFILE_TASK_TYPE_INHALATIONPEP) {
    drawInhaleExhaleIconsRecorded(&blowData);
    if (blowData.blowCount >= blowData.totalBlowCount) {
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 240, 210, 80, 30, TFT_BLUE);
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Fertig", 255, 220, spr.textcolor, spr.textsize, spr.textdatum);
    }
  }

  doSystemTasks();
  blitWorld3DFrame3D(&spr);
  gfx2d::gfxRecorderReset(rec);
  gfxChromeRecord3D = savedChromeFlag;
  luaGfxRecorderEnable(false);
}

void drawPEPDisplay() {
  drawPEPDisplayRecorded();
}

static void drawTrampolineDisplayLegacy() {
  beginWorld3DFill3D(&spr);
  String errorMessage;
  drawTrampolineGame(&spr, &jumpData, &errorMessage);
  checkFailWithMessage(errorMessage);
  barrierWorld3DFill3D(); // HUD writes below target the same buffer
  if (jumpData.msLeft > 0) {
    claimFramebufferRect3D(&spr, PRESSURE_BAR_X - 1, PRESSURE_BAR_Y - 15, PRESSURE_BAR_WIDTH + 2, 15); // count text above the bar
    drawProgressBar(&spr, (100L*(jumpData.totalTime-jumpData.msLeft))/jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    spr.setTextSize(2);
    spr.drawString(String(jumpData.jumpCount) + "/" + String(jumpData.highscore), PRESSURE_BAR_X + 20, PRESSURE_BAR_Y - 14);
    spr.setCursor(100, 5);
    spr.setTextSize(3);
    int32_t secondsLeft = _max(0, jumpData.msLeft/1000);
    claimFramebufferRect3D(&spr, 99, 4, 102, 26); // mm:ss timer at top center
    spr.print(secondsLeft / 60);
    spr.print(":");
    if ((secondsLeft % 60) < 10) {
      spr.print("0");
    }
    spr.print(secondsLeft % 60);
  }
  doSystemTasks();
  blitWorld3DFrame3D(&spr);
}

// Whole-frame recorder path — see drawInhalationDisplayRecorded. The mm:ss
// timer's sequential print() pieces collapse to one string at the raw cursor
// (L_BASELINE placement, proven pixel-identical by the manometer migration).
static void drawTrampolineDisplayRecorded() {
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    drawTrampolineDisplayLegacy(); // pool OOM: legacy frame beats a HUD-less strip frame
    return;
  }
  luaGfxRecorderEnable(true);
  bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  beginWorld3DFill3D(&spr);
  String errorMessage;
  drawTrampolineGame(&spr, &jumpData, &errorMessage);
  checkFailWithMessage(errorMessage);
  barrierWorld3DFill3D();
  if (jumpData.msLeft > 0) {
    drawProgressBar(&spr, (100L*(jumpData.totalTime-jumpData.msLeft))/jumpData.totalTime, 0, PRESSURE_BAR_X, PRESSURE_BAR_Y, PRESSURE_BAR_WIDTH, PRESSURE_BAR_HEIGHT);
    spr.setTextSize(2);
    String countLabel = String(jumpData.jumpCount) + "/" + String(jumpData.highscore);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, countLabel.c_str(), PRESSURE_BAR_X + 20, PRESSURE_BAR_Y - 14, spr.textcolor, spr.textsize, spr.textdatum);
    spr.setCursor(100, 5);
    spr.setTextSize(3);
    int32_t secondsLeft = _max(0, jumpData.msLeft/1000);
    String timer = String(secondsLeft / 60);
    timer += ":";
    if ((secondsLeft % 60) < 10) {
      timer += "0";
    }
    timer += String(secondsLeft % 60);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, timer.c_str(), 100, 5, spr.textcolor, 3, L_BASELINE);
  }
  doSystemTasks();
  blitWorld3DFrame3D(&spr);
  gfx2d::gfxRecorderReset(rec);
  gfxChromeRecord3D = savedChromeFlag;
  luaGfxRecorderEnable(false);
}

void drawTrampolineDisplay() {
  drawTrampolineDisplayRecorded();
}

static void handleLogExecutions() {
  uint32_t textDatumBak = tft.getTextDatum();

  spr.fillSprite(TFT_BLACK);
  spr.setTextSize(2);
  spr.setTextDatum(TL_DATUM);
  spr.drawString("Datum und Uhrzeit", 20, 100);
  spr.drawString("werden abgerufen.", 20, 120);
  spr.drawString("Bitte warten...", 20, 140);
  spr.pushSpriteFast(0,0);

  String errorMessage = "";
  String ntpDateString, ntpTimeString;
  if (!isTimeAvailable()) {
    displayDateTimeSelection();
    getFormattedTime(&ntpDateString, &ntpTimeString, &errorMessage);
    checkSoftFailWithMessage(errorMessage);
    if (!errorMessage.isEmpty()) { // Should never happen
      ntpDateString = "N/A";
      ntpTimeString = "N/A";
      errorMessage = "";
    }
  } else {
    getFormattedTime(&ntpDateString, &ntpTimeString, &errorMessage);
  }
  Serial.println("NTP Time: " + ntpDateString + " " + ntpTimeString);

  spr.fillSprite(TFT_BLACK);
  spr.setTextDatum(TC_DATUM);
  spr.setTextSize(2);
  spr.drawString("Schreibe Log auf SD-Karte", 160, 120);
  spr.drawString("NICHT AUSSCHALTEN!", 160, 140);
  spr.setTextDatum(textDatumBak);
  spr.pushSpriteFast(0,0);

  logExecutionToSD(&profileData, ntpDateString, ntpTimeString, blowData.successes, blowData.fails, blowData.totalTimeSpentBreathing, &errorMessage);
  checkFailWithMessage(errorMessage);
}

static void drawFinished() {
  quiesceWorld3DBlit3D(); // menu paths below write the TFT directly
  static uint32_t winscreenTimeout = 0;
  static String winScreenPath = "";
  if (winscreenTimeout == 0) { // Only runs on first execution
    Serial.print("##### Start drawFinished(): ");
    Serial.println(millis());
    String errorMessage;
    Serial.print("##### Start handleLogExecutions(): ");
    Serial.println(millis());
    if (systemConfig.logExecutions) {
      handleLogExecutions();
    }
    Serial.print("##### initializing win screen: ");
    Serial.println(millis());
    endGame(&errorMessage);
    checkFailWithMessage(errorMessage);
    winscreenTimeout = millis() + WIN_SCREEN_TIMEOUT;
    spr.frameBuffer(1); // Clearing both frame buffers to get rid of old content
    spr.fillSprite(TFT_GREEN);
    spr.frameBuffer(2);
    spr.fillSprite(TFT_GREEN);
    spr.frameBuffer(1);
    spr.fillSprite(TFT_BLACK);
    spr.frameBuffer(2);
    spr.fillSprite(TFT_BLACK);
    spr.pushSpriteFast(0,0);
    tft.fillScreen(TFT_BLACK);
    Serial.print("##### start displaying win screen: ");
    Serial.println(millis());
    {
      // Recorder-only win-screen loop (mirrors the progression menu): the
      // script records UNDER, chrome records OVER, frame strip-presents;
      // pool OOM falls back to spr. Chrome is drawn before the present (the
      // original presented it a frame late; the static frame is unchanged).
      // The win-screen image + update modal below stay legacy for now.
      const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
      const bool savedChromeFlag = gfxChromeRecord3D;
      if (recordedFrame) {
        luaGfxRecorderEnable(true);
        gfxChromeRecord3D = true;
      }
      struct WinScreenLoopGuard {
        bool recorded;
        bool savedChrome;
        ~WinScreenLoopGuard() {
          gfxChromeRecord3D = savedChrome;
          if (recorded) luaGfxRecorderEnable(false);
        }
      } winScreenLoopGuard{recordedFrame, savedChromeFlag};
      while (displayWinScreen(&spr, &errorMessage) && millis() < winscreenTimeout) {
        checkFailWithMessage(errorMessage);
        doSystemTasks();
        if (recordedFrame) {
          presentRecordedFrame3D();
        } else {
          spr.pushSpriteFast(0,0);
          spr.fillSprite(TFT_BLACK);
        }
        handleSerial();
        vTaskDelay(1); // watchdog
        if (isTouchInZone(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT)) {
          winscreenTimeout = millis() + WIN_SCREEN_TIMEOUT;
        }
      }
    }
    Serial.print("##### Display winscreen done: ");
    Serial.println(millis());
    if (systemConfig.manometerMode) {
      winScreenPath = MANOMETER_WINSCREEN_PATH;
    } else {
      winScreenPath = getRandomWinScreenPathForCurrentGame(&errorMessage);
      Serial.println("Win screen path: "+winScreenPath);
      checkFailWithMessage(errorMessage);
    }
    // Recorder-driven win screen: the win image is redrawn as part of every
    // whole recorded frame (gfx2d blit UNDER + chrome/modal/button OVER ->
    // presentRecordedFrame3D). This replaces the legacy drawBmpSlice (a direct
    // tft.pushImage one-shot the spr.pushSpriteFast loops immediately
    // overwrote) and the spr/tft mix. Win image + update icon are gfx2d
    // sprites (0x0000 key, == the fork's tft.pushImage(...,0x0000)).
    static int winImageSlot = -1;
    static int updateIconSlot = -1;
    if (winImageSlot < 0) winImageSlot = gfx2d::gfxSpriteFindFree();
    if (updateIconSlot < 0) updateIconSlot = gfx2d::gfxSpriteFindFree();
    if (winImageSlot >= 0) gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(winImageSlot), winScreenPath.c_str(), 0, 0x0000);
    if (updateIconSlot >= 0) gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(updateIconSlot), "/gfx/systemupdate.bmp", 0, 0x0000);

    const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
    const bool savedChromeFlag = gfxChromeRecord3D;
    if (recordedFrame) gfxChromeRecord3D = true;
    struct WinScreenTailGuard {
      bool savedChrome;
      ~WinScreenTailGuard() { gfxChromeRecord3D = savedChrome; }
    } winScreenTailGuard{savedChromeFlag};

    const bool updateAvailable = (getSystemUpdateAvailableStatus() == FIRMWARE_UPDATE_AVAILABLE);
    const uint32_t modalShowMs = updateAvailable ? (millis() + SHOW_SYSTEM_UPDATE_ON_WINSCREEN_TIMEOUT) : 0;
    winscreenTimeout = millis() + WIN_SCREEN_TIMEOUT;
    bool isUpdateStarted = false;
    while (!isUpdateStarted && millis() < winscreenTimeout) {
      // Update modal appears SHOW_SYSTEM_UPDATE_ON_WINSCREEN_TIMEOUT after the
      // win screen starts; with no update the restart button shows immediately.
      const bool showModal = updateAvailable && ((int32_t)(millis() - modalShowMs) >= 0);
      if (recordedFrame) {
        gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
        gfx2d::gfxRecorderReset(rec);
        if (winImageSlot >= 0) {
          gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, winImageSlot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
        }
        if (showModal) {
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 25, 25, 270, 190, 0x001F);
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 30, 30, 260, 180, 0x94b2);
          if (updateIconSlot >= 0) {
            gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_OVER, updateIconSlot, 144, 35, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
          }
          gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Update verfügbar", 160, 80, 0xFFFF, 2, 1);
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 60, 110, 200, 45, COLOR_BUTTON_PRIMARY);
          gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Update jetzt starten", 160, 125, 0xFFFF, 2, 1);
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 60, 160, 200, 45, COLOR_BUTTON_PRIMARY);
          gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Neustart", 160, 175, 0xFFFF, 2, 1);
        } else if (!updateAvailable) {
          if (isJoystickPresent()) {
            gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 55, 175, 210, 55, TFT_YELLOW);
            gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 58, 178, 204, 49, COLOR_BUTTON_PRIMARY);
          } else {
            gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 55, 175, 210, 55, COLOR_BUTTON_PRIMARY_FRAME);
            gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 60, 180, 200, 45, COLOR_BUTTON_PRIMARY);
          }
          gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Neustart", 160, 195, COLOR_BUTTON_PRIMARY_TEXT, 2, 1);
        }
        doSystemTasks();
        presentRecordedFrame3D();
      } else {
        // Recorder-pool OOM (dead in practice: the win-screen Lua loop above
        // attaches the pool): win image + chrome direct on spr via gfx2d.
        spr.fillSprite(TFT_BLACK);
        if (winImageSlot >= 0 && winImageSlot < GFX2D_SPRITE_LIMIT) {
          gfx2d::Target sprTarget = gfx2d::makeTarget((uint16_t*)spr.getPointer(), 320, 240);
          gfx2d::gfxBlitSprite(sprTarget, gfx2d::gfxSpriteAt(winImageSlot), 0, 0, 0x0000, 1.0f, 0, 0, -1, -1,
                               GFX2D_TRANSP_MASK);
        }
        doSystemTasks();
        spr.pushSpriteFast(0,0);
        spr.fillSprite(TFT_BLACK);
      }
      if (showModal) {
        isUpdateStarted = isTouchInZone(60, 110, 200, 45);
        if (isTouchInZone(60, 160, 200, 45)) {
          tft.fillScreen(TFT_BLACK);
          deepSleepReset();
        }
      } else if (!updateAvailable) {
        if (isTouchInZone(60, 160, 200, 45) || getJoystickButton()) {
          tft.fillScreen(TFT_BLACK);
          deepSleepReset();
        }
      }
      handleSerial();
      vTaskDelay(1); // watchdog
    }
    if (isUpdateStarted) {
      Serial.println("Starting update.");
      String updateErrorMessage;
      tft.fillScreen(TFT_BLACK);
      downloadAndRunSystemUpdate(&updateErrorMessage, false);
      checkFailWithMessage(updateErrorMessage);
    } else {
      Serial.println("Power off.");
      power_off();
    }
  } else if (millis() > winscreenTimeout) {
    power_off();
  }
}

// Non-static: the [gfx][rotate][content] test drives this seam (extern-declared
// there). The OK-button deadline latches inside: the recorder wipes the frame
// list on every gfxRecorderReset, so a button recorded in one frame is gone the
// next — okButtonVisible stays true and every frame re-records it.
void recordRotateScreenFrame(uint32_t& displayOkButtonMs, bool& okButtonVisible, uint32_t nowMs,
                             int imageSlot, bool imageReady, const String& changeMessage,
                             uint16_t textColor) {
  if (displayOkButtonMs != 0 && nowMs > displayOkButtonMs) {
    displayOkButtonMs = 0;
    okButtonVisible = true;
  }
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  if (imageReady) {
    gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, imageSlot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  }
  if (!changeMessage.isEmpty()) {
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, changeMessage.c_str(), 5, 5, textColor, 4, TL_DATUM);
  }
  if (okButtonVisible) {
    if (isJoystickPresent()) {
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 230, 170, 80, 60, TFT_YELLOW);
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 233, 173, 74, 54, 0x18db);
    } else {
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 230, 170, 80, 60, 0x18db);
    }
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "OK", 245, 185, textColor, 4, TL_DATUM);
  }
}

void displayPhysioRotateScreen() {
  quiesceWorld3DBlit3D(); // the OOM fallback below writes spr directly; a pipelined push may still be reading it
  if (profileData.taskChangeImagePath[currentTask].isEmpty() && profileData.taskChangeMessage[currentTask].isEmpty()) {
    return;
  }
  const String& imagePath = profileData.taskChangeImagePath[currentTask];
  const String& changeMessage = profileData.taskChangeMessage[currentTask];
  // Recorder-driven task-change screen (mirrors drawFinished's tail): the
  // legacy drawBmp image (a direct tft.pushImage one-shot) was overwritten by
  // the spr.pushSpriteFast loops — never visible. The image is now a gfx2d
  // sprite (0x0000 key == drawBmpSlice's parseBitmapLine(TFT_BLACK) +
  // tft.pushImage(..., 0x0000)), part of every recorded frame; freed at the
  // end because the screen shows once per task change and the next task
  // usually loads a different image (the legacy drawBmp re-read per call).
  static int rotateImageSlot = -1;
  bool imageReady = false;
  if (!imagePath.isEmpty()) {
    if (rotateImageSlot < 0) rotateImageSlot = gfx2d::gfxSpriteFindFree();
    if (rotateImageSlot >= 0) {
      imageReady = gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(rotateImageSlot), imagePath.c_str(), 0, 0x0000);
    }
  }

  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct RotateScreenGuard {
    bool savedChrome;
    ~RotateScreenGuard() { gfxChromeRecord3D = savedChrome; }
  } rotateScreenGuard{savedChromeFlag};

  uint32_t displayOkButtonMs = millis() + 5000;
  boolean joystickLocked = getJoystickButton();
  bool okButtonVisible = false;
  const uint16_t textColor = spr.textcolor;
  if (recordedFrame) {
    // Present the first frame before the wait: legacy showed image+message
    // before the loop, so a touch already in the OK zone at entry still sees
    // the task-change frame (the loop body may never run).
    recordRotateScreenFrame(displayOkButtonMs, okButtonVisible, millis(), rotateImageSlot, imageReady, changeMessage, textColor);
    presentRecordedFrame3D();
  } else {
    // Recorder-pool OOM (dead in practice): image + message direct on spr via gfx2d.
    spr.fillSprite(TFT_BLACK);
    gfx2d::Target sprTarget = gfx2d::makeTarget((uint16_t*)spr.getPointer(), 320, 240);
    if (imageReady) {
      gfx2d::gfxBlitSprite(sprTarget, gfx2d::gfxSpriteAt(rotateImageSlot), 0, 0, 0x0000, 1.0f, 0, 0, -1, -1,
                           GFX2D_TRANSP_MASK);
    }
    if (!changeMessage.isEmpty()) {
      gfx2d::gfxDrawString(sprTarget, changeMessage.c_str(), 5, 5, gfx2d::TextStyle{textColor, textColor, 4, TL_DATUM});
    }
    doSystemTasks();
    spr.pushSpriteFast(0, 0);
  }
  while (!isTouchInZone(230, 170, 80, 60) && (joystickLocked || !getJoystickButton())) {
    if (joystickLocked && !getJoystickButton()) {
      joystickLocked = false;
    }
    if (recordedFrame) {
      recordRotateScreenFrame(displayOkButtonMs, okButtonVisible, millis(), rotateImageSlot, imageReady, changeMessage, textColor);
      doSystemTasks();
      presentRecordedFrame3D();
    } else {
      // spr retains pixels: the button is drawn + pushed once at the deadline.
      const bool okButtonJustDue = (displayOkButtonMs != 0 && millis() > displayOkButtonMs);
      if (okButtonJustDue) {
        displayOkButtonMs = 0;
        gfx2d::Target sprTarget = gfx2d::makeTarget((uint16_t*)spr.getPointer(), 320, 240);
        if (isJoystickPresent()) {
          gfx2d::fillRect(sprTarget, 230, 170, 80, 60, TFT_YELLOW);
          gfx2d::fillRect(sprTarget, 233, 173, 74, 54, 0x18db);
        } else {
          gfx2d::fillRect(sprTarget, 230, 170, 80, 60, 0x18db);
        }
        gfx2d::gfxDrawString(sprTarget, "OK", 245, 185, gfx2d::TextStyle{textColor, textColor, 4, TL_DATUM});
        spr.pushSpriteFast(0, 0);
      }
      doSystemTasks();
    }
    handleSerial();
    vTaskDelay(1); // watchdog
  }

  if (recordedFrame) {
    // An empty list presents nothing (presentRecordedFrame3D no-ops on
    // cmdCount == 0); a recorded BG is the black present.
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    presentRecordedFrame3D();
  } else {
    tft.fillScreen(TFT_BLACK);
    spr.fillScreen(TFT_BLACK);
    spr.pushSpriteFast(0, 0);
  }
  delay(200);
  if (rotateImageSlot >= 0) {
    gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(rotateImageSlot));
    rotateImageSlot = -1;
  }
}

inline static unsigned long getLastBlowEvent() {
  return blowData.currentlyBlowing ? blowData.blowStartMs : blowData.blowEndMs;
}

inline static bool isPepTask() {
  switch (profileData.taskType[currentTask]) {
    case PROFILE_TASK_TYPE_LONGBLOWS:
    case PROFILE_TASK_TYPE_EQUALBLOWS:
    case PROFILE_TASK_TYPE_SHORTBLOWS:
      return true;
    default:
      return false;
    }
}

void handlePhysioTask() {
  static uint32_t taskFinishedTimeout = 0;
  static bool touchBlocked = false;
  lastMs = blowData.ms;
  blowData.ms = millis();
  jumpData.ms = blowData.ms;
  if (blowData.taskStartMs == 0) {
    blowData.taskStartMs = blowData.ms;
  }
  if (isTrampolineTask()) {
    if (jumpData.msLeft < -5000) {
      currentCycle++;
      drawFinished(); //Todo: Make jump task compatible with multi-task configs
      return;
    }

    jumpData.cycleNumber = currentCycle;
    jumpData.taskNumber = currentTask;
    jumpData.totalTime = profileData.taskTime[currentTask];

    getJumpData(&jumpData, &profileData, currentTask);
  } else {
    blowData.taskNumber = currentTask;
    blowData.cycleNumber = currentCycle;
    blowData.totalBlowCount = profileData.taskRepetitions[currentTask];
    blowData.taskType = profileData.taskType[currentTask];
    static int tareTaskNumber = -1;
    static uint32_t tareTarget1 = 0, tareTarget2 = 0;
    if (currentTask != tareTaskNumber ||
        profileData.taskTargetStrength[currentTask] != tareTarget1 ||
        profileData.taskTargetStrength2[currentTask] != tareTarget2) {
      tareTaskNumber = currentTask;
      tareTarget1 = profileData.taskTargetStrength[currentTask];
      tareTarget2 = profileData.taskTargetStrength2[currentTask];
      tareReset();
      float inhFS = 0, pepFS = 0;
      if (isInhalationPEPTask()) {
        inhFS = profileData.taskTargetStrength[currentTask] / 10.0f;
        pepFS = profileData.taskTargetStrength2[currentTask] / 10.0f;
      } else if (isInhalationTask()) {
        inhFS = profileData.taskTargetStrength[currentTask] / 10.0f;
      } else if (isPepTask()) {
        pepFS = profileData.taskTargetStrength[currentTask] / 10.0f;
      }
      tareSetTask(inhFS, pepFS);
    }
    bool actingLikePEP = isInhalationPEPTaskActingLikePEP(&blowData);
    if (isInhalationPEPTask() && systemConfig.manometerMode) {
      manometerAutoDirectionUpdate(pressureDeviationMbar());
      actingLikePEP = manometerAutoDirectionIsPep();
    }
    if (isPepTask() || isInhalationTask() || (isInhalationPEPTask() && !actingLikePEP)) {
      blowData.targetPressure = profileData.taskTargetStrength[currentTask];
      blowData.minPressure = 100*profileData.taskMinStrength[currentTask]/profileData.taskTargetStrength[currentTask];
      blowData.negativePressure = profileData.taskNegativeStrength[currentTask];
      blowData.targetDurationMs = profileData.taskTime[currentTask];
    } else { // InhalationPEP task acting in PEP mode
      blowData.targetPressure = profileData.taskTargetStrength2[currentTask];
      blowData.minPressure = 100*profileData.taskMinStrength2[currentTask]/profileData.taskTargetStrength2[currentTask];
      blowData.negativePressure = profileData.taskNegativeStrength2[currentTask];
      blowData.targetDurationMs = profileData.taskTime2[currentTask];
    }

    if (currentCycle >= blowData.totalCycleNumber) {
      drawFinished();
      return;
    }
    int64_t sensorT0 = esp_timer_get_time();
    readPressure(&blowData);
    addWorld3DSensorUs3D((int32_t)(esp_timer_get_time() - sensorT0));
    if (blowData.pressure>blowData.minPressure && !blowData.currentlyBlowing) {
      Serial.print(F("Blowing... "));
      blowData.currentlyBlowing = true;
      blowData.blowStartMs = blowData.ms;
      blowData.peakPressure = 0;
      blowData.cumulativeError = 0;
      blowData.lastBlowStatus |= NEW_BLOW;
    } else if (blowData.pressure<=blowData.minPressure && blowData.currentlyBlowing) {
      blowData.blowEndMs = blowData.ms;
      blowData.totalTimeSpentBreathing += blowData.blowEndMs-blowData.blowStartMs;
      blowData.breathingScore = 200 * blowData.totalTimeSpentBreathing / getTaskDurationUntilLastAction();
      Serial.print(blowData.blowEndMs-blowData.blowStartMs);
      Serial.println(F("ms"));
      blowData.currentlyBlowing = false;
      Serial.print(F("Ending blow"));
      if (blowData.ms-blowData.blowStartMs > blowData.targetDurationMs) {
        blowData.blowCount++;
        blowData.lastBlowStatus = LAST_BLOW_SUCCEEDED;
        blowData.successes++;
        Serial.println(F(" successfully"));
        Serial.print(F(" Blowstart:       "));
        Serial.println(blowData.blowStartMs);
        Serial.print(F(" Blowend:         "));  
        Serial.println(blowData.blowEndMs);
        Serial.print(F(" Target Duration: "));
        Serial.println(blowData.targetDurationMs);
        // Check for task end on PEP tasks
        if (!systemConfig.manometerMode && isPepTask() && taskFinishedTimeout==0 && blowData.blowCount >= blowData.totalBlowCount) {
          taskFinishedTimeout = blowData.ms + 2000;
        }
      } else {
        blowData.fails++;
        blowData.lastBlowStatus = LAST_BLOW_FAILED;
      }
    }
    // Check for task end on inhalation tasks
    if (blowData.blowCount >= blowData.totalBlowCount) {
      if (isTouchInZone(240, 210, 80, 30)) {
        taskFinishedTimeout = blowData.ms;
        tft.invertDisplay(0);
      } else if ((isInhalationTask() || isInhalationPEPTask()) && !blowData.currentlyBlowing && blowData.ms-getLastBlowEvent() > INHALATION_TASK_END_TIMEOUT && taskFinishedTimeout==0) {
        taskFinishedTimeout = blowData.ms;
        tft.invertDisplay(0);
      } else if ((isInhalationTask() || isInhalationPEPTask()) && !blowData.currentlyBlowing && blowData.ms-getLastBlowEvent() > INHALATION_TASK_WARN_TIMEOUT) {
        tft.invertDisplay((blowData.ms/500) % 2);
      } else {
        tft.invertDisplay(0);
      }
    }
    if (systemConfig.manometerMode && !touchBlocked && isTouchInZone(240, 210, 80, 30)) {
      if (isTouchInZone(240, 210, 80, 30)) {
        taskFinishedTimeout = blowData.ms;
        tft.invertDisplay(0);
      }
    }
    blowData.peakPressure = _max(blowData.peakPressure, blowData.pressure);
    if (taskFinishedTimeout!=0 && blowData.ms > taskFinishedTimeout) {
      Serial.println();
      Serial.println("##### DISPLAY ROTATE ######");
      Serial.print("    Rotating to: ");
      switch (blowData.taskType) {
        case PROFILE_TASK_TYPE_EQUALBLOWS:
          Serial.print("Equal blows");break;
        case PROFILE_TASK_TYPE_LONGBLOWS:
          Serial.print("Long blows");break;
        case PROFILE_TASK_TYPE_SHORTBLOWS:
          Serial.print("Short blows");break;
        case PROFILE_TASK_TYPE_TRAMPOLINE:
          Serial.print("Trampoline");break;
        case PROFILE_TASK_TYPE_INHALATION:
          Serial.print("Inhalation");break;
        case PROFILE_TASK_TYPE_INHALATIONPEP:
          Serial.print("Inhalation+PEP");break;
      }
      Serial.println();
      currentTask++;
      if (currentTask >= profileData.tasks) {
        currentCycle++;
        currentTask = 0;
      }
      blowData.blowCount = 0;
      blowData.lastBlowStatus = 0;
      blowData.taskStartMs = blowData.ms;
      taskFinishedTimeout = 0;
      if (currentCycle < blowData.totalCycleNumber) {
        displayPhysioRotateScreen();
      }
    }
  }

  if (systemConfig.manometerMode) {
    drawManometerModeDisplay();
  } else if (isPepTask() || isInhalationPEPTask()) {
    drawPEPDisplay();
  } else if (isInhalationTask()) {
    drawInhalationDisplay();
  } else if (isTrampolineTask()) {
    drawTrampolineDisplay();
  }
  if (!isTouchInZone(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT)) {
    touchBlocked = false;
  }
}
