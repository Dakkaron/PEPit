#include "gfxHandler.hpp"
#include <vector>
#include <math.h>
#include "hardware/touchHandler.h"
#include "hardware/sdHandler.h"
#include "hardware/serialHandler.h"
#include "hardware/powerHandler.h"
#include "hardware/MyFont.h"
#include "updateHandler.h"
#include "systemStateHandler.h"
#include "hardware/wifiHandler.h"
#include "systemconfig.h"
#include "autoSelection.h"
#include "joystickHandler.h"
#include "engine3d.hpp"
#include "panel.hpp"
#include "gfx2d.hpp"

#define MYFONT5x7 &Font5x7Fixed

#define SELECTION_MODE_NO_SELECTION 0
#define SELECTION_MODE_PROFILE 1
#define SELECTION_MODE_GAME 2
#define SELECTION_MODE_DONE 3

GfxContext gfxContext;
#define SYSTEM_STATS_SPRITE_COUNT 6

int32_t GfxContext::textWidth(const char* s) const {
  return gfx2d::gfxTextWidth(s) * textsize;
}

int32_t GfxContext::fontHeight() const {
  return font ? (int32_t)font->yAdvance * textsize : 0;
}

void initGfxHandler() {
  panelSleepOut();
  panelFillScreen(TFT_BLACK);
  gfxContext.setFreeFont(MYFONT5x7);
  // gfx2d keeps its own font pointer; recorded text renders as a silent no-op
  // without it (chrome record path).
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)MYFONT5x7);
}

// Time-bar shatter state: non-static so the [gfx][progressbar] test can
// extern-declare and drive these (mirroring the calibration seams).
bool gTimeBarShatterArmed = true;
uint32_t gTimeBarShatterStartMs = 0;
static const uint32_t kTimeBarShatterMs = 450;
static const float kShatterGravity = 1400.0f;  // px/s²

// One glass shard: launch point along the bar's right edge (yOff), launch
// velocity px/s (vx outward, vy up-negative), spin deg/s, radius px. Fixed
// table: every trajectory is a pure function of elapsed time, so each frame
// re-records identical shards.
struct ShatterShard {
  int16_t yOff;
  int16_t vx;
  int16_t vy;
  int16_t spin;
  int16_t radius;
};
static const ShatterShard kShatterShards[10] = {
  {0, 55,  -85,  620, 4},
  {1, 70,  -40, -540, 5},
  {2, 30,  -95,  760, 3},
  {3, 25, -110, -680, 6},
  {4, 65,  -65,  480, 4},
  {5, 40,  -95, -820, 3},
  {6, 15,  -30,  590, 5},
  {7, 60, -120, -450, 4},
  {8, 80,  -50,  710, 3},
  {9, 35,  -75, -610, 5},
};

static void drawTimeBarShatter(gfx2d::Gfx2DRecorder& rec, int32_t x, int32_t y,
                               int32_t w, uint32_t nowMs) {
  uint32_t age = nowMs - gTimeBarShatterStartMs;
  if (age >= kTimeBarShatterMs) {
    gTimeBarShatterStartMs = 0;
    return;
  }
  const float t = age / 1000.0f;
  const float fall = 0.5f * kShatterGravity * t * t;
  for (int32_t i = 0; i < 10; i++) {
    const ShatterShard& s = kShatterShards[i];
    const float cy = y + s.yOff + s.vy * t + fall;
    if (cy > SCREEN_HEIGHT + 8) continue;  // already below the panel
    const float cx = x + w + s.vx * t;
    const float spin = (s.spin * t + i * 53) * 0.017453292519943295f;
    int32_t px[3], py[3];
    for (int32_t k = 0; k < 3; k++) {
      const float ang = spin + k * 2.0943951f;  // 120°
      const float rad = s.radius * (k == 0 ? 1.0f : (k == 1 ? 0.62f : 0.81f));
      px[k] = (int32_t)(cx + cosf(ang) * rad);
      py[k] = (int32_t)(cy + sinf(ang) * rad);
    }
    gfx2d::gfxRecTriangle(rec, gfx2d::GFX2D_LAYER_OVER, px[0], py[0],
                          px[1], py[1], px[2], py[2], TFT_WHITE);
  }
}

static void drawProgressBarCommon(GfxContext* display, uint16_t percent, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  uint16_t fillWidth = (w * percent) / 100;
  uint16_t color;
  if (greenOffset == 0) {
    // greenOffset 0 marks the time bars: red until the target is reached,
    // green from then on (no intermediate bands). Crossing 100% shatters the
    // right end into falling glass shards once; any below-100 call re-arms
    // for the next task.
    color = percent >= 100 ? TFT_GREEN : TFT_RED;
    if (percent < 100) {
      gTimeBarShatterArmed = true;
      gTimeBarShatterStartMs = 0;
    } else if (gTimeBarShatterArmed) {
      gTimeBarShatterArmed = false;
      gTimeBarShatterStartMs = millis();
    }
  } else {
    uint16_t percentOffset = abs(100-percent);
    if (percentOffset < greenOffset) {
      color = TFT_GREEN;
    } else if (percentOffset < 25) {
      color = TFT_YELLOW;
    } else if (percentOffset < 45) {
      color = TFT_ORANGE;
    } else {
      color = TFT_RED;
    }
  }
  // The bar records OVER (it paints over the game/3D frame). The claim is
  // skipped — the coverage mask is inert in strip mode. fillWidth < 2 records
  // a negative-width fill; the gfx2d kernel drops it.
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecDrawRect(rec, gfx2d::GFX2D_LAYER_OVER, x, y, w, h, TFT_WHITE);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, x + 1, y + 1,
                        (int32_t)fillWidth - 2, h - 2, color);
  if (greenOffset == 0 && gTimeBarShatterStartMs != 0) {
    drawTimeBarShatter(rec, x, y, w, millis());
  }
}

void drawProgressBar(GfxContext* display, uint16_t percent, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  drawProgressBarCommon(display, percent, greenOffset, x, y, w, h);
  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  display->setCursor(x, y - 11);
  char spercent[10];
  sprintf(spercent, "%d%%", percent);
  printShaded(display, spercent);
}

void drawProgressBar(GfxContext* display, uint16_t val, uint16_t maxVal, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  uint16_t percent = (val * 100) / _max(1, maxVal);
  greenOffset = (greenOffset * 100) /_max(1, maxVal);
  drawProgressBarCommon(display, percent, greenOffset, x, y, w, h);
  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  display->setCursor(x, y - 11);
  printShaded(display, String(val) + "/" + String(maxVal));
}

void printShaded(GfxContext* display, String text) {
  printShaded(display, text, 1, 0xFFFF, 0x0000);
}

void printShaded(GfxContext* display, String text, uint8_t shadeStrength) {
  printShaded(display, text, shadeStrength, 0xFFFF, 0x0000);
}

void printShaded(GfxContext* display, String text, uint8_t shadeStrength, uint16_t textColor) {
  printShaded(display, text, shadeStrength, textColor, 0x0000);
}

void printShaded(GfxContext* display, String text, uint8_t shadeStrength, uint16_t textColor, uint16_t shadeColor) {
  int16_t x = display->getCursorX();
  int16_t y = display->getCursorY();
  // print() draws at the raw cursor ignoring datum; L_BASELINE nets
  // gfxDrawStringShaded's free-font baseline shift to zero — the same
  // placement (proven by the [shaded] parity test). Size comes from the
  // live textsize, which callers set explicitly.
  gfx2d::gfxRecTextShaded(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_OVER,
                          text.c_str(), x, y, (int8_t)shadeStrength, textColor,
                          shadeColor, display->textsize, L_BASELINE);
}

void recordTextLines(const String& message, int32_t x, int32_t y, uint32_t color,
                     uint8_t size, uint8_t layer) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  // Each '\n' advances by textsize * gfxFont->yAdvance and resets the
  // cursor x to 0 — later lines start at x=0, not at x.
  const int32_t advance = (int32_t)size * (gfxContext.font ? gfxContext.font->yAdvance : 8);
  const int32_t len = message.length();
  int32_t lineStart = 0;
  int32_t line = 0;
  while (lineStart <= len) {
    const int32_t nl = message.indexOf('\n', lineStart);
    const int32_t lineEnd = (nl < 0) ? len : nl;
    if (lineEnd > lineStart) {
      gfx2d::gfxRecText(rec, layer, message.substring(lineStart, lineEnd).c_str(),
                        line == 0 ? x : 0, y + line * advance, color, size, L_BASELINE);
    }
    if (nl < 0) break;
    lineStart = nl + 1;
    line++;
  }
}

// Slots are keyed by content id, not by page position, so paging between pages
// does not invalidate the cached sprite.
#define MENU_SPRITE_COUNT_LIMIT 29
#define MENU_GAME_SPRITE_BASE 0
#define MENU_GAME_SPRITE_COUNT 16
#define MENU_PROFILE_SPRITE_BASE 16
#define MENU_PROFILE_SPRITE_COUNT 8
#define MENU_ICON_SPRITE_BASE 24
// gfx2d mirror of the menu sprite pool: slotId-keyed gfx2d slots, lazy load on
// path change. Recorded frames blit from these.
static int32_t menuGfxSlot[MENU_SPRITE_COUNT_LIMIT] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static String menuGfxPaths[MENU_SPRITE_COUNT_LIMIT];

static void refreshAndDrawMenuSprite(GfxContext* display, uint32_t slotId, String path, int32_t x, int32_t y) {
  // The sprite loads with mask 0xf81f (key pixels baked) and blits with the
  // same key — the load mask and blit key must match.
  if (slotId >= MENU_SPRITE_COUNT_LIMIT) return;
  if (!menuGfxPaths[slotId].equals(path)) {
    if (menuGfxSlot[slotId] < 0) {
      menuGfxSlot[slotId] = gfx2d::gfxSpriteFindFree();
    }
    bool loaded = false;
    if (menuGfxSlot[slotId] >= 0) {
      loaded = gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(menuGfxSlot[slotId]), path.c_str(), 0, 0xf81f);
    }
    // Cache the path only on success — a failed load must retry next frame.
    if (loaded) menuGfxPaths[slotId] = path;
    else if (menuGfxSlot[slotId] >= 0) {
      // A failed reload must not keep showing the previous path's pixels at
      // this cell. Release the slot and let the next frame retry; clearing
      // the cache avoids a stale short-circuit.
      gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(menuGfxSlot[slotId]));
      menuGfxSlot[slotId] = -1;
      menuGfxPaths[slotId] = "";
    }
  }
  if (menuGfxSlot[slotId] < 0) return;
  const gfx2d::Sprite& sp = gfx2d::gfxSpriteAt(menuGfxSlot[slotId]);
  gfx2d::gfxRecBlit(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, menuGfxSlot[slotId],
                    x - sp.w / 2, y - sp.h / 2, 0xf81f, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
}

static void drawStringWordWrapped(GfxContext* display, String string, uint32_t charsPerLine, int32_t x, int32_t y) {
  // drawString honors the live datum/size (the page renderer sets BC/size 1
  // around the call in both paths); the ops snapshot them. The word stack
  // keeps the 9px-per-line geometry.
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  const uint16_t color = display->textcolor;
  const uint8_t size = display->textsize;
  const uint8_t datum = display->textdatum;
  if (string.length()<=charsPerLine) {
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, string.c_str(), x, y, color, size, datum);
  } else {
    int32_t wordCount = 0;
    int32_t spacePos = 0;
    while (spacePos >= 0) {
      spacePos = string.indexOf(" ", spacePos+1);
      wordCount++;
    }
    spacePos = -1;
    for (int32_t i=1;i<=wordCount;i++) {
      int32_t nextSpacePos = string.indexOf(" ", spacePos+1);
      if (nextSpacePos==-1) {
        nextSpacePos = string.length();
      }
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER,
                        string.substring(spacePos+1, nextSpacePos).c_str(),
                        x, y + (i - wordCount)*9, color, size, datum);
      spacePos = nextSpacePos;
    }
  }
}

static char** selectionImagePaths;
static char** selectionNames;
static uint32_t selectionNumberOfSlots = 0;
static uint32_t selectionMode = SELECTION_MODE_NO_SELECTION;

void drawProfileSelectionPage(GfxContext* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint8_t systemUpdateAvailableStatus, int32_t joystickSelection, String* errorMessage) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  int32_t columns = _min(4, nr);
  int32_t rows = nr>4 ? 2 : 1;
  int32_t cWidth = (290 - 10*columns) / columns;
  int32_t cHeight = rows==1 ? 200 : 95;
  for (int32_t c = 0; c<columns; c++) {
    for (int32_t r = 0; r<rows; r++) {
      int32_t pageSlot = c + r*columns;
      int32_t profileId = startNr + pageSlot;
      if (pageSlot < nr) {
        const int32_t cellX = 20 + c*(cWidth + 10);
        const int32_t cellY = 30+r*(cHeight+10);
        if (joystickSelection == profileId) {
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, cellX, cellY, cWidth, cHeight, TFT_YELLOW);
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
        } else {
          gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, cellX, cellY, cWidth, cHeight, TFT_BLUE);
        }
        refreshAndDrawMenuSprite(display, MENU_PROFILE_SPRITE_BASE + (profileId % MENU_PROFILE_SPRITE_COUNT), selectionImagePaths[profileId], cellX + cWidth/2, cellY + cHeight/2);
        uint8_t textDatumBackup = display->getTextDatum();
        display->setTextDatum(BC_DATUM);
        display->setTextSize(1);
        drawStringWordWrapped(display, selectionNames[profileId], 13, cellX + cWidth/2, cellY + cHeight - 3);
        display->setTextDatum(textDatumBackup);
      }
    }
  }
  refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE, "/gfx/progressionmenu.bmp", SCREEN_WIDTH - 16, 16);
  refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 1, "/gfx/executionlist.bmp", SCREEN_WIDTH - 64, 16);
  if (systemUpdateAvailableStatus == FIRMWARE_UPDATE_AVAILABLE) {
    display->setTextDatum(BR_DATUM);
    display->setTextSize(1);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "System-Update verfügbar",
                      SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, display->textcolor, 1, display->textdatum);
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 2, "/gfx/systemupdate.bmp", SCREEN_WIDTH - 16, SCREEN_HEIGHT - 16);
  } else if (systemUpdateAvailableStatus == FIRMWARE_UPDATE_CHECK_RUNNING) {
    display->setTextDatum(BR_DATUM);
    display->setTextSize(1);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Suche System-Update...",
                      SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, display->textcolor, 1, display->textdatum);
  }
  if (drawLeftArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 3, "/gfx/arrow_left.bmp", 16, SCREEN_HEIGHT/2 + 16);
  }
  if (drawRightArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 4, "/gfx/arrow_right.bmp", SCREEN_WIDTH - 16, SCREEN_HEIGHT/2 + 16);
  }
}

void drawGameSelectionPage(GfxContext* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint32_t requiredTaskTypes, uint32_t joystickSelection, String* errorMessage) {
  int32_t columns = _min(4, nr);
  int32_t rows = nr>4 ? 2 : 1;
  int32_t cWidth = (290 - 10*columns) / columns;
  int32_t cHeight = rows==1 ? 200 : 95; 
  display->setTextDatum(BC_DATUM);
  display->setTextSize(1);
  String ignoreErrors;
  for (int32_t c = 0; c<columns; c++) {
    for (int32_t r = 0; r<rows; r++) {
      if (c + r*columns < nr) {
        uint32_t gameId = startNr + c + r*columns;
        const int32_t cellX = 20 + c*(cWidth + 10);
        const int32_t cellY = 30+r*(cHeight+10);
        if (joystickSelection == gameId) {
          gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                cellX, cellY, cWidth, cHeight, TFT_YELLOW);
          gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
        } else {
          gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                cellX, cellY, cWidth, cHeight, TFT_BLUE);
        }
        refreshAndDrawMenuSprite(display, MENU_GAME_SPRITE_BASE + (gameId % MENU_GAME_SPRITE_COUNT), selectionImagePaths[gameId], cellX + cWidth/2, cellY + cHeight/2);
        drawStringWordWrapped(display, selectionNames[gameId], 13, cellX + cWidth/2, cellY + cHeight - 3);
      }
    }
  }
  display->setTextDatum(TL_DATUM);
  if (drawLeftArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 3, "/gfx/arrow_left.bmp", 16, SCREEN_HEIGHT/2+16);
  }
  if (drawRightArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 4, "/gfx/arrow_right.bmp", SCREEN_WIDTH - 16, SCREEN_HEIGHT/2+16);
  }
}

static int16_t checkSelectionPageSelection(uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, bool progressMenuIcon, bool executionListIcon, bool systemupdateAvailable) {
  int32_t columns = _min(4, nr);
  int32_t rows = nr>4 ? 2 : 1;
  int32_t cWidth = (290 - 10*columns) / columns;
  int32_t cHeight = rows==1 ? 200 : 95; 
  if (progressMenuIcon && isTouchInZone(SCREEN_WIDTH - 32, 0, 32, 32)) {
    return PROGRESS_MENU_SELECTION_ID;
  }
  if (progressMenuIcon && isTouchInZone(SCREEN_WIDTH - 80, 0, 32, 32)) {
    return EXECUTION_LIST_SELECTION_ID;
  }
  if (systemupdateAvailable==FIRMWARE_UPDATE_AVAILABLE && isTouchInZone(SCREEN_WIDTH - 32, SCREEN_HEIGHT - 32, 32, 32)) {
    Serial.println("System update selected");
    return SYSTEM_UPDATE_SELECTION_ID;
  }
  if (drawLeftArrow && isTouchInZone(0, SCREEN_HEIGHT/2, 32, 32)) {
    return PREV_PAGE_SELECTION_ID;
  }
  if (drawRightArrow && isTouchInZone(SCREEN_WIDTH - 32, SCREEN_HEIGHT/2, 32, 32)) {
    return NEXT_PAGE_SELECTION_ID;
  }
  for (uint32_t c = 0; c<columns; c++) {
    for (uint32_t r = 0; r<rows; r++) {
      if (c + r*columns < nr && isTouchInZone(20 + c*(cWidth + 10), 30 + r*(cHeight+10), cWidth, cHeight)) {
        return startNr + c + r*columns;
      }
    }
  }
  return -1;
}

boolean updateJoystickSelection(int32_t* selection, uint32_t maxSelection) {
  static boolean moved = false;
  float x;
  float y;
  getJoystickXY(&x, &y);
  if (!moved && abs(x)>0.2) {
    if (x>0) {
      *selection+=1;
      if (*selection > maxSelection) {
        *selection = 0;
      }
    } else {
      *selection-=1;
      if (*selection < 0) {
        *selection = maxSelection;
      }
    }
    moved = true;
  }
  if (maxSelection>3 && !moved && abs(y)>0.2) {
    if (y>0) {
      if (*selection <= maxSelection-4) {
        *selection+=4;
      }
    } else {
      if (*selection >= 4) {
        *selection-=4;
      }
    }
    moved = true;
  }
  if (moved) {
    if (abs(x)<=0.2 && abs(y)<=0.2) {
      moved = false;
    }
  }
  return (*selection>=0 && getJoystickButton());
}

void freeSelectionMetadata() {
  if (selectionImagePaths != nullptr) {
    for (int32_t i = 0; i < selectionNumberOfSlots; i++) free(selectionImagePaths[i]);
    free(selectionImagePaths);
    selectionImagePaths = nullptr;
  }
  if (selectionNames != nullptr) {
    for (int32_t i = 0; i < selectionNumberOfSlots; i++) free(selectionNames[i]);
    free(selectionNames);
    selectionNames = nullptr;
  }
}

// Once the selection is final the menu is never drawn again before the reboot,
// so the selection metadata can be handed back to the heap. The gfx2d icon
// slots stay cached: they are reused by the progression menu screens.
void freeGameSelectionResources() {
  freeSelectionMetadata();
}

// Selection metadata (names + logo paths) for the page renderers. Extracted
// from displayGameSelection so the page-parity test can populate it without
// driving the interactive loop.
void initSelectionMetadata(uint16_t nr, uint32_t requiredTaskTypes, String* errorMessage) {
  if (selectionMode != SELECTION_MODE_GAME || selectionNames == nullptr || selectionNumberOfSlots != nr) {
    selectionMode = SELECTION_MODE_GAME;
    freeSelectionMetadata();
    selectionImagePaths = (char**)calloc(nr, sizeof(char*));
    selectionNames = (char**)calloc(nr, sizeof(char*));
    selectionNumberOfSlots = nr;
    for (int32_t gameId = 0; gameId < nr; gameId++) {
      String gamePath = getGamePath(gameId, requiredTaskTypes, errorMessage);
      const GameCacheEntry* cachedGame = getCachedGame(gamePath, errorMessage);
      String gameName = cachedGame != nullptr ? cachedGame->config.name : "";
      String gameLogoPath = gamePath + "logo.bmp";
      selectionImagePaths[gameId] = (char*)malloc((gameLogoPath.length()+1) * sizeof(char));
      strcpy(selectionImagePaths[gameId], gameLogoPath.c_str());
      selectionNames[gameId] = (char*)malloc((gameName.length()+1) * sizeof(char));
      strcpy(selectionNames[gameId], gameName.c_str());
    }
  }
}

int16_t displayGameSelection(GfxContext* display, uint16_t nr, uint32_t requiredTaskTypes, String* errorMessage) {
  uint16_t startNr = 0;
  uint32_t ms = millis();
  uint32_t lastMs = millis();
  boolean joystickClickUnlocked = false;
  int32_t joystickSelection = isJoystickPresent() ? 0 : -1;
  uint32_t numberOfClicksOnBattery = 0;
  boolean touched = false;

  initSelectionMetadata(nr, requiredTaskTypes, errorMessage);

  // The menu owns its whole frame (BG + page + chrome + present) — record it
  // while the recorder attaches.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);

  while (true) {
    lastMs = ms;
    ms = millis();
    handleSerial();
    int32_t autoSelection = checkAutoSelection(AUTO_STAGE_GAME, selectionNames, nr);
    if (autoSelection != -1) return autoSelection;
    int32_t previousJoystickSelection = joystickSelection;
    boolean joystickSelected = updateJoystickSelection(&joystickSelection, nr-1);
    if (joystickSelection != previousJoystickSelection && joystickSelection >= 0
        && (joystickSelection < (int32_t)startNr || joystickSelection >= (int32_t)startNr + 8)) {
      startNr = joystickSelection & 0xFFF8;
    }
    if (!joystickSelected) {
      joystickClickUnlocked = true;
    }
    if (joystickClickUnlocked && joystickSelected) {
      panelFillScreen(TFT_BLACK);
      return joystickSelection;
    }
    int16_t selection = checkSelectionPageSelection(startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, false, false, false);
    if (selection != -1 && selection<nr) {
      return selection;
    }
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    drawGameSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, requiredTaskTypes, joystickSelection, errorMessage);
    doSystemTasks();
    presentRecordedFrame3D();
    if (millis()>GAME_SELECTION_POWEROFF_TIMEOUT) {
      power_off();
    }
    if (!touched && isTouchInZone(0,0,32,20)) {
      Serial.printf("Clicked on battery %i times\n", numberOfClicksOnBattery);
      numberOfClicksOnBattery++;
      touched = true;
      if (numberOfClicksOnBattery >= 5) {
        Serial.println("Starting hidden game.");
        return HIDDEN_GAME_ID;
      }
    } else if (touched && !isTouchInZone(0,0,320,240)) {
      touched = false;
    }
    if (selection == PREV_PAGE_SELECTION_ID) {
      startNr = _max(0, (int32_t)startNr-8);
    } else if (selection == NEXT_PAGE_SELECTION_ID) {
      startNr = _min((int32_t)((nr-1) & 0xFFF8), (int32_t)startNr+8); //round to nearest full page
    }
  }
}

struct DescSegment {
  String text;
  uint16_t color;
  bool spaceAfter;
};

struct DescLine {
  std::vector<DescSegment> segments;
  bool bullet;
  int32_t indent;
  uint8_t fontsize;
};

#define DESCRIPTION_MARGIN_LEFT 8
#define DESCRIPTION_TEXT_TOP 32
#define DESCRIPTION_TEXT_BOTTOM 186
#define DESCRIPTION_SCROLLBAR_X 314
#define DESCRIPTION_BLOCK_INDENT 16
#define DESCRIPTION_MAX_LINE_WIDTH 302
#define DESCRIPTION_BUTTON_Y 194
#define DESCRIPTION_BUTTON_HEIGHT 40
#define DESCRIPTION_BUTTON_TEXT_SIZE 2
// CC_DATUM centers GFXFF on the font baseline, and MYFONT5x7 has no ascender height
// (glyph_ab = 0), so vertical centering needs the half glyph height as an offset.
#define DESCRIPTION_BUTTON_GLYPH_HALF_HEIGHT 7
#define DESCRIPTION_CANCEL_X 10
#define DESCRIPTION_CANCEL_WIDTH 145
#define DESCRIPTION_PLAY_X 165
#define DESCRIPTION_PLAY_WIDTH 145

// A char that is last in a string is measured as its glyph width instead of its
// xAdvance, which makes a trailing space measure 0. Measuring with a sentinel
// char keeps wrap widths equal to the advances used while drawing.
static int32_t descriptionWidth(GfxContext* display, String text) {
  return display->textWidth((text + "x").c_str()) - display->textWidth("x");
}

static void addDescriptionSegment(std::vector<DescLine>* lines, DescLine* currentLine,
                                  String text, uint16_t color, int32_t* usedWidth,
                                  GfxContext* display) {
  if (text.isEmpty()) return;
  int32_t width = descriptionWidth(display, text);
  int32_t availableWidth = DESCRIPTION_MAX_LINE_WIDTH - currentLine->indent;
  if (!currentLine->segments.empty() && *usedWidth + width > availableWidth) {
    lines->push_back(*currentLine);
    currentLine->segments.clear();
    currentLine->bullet = false;
    *usedWidth = 0;
  }
  DescSegment segment;
  segment.text = text;
  segment.color = color;
  segment.spaceAfter = false;
  currentLine->segments.push_back(segment);
  *usedWidth += width;
}

static void buildDescriptionLines(GfxContext* display, char* buffer, std::vector<DescLine>* lines) {
  char* p = buffer;
  while (p != nullptr && *p != '\0') {
    char* lineEnd = strchr(p, '\n');
    if (lineEnd) *lineEnd = '\0';

    uint8_t fontsize = 1;
    bool bullet = false;
    if (*p == '#') {
      fontsize = 2;
      p++;
    }
    if (*p == '-') {
      bullet = true;
      p++;
    }
    int32_t indent = (bullet || (p[0] == ' ' && p[1] == ' ')) ? DESCRIPTION_BLOCK_INDENT : 0;
    while (*p == ' ' || *p == '\t') p++;

    display->setFreeFont(MYFONT5x7);
    display->setTextSize(fontsize);
    DescLine currentLine;
    currentLine.bullet = bullet;
    currentLine.indent = indent;
    currentLine.fontsize = fontsize;
    int32_t usedWidth = 0;
    bool inStar = false;

    while (*p != '\0') {
      int32_t length = 0;
      while (p[length] != '\0' && p[length] != ' ' && p[length] != '*') length++;
      if (length > 0) {
        addDescriptionSegment(lines, &currentLine, String(p).substring(0, length),
                              inStar ? TFT_YELLOW : TFT_WHITE, &usedWidth, display);
        p += length;
      }
      if (*p == ' ') {
        if (!currentLine.segments.empty()) currentLine.segments.back().spaceAfter = true;
        usedWidth += descriptionWidth(display, " ");
        p++;
      } else if (*p == '*') {
        inStar = !inStar;
        p++;
      }
    }
    lines->push_back(currentLine);
    if (lineEnd == nullptr) break;
    p = lineEnd + 1;
  }
}

static void drawDescriptionButton(GfxContext* display, String text, int32_t x, int32_t y, int32_t w, int32_t h, bool focused) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, x, y, w, h, focused ? TFT_YELLOW : COLOR_BUTTON_PRIMARY_FRAME);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, x + 2, y + 2, w - 4, h - 4, COLOR_BUTTON_PRIMARY);
  uint8_t datumBak = display->getTextDatum();
  display->setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
  display->setFreeFont(MYFONT5x7);
  display->setTextSize(DESCRIPTION_BUTTON_TEXT_SIZE);
  display->setTextDatum(CC_DATUM);
  // With CC_DATUM, GFXFF glyphs hang below the datum, so lift it by half the glyph height.
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, text.c_str(), x + w/2,
                    y + h/2 - DESCRIPTION_BUTTON_GLYPH_HALF_HEIGHT, display->textcolor,
                    display->textsize, display->textdatum);
  display->setTextDatum(datumBak);
}

// Description scene: the parsed lines + per-frame layout constants. Built once
// (buildDescriptionScene) and drawn per frame (drawDescriptionFrame) — split
// out so the page-parity test can drive a single frame without the loop.
struct DescScene {
  std::vector<DescLine> lines;
  std::vector<int32_t> lineHeights;
  int32_t totalHeight = 0;
  int32_t visibleHeight = 0;
  bool scrollable = false;
  int32_t maxFirstLine = 0;
};

static void buildDescriptionScene(GfxContext* display, const String& gamePath, DescScene* scene) {
  String localError;
  GameConfig gameConfig;
  readGameConfig(gamePath, &gameConfig, &localError);

  char* buffer = readFileToNewPSBuffer((gamePath + "description.txt").c_str());
  if (buffer != nullptr) {
    buildDescriptionLines(display, buffer, &scene->lines);
    free(buffer);
  }
  if (scene->lines.empty()) {
    DescLine line;
    line.bullet = false;
    line.indent = 0;
    line.fontsize = 2;
    DescSegment segment;
    segment.text = gameConfig.name.isEmpty() ? gamePath : gameConfig.name;
    segment.color = TFT_WHITE;
    segment.spaceAfter = false;
    line.segments.push_back(segment);
    scene->lines.push_back(line);
  }

  display->setFreeFont(MYFONT5x7);
  scene->totalHeight = 0;
  for (uint32_t i = 0; i < scene->lines.size(); i++) {
    display->setTextSize(scene->lines[i].fontsize);
    scene->lineHeights.push_back(display->fontHeight());
    scene->totalHeight += scene->lineHeights[i];
  }
  scene->visibleHeight = DESCRIPTION_TEXT_BOTTOM - DESCRIPTION_TEXT_TOP;
  scene->scrollable = scene->totalHeight > scene->visibleHeight;
  scene->maxFirstLine = scene->scrollable ? (int32_t)scene->lines.size() - 1 : 0;
}

// One description frame: BG + text lines (colored segments, bullets) +
// scrollbar + the two buttons. doSystemTasks/present stay with the caller.
static void drawDescriptionFrame(GfxContext* display, const DescScene& scene,
                                 int32_t firstLine, int32_t focusedButton) {
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  display->setTextDatum(TL_DATUM);

  int32_t y = DESCRIPTION_TEXT_TOP;
  for (int32_t i = firstLine; i < (int32_t)scene.lines.size() && y < DESCRIPTION_TEXT_BOTTOM; i++) {
    display->setTextSize(scene.lines[i].fontsize);
    int32_t x = DESCRIPTION_MARGIN_LEFT;
    if (scene.lines[i].bullet) {
      gfx2d::gfxRecFCircle(rec, gfx2d::GFX2D_LAYER_UNDER, x + 2, y + scene.lineHeights[i]/2, 2, TFT_WHITE);
    }
    x += scene.lines[i].indent;
    for (const DescSegment& segment : scene.lines[i].segments) {
      display->setTextColor(segment.color);
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, segment.text.c_str(), x, y,
                        display->textcolor, display->textsize, display->textdatum);
      x += descriptionWidth(display, segment.text);
      if (segment.spaceAfter) x += descriptionWidth(display, " ");
    }
    y += scene.lineHeights[i];
  }

  if (scene.scrollable) {
    int32_t scrolledHeight = 0;
    for (int32_t i = 0; i < firstLine; i++) scrolledHeight += scene.lineHeights[i];
    int32_t thumbHeight = _max(8, scene.visibleHeight*scene.visibleHeight/scene.totalHeight);
    int32_t thumbY = DESCRIPTION_TEXT_TOP + (scene.visibleHeight - thumbHeight)*scrolledHeight/scene.totalHeight;
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, DESCRIPTION_SCROLLBAR_X, thumbY, 5, thumbHeight, TFT_WHITE);
  }

  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  drawDescriptionButton(display, "Zurück", DESCRIPTION_CANCEL_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_CANCEL_WIDTH, DESCRIPTION_BUTTON_HEIGHT, focusedButton == 0);
  drawDescriptionButton(display, "Spielen", DESCRIPTION_PLAY_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_PLAY_WIDTH, DESCRIPTION_BUTTON_HEIGHT, focusedButton == 1);
}

// Returns true when the game should be started, false when the user cancelled.
bool displayGameDescription(GfxContext* display, String gamePath) {
  DescScene scene;
  buildDescriptionScene(display, gamePath, &scene);

  int32_t firstLine = 0;
  int32_t dragRemainder = 0;
  int32_t lastTouchY = -1;
  bool touchPressed = false;
  // The touch that selected the game may still be down on a button: only
  // start reacting to touches after one whole frame without any touch.
  bool touchArmed = false;
  int32_t focusedButton = isJoystickPresent() ? 1 : -1;
  boolean joystickClickUnlocked = false;
  boolean joystickMoved = false;
  uint32_t lastScrollMs = millis();

  uint8_t textDatumBak = display->getTextDatum();

  // The screen owns its whole frame (BG + description + chrome + present) —
  // record it while the recorder attaches.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);

  while (true) {
    handleSerial();

    if (!isTouchInZone(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT)) {
      touchArmed = true;
    }

    if (isJoystickPresent()) {
      float x;
      float y;
      getJoystickXY(&x, &y);
      if (!joystickMoved && fabs(x) > 0.2) {
        focusedButton = x > 0 ? 1 : 0;
        joystickMoved = true;
      }
      if (scene.scrollable && fabs(y) > 0.2 && millis()-lastScrollMs > 250) {
        firstLine += y > 0 ? 1 : -1;
        firstLine = _min(_max(firstLine, 0), scene.maxFirstLine);
        lastScrollMs = millis();
      }
      if (joystickMoved && fabs(x) <= 0.2 && fabs(y) <= 0.2) {
        joystickMoved = false;
      }
      if (!getJoystickButton()) {
        joystickClickUnlocked = true;
      } else if (joystickClickUnlocked) {
        joystickClickUnlocked = false;
        display->setTextDatum(textDatumBak);
        return focusedButton == 1;
      }
    }

    if (touchArmed && touch.pressed()) {
      int32_t tx = touch.X();
      int32_t ty = touch.Y();
      if (isTouchInZone(DESCRIPTION_CANCEL_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_CANCEL_WIDTH, DESCRIPTION_BUTTON_HEIGHT)) {
        display->setTextDatum(textDatumBak);
        return false;
      }
      if (isTouchInZone(DESCRIPTION_PLAY_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_PLAY_WIDTH, DESCRIPTION_BUTTON_HEIGHT)) {
        display->setTextDatum(textDatumBak);
        return true;
      }
      if (scene.scrollable && ty >= DESCRIPTION_TEXT_TOP && ty < DESCRIPTION_TEXT_BOTTOM) {
        if (touchPressed && lastTouchY >= 0) {
          dragRemainder += lastTouchY - ty;
          while (dragRemainder >= scene.lineHeights[firstLine] && firstLine < scene.maxFirstLine) {
            dragRemainder -= scene.lineHeights[firstLine];
            firstLine++;
          }
          while (firstLine > 0 && dragRemainder <= -scene.lineHeights[firstLine-1]) {
            firstLine--;
            dragRemainder += scene.lineHeights[firstLine];
          }
        }
        touchPressed = true;
        lastTouchY = ty;
      }
    } else {
      touchPressed = false;
      lastTouchY = -1;
      dragRemainder = 0;
    }

    drawDescriptionFrame(display, scene, firstLine, focusedButton);
    doSystemTasks();
    presentRecordedFrame3D();
    if (millis() > GAME_SELECTION_POWEROFF_TIMEOUT) {
      power_off();
    }
  }
}

// Test seam: build the description scene for gamePath and draw ONE frame (no
// interactive loop), so the page-parity test can compare recorded vs golden
// frames without driving joystick/touch. Same seam shape as the menu pages.
void drawGameDescriptionFrameForTest(GfxContext* display, const String& gamePath,
                                     int32_t firstLine, int32_t focusedButton) {
  DescScene scene;
  buildDescriptionScene(display, gamePath, &scene);
  drawDescriptionFrame(display, scene, firstLine, focusedButton);
}

// Profile selection metadata (names + image paths), split out of
// displayProfileSelection so the page-parity test can seed it without driving
// the interactive loop (same seam shape as initSelectionMetadata).
void initProfileSelectionMetadata(uint16_t nr, String* errorMessage) {
  if (selectionMode != SELECTION_MODE_PROFILE || selectionNames == nullptr || selectionNumberOfSlots != nr) {
    selectionMode = SELECTION_MODE_PROFILE;
    freeSelectionMetadata();
    selectionImagePaths = (char**)calloc(nr, sizeof(char*));
    selectionNames = (char**)calloc(nr, sizeof(char*));
    selectionNumberOfSlots = nr;
    for (int32_t profileId = 0; profileId < nr; profileId++) {
      ProfileData profileData;
      readProfileData(profileId, &profileData, errorMessage);
      if (!errorMessage->isEmpty()) {
        return;
      }
      selectionImagePaths[profileId] = (char*)malloc((profileData.imagePath.length()+1) * sizeof(char));
      strcpy(selectionImagePaths[profileId], profileData.imagePath.c_str());
      selectionNames[profileId] = (char*)malloc((profileData.name.length()+1) * sizeof(char));
      strcpy(selectionNames[profileId], profileData.name.c_str());
    }
  }
}

int16_t displayProfileSelection(GfxContext* display, uint16_t nr, String* errorMessage) {
  uint16_t startNr = 0;
  uint32_t ms = millis();
  uint32_t lastMs = millis();
  int32_t joystickSelection = isJoystickPresent() ? 0 : -1;

  uint8_t systemupdateAvailableStatus = getSystemUpdateAvailableStatus();

  initProfileSelectionMetadata(nr, errorMessage);
  if (!errorMessage->isEmpty()) {
    return 0;
  }

  // The menu owns its whole frame (BG + page + chrome + present) — record it
  // while the recorder attaches.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);

  while (true) {
    lastMs = ms;
    ms = millis();
    handleSerial();
    int32_t autoSelection = checkAutoSelection(AUTO_STAGE_PROFILE, selectionNames, nr);
    if (autoSelection != -1) return autoSelection;
    if (systemupdateAvailableStatus == FIRMWARE_UPDATE_CHECK_RUNNING) {
      String throbber = "";
      uint32_t throbNr = (millis()/300L)%4;
      switch (throbNr) {
        case 0:
          throbber = "|";break;
        case 1:
          throbber = "/";break;
        case 2:
          throbber = "-";break;
        case 3:
          throbber = "\\";break;
      }
      // The throbber cell is cleared by the fillRect, then the throbber is
      // drawn; both ops land before gfxRecBG's frame clear.
      // The recorded op carries size/datum explicitly.
      gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                            SCREEN_WIDTH - 15, SCREEN_HEIGHT - 19, 15, 19, TFT_BLACK);
      gfx2d::gfxRecText(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                        throbber.c_str(), SCREEN_WIDTH - 2, SCREEN_HEIGHT - 2,
                        display->textcolor, 2, BR_DATUM);

      systemupdateAvailableStatus = getSystemUpdateAvailableStatus();
    }

    int32_t previousJoystickSelection = joystickSelection;
    if (updateJoystickSelection(&joystickSelection, nr-1)) {
      return joystickSelection;
    }
    if (joystickSelection != previousJoystickSelection && joystickSelection >= 0
        && (joystickSelection < (int32_t)startNr || joystickSelection >= (int32_t)startNr + 8)) {
      startNr = joystickSelection & 0xFFF8;
    }
    int16_t selection = checkSelectionPageSelection(startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, true, true, systemupdateAvailableStatus);
    if (selection != -1 && (selection<nr || selection == PROGRESS_MENU_SELECTION_ID || selection == SYSTEM_UPDATE_SELECTION_ID || selection == EXECUTION_LIST_SELECTION_ID)) {
      return selection;
    }
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    drawProfileSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, systemupdateAvailableStatus, joystickSelection, errorMessage);
    doSystemTasks();
    presentRecordedFrame3D();
    if (millis()>GAME_SELECTION_POWEROFF_TIMEOUT) {
      power_off();
    }
    if (selection == PREV_PAGE_SELECTION_ID) {
      startNr = _max(0, (int32_t)startNr-8);
    } else if (selection == NEXT_PAGE_SELECTION_ID) {
      startNr = _min((int32_t)((nr-1) & 0xFFF8), (int32_t)startNr+8); //round to nearest full page
    }
  }
}

static String leftPad(String s, uint16_t len, String c) {
  uint32_t charsToAdd = len - s.length();
  for (uint32_t i=0; i<charsToAdd; i++) {
    s = c + s;
  }
  return s;
}

namespace {

// The page-string cache and battery counters are content state shared across
// frames — a per-frame reset would diverge whenever a page change re-fetches at
// a different wall-clock minute.
struct SystemStatsState {
  bool initialized = false;
  int32_t lowBatteryCount = -1;
  uint32_t lowBatteryWarningCount = 0;
  uint32_t lastMs = 0;
  String shownTimeString = "";
  String shownIpString = "";
  uint32_t shownPage = 0;
};
SystemStatsState g_statsState;

}  // namespace

// Draws battery icon, battery voltage, FPS: every draw is a gfxRec op on the
// OVER layer (chrome paints over the game/3D frame); the recorded OVER ops
// re-present over the 3D bands, so no coverage-mask claim is needed. Icon
// sprites load raw (options 0 / mask TFT_BLACK); the transparency key applies
// at blit time.
void drawSystemStats() {
  static int16_t iconSlots[SYSTEM_STATS_SPRITE_COUNT];
  static bool iconSlotsInit = false;
  if (!iconSlotsInit) {
    for (uint32_t i = 0; i < SYSTEM_STATS_SPRITE_COUNT; i++) iconSlots[i] = -1;
    iconSlotsInit = true;
  }
  static const char* iconPaths[SYSTEM_STATS_SPRITE_COUNT] = {
      "/gfx/battery_low.bmp", "/gfx/battery_half.bmp", "/gfx/battery_full.bmp",
      "/gfx/battery_charging.bmp", "/gfx/wifi.bmp", "/gfx/nowifi.bmp"};
  for (uint32_t i = 0; i < SYSTEM_STATS_SPRITE_COUNT; i++) {
    // Latch only on success: a transient SD error must not kill an icon for
    // the session (unlatched slots retry next frame).
    if (iconSlots[i] < 0) {
      int32_t slot = gfx2d::gfxSpriteFindFree();
      if (slot >= 0 &&
          gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(slot), iconPaths[i], 0, 0x0000)) {
        iconSlots[i] = (int16_t)slot;
      }
    }
  }
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  auto recordIcon = [&](int32_t slot, int32_t x, int32_t y, int32_t maskColor) {
    if (slot < 0) return;
    gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_OVER, slot, x, y, maskColor, 1.0f, 0, 0, -1, -1,
                      TRANSP_MASK);
  };
  auto recordText = [&](const char* str, int32_t x, int32_t y) {
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, str, x, y, gfxContext.textcolor, 1, 0);
  };
  if (!g_statsState.initialized) {
    g_statsState.lastMs = millis();
    g_statsState.initialized = true;
  }
  uint32_t ms = millis();
  uint32_t batteryVoltage = readBatteryVoltageAveraged();
  if (batteryVoltage < 3600) {
    recordIcon(iconSlots[0], 0, 0, 0x0000);
  } else if (batteryVoltage < 3800) {
    recordIcon(iconSlots[1], 0, 0, 0x0000);
  } else if (batteryVoltage < 4250) {
    recordIcon(iconSlots[2], 0, 0, 0x0000);
  } else {
    recordIcon(iconSlots[3], 0, 0, 0x0000);
  }
  if (batteryVoltage<BATTERY_LOW_WARNING_VOLTAGE ) {
    g_statsState.lowBatteryWarningCount++;
  } else {
    g_statsState.lowBatteryWarningCount = 0;
  }
  if (g_statsState.lowBatteryWarningCount>100 && batteryVoltage<BATTERY_LOW_WARNING_VOLTAGE && (ms/1000)&0x01) {
    recordIcon(iconSlots[0], 144, 110, 0x0000);
  }
  if (batteryVoltage<BATTERY_LOW_SHUTDOWN_VOLTAGE) {
    g_statsState.lowBatteryCount++;
  } else {
    g_statsState.lowBatteryCount = 0;
  }
  if (g_statsState.lowBatteryCount>100) {
    power_off();
  }
  if (getWifiStatus() == WIFI_CONNECTION_OK) {
    recordIcon(iconSlots[4], 34, 0, 0xf81f);
  } else if (getWifiStatus() == WIFI_CONNECTION_NOWIFI) {
    recordIcon(iconSlots[5], 34, 0, 0xf81f);
  } else if ((millis() >> 10) & 0x01) { // WIFI_CONNECTION_SEARCHING, blink once per second
    recordIcon(iconSlots[4], 34, 0, 0xf81f);
  }
  // Side-effect: drawSystemStats pins datum/size for the NEXT
  // frame's game draws (the menu pages leave BR/CC datums behind); the
  // recorded frame must reproduce it or datum drifts once recording is
  // the only mode.
  gfxContext.setTextDatum(TL_DATUM);
  gfxContext.setTextSize(1);
  // Pages are battery, time and (with the dev server on) the IP address. Strings are
  // fetched only on a page change: getFormattedTime churns Strings and rewrites the
  // prefs-backed datetime, so fetching per frame would tax the game frame.
  uint32_t page = systemConfig.devServer ? ((millis()>>12)%3) : ((millis()>>12)&0x01);
  if (page != g_statsState.shownPage) {
    g_statsState.shownPage = page;
    if (page == 1) {
      String timeString;
      String dateString;
      String errorMessage;
      getFormattedTime(&dateString, &timeString, &errorMessage);
      g_statsState.shownTimeString = timeString;
    } else if (page == 2) {
      g_statsState.shownIpString = getWifiIpAddress();
    }
  }
  if (page == 2) {
    int32_t secondDot = g_statsState.shownIpString.indexOf(".", g_statsState.shownIpString.indexOf(".")+1);
    if (secondDot < 1) {
      if (!((millis()>>9)&0x01)) { // blink 2x per second while the address is unknown
        recordText("IP", 64, 1);
        recordText("N/A", 64, 11);
      }
    } else {
      recordText(g_statsState.shownIpString.substring(0, secondDot).c_str(), 64, 1);
      recordText(g_statsState.shownIpString.substring(secondDot+1).c_str(), 64, 11);
    }
    g_statsState.lastMs = ms;
    return;
  }
  recordText(String(1000L/_max(1,ms-g_statsState.lastMs)).c_str(), 64, 11); //FPS counter
  if (page == 0) {
    recordText((String(batteryVoltage/1000) + "." + leftPad(String((batteryVoltage/10)%100), 2, "0") + "V").c_str(), 64, 1); // Battery voltage
  } else {
    if (g_statsState.shownTimeString.equals("N/A")) {
      if (!((millis()>>9)&0x01)) { // blink 2x per second
        recordText("00:00", 64, 1); // Clock
      }
    } else {
      recordText(g_statsState.shownTimeString.c_str(), 64, 1); // Clock
    }
  }
  g_statsState.lastMs = ms;
}


// Message/error frames own their whole panel frame (fill + text + chrome +
// present), so they record unconditionally. print() draws at the raw
// cursor ignoring datum; L_BASELINE nets gfxDrawString's free-font baseline
// shift (the [shaded]-proven pattern), and println's '\n' advances textsize *
// Font5x7Fixed.yAdvance (8) — the second line sits one advance below.
// The message starts at x=0 (not the "FEHLER:" x=1), because the '\n'
// resets the cursor x to 0.
void checkFailWithMessage(String message) {
  if (message.isEmpty()) return;
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  panelFillScreen(TFT_BLACK);
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  while (true) {
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "FEHLER:", 1, 32,
                      gfxContext.textcolor, 1, L_BASELINE);
    recordTextLines(message, 0, 40, gfxContext.textcolor, 1, gfx2d::GFX2D_LAYER_OVER);
    doSystemTasks();
    presentRecordedFrame3D();
    handleSerial();
  }
}

void checkSoftFailWithMessage(String message, uint8_t textSize) {
  if (message.isEmpty()) return;
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  panelFillScreen(TFT_BLACK);
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "FEHLER:", 1, 30,
                    gfxContext.textcolor, textSize, L_BASELINE);
  recordTextLines(message, 0, 30 + (int32_t)textSize * 8, gfxContext.textcolor,
                  textSize, gfx2d::GFX2D_LAYER_OVER);
  presentRecordedFrame3D();
  gfx2d::gfxRecorderReset(rec);
  delay(5000);
}

void displayFullscreenMessage(String message, uint8_t textSize) {
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  doSystemTasks();
  recordTextLines(message, 1, 30, gfxContext.textcolor, textSize, gfx2d::GFX2D_LAYER_OVER);
  presentRecordedFrame3D();
  gfx2d::gfxRecorderReset(rec);
}

static bool touchPressed = false;
void displayDigitSelector(int32_t* digit, int32_t min, int32_t max, uint32_t digits, int32_t x, int32_t y) {
  *digit = _max(_min(*digit, max), min);
  String digitString = String(*digit);
  digitString = leftPad(digitString, digits, "0");
  gfxContext.setTextDatum(CC_DATUM);
  gfxContext.setTextSize(2);
  gfxContext.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, x, y, 50, 50, COLOR_BUTTON_PRIMARY_FRAME);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, x+2, y+2, 46, 46, COLOR_BUTTON_PRIMARY);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, digitString.c_str(), x+25, y+17,
                    gfxContext.textcolor, gfxContext.textsize, gfxContext.textdatum);
  if (*digit < max) {
    gfx2d::gfxRecTriangle(rec, gfx2d::GFX2D_LAYER_UNDER, x, y-5, x+25, y-35, x+50, y-5, COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::gfxRecTriangle(rec, gfx2d::GFX2D_LAYER_UNDER, x+4, y-7, x+25, y-32, x+46, y-7, COLOR_BUTTON_PRIMARY);
    if (!touchPressed && isTouchInZone(x, y-35, 50, 25)) {
      (*digit)++;
      touchPressed = true;
    }
  }
  if (*digit > min) {
    gfx2d::gfxRecTriangle(rec, gfx2d::GFX2D_LAYER_UNDER, x, y+55, x+25, y+80, x+50, y+55, COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::gfxRecTriangle(rec, gfx2d::GFX2D_LAYER_UNDER, x+4, y+57, x+25, y+78, x+46, y+57, COLOR_BUTTON_PRIMARY);
    if (!touchPressed && isTouchInZone(x, y+55, 50, 25)) {
      (*digit)--;
      touchPressed = true;
    }
  }
}

static uint32_t getDaysInMonth(int32_t month, int32_t year) {
  if (month == 1 || month == 3 || month == 5 || month == 7 || month == 8 || month == 10 || month == 12) {
    return 31;
  } else if (month == 2) {
    if (year % 400 == 0) {
      return 29;
    } else if (year % 100 == 0) {
      return 28;
    } else if (year % 4 == 0) {
      return 29;
    } else {
      return 28;
    }
  } else {
    return 30;
  }
}

void displayDateTimeSelection() {
  int32_t hour = 0;
  int32_t minute = 0;
  int32_t day = 1;
  int32_t month = 1;
  int32_t year = 2026;
  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 0)) {
    hour = timeinfo.tm_hour;
    minute = timeinfo.tm_min;
    day = timeinfo.tm_mday;
    month = timeinfo.tm_mon + 1;
    year = timeinfo.tm_year + 1900;
  }
  // The selector owns its whole frame (BG + selectors + labels + button +
  // chrome + present) — record it while the recorder attaches.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  while (true) {
    gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    doSystemTasks();
    displayDigitSelector(&hour, 0, 23, 2, 10, 105);
    displayDigitSelector(&minute, 0, 59, 2, 65, 105);

    displayDigitSelector(&day, 1, getDaysInMonth(month, year), 2, 140, 105);
    displayDigitSelector(&month, 1, 12, 2, 195, 105);
    displayDigitSelector(&year, 2026, 2100, 4, 250, 105);

    gfxContext.setTextDatum(CC_DATUM);
    gfxContext.setTextSize(2);
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Uhrzeit", 60, 40,
                      gfxContext.textcolor, gfxContext.textsize, gfxContext.textdatum);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Datum", 220, 40,
                      gfxContext.textcolor, gfxContext.textsize, gfxContext.textdatum);
    gfxContext.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 120, 200, 80, 40, COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 125, 205, 70, 30, COLOR_BUTTON_PRIMARY);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "OK", 160, 212,
                      gfxContext.textcolor, gfxContext.textsize, gfxContext.textdatum);
    
    if (isTouchInZone(120, 200, 80, 40)) {
      break;
    } else if (!isTouchInZone(0, 0, 320, 240)) {
      touchPressed = false;
    }
    
    presentRecordedFrame3D();
  }

  setTime(year, month, day, hour, minute, 0);
  gfxContext.setTextDatum(TL_DATUM);
}
