#ifndef __GFXHANDLER_H__
#define __GFXHANDLER_H__
#include <Arduino.h>
#include <TFT_eSPI.h>
#include "matrix.h"

#define DISPLAY_T TFT_eSprite

extern TFT_eSPI tft;

// Fork text state (color/size/datum/cursor) after the double-buffered
// display sprite removal: the recorded helpers snapshot it, the display code
// mutates it with the fork's setter names. Metrics mirror the fork's
// free-font path (gfx2d's gfxTextWidth is the golden-proven port).
struct ForkTextState {
  uint16_t textcolor = 0xFFFF;
  uint8_t textsize = 1;
  uint8_t textdatum = 0;  // TL_DATUM
  int16_t cursorX = 0;
  int16_t cursorY = 0;
  const GFXfont* font = nullptr;

  void setTextSize(uint8_t s) { textsize = (s > 7) ? 7 : ((s > 0) ? s : 1); }
  void setTextColor(uint16_t c) { textcolor = c; }
  void setTextDatum(uint8_t d) { textdatum = d; }
  uint8_t getTextDatum() const { return textdatum; }
  void setCursor(int16_t x, int16_t y) { cursorX = x; cursorY = y; }
  int16_t getCursorX() const { return cursorX; }
  int16_t getCursorY() const { return cursorY; }
  void setFreeFont(const GFXfont* f) { font = f; }
  int32_t textWidth(const char* s) const;
  int32_t fontHeight() const;
};
extern ForkTextState forkText;

#define FLIPPED_H 0x01
#define FLIPPED_V 0x02
#define DITHER_TRANSPARENCY 0x04

#define ALIGN_H_LEFT 0x00
#define ALIGN_H_CENTER 0x01
#define ALIGN_H_RIGHT 0x02
#define ALIGN_V_TOP 0x00
#define ALIGN_V_CENTER 0x04
#define ALIGN_V_BOTTOM 0x08

#define TRANSP_OFF 0x00
#define TRANSP_MASK 0x10

#define HIDDEN_GAME_ID -2

void initGfxHandler();
bool getBmpDimensions(String filename, int16_t* w, int16_t* h);
bool loadBmp(DISPLAY_T* display, String filename);
bool loadBmp(DISPLAY_T* display, String filename, uint8_t options);
bool loadBmp(DISPLAY_T* display, String filename, uint8_t options, uint16_t maskingColor);
bool loadBmpAnim(DISPLAY_T** display, String filename, uint8_t animFrames);
bool loadBmpAnim(DISPLAY_T** display, String filename, uint8_t animFrames, uint8_t options);
bool loadBmpAnim(DISPLAY_T** displays, String filename, uint8_t animFrames, uint8_t options, uint16_t maskingColor);
void fillTriangle(DISPLAY_T* display, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint16_t color);
void fillQuad(DISPLAY_T* display, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, uint16_t color);
void drawSprite(DISPLAY_T* display, TFT_eSprite* sprite, int32_t dstX, int32_t dstY, int32_t maskingColor, float alpha, int32_t srcX=0, int32_t srcY=0, int32_t srcW=-1, int32_t srcH=-1, int32_t flags=0);
void drawSpriteScaled(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha);
void drawSpriteScaled(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor);
void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha);
void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr);
void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, float alpha);
void drawProgressBar(ForkTextState* display, uint16_t progress, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h);
void drawProgressBar(ForkTextState* display, uint16_t val, uint16_t maxVal, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h);
void printShaded(ForkTextState* display, String text, uint8_t shadeStrength, uint16_t textColor, uint16_t shadeColor);
void printShaded(ForkTextState* display, String text, uint8_t shadeStrength, uint16_t textColor);
void printShaded(ForkTextState* display, String text, uint8_t shadeStrength);
void printShaded(ForkTextState* display, String text);
// Records `message` as one L_BASELINE text op per '\n'-separated line, mirroring
// the fork print()/println() cursor contract: line 0 at (x, y), each later line
// at x=0 with y advanced by size * font yAdvance. gfxDrawString skips '\n'
// (no glyph, no advance), so a raw multi-line string would collapse lines.
void recordTextLines(const String& message, int32_t x, int32_t y, uint32_t color,
                     uint8_t size, uint8_t layer);
void drawSystemStats();
bool checkButton(int16_t x, int16_t y, int16_t w, int16_t h);
int16_t displayProfileSelection(ForkTextState* display, uint16_t nr, String* errorMessage);
int16_t displayGameSelection(ForkTextState* display, uint16_t nr, uint32_t requiredTaskTypes, String* errorMessage);
bool displayGameDescription(ForkTextState* display, String gamePath);
// Test seam: build the description scene + draw one frame (no interactive loop).
void drawGameDescriptionFrameForTest(ForkTextState* display, const String& gamePath,
                                     int32_t firstLine, int32_t focusedButton);
// Selection-metadata population, split out of displayGameSelection so the
// page-parity test can seed names/logos without driving the interactive loop.
void initSelectionMetadata(uint16_t nr, uint32_t requiredTaskTypes, String* errorMessage);
void drawGameSelectionPage(ForkTextState* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint32_t requiredTaskTypes, uint32_t joystickSelection, String* errorMessage);
void initProfileSelectionMetadata(uint16_t nr, String* errorMessage);
void drawProfileSelectionPage(ForkTextState* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint8_t systemUpdateAvailableStatus, int32_t joystickSelection, String* errorMessage);
// DateTime-selection digit selector, exposed for the page-parity test (the
// selection loop itself is interactive/touch-driven).
void displayDigitSelector(int32_t* digit, int32_t min, int32_t max, uint32_t digits, int32_t x, int32_t y);
void freeGameSelectionResources();
void checkFailWithMessage(String message);
void checkSoftFailWithMessage(String message, uint8_t textSize = 2);
void displayFullscreenMessage(String message, uint8_t textSize = 2);
void displayDateTimeSelection();

#endif /*__GFXHANDLER_H__*/
