#include "games.h"
#include "gameRacing.h"
#include "gameLua.h"
#include "systemStateHandler.h"
#include "hardware/powerHandler.h"
#include "hardware/engine3d.hpp"
#include "gfx2d.hpp"
#include "systemconfig.h"

#define EXECUTION_LOG_MAX_LINES 24

static String currentGamePath;
static GameConfig gameConfig;
void initGames(String gamePath, String* errorMessage) {
  currentGamePath = gamePath;
  // 3D handles and mask-mode eligibility are per-game state.
  resetWorld3D();
  // The sprite-cache kill switch (systemconfig sibling of debugLogRender3D)
  // and a whole-arena reset are per-game state too: the new game's sprites
  // start with clean residency stats and no stale copies.
  gfx2d::gfxSpriteCacheSetEnabled(systemConfig.spriteCache2D);
  gfx2d::gfxSpriteCacheReset();
  readGameConfig(gamePath, &gameConfig, errorMessage);
  if (gameConfig.templateName == "race") {
    initGames_racing(gamePath, &gameConfig, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    initGames_lua(gamePath, &gameConfig, errorMessage);
  } else {
    errorMessage->concat("Invalid game template ");
    errorMessage->concat(gameConfig.templateName);
  }
}

String getRandomWinScreenPathForCurrentGame(String* errorMessage) {
  return getRandomWinScreenPath(currentGamePath, errorMessage);
}

bool isLuaGame() {
  return gameConfig.templateName == "lua";
}

void drawShortBlowGame(ForkTextState* display, BlowData* blowData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawShortBlowGame_racing(display, blowData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawShortBlowGame_lua(display, blowData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

void drawEqualBlowGame(ForkTextState* display, BlowData* blowData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawEqualBlowGame_racing(display, blowData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawEqualBlowGame_lua(display, blowData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

void drawLongBlowGame(ForkTextState* display, BlowData* blowData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawLongBlowGame_racing(display, blowData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawLongBlowGame_lua(display, blowData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

void drawTrampolineGame(ForkTextState* display, JumpData* jumpData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawTrampolineGame_racing(display, jumpData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawTrampolineGame_lua(display, jumpData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

void drawInhalationGame(ForkTextState* display, BlowData* blowData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawInhalationGame_racing(display, blowData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawInhalationGame_lua(display, blowData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

void drawInhalationBlowGame(ForkTextState* display, BlowData* blowData, String* errorMessage) {
  if (gameConfig.templateName == "race") {
    drawInhalationBlowGame_racing(display, blowData, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    drawInhalationBlowGame_lua(display, blowData, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
  }
}

bool displayProgressionMenu(ForkTextState* display, String *errorMessage) {
  if (gameConfig.templateName == "race") {
    return displayProgressionMenu_racing(display, errorMessage);
  } else if (gameConfig.templateName == "lua") {
    return displayProgressionMenu_lua(display, errorMessage);
  } else {
    errorMessage->concat("No game loaded!");
    return false;
  }
}

static String leftPadString(String str, int len, String chr = " ") {
  for (uint32_t i = str.length(); i < len; i++) {
    str = chr + str;
  }
  return str;
}

String getCsvToken(String* input, uint32_t index) {
  int32_t startIndex = 0;
  int32_t endIndex = input->indexOf(';');
  for (int32_t i = 0; i<index; i++) {
    if (endIndex == -1) {
      return "";
    }
    startIndex = endIndex + 1;
    endIndex = input->indexOf(';', endIndex + 1);
  }
  if (endIndex == -1) {
    return input->substring(startIndex, input->length());
  } else {
    return input->substring(startIndex, endIndex);
  }
}

int32_t charArrIndexOf(char* arr, int32_t len, char c, uint32_t offset = 0) {
  if (offset >= len) {
    return -1;
  }
  char* start = arr + offset;
  char* end = arr + len;
  int32_t res = (int32_t)(std::find(start, end, c)-arr);
  return res;
}

// gfx2d mirror of the execution-list arrow sprites (keyed 0xf81f — the fork's
// loadBmp mask + pushToSprite key). Lazy-loaded on the first recorded frame.
static int32_t execArrowGfxSlot[2] = {-1, -1};

static void loadExecArrowsGfx() {
  static const char* paths[2] = {"/gfx/arrow_up.bmp", "/gfx/arrow_down.bmp"};
  for (int i = 0; i < 2; i++) {
    if (execArrowGfxSlot[i] < 0) {
      execArrowGfxSlot[i] = gfx2d::gfxSpriteFindFree();
      if (execArrowGfxSlot[i] >= 0) {
        gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(execArrowGfxSlot[i]), paths[i], 0, 0xf81f);
      }
    }
  }
}

bool displayExecutionList(ForkTextState* display, char* executionLog, String* errorMessage) {
  static uint32_t skipLines = 0xFFFFFFFF;
  static int32_t totalLineCount = -1;
  uint32_t lineStart = 0;
  uint32_t yPos = 40;
  uint32_t executionLogLength = strlen(executionLog);
  char lineBuff[256];
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();

  loadExecArrowsGfx();

  if (executionLogLength==0 || charArrIndexOf(executionLog, executionLogLength, '\n')==-1) {
    forkText.setTextSize(2);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Keine gespeicherten Ausführungen.", 0, 100, forkText.textcolor, forkText.textsize, forkText.textdatum);
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 240, 200, 100, 40, 0x001F);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Zurück", 250, 215, forkText.textcolor, forkText.textsize, forkText.textdatum);
    forkText.setTextSize(1);
    if (isTouchInZone(240, 200, 100, 40)) {
      deepSleepReset();
    }
    return true;
  }
  if (totalLineCount==-1) {
    totalLineCount = 0;
    while (lineStart < executionLogLength) {
      uint32_t lineEnd = charArrIndexOf(executionLog, executionLogLength, '\n', lineStart);
      if (lineEnd == -1) {
        lineEnd = executionLogLength;
      }
      lineStart = lineEnd + 1;
      totalLineCount++;
    }
  }

  if (skipLines > totalLineCount) {
    if (totalLineCount > EXECUTION_LOG_MAX_LINES) {
      skipLines = totalLineCount - EXECUTION_LOG_MAX_LINES;
    } else {
      skipLines = 0;
    }
  }

  {
    const char* cols[6] = {"Datum", "Zeit", "Profil", "OK", "NOK", "Dauer"};
    const int32_t xs[6] = {0, 58, 90, 160, 180, 210};
    for (int c = 0; c < 6; c++) {
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, cols[c], xs[c], 32, forkText.textcolor, forkText.textsize, forkText.textdatum);
    }
    gfx2d::gfxRecHLine(rec, gfx2d::GFX2D_LAYER_UNDER, 0, 39, 320, 0xffff);
  }

  lineStart = 0;
  uint32_t lineCount = 0;
  String lastDate = "";
  while (lineStart < executionLogLength) {
    uint32_t lineEnd = charArrIndexOf(executionLog, executionLogLength, '\n', lineStart);
    if (lineEnd == -1) {
      lineEnd = executionLogLength;
    }
    lineCount++;
    if (lineCount < skipLines) {
      lineStart = lineEnd + 1;
      continue;
    }
    uint32_t lineLen = _min(lineEnd-lineStart, 255);
    memcpy(lineBuff, &executionLog[lineStart], lineLen);
    lineBuff[lineLen] = '\0';
    String line = lineBuff;
    if (!line.startsWith("profileName;executionDate;executionTime")) {
      String profile = getCsvToken(&line, 0);
      String date = getCsvToken(&line, 1);
      if (date.equals(lastDate)) {
        date = "";
      } else {
        if (yPos > 40) {
          gfx2d::gfxRecHLine(rec, gfx2d::GFX2D_LAYER_UNDER, 0, yPos-1, 320, 0x528a);
        }
        lastDate = date;
      }
      String time = getCsvToken(&line, 2);
      time = leftPadString(time, 5);
      String successes = getCsvToken(&line, 3);
      String fails = getCsvToken(&line, 4);
      int32_t durationSeconds = getCsvToken(&line, 5).toInt() / 1000;
      String duration = leftPadString(String(durationSeconds/60), 2, "0") + ":" + leftPadString(String(durationSeconds%60), 2, "0");
      const char* cols[6] = {date.c_str(), time.c_str(), profile.c_str(), successes.c_str(), fails.c_str(), duration.c_str()};
      const int32_t xs[6] = {0, 58, 90, 160, 180, 210};
      for (int c = 0; c < 6; c++) {
        gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, cols[c], xs[c], yPos, forkText.textcolor, forkText.textsize, forkText.textdatum);
      }
    }
    yPos += 8;
    lineStart = lineEnd + 1;
  }
  if (execArrowGfxSlot[0] >= 0) {
    gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, execArrowGfxSlot[0], 280, 40, 0xf81f, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  }
  if (execArrowGfxSlot[1] >= 0) {
    gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, execArrowGfxSlot[1], 280, 158, 0xf81f, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  }
  if (skipLines > 0 && isTouchInZone(280, 40, 32, 32)) {
    skipLines--;
  } else if (skipLines < totalLineCount - EXECUTION_LOG_MAX_LINES && isTouchInZone(280, 158, 32, 32)) {
    skipLines++;
  }
  uint32_t scrollBarHeight = (160*EXECUTION_LOG_MAX_LINES)/totalLineCount;
  uint32_t scrollBarY = (160*skipLines)/totalLineCount;
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 315, scrollBarY+40, 5, scrollBarHeight, TFT_WHITE);

  forkText.setTextSize(2);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 240, 200, 100, 40, 0x001F);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Zurück", 250, 215, forkText.textcolor, forkText.textsize, forkText.textdatum);
  forkText.setTextSize(1);
  if (isTouchInZone(240, 200, 100, 40)) {
    deepSleepReset();
  }
  return true;
}

void endGame(String* errorMessage) {
  setSystemState(STATE_GAME_ENDING);
  if (gameConfig.templateName == "lua") {
    endGame_lua(errorMessage);
  }
}


bool displayWinScreen(ForkTextState* display, String *errorMessage) {
  setSystemState(STATE_WIN_SCREEN);
  if (gameConfig.templateName == "lua") {
    return displayWinScreen_lua(display, errorMessage);
  }
  return false;
}