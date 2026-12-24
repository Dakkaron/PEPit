#ifndef __GFXHANDLER_H__
#define __GFXHANDLER_H__
#include <Arduino.h>

// Font structs mirrored from the fork's Fonts/GFXFF/gfxfont.h under the
// fork's own include guard: the firmware no longer includes the fork's
// display header, and host TUs that pull in both must not double-define
// the types.
#ifndef _GFXFONT_H_
#define _GFXFONT_H_
typedef struct { // Data stored PER GLYPH
  uint32_t bitmapOffset;     // Pointer into GFXfont->bitmap
  uint8_t  width, height;    // Bitmap dimensions in pixels
  uint8_t  xAdvance;         // Distance to advance cursor (x axis)
  int8_t   xOffset, yOffset; // Dist from cursor pos to UL corner
} GFXglyph;

typedef struct { // Data stored for FONT AS A WHOLE:
  uint8_t  *bitmap;      // Glyph bitmaps, concatenated
  GFXglyph *glyph;       // Glyph array
  uint16_t  first, last; // ASCII extents
  uint8_t   yAdvance;    // Newline distance (y axis)
} GFXfont;
#endif

// RGB565 colors, values frozen from the fork's color table (host TUs that
// also include the fork header re-define them identically — benign).
#define TFT_BLACK  0x0000
#define TFT_BLUE   0x001F
#define TFT_GREEN  0x07E0
#define TFT_RED    0xF800
#define TFT_ORANGE 0xFDA0
#define TFT_YELLOW 0xFFE0
#define TFT_WHITE  0xFFFF

// Text datum codes, mirrored from the fork's table (gfx2d's datum argument
// takes these values; the fork header re-defines them identically on host).
#define TL_DATUM 0 // Top left (default)
#define TC_DATUM 1 // Top centre
#define TR_DATUM 2 // Top right
#define ML_DATUM 3 // Middle left
#define CL_DATUM 3 // Centre left, same as above
#define MC_DATUM 4 // Middle centre
#define CC_DATUM 4 // Centre centre, same as above
#define MR_DATUM 5 // Middle right
#define CR_DATUM 5 // Centre right, same as above
#define BL_DATUM 6 // Bottom left
#define BC_DATUM 7 // Bottom centre
#define BR_DATUM 8 // Bottom right
#define L_BASELINE  9 // Left character baseline (Line the 'A' character would sit on)
#define C_BASELINE 10 // Centre character baseline
#define R_BASELINE 11 // Right character baseline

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
