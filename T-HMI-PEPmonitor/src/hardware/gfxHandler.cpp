#include "gfxHandler.hpp"
#include <SD_MMC.h>
#include <FS.h>
#include <SPI.h>
#include <SD.h>
#include <algorithm>
#include <vector>
#include "hardware/touchHandler.h"
#include "hardware/sdHandler.h"
#include "hardware/serialHandler.h"
#include "hardware/powerHandler.h"
#include "hardware/MyFont.h"
#include "updateHandler.h"
#include "systemStateHandler.h"
#include "hardware/wifiHandler.h"
#include "systemconfig.h"
#include "joystickHandler.h"
#include "hardware/engine3d.hpp"
#include "gfx2d.hpp"

#define GFXFF 1
#define MYFONT5x7 &Font5x7Fixed

#define SWAP_BYTES(a) (((a & 0xFF) << 8) | ((a & 0xFF00) >> 8))
#define COMPOSE_RGB565(r, g, b) ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)

#define ALPHA_BLEND_PIXEL(origP, newP, alpha, invAlpha) ((uint32_t)(invAlpha * (origP & 0xF800) + alpha * (newP & 0xF800)) & 0xF800) | \
                                                        ((uint32_t)(invAlpha * (origP & 0x07E0) + alpha * (newP & 0x07E0)) & 0x07E0) | \
                                                        ((uint32_t)(invAlpha * (origP & 0x001F) + alpha * (newP & 0x001F)) & 0x001F)

#define BMP16_ALPHA_FLAG_OFFSET 0x43

#define SELECTION_MODE_NO_SELECTION 0
#define SELECTION_MODE_PROFILE 1
#define SELECTION_MODE_GAME 2
#define SELECTION_MODE_DONE 3

#define swap(x, y) do \
  { unsigned char swap_temp[sizeof(x) == sizeof(y) ? (signed)sizeof(x) : -1]; \
    memcpy(swap_temp, &y, sizeof(x)); \
    memcpy(&y, &x, sizeof(x)); \
    memcpy(&x, swap_temp, sizeof(x)); \
  } while(0)

TFT_eSPI tft = TFT_eSPI();
TFT_eSprite spr = TFT_eSprite(&tft);
#define SYSTEM_STATS_SPRITE_COUNT 6
static TFT_eSprite* systemStatsSprites = nullptr;
bool gfxChromeRecord3D = false;

/* gfx2d present seam: the 2D engine calls this free function to push a rect
 * to the panel, so lib/gfx2d never includes TFT_eSPI. Thin wrapper over the
 * existing i80 panel DMA (reused asset; no driver change). Declared in
 * gfx_backend.cpp; C linkage so the engine stays TFT_eSPI-free. */
extern "C" bool panelPresentRectI80(int32_t x, int32_t y, int32_t w, int32_t h,
                                    const uint16_t* pixels) {
  if (!pixels || w <= 0 || h <= 0) return false;
  return tft.pushRectI80(x, y, w, h, const_cast<uint16_t*>(pixels));
}

void initGfxHandler() {
  tft.writecommand(0x11);
  tft.fillScreen(TFT_BLACK);
  spr.setColorDepth(16);
  spr.createSprite(SCREEN_WIDTH, SCREEN_HEIGHT, 2);
  spr.frameBuffer(0);
  spr.fillSprite(TFT_BLACK);
  spr.frameBuffer(1);
  spr.fillSprite(TFT_BLACK);
  spr.setTextColor(TFT_WHITE);

  tft.setFreeFont(MYFONT5x7);
  spr.setFreeFont(MYFONT5x7);
  // gfx2d keeps its own font pointer; recorded text renders as a silent no-op
  // without it (chrome record path).
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)MYFONT5x7);
}

static uint16_t read16(fs::File &f) {
  uint16_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read(); // MSB
  return result;
}


static uint32_t read32(fs::File &f) {
  uint32_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read();
  ((uint8_t *)&result)[2] = f.read();
  ((uint8_t *)&result)[3] = f.read(); // MSB
  return result;
}

static void parseBitmapLine(File* bmpFS, uint8_t* lineBuffer, uint16_t bytesPerPixel, uint16_t w, bool hasAlpha, uint16_t padding, uint16_t maskingColor, bool enableDitherTransparency, bool oddRow) {
  uint8_t r, g, b, a;
  // No zeroing here: the conversion loop below writes a value for every one of the
  // w pixels, and the trailing bmp row padding is never read back.
  bmpFS->read(lineBuffer, w * bytesPerPixel);
  uint8_t*  bptr = lineBuffer;
  uint16_t* tptr = (uint16_t*)lineBuffer;
  // Convert 24 to 16 bit colours
  for (uint16_t col = 0; col < w; col++) {
    if (bytesPerPixel == 4) {
      b = *bptr++;
      g = *bptr++;
      r = *bptr++;
      a = *bptr++;
      if (a == 0 || (enableDitherTransparency && (col & 0x01) == oddRow)) {
        *tptr++ = SWAP_BYTES(maskingColor);
      } else {
        uint16_t res = COMPOSE_RGB565(r,g,b);
        if (res == maskingColor) {
          res = (res & 0xFFDF) | (~res & 0x0020); // flip lowest green bit
        }
        *tptr++ = SWAP_BYTES(res);
      }
    } else if (bytesPerPixel == 3) {
      if (enableDitherTransparency && (col & 0x01) == oddRow) {
        *tptr++ = SWAP_BYTES(maskingColor);
      } else {
        b = *bptr++;
        g = *bptr++;
        r = *bptr++;
        uint16_t res = COMPOSE_RGB565(r,g,b);
        *tptr++ = SWAP_BYTES(res);
      }
    } else if (bytesPerPixel == 2) {
      if (hasAlpha) {
        uint16_t color = (*bptr++);
        color |= (*bptr++) << 8;
        a = (color & 0x8000) >> 15;
        if (a == 0 || (enableDitherTransparency && (col & 0x01) == oddRow)) {
          *tptr++ = SWAP_BYTES(maskingColor);
        } else {
          r = (color & 0xFC00) >> 10;
          g = (color & 0x03E0) >> 5;
          b = (color & 0x001F);
          if (color == maskingColor) {
            g = (g & 0xFFFE) | (~g & 0x1); // flip lowest green bit
          }
          uint16_t res = (r << 11) | (g << 6) | b;
          *tptr++ = SWAP_BYTES(res);
        }
      } else {
        if (enableDitherTransparency && ((col & 0x01) == oddRow)) {
          bptr++;
          bptr++;
          *tptr++ = SWAP_BYTES(maskingColor);
        } else {
          uint16_t color = (*bptr++) << 8;
          color |= (*bptr++);
          *tptr++ = color;
        }
      }
    }
  }
  // Read any line padding
  if (padding) {
    bmpFS->read((uint8_t*)tptr, padding);
  }
}

bool getBmpDimensions(String filename, int16_t* w, int16_t* h) {
  File bmpFS;
  bmpFS = SD_MMC.open(filename);

  if (!bmpFS)
  {
    Serial.print("File not found: ");
    Serial.println(filename);
    Serial.println("#");
    return false;
  }
  uint16_t headerBytes = read16(bmpFS);
  if (headerBytes == 0x4D42) {
    read32(bmpFS);
    read32(bmpFS);
    read32(bmpFS);
    read32(bmpFS);
    *w = read32(bmpFS);
    *h = read32(bmpFS);
  } else {
    Serial.print("Wrong file format: ");
    Serial.println(headerBytes);
    bmpFS.close();
    return false;
  }
  bmpFS.close();
  return true;
}

bool loadBmp(DISPLAY_T* display, String filename) {
  return loadBmp(display, filename, 0);
}

bool loadBmp(DISPLAY_T* display, String filename, uint8_t options) {
  return loadBmpAnim(&display, filename, 1, options);
}

bool loadBmp(DISPLAY_T* display, String filename, uint8_t options, uint16_t maskingColor) {
  return loadBmpAnim(&display, filename, 1, options, maskingColor);
}

bool loadBmpAnim(DISPLAY_T** display, String filename, uint8_t animFrames) {
  return loadBmpAnim(display, filename, animFrames, 0);
}

bool loadBmpAnim(DISPLAY_T** displays, String filename, uint8_t animFrames, uint8_t options) {
  return loadBmpAnim(displays, filename, animFrames, options, TFT_BLACK);
}

/*
 * animFrames -> number of frames to export, 1 == no animation, still image
 */
bool loadBmpAnim(DISPLAY_T** displays, String filename, uint8_t animFrames, uint8_t options, uint16_t maskingColor) {
  Serial.print("File: ");
  Serial.println(filename);
  Serial.print("Options: ");
  Serial.println(options);
  Serial.println("#");

  File bmpFS;

  // Open requested file on SD card
  bmpFS = SD_MMC.open(filename);

  if (!bmpFS) {
    Serial.print("File not found: ");
    Serial.print(filename);
    Serial.println(", retrying.");
    bmpFS = SD_MMC.open(filename);
    if (!bmpFS) {
      Serial.print("Retry failed, file not found: ");
      Serial.println(filename);
      return false;
    }
  }

  uint32_t seekOffset;
  uint16_t w, h, row, frameNr, frameH;

  uint32_t startTime = millis();

  uint16_t headerBytes = read16(bmpFS);
  if (headerBytes == 0x4D42) {
    read32(bmpFS);
    read32(bmpFS);
    seekOffset = read32(bmpFS);
    read32(bmpFS);
    w = read32(bmpFS);
    h = read32(bmpFS);
    frameH = h / animFrames;

    uint16_t colorPanes = read16(bmpFS);
    uint16_t bitDepth = read16(bmpFS);
    uint16_t compression = read16(bmpFS);

    if ((colorPanes == 1) && (((bitDepth == 16) && (compression == 3)) || ((bitDepth == 24) && (compression == 0)) || ((bitDepth == 32) && (compression == 3)))) { // BITMAPINFOHEADER
      uint8_t bytesPerPixel = bitDepth/8;
      bool hasAlpha = (bitDepth == 32);
      
      for (uint8_t i=0; i < animFrames; i++) {
        displays[i]->setSwapBytes(false);
        displays[i]->fillSprite(TFT_BLACK);
      }
      uint16_t padding = 0;
      if (bitDepth == 16) {
        bmpFS.seek(BMP16_ALPHA_FLAG_OFFSET);
        hasAlpha = bmpFS.read() == 0x80;
        padding = (4 - ((w * 2) & 0b11)) & 0b11;
      } else if (bitDepth == 24) {
        padding = (4 - ((w * 3) & 0b11)) & 0b11;
      }
      bmpFS.seek(seekOffset);
      uint8_t lineBuffer[w * bytesPerPixel + padding];

      for (frameNr = 0; frameNr < animFrames; frameNr++) {
        if (displays[frameNr]->created() && (displays[frameNr]->width()!=w || displays[frameNr]->height()!=frameH)) {
          displays[frameNr]->deleteSprite();
        }
        if (!displays[frameNr]->created()) {
          displays[frameNr]->setSwapBytes(false);
          displays[frameNr]->setColorDepth(16);
          displays[frameNr]->createSprite(w, frameH);
        }

        Serial.print("Loading frame: ");
        Serial.println(frameNr);
        for (row = 0; row < frameH; row++) {
          parseBitmapLine(&bmpFS, lineBuffer, bytesPerPixel, w, hasAlpha, padding, maskingColor, options & DITHER_TRANSPARENCY, row & 0x01);

          if (options & FLIPPED_H) {
            std::reverse((uint16_t*)lineBuffer, ((uint16_t*)lineBuffer)+w);
          }
          // Push the pixel row to screen, pushImage will crop the line if needed
          if (options & FLIPPED_V) {
            displays[frameNr]->pushImage(0, row, w, 1, (uint16_t*)lineBuffer);
          } else {
            displays[frameNr]->pushImage(0, frameH - 1 - row, w, 1, (uint16_t*)lineBuffer);
          }
        }
      }
      Serial.print("Loaded in "); Serial.print(millis() - startTime);
      Serial.println(" ms");
    } else {
      Serial.print("BMP format not recognized: ");
      Serial.print(colorPanes);
      Serial.print(" ");
      Serial.print(bitDepth);
      Serial.print(" ");
      Serial.println(compression);
      bmpFS.close();
      return false;
    }
  } else {
    Serial.print("Wrong file format: ");
    Serial.println(headerBytes);
    bmpFS.close();
    return false;
  }
  bmpFS.close();
  return true;
}

static bool drawBmpSlice(String filename, int16_t x, int16_t y, int16_t maxH, bool debugLog) {
  if (debugLog) {
    Serial.print("File: ");
    Serial.println(filename);
    Serial.println("#");
  }

  File bmpFS;

  // Open requested file on SD card
  bmpFS = SD_MMC.open(filename);

  if (!bmpFS) {
    Serial.print("File not found: ");
    Serial.print(filename);
    Serial.println(", retrying.");
    bmpFS = SD_MMC.open(filename);
    if (!bmpFS) {
      Serial.print("Retry failed, file not found: ");
      Serial.println(filename);
      return false;
    }
  }

  uint32_t seekOffset;
  uint16_t w, h, row;

  uint32_t startTime = millis();

  uint16_t headerBytes = read16(bmpFS);
  if (headerBytes == 0x4D42) {
    read32(bmpFS);
    read32(bmpFS);
    seekOffset = read32(bmpFS);
    read32(bmpFS);
    w = read32(bmpFS);
    h = read32(bmpFS);

    uint16_t colorPanes = read16(bmpFS);
    uint16_t bitDepth = read16(bmpFS);
    uint16_t compression = read16(bmpFS);

    if ((colorPanes == 1) && (((bitDepth == 16) && (compression == 3)) || ((bitDepth == 24) && (compression == 0)) || ((bitDepth == 32) && (compression == 3)))) { // BITMAPINFOHEADER
      uint8_t bytesPerPixel = bitDepth/8;
      bool hasAlpha = (bitDepth == 32);
      
      maxH = maxH == -1 ? h : maxH;

      uint16_t padding = 0;
      if (bitDepth == 16) {
        bmpFS.seek(BMP16_ALPHA_FLAG_OFFSET);
        hasAlpha = bmpFS.read() == 0x80;
        padding = (4 - ((w * 2) & 0b11)) & 0b11;
      } else if (bitDepth == 24) {
        padding = (4 - ((w * 3) & 0b11)) & 0b11;
      }
      bmpFS.seek(seekOffset);
      uint8_t lineBuffer[w * bytesPerPixel + padding];

      for (row = h-maxH; row < h; row++) {
        parseBitmapLine(&bmpFS, lineBuffer, bytesPerPixel, w, hasAlpha, padding, TFT_BLACK, false, row & 0x01);

        // Push the pixel row to screen, pushImage will crop the line if needed
        tft.pushImage(x, y + h - 1 - row, w, 1, (uint16_t*)lineBuffer, 0x0000);
      }
      if (debugLog) {
        Serial.print("Loaded in ");
        Serial.print(millis() - startTime);
        Serial.println(" ms");
      }
    } else {
      Serial.print("BMP format not recognized: ");
      Serial.print(colorPanes);
      Serial.print(" ");
      Serial.print(bitDepth);
      Serial.print(" ");
      Serial.println(compression);
      bmpFS.close();
      return false;
    }
  } else {
    Serial.print("Wrong file format: ");
    Serial.println(headerBytes);
    bmpFS.close();
    return false;
  }
  bmpFS.close();
  return true;
}

bool drawBmp(String filename, int16_t x, int16_t y, bool debugLog) {
  return drawBmpSlice(filename, x, y, -1, debugLog);
}

static bool drawBmp(DISPLAY_T* sprite, String filename, int16_t x, int16_t y, uint16_t transp, bool enableTransp, bool debugLog) {
  if (debugLog) {
    Serial.print("File: ");
    Serial.println(filename);
    Serial.println("#");
  }

  File bmpFS;
  transp = SWAP_BYTES(transp);

  // Open requested file on SD card
  bmpFS = SD_MMC.open(filename);

  if (!bmpFS)
  {
    Serial.print("File not found: ");
    Serial.println(filename);
    Serial.println("#");
    return false;
  }

  uint32_t seekOffset;
  uint16_t w, h, row;

  uint32_t startTime = millis();

  uint16_t headerBytes = read16(bmpFS);
  if (headerBytes == 0x4D42) {
    read32(bmpFS);
    read32(bmpFS);
    seekOffset = read32(bmpFS);
    read32(bmpFS);
    w = read32(bmpFS);
    h = read32(bmpFS);

    uint16_t colorPanes = read16(bmpFS);
    uint16_t bitDepth = read16(bmpFS);
    uint16_t compression = read16(bmpFS);

    if ((colorPanes == 1) && (((bitDepth == 16) && (compression == 3)) || ((bitDepth == 24) && (compression == 0)) || ((bitDepth == 32) && (compression == 3)))) { // BITMAPINFOHEADER
      uint8_t bytesPerPixel = bitDepth/8;
      bool hasAlpha = (bitDepth == 32);
      
      sprite->setSwapBytes(false);
      bmpFS.seek(seekOffset);

      uint16_t padding = 0;
      if (bitDepth == 16) {
        bmpFS.seek(BMP16_ALPHA_FLAG_OFFSET);
        hasAlpha = bmpFS.read() == 0x80;
        padding = (4 - ((w * 2) & 0b11)) & 0b11;
      } else if (bitDepth == 24) {
        padding = (4 - ((w * 3) & 0b11)) & 0b11;
      }
      bmpFS.seek(seekOffset);
      uint8_t lineBuffer[w * bytesPerPixel + padding];

      for (row = 0; row < h; row++) {
        parseBitmapLine(&bmpFS, lineBuffer, bytesPerPixel, w, hasAlpha, padding, transp, false, row & 0x01);

        // Push the pixel row to screen, pushImage will crop the line if needed
        if (enableTransp) {
          uint32_t currX = 0;
          for (uint16_t iX = 0; iX < w; iX++) {
            uint16_t color = ((uint16_t*)lineBuffer)[iX];
            if (color == transp) {
              Serial.println(currX +  "->" +iX);
              if (currX == iX-1) {
                currX = iX + 1;
              } else {
                sprite->pushImage(x + currX, y + h - 1 - row, 1, 1, (uint16_t*)lineBuffer + currX, bytesPerPixel);
                currX = iX + 1;
              }
            }
          }
          sprite->pushImage(x + currX, y + h - 1 - row, w-currX, 1, (uint16_t*)lineBuffer + currX, bytesPerPixel);
        } else {
          sprite->pushImage(x, y + h - 1 - row, w, 1, (uint16_t*)lineBuffer, bytesPerPixel);
        }
      }
      if (debugLog) {
        Serial.print("Loaded in "); Serial.print(millis() - startTime);
        Serial.println(" ms");
      }
    } else {
      Serial.print("BMP format not recognized: ");
      Serial.print(colorPanes);
      Serial.print(" ");
      Serial.print(bitDepth);
      Serial.print(" ");
      Serial.println(compression);
      bmpFS.close();
      return false;
    }
  } else {
    Serial.print("Wrong file format: ");
    Serial.println(headerBytes);
    bmpFS.close();
    return false;
  }
  bmpFS.close();
  return true;
}

bool drawBmp(DISPLAY_T* sprite, String filename, int16_t x, int16_t y, bool debugLog) {
  return drawBmp(sprite, filename, x, y, TFT_BLACK, false, debugLog);
}

bool drawBmp(DISPLAY_T* sprite, String filename, int16_t x, int16_t y, uint16_t transp, bool debugLog) {
  return drawBmp(sprite, filename, x, y, transp, true, debugLog);
}

void fillTriangle(DISPLAY_T* display, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint16_t color) {
  fillQuad(display, x0, y0, x1, y1, x2, y2, x2, y2, color);
}

void fillQuad(DISPLAY_T* display, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, uint16_t color) {
  if (y0 < y1) { swap(y0, y1); swap(x0, x1); }
  if (y2 < y3) { swap(y2, y3); swap(x2, x3); }
  if (y0 < y2) { swap(y0, y2); swap(x0, x2); }
  if (y1 < y2) { swap(y1, y2); swap(x1, x2); }
  int32_t x4 = x0 + (x2 - x0) * (y1 - y0) / (y2 - y0);
  int32_t x5 = x1 + (x3 - x1) * (y2 - y1) / (y3 - y1);
  if ((x5 > x2) == (x4 > x1)) {
    swap(x2, x5);
  }
  int32_t y, a, b;
  for (y = y0; y <= y1; y++) {
    a = x0 + (x4 - x0) * (y - y0) / (y1 - y0);
    b = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
    if (a > b) swap(a, b);
    display->drawFastHLine(a, y, b-a, color);
  }
  for (; y <= y2; y++) {
    a = x4 + (x2 - x4) * (y - y1) / (y2 - y1);
    b = x1 + (x5 - x1) * (y - y1) / (y2 - y1);
    if (a > b) swap(a, b);
    display->drawFastHLine(a, y, b-a, color);
  }
  for (; y <= y3; y++) {
    a = x2 + (x3 - x2) * (y - y2) / (y3 - y2);
    b = x5 + (x3 - x5) * (y - y2) / (y3 - y2);
    if (a > b) swap(a, b);
    display->drawFastHLine(a, y, b-a, color);
  }
}

void drawSprite(DISPLAY_T* display, TFT_eSprite* sprite, int32_t dstX, int32_t dstY, int32_t maskingColor, float alpha, int32_t srcX, int32_t srcY, int32_t frameW, int32_t frameH, int32_t flags) {
  //Serial.printf("drawSprite(dstX=%d, dstY=%d, maskingColor=%d, alpha=%f, srcX=%d, srcY=%d, frameW=%d, frameH=%d, flags=%d)\n", dstX, dstY, maskingColor, alpha, srcX, srcY, frameW, frameH, flags);
  int32_t srcW = sprite->width();
  int32_t srcH = sprite->height();
  frameW = frameW>=0 && frameW+srcX<=sprite->width()  ? frameW : sprite->width()-srcX;
  frameH = frameH>=0 && frameH+srcY<=sprite->height() ? frameH : sprite->height()-srcY;
  dstX += (flags & ALIGN_H_CENTER) ? -frameW / 2 : ((flags & ALIGN_H_RIGHT) ? -frameW : 0);
  dstY += (flags & ALIGN_V_CENTER) ? -frameH / 2 : ((flags & ALIGN_V_BOTTOM) ? -frameH : 0);
  //Serial.printf("drawSprite(dstX=%d, dstY=%d)\n", dstX, dstY);
  if (alpha >= 1) {
    if (maskingColor != -1) {
      sprite->pushToSprite(display, dstX, dstY, srcX, srcY, frameW, frameH, maskingColor);
    } else {
      sprite->pushToSprite(display, dstX, dstY, srcX, srcY, frameW, frameH);
    }
    return;
  } else if (alpha <= 0) {
    return;
  }
  int32_t dstW = display->width();
  int32_t dstH = display->height();
  int32_t w = _min(frameW, dstW-dstX);
  int32_t h = _min(frameH, dstH-dstY);
  float invAlpha = 1.0f-alpha;
  uint16_t* srcBuffer = sprite->get16BitBuffer();
  uint16_t* dstBuffer = display->get16BitBuffer();
  for (int32_t y = 0; y < h; y++) {
    for (int32_t x = 0; x < w; x++) {
      uint32_t dstAddr = (dstY+y)*dstW + (dstX+x);
      uint32_t srcPixel = SWAP_BYTES(srcBuffer[(srcY+y)*srcW + (srcX+x)]);
      
      if (srcPixel != maskingColor) {
        uint32_t origPixel = SWAP_BYTES(dstBuffer[dstAddr]);
        dstBuffer[dstAddr] = SWAP_BYTES(ALPHA_BLEND_PIXEL(origPixel, srcPixel, alpha, invAlpha));
      }
    }
  }
}

void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, float alpha) {
  drawSpriteTransformed(display, sprite, pos, transform, flags, maskColor, sprite->width(), sprite->height(), 0, alpha);
}

void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr) {
  drawSpriteTransformed(display, sprite, pos, transform, flags, maskColor, frameWidth, frameHeight, frameNr, 1);
}

void drawSpriteTransformed(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha) {
  const int32_t spriteWidth = frameWidth;
  const int32_t spriteHeight = frameHeight;
  int32_t frameOffset = frameNr * frameHeight * frameWidth;
  uint16_t* screenBuffer = display->get16BitBuffer();
  uint16_t* spriteBuffer = sprite->get16BitBuffer() + frameOffset;

  maskColor = SWAP_BYTES(maskColor);

  int32_t xOffset = flags & ALIGN_H_CENTER ? -spriteWidth / 2 : (flags & ALIGN_H_RIGHT ? -spriteWidth : 0);
  int32_t yOffset = flags & ALIGN_V_CENTER ? -spriteHeight / 2 : (flags & ALIGN_V_BOTTOM ? -spriteHeight : 0);
  int32_t xIndexOffset = xOffset - spriteWidth / 2;
  int32_t yIndexOffset = yOffset - spriteHeight / 2;

  Matrix2D inv;
  invertM(transform, &inv);

  Vector2D corners[4] = {
    { (float)xOffset, (float)yOffset },
    { (float)(xOffset + spriteWidth), (float)yOffset },
    { (float)(xOffset + spriteWidth), (float)(yOffset + spriteHeight) },
    { (float)xOffset,  (float)(yOffset + spriteHeight) }
  };

  Vector2D screenCorners[4];
  for (int32_t i = 0; i < 4; ++i) {
    screenCorners[i].x = transform->a * corners[i].x + transform->b * corners[i].y + pos->x;
    screenCorners[i].y = transform->c * corners[i].x + transform->d * corners[i].y + pos->y;
  }

  float invAlpha = 1-alpha;

  float minX = screenCorners[0].x;
  float maxX = screenCorners[0].x;
  float minY = screenCorners[0].y;
  float maxY = screenCorners[0].y;
  for (int32_t i = 1; i < 4; ++i) {
    minX = fmin(minX, screenCorners[i].x);
    maxX = fmax(maxX, screenCorners[i].x);
    minY = fmin(minY, screenCorners[i].y);
    maxY = fmax(maxY, screenCorners[i].y);
  }

  int32_t startX = fmax(0, (int32_t)floor(minX));
  int32_t endX   = fmin(SCREEN_WIDTH - 1, (int32_t)ceil(maxX));
  int32_t startY = fmax(0, (int32_t)floor(minY));
  int32_t endY   = fmin(SCREEN_HEIGHT - 1, (int32_t)ceil(maxY));

  for (int32_t y = startY; y <= endY; ++y) {
    for (int32_t x = startX; x <= endX; ++x) {
      float dx = x - pos->x;
      float dy = y - pos->y;
      float sx = inv.a * dx + inv.b * dy - xOffset;
      float sy = inv.c * dx + inv.d * dy - yOffset;

      int32_t yAddScreen = y * SCREEN_WIDTH;
      int32_t yAddSprite = (int32_t)(sy) * spriteWidth;
      if (sx >= 0 && sx < spriteWidth && sy >= 0 && sy < spriteHeight) {
        uint16_t color = spriteBuffer[yAddSprite + (int32_t)sx];
        if (!(flags & TRANSP_MASK && color == maskColor)) {
          uint32_t origPixel = SWAP_BYTES(screenBuffer[yAddScreen + x]);
          screenBuffer[yAddScreen + x] = SWAP_BYTES(ALPHA_BLEND_PIXEL(origPixel, SWAP_BYTES(color), alpha, invAlpha));
        }
      }
    }
  }
}

void drawSpriteScaled(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor) {
  drawSpriteScaled(display, sprite, position, scale, flags, maskColor, sprite->width(), sprite->height(), 0, 1);
}

void drawSpriteScaled(DISPLAY_T* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha) {
  if (alpha <= 0.0f) {
    return;
  }
  alpha = _min(alpha, 1.0f);
  float inverseAlpha = 1.0f - alpha;
  float spriteWScaled = fabs(frameWidth * scale->x);
  float spriteHScaled = fabs(frameHeight * scale->y);
  float drawPosX = position->x;
  float drawPosY = position->y;
  uint16_t* screenBuffer = display->get16BitBuffer();
  uint16_t* spriteBuffer = sprite->get16BitBuffer();
  if (flags & ALIGN_H_CENTER) {
    drawPosX -= spriteWScaled*0.5f;
  } else if (flags & ALIGN_H_RIGHT) {
    drawPosX -= spriteWScaled;
  }
  if (flags & ALIGN_V_CENTER) {
    drawPosY -= spriteHScaled*0.5f;
  } else if (flags & ALIGN_V_BOTTOM) {
    drawPosY -= spriteHScaled;
  }
  uint32_t displayW = display->width();
  uint32_t displayH = display->height();
  int32_t toX = _min(drawPosX+spriteWScaled, displayW);
  int32_t toY = _min(drawPosY+spriteHScaled, displayH);
  float inverseScaleX = fabs(1/scale->x);
  float inverseScaleY = fabs(1/scale->y);
  maskColor = SWAP_BYTES(maskColor);
  int32_t frameOffset = frameNr * frameHeight * frameWidth;
  for (int32_t y = _max(drawPosY, 0); y<toY; y++) {
    int32_t addYScreen = y * displayW;
    int32_t scaledSpriteY = constrain((int32_t)((y-drawPosY) * inverseScaleY), 0, frameHeight-1);
    int32_t addYSprite;
    if (scale->y >= 0) {
      addYSprite = scaledSpriteY * frameWidth + frameOffset;
    } else {
      addYSprite = (frameHeight - scaledSpriteY -1) * frameWidth + frameOffset;
    }
    for (int32_t x = _max(drawPosX, 0); x<toX; x++) {
      int32_t scaledSpriteX = constrain((int32_t)((x-drawPosX) * inverseScaleX), 0, frameWidth-1);
      uint16_t color;
      if (scale->x >= 0) {
        color = spriteBuffer[scaledSpriteX + addYSprite];
      } else {
        color = spriteBuffer[frameWidth - scaledSpriteX - 1 + addYSprite];
      }
      if (!(flags & TRANSP_MASK && color == maskColor)) {
        if (alpha == 1) {
          screenBuffer[x + addYScreen] = color;
        } else {
          uint32_t origPixel = screenBuffer[x + addYScreen];
          screenBuffer[x + addYScreen] = SWAP_BYTES(ALPHA_BLEND_PIXEL(SWAP_BYTES(origPixel), SWAP_BYTES(color), alpha, inverseAlpha));
        }
      }
    }
  }
}

static void drawProgressBarCommon(DISPLAY_T* display, uint16_t percent, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  uint16_t fillWidth = (w * percent) / 100;
  uint16_t color;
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
  if (gfxChromeRecord3D) {
    // Recorder-only frame: the bar records OVER (it paints over the game/3D
    // frame). The claim is skipped — the coverage mask is inert in strip mode.
    // fillWidth < 2 records a negative-width fill; the gfx2d kernel drops it,
    // like the fork's empty loop.
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecDrawRect(rec, gfx2d::GFX2D_LAYER_OVER, x, y, w, h, TFT_WHITE);
    gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, x + 1, y + 1,
                          (int32_t)fillWidth - 2, h - 2, color);
    return;
  }
  // percent may exceed 100 (overshooting target pressure, blowing past the time
  // limit) and the fill is meant to overdraw past the frame box, so the claim
  // must cover the fill's actual width or the gap fill would erase the overshoot.
  int16_t drawnW = fillWidth > w ? (int16_t)fillWidth : w;
  claimFramebufferRect3D(display, x - 1, y - 1, drawnW + 2, h + 2);
  display->drawRect(x, y, w, h, TFT_WHITE);
  display->fillRect(x+1, y+1, fillWidth-2, h-2, color);
}

void drawProgressBar(DISPLAY_T* display, uint16_t percent, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  drawProgressBarCommon(display, percent, greenOffset, x, y, w, h);
  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  display->setCursor(x, y - 11);
  char spercent[10];
  sprintf(spercent, "%d%%", percent);
  printShaded(display, spercent);
}

void drawProgressBar(DISPLAY_T* display, uint16_t val, uint16_t maxVal, uint16_t greenOffset, int16_t x, int16_t y, int16_t w, int16_t h) {
  uint16_t percent = (val * 100) / _max(1, maxVal);
  greenOffset = (greenOffset * 100) /_max(1, maxVal);
  drawProgressBarCommon(display, percent, greenOffset, x, y, w, h);
  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  display->setCursor(x, y - 11);
  printShaded(display, String(val) + "/" + String(maxVal));
}

void printShaded(DISPLAY_T* display, String text) {
  printShaded(display, text, 1, 0xFFFF, 0x0000);
}

void printShaded(DISPLAY_T* display, String text, uint8_t shadeStrength) {
  printShaded(display, text, shadeStrength, 0xFFFF, 0x0000);
}

void printShaded(DISPLAY_T* display, String text, uint8_t shadeStrength, uint16_t textColor) {
  printShaded(display, text, shadeStrength, textColor, 0x0000);
}

void printShaded(DISPLAY_T* display, String text, uint8_t shadeStrength, uint16_t textColor, uint16_t shadeColor) {
  int16_t x = display->getCursorX();
  int16_t y = display->getCursorY();
  if (gfxChromeRecord3D) {
    // print() draws at the raw cursor ignoring datum; L_BASELINE nets
    // gfxDrawStringShaded's free-font baseline shift to zero — the same
    // placement (proven by the [shaded] parity test). Size comes from the
    // live textsize, which callers set explicitly.
    gfx2d::gfxRecTextShaded(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_OVER,
                            text.c_str(), x, y, (int8_t)shadeStrength, textColor,
                            shadeColor, display->textsize, L_BASELINE);
    return;
  }
  claimTextRect3D(display, text.c_str(), x, y);
  display->setTextColor(shadeColor);
  for (int16_t xOffset = -(int8_t)shadeStrength; xOffset<=shadeStrength; xOffset+=2) {
    for (int16_t yOffset = -(int8_t)shadeStrength; yOffset<=shadeStrength; yOffset+=2) {
      display->setCursor(x+xOffset, y+yOffset);
      display->print(text);
    }
  }
  display->setTextColor(textColor);
  display->setCursor(x, y);
  display->print(text);
}

// Slots are keyed by content id, not by page position, so paging between pages
// does not invalidate the cached sprite.
#define MENU_SPRITE_COUNT_LIMIT 29
#define MENU_GAME_SPRITE_BASE 0
#define MENU_GAME_SPRITE_COUNT 16
#define MENU_PROFILE_SPRITE_BASE 16
#define MENU_PROFILE_SPRITE_COUNT 8
#define MENU_ICON_SPRITE_BASE 24
static String menuSpritePaths[MENU_SPRITE_COUNT_LIMIT];
static TFT_eSprite* menuSprites = nullptr;
// gfx2d mirror of the menu sprite pool: slotId-keyed gfx2d slots, lazy load on
// path change (same cache key as the fork path). Recorded frames blit from
// these; fork-presenting contexts keep menuSprites[].
static int32_t menuGfxSlot[MENU_SPRITE_COUNT_LIMIT] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static String menuGfxPaths[MENU_SPRITE_COUNT_LIMIT];

static void refreshMenuSprites() {
  if (menuSprites == nullptr) {
    menuSprites = (TFT_eSprite*) heap_caps_malloc(sizeof(TFT_eSprite) * MENU_SPRITE_COUNT_LIMIT, MALLOC_CAP_SPIRAM);
    if (!menuSprites) {
      Serial.println("Failed to allocate sprites in PSRAM!");
      checkFailWithMessage("init: Failed to allocate sprites in PSRAM!");
      return;
    }

    for (size_t i = 0; i < MENU_SPRITE_COUNT_LIMIT; ++i) {
      new (&menuSprites[i]) TFT_eSprite(&tft);
      menuSprites[i].setColorDepth(16);
    }
  }
}

static void refreshAndDrawMenuSprite(DISPLAY_T* display, uint32_t slotId, String path, int32_t x, int32_t y) {
  if (gfxChromeRecord3D) {
    // The fork loads with mask 0xf81f (key pixels baked) and blits with the
    // same key — gfx2d mirrors both (load bake == parseBitmapLine port, key
    // compare in panel order, B2-proven).
    if (slotId >= MENU_SPRITE_COUNT_LIMIT) return;
    if (!menuGfxPaths[slotId].equals(path)) {
      if (menuGfxSlot[slotId] < 0) {
        menuGfxSlot[slotId] = gfx2d::gfxSpriteFindFree();
      }
      if (menuGfxSlot[slotId] >= 0) {
        gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(menuGfxSlot[slotId]), path.c_str(), 0, 0xf81f);
      }
      menuGfxPaths[slotId] = path;
    }
    if (menuGfxSlot[slotId] < 0) return;
    const gfx2d::Sprite& sp = gfx2d::gfxSpriteAt(menuGfxSlot[slotId]);
    gfx2d::gfxRecBlit(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, menuGfxSlot[slotId],
                      x - sp.w / 2, y - sp.h / 2, 0xf81f, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
    return;
  }
  refreshMenuSprites();
  if (!menuSpritePaths[slotId].equals(path)) {
    Serial.print("(Re-)loading menu sprite ");
    Serial.print(path);
    Serial.print(" to slot ");
    Serial.print(slotId);
    Serial.println(".");
    if (menuSprites[slotId].created()) {
      menuSprites[slotId].deleteSprite();
    }
    if (!loadBmp(&menuSprites[slotId], path, 0, 0xf81f)) {
      Serial.println("Failed to load sprite " + path);
    }
    menuSpritePaths[slotId] = path;
  }
  menuSprites[slotId].pushToSprite(display, x - menuSprites[slotId].width()/2, y  - menuSprites[slotId].height()/2, 0xf81f);
}

static void drawStringWordWrapped(DISPLAY_T* display, String string, uint32_t charsPerLine, int32_t x, int32_t y) {
  if (gfxChromeRecord3D) {
    // drawString honors the live datum/size (the page renderer sets BC/size 1
    // around the call in both paths); the ops snapshot them. The word stack
    // keeps the fork's 9px-per-line geometry verbatim.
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
    return;
  }
  if (string.length()<=charsPerLine) {
    display->drawString(string, x, y);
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
      display->drawString(string.substring(spacePos+1, nextSpacePos), x, y + (i - wordCount)*9);
      spacePos = nextSpacePos;
    }
  }
}

static char** selectionImagePaths;
static char** selectionNames;
static uint32_t selectionNumberOfSlots = 0;
static uint32_t selectionMode = SELECTION_MODE_NO_SELECTION;

void drawProfileSelectionPage(DISPLAY_T* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint8_t systemUpdateAvailableStatus, int32_t joystickSelection, String* errorMessage) {
  refreshMenuSprites();
  gfx2d::Gfx2DRecorder* rec = gfxChromeRecord3D ? &gfx2d::gfx2dAppRecorder() : nullptr;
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
          if (rec) {
            gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, cellX, cellY, cWidth, cHeight, TFT_YELLOW);
            gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
          } else {
            display->fillRect(cellX, cellY, cWidth, cHeight, TFT_YELLOW);
            display->fillRect(cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
          }
        } else {
          if (rec) {
            gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, cellX, cellY, cWidth, cHeight, TFT_BLUE);
          } else {
            display->fillRect(cellX, cellY, cWidth, cHeight, TFT_BLUE);
          }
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
    if (rec) {
      gfx2d::gfxRecText(*rec, gfx2d::GFX2D_LAYER_UNDER, "System-Update verfügbar",
                        SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, display->textcolor, 1, display->textdatum);
    } else {
      display->drawString("System-Update verfügbar", SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, GFXFF);
    }
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 2, "/gfx/systemupdate.bmp", SCREEN_WIDTH - 16, SCREEN_HEIGHT - 16);
  } else if (systemUpdateAvailableStatus == FIRMWARE_UPDATE_CHECK_RUNNING) {
    display->setTextDatum(BR_DATUM);
    display->setTextSize(1);
    if (rec) {
      gfx2d::gfxRecText(*rec, gfx2d::GFX2D_LAYER_UNDER, "Suche System-Update...",
                        SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, display->textcolor, 1, display->textdatum);
    } else {
      display->drawString("Suche System-Update...", SCREEN_WIDTH - 35, SCREEN_HEIGHT - 1, GFXFF);
    }
  }
  if (drawLeftArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 3, "/gfx/arrow_left.bmp", 16, SCREEN_HEIGHT/2 + 16);
  }
  if (drawRightArrow) {
    refreshAndDrawMenuSprite(display, MENU_ICON_SPRITE_BASE + 4, "/gfx/arrow_right.bmp", SCREEN_WIDTH - 16, SCREEN_HEIGHT/2 + 16);
  }
}

void drawGameSelectionPage(DISPLAY_T* display, uint16_t startNr, uint16_t nr, bool drawLeftArrow, bool drawRightArrow, uint32_t requiredTaskTypes, uint32_t joystickSelection, String* errorMessage) {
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
          if (gfxChromeRecord3D) {
            gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                  cellX, cellY, cWidth, cHeight, TFT_YELLOW);
            gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                  cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
          } else {
            display->fillRect(cellX, cellY, cWidth, cHeight, TFT_YELLOW);
            display->fillRect(cellX + 3, cellY + 3, cWidth - 6, cHeight - 6, TFT_BLUE);
          }
        } else {
          if (gfxChromeRecord3D) {
            gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                                  cellX, cellY, cWidth, cHeight, TFT_BLUE);
          } else {
            display->fillRect(cellX, cellY, cWidth, cHeight, TFT_BLUE);
          }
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
// so the logo sprites and the metadata can be handed back to the heap.
// The icon slots stay cached: they are reused by the progression menu screens.
static void freeMenuSpriteSlots(uint32_t base, uint32_t count) {
  if (menuSprites == nullptr) {
    return;
  }
  for (uint32_t slot = base; slot < base + count; slot++) {
    if (menuSprites[slot].created()) {
      menuSprites[slot].deleteSprite();
    }
    menuSpritePaths[slot] = "";
  }
}

void freeGameSelectionResources() {
  freeMenuSpriteSlots(MENU_GAME_SPRITE_BASE, MENU_GAME_SPRITE_COUNT);
  freeMenuSpriteSlots(MENU_PROFILE_SPRITE_BASE, MENU_PROFILE_SPRITE_COUNT);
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

int16_t displayGameSelection(DISPLAY_T* display, uint16_t nr, uint32_t requiredTaskTypes, String* errorMessage) {
  uint16_t startNr = 0;
  uint32_t ms = millis();
  uint32_t lastMs = millis();
  boolean joystickClickUnlocked = false;
  int32_t joystickSelection = isJoystickPresent() ? 0 : -1;
  uint32_t numberOfClicksOnBattery = 0;
  boolean touched = false;

  initSelectionMetadata(nr, requiredTaskTypes, errorMessage);

  // The menu owns its whole frame (BG + page + chrome + present) — record it
  // while the recorder attaches; OOM falls back to the fork path for the loop.
  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct MenuFlagGuard {
    bool saved;
    ~MenuFlagGuard() { gfxChromeRecord3D = saved; }
  } menuFlagGuard{savedChromeFlag};

  while (true) {
    lastMs = ms;
    ms = millis();
    handleSerial();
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
      tft.fillScreen(TFT_BLACK);
      return joystickSelection;
    }
    int16_t selection = checkSelectionPageSelection(startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, false, false, false);
    if (selection != -1 && selection<nr) {
      return selection;
    }
    if (gfxChromeRecord3D) {
      gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      drawGameSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, requiredTaskTypes, joystickSelection, errorMessage);
      doSystemTasks();
      presentRecordedFrame3D();
    } else {
      display->fillSprite(TFT_BLACK);
      drawGameSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, requiredTaskTypes, joystickSelection, errorMessage);
      doSystemTasks();
      display->pushSpriteFast(0,0);
    }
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
static int32_t descriptionWidth(DISPLAY_T* display, String text) {
  return display->textWidth((text + "x").c_str()) - display->textWidth("x");
}

static void addDescriptionSegment(std::vector<DescLine>* lines, DescLine* currentLine,
                                  String text, uint16_t color, int32_t* usedWidth,
                                  DISPLAY_T* display) {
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

static void buildDescriptionLines(DISPLAY_T* display, char* buffer, std::vector<DescLine>* lines) {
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

static void drawDescriptionButton(DISPLAY_T* display, String text, int32_t x, int32_t y, int32_t w, int32_t h, bool focused) {
  gfx2d::Gfx2DRecorder* rec = gfxChromeRecord3D ? &gfx2d::gfx2dAppRecorder() : nullptr;
  if (rec) {
    gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, x, y, w, h, focused ? TFT_YELLOW : COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, x + 2, y + 2, w - 4, h - 4, COLOR_BUTTON_PRIMARY);
  } else {
    display->fillRect(x, y, w, h, focused ? TFT_YELLOW : COLOR_BUTTON_PRIMARY_FRAME);
    display->fillRect(x + 2, y + 2, w - 4, h - 4, COLOR_BUTTON_PRIMARY);
  }
  uint8_t datumBak = display->getTextDatum();
  display->setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
  display->setFreeFont(MYFONT5x7);
  display->setTextSize(DESCRIPTION_BUTTON_TEXT_SIZE);
  display->setTextDatum(CC_DATUM);
  // With CC_DATUM, GFXFF glyphs hang below the datum, so lift it by half the glyph height.
  if (rec) {
    gfx2d::gfxRecText(*rec, gfx2d::GFX2D_LAYER_UNDER, text.c_str(), x + w/2,
                      y + h/2 - DESCRIPTION_BUTTON_GLYPH_HALF_HEIGHT, display->textcolor,
                      display->textsize, display->textdatum);
  } else {
    display->drawString(text, x + w/2, y + h/2 - DESCRIPTION_BUTTON_GLYPH_HALF_HEIGHT);
  }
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

static void buildDescriptionScene(DISPLAY_T* display, const String& gamePath, DescScene* scene) {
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
    scene->lineHeights.push_back(display->fontHeight(GFXFF));
    scene->totalHeight += scene->lineHeights[i];
  }
  scene->visibleHeight = DESCRIPTION_TEXT_BOTTOM - DESCRIPTION_TEXT_TOP;
  scene->scrollable = scene->totalHeight > scene->visibleHeight;
  scene->maxFirstLine = scene->scrollable ? (int32_t)scene->lines.size() - 1 : 0;
}

// One description frame: BG + text lines (colored segments, bullets) +
// scrollbar + the two buttons. doSystemTasks/present stay with the caller.
static void drawDescriptionFrame(DISPLAY_T* display, const DescScene& scene,
                                 int32_t firstLine, int32_t focusedButton) {
  gfx2d::Gfx2DRecorder* rec = gfxChromeRecord3D ? &gfx2d::gfx2dAppRecorder() : nullptr;
  if (rec) {
    gfx2d::gfxRecBG(*rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  } else {
    display->fillSprite(TFT_BLACK);
  }
  display->setTextDatum(TL_DATUM);

  int32_t y = DESCRIPTION_TEXT_TOP;
  for (int32_t i = firstLine; i < (int32_t)scene.lines.size() && y < DESCRIPTION_TEXT_BOTTOM; i++) {
    display->setTextSize(scene.lines[i].fontsize);
    int32_t x = DESCRIPTION_MARGIN_LEFT;
    if (scene.lines[i].bullet) {
      if (rec) {
        gfx2d::gfxRecFCircle(*rec, gfx2d::GFX2D_LAYER_UNDER, x + 2, y + scene.lineHeights[i]/2, 2, TFT_WHITE);
      } else {
        display->fillCircle(x + 2, y + scene.lineHeights[i]/2, 2, TFT_WHITE);
      }
    }
    x += scene.lines[i].indent;
    for (const DescSegment& segment : scene.lines[i].segments) {
      display->setTextColor(segment.color);
      if (rec) {
        gfx2d::gfxRecText(*rec, gfx2d::GFX2D_LAYER_UNDER, segment.text.c_str(), x, y,
                          display->textcolor, display->textsize, display->textdatum);
      } else {
        display->drawString(segment.text.c_str(), x, y);
      }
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
    if (rec) {
      gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, DESCRIPTION_SCROLLBAR_X, thumbY, 5, thumbHeight, TFT_WHITE);
    } else {
      display->fillRect(DESCRIPTION_SCROLLBAR_X, thumbY, 5, thumbHeight, TFT_WHITE);
    }
  }

  display->setTextSize(1);
  display->setTextColor(TFT_WHITE);
  drawDescriptionButton(display, "Zurück", DESCRIPTION_CANCEL_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_CANCEL_WIDTH, DESCRIPTION_BUTTON_HEIGHT, focusedButton == 0);
  drawDescriptionButton(display, "Spielen", DESCRIPTION_PLAY_X, DESCRIPTION_BUTTON_Y, DESCRIPTION_PLAY_WIDTH, DESCRIPTION_BUTTON_HEIGHT, focusedButton == 1);
}

// Returns true when the game should be started, false when the user cancelled.
bool displayGameDescription(DISPLAY_T* display, String gamePath) {
  DescScene scene;
  buildDescriptionScene(display, gamePath, &scene);

  int32_t firstLine = 0;
  int32_t dragRemainder = 0;
  int32_t lastTouchY = -1;
  bool touchPressed = false;
  int32_t focusedButton = isJoystickPresent() ? 1 : -1;
  boolean joystickClickUnlocked = false;
  boolean joystickMoved = false;
  uint32_t lastScrollMs = millis();

  uint8_t textDatumBak = display->getTextDatum();

  // The screen owns its whole frame (BG + description + chrome + present) —
  // record it while the recorder attaches; OOM falls back to the fork path.
  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct MenuFlagGuard {
    bool saved;
    ~MenuFlagGuard() { gfxChromeRecord3D = saved; }
  } menuFlagGuard{savedChromeFlag};

  while (true) {
    handleSerial();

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

    if (touch.pressed()) {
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
    if (gfxChromeRecord3D) {
      presentRecordedFrame3D();
    } else {
      display->pushSpriteFast(0, 0);
    }
    if (millis() > GAME_SELECTION_POWEROFF_TIMEOUT) {
      power_off();
    }
  }
}

// Test seam: build the description scene for gamePath and draw ONE frame (no
// interactive loop), so the page-parity test can compare fork vs recorded
// without driving joystick/touch. Same seam shape as the menu pages.
void drawGameDescriptionFrameForTest(DISPLAY_T* display, const String& gamePath,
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

int16_t displayProfileSelection(DISPLAY_T* display, uint16_t nr, String* errorMessage) {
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
  // while the recorder attaches; OOM falls back to the fork path for the loop.
  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct MenuFlagGuard {
    bool saved;
    ~MenuFlagGuard() { gfxChromeRecord3D = saved; }
  } menuFlagGuard{savedChromeFlag};

  while (true) {
    lastMs = ms;
    ms = millis();
    handleSerial();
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
      // The fork draws the throbber, then the frame's fillSprite clears it —
      // recorded the same way: the ops land before gfxRecBG's frame clear.
      // The recorded op carries size/datum explicitly; the fork path keeps
      // its original state mutation (size 2 / BR left set afterwards).
      if (gfxChromeRecord3D) {
        gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                              SCREEN_WIDTH - 15, SCREEN_HEIGHT - 19, 15, 19, TFT_BLACK);
        gfx2d::gfxRecText(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                          throbber.c_str(), SCREEN_WIDTH - 2, SCREEN_HEIGHT - 2,
                          display->textcolor, 2, BR_DATUM);
      } else {
        display->fillRect(SCREEN_WIDTH - 15, SCREEN_HEIGHT - 19, 15, 19, TFT_BLACK);
        display->setTextSize(2);
        display->setTextDatum(BR_DATUM);
        display->drawString(throbber, SCREEN_WIDTH - 2, SCREEN_HEIGHT - 2);
      }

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
    if (gfxChromeRecord3D) {
      gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      drawProfileSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, systemupdateAvailableStatus, joystickSelection, errorMessage);
      doSystemTasks();
      presentRecordedFrame3D();
    } else {
      display->fillSprite(TFT_BLACK);
      drawProfileSelectionPage(display, startNr, _min(nr - startNr, 8), startNr>0, (nr-startNr)>8, systemupdateAvailableStatus, joystickSelection, errorMessage);
      doSystemTasks();
      display->pushSpriteFast(0,0);
    }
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

static void initSystemStatsSprites() {
  if (systemStatsSprites == nullptr) {
    systemStatsSprites = (TFT_eSprite*) heap_caps_malloc(sizeof(TFT_eSprite)*SYSTEM_STATS_SPRITE_COUNT, MALLOC_CAP_SPIRAM);
    if (!systemStatsSprites) {
      Serial.println("Failed to allocate sprites in PSRAM!");
      checkFailWithMessage("init: Failed to allocate sprites in PSRAM!");
      return;
    }
    for (uint32_t i=0; i<SYSTEM_STATS_SPRITE_COUNT; i++) {
      new (&systemStatsSprites[i]) TFT_eSprite(&tft);
      systemStatsSprites[i].setColorDepth(16);
    }

    loadBmp(&systemStatsSprites[0], "/gfx/battery_low.bmp");
    loadBmp(&systemStatsSprites[1], "/gfx/battery_half.bmp");
    loadBmp(&systemStatsSprites[2], "/gfx/battery_full.bmp");
    loadBmp(&systemStatsSprites[3], "/gfx/battery_charging.bmp");
    loadBmp(&systemStatsSprites[4], "/gfx/wifi.bmp");
    loadBmp(&systemStatsSprites[5], "/gfx/nowifi.bmp");
  }
}

namespace {

// Shared by the fork and recorded drawSystemStats paths: the page-string cache
// and battery counters are content state, so both paths must observe the same
// values — a per-path cache would diverge whenever a page change re-fetches at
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

// Recorder mirror of drawSystemStats: same content logic and shared state, but
// every draw becomes a gfxRec op on the OVER layer (chrome paints over the
// game/3D frame). The claimFramebufferRect3D calls are skipped: the coverage
// mask is inert in strip mode and the recorded OVER ops re-present over the 3D
// bands instead. Icon sprites load raw (the fork's 2-arg loadBmp == options 0
// / mask TFT_BLACK); the transparency key applies at blit time, matching the
// fork's pushToSprite transp variant.
static void drawSystemStatsRecorded() {
  static int16_t iconSlots[SYSTEM_STATS_SPRITE_COUNT];
  static bool iconsLoaded = false;
  if (!iconsLoaded) {
    iconsLoaded = true;
    static const char* iconPaths[SYSTEM_STATS_SPRITE_COUNT] = {
        "/gfx/battery_low.bmp", "/gfx/battery_half.bmp", "/gfx/battery_full.bmp",
        "/gfx/battery_charging.bmp", "/gfx/wifi.bmp", "/gfx/nowifi.bmp"};
    for (uint32_t i = 0; i < SYSTEM_STATS_SPRITE_COUNT; i++) {
      iconSlots[i] = gfx2d::gfxSpriteFindFree();
      if (iconSlots[i] >= 0) {
        gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(iconSlots[i]), iconPaths[i], 0, 0x0000);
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
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, str, x, y, spr.textcolor, 1, 0);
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
  // Fork parity side-effect: drawSystemStats pins datum/size for the NEXT
  // frame's game draws (the menu pages leave BR/CC datums behind); the
  // recorded frame must reproduce it or datum drifts once recording is
  // the only mode.
  spr.setTextDatum(TL_DATUM);
  spr.setTextSize(1);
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

// Draws battery icon, battery voltage, FPS
void drawSystemStats() {
  if (gfxChromeRecord3D) {
    drawSystemStatsRecorded();
    return;
  }
  initSystemStatsSprites();
  claimFramebufferRect3D(&spr, 0, 0, 120, 26); // battery/wifi icons and the stat texts
  if (!g_statsState.initialized) {
    g_statsState.lastMs = millis();
    g_statsState.initialized = true;
  }
  uint32_t ms = millis();
  uint32_t batteryVoltage = readBatteryVoltageAveraged();
  if (batteryVoltage < 3600) {
    systemStatsSprites[0].pushToSprite(&spr, 0, 0, 0x0000);
  } else if (batteryVoltage < 3800) {
    systemStatsSprites[1].pushToSprite(&spr, 0, 0, 0x0000);
  } else if (batteryVoltage < 4250) {
    systemStatsSprites[2].pushToSprite(&spr, 0, 0, 0x0000);
  } else {
    systemStatsSprites[3].pushToSprite(&spr, 0, 0, 0x0000);
  }
  if (batteryVoltage<BATTERY_LOW_WARNING_VOLTAGE ) {
    g_statsState.lowBatteryWarningCount++;
  } else {
    g_statsState.lowBatteryWarningCount = 0;
  }
  if (g_statsState.lowBatteryWarningCount>100 && batteryVoltage<BATTERY_LOW_WARNING_VOLTAGE && (ms/1000)&0x01) {
    claimFramebufferRect3D(&spr, 143, 109, 50, 50);
    systemStatsSprites[0].pushToSprite(&spr, 144, 110, 0x0000);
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
    systemStatsSprites[4].pushToSprite(&spr, 34, 0, 0xf81f);
  } else if (getWifiStatus() == WIFI_CONNECTION_NOWIFI) {
    systemStatsSprites[5].pushToSprite(&spr, 34, 0, 0xf81f);
  } else if ((millis() >> 10) & 0x01) { // WIFI_CONNECTION_SEARCHING, blink once per second
    systemStatsSprites[4].pushToSprite(&spr, 34, 0, 0xf81f);
  }
  spr.setTextDatum(TL_DATUM);
  spr.setTextSize(1);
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
        spr.drawString("IP", 64, 1);
        spr.drawString("N/A", 64, 11);
      }
    } else {
      spr.drawString(g_statsState.shownIpString.substring(0, secondDot), 64, 1);
      spr.drawString(g_statsState.shownIpString.substring(secondDot+1), 64, 11);
    }
    g_statsState.lastMs = ms;
    return;
  }
  spr.drawString(String(1000L/_max(1,ms-g_statsState.lastMs)), 64, 11); //FPS counter
  if (page == 0) {
    spr.drawString(String(batteryVoltage/1000) + "." + leftPad(String((batteryVoltage/10)%100), 2, "0") + "V", 64, 1); // Battery voltage
  } else {
    if (g_statsState.shownTimeString.equals("N/A")) {
      if (!((millis()>>9)&0x01)) { // blink 2x per second
        spr.drawString("00:00", 64, 1); // Clock
      }
    } else {
      spr.drawString(g_statsState.shownTimeString, 64, 1); // Clock
    }
  }
  g_statsState.lastMs = ms;
}

void drawImageButton(DISPLAY_T* display, String path, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color, uint16_t textColor) {
  display->fillRect(x, y, w, h, color);
  int16_t bmpW, bmpH;
  getBmpDimensions(path, &bmpW, &bmpH);
  drawBmp(display, path, x + w/2 - bmpW/2, y + h/2 - bmpH/2);
}

void drawButton(DISPLAY_T* display, String text, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color, uint16_t textColor) {
  display->fillRect(x, y, w, h, color);
  uint8_t textDatumBak = display->getTextDatum();
  display->setTextDatum(CC_DATUM);
  uint32_t textColorBak = display->textcolor;
  display->setTextColor(textColor);
  display->drawString(text, x + w/2, y + h/2);
  display->setTextDatum(textDatumBak);
  display->setTextColor(textColorBak);
}


bool checkButton(int16_t x, int16_t y, int16_t w, int16_t h) {
  return isTouchInZone(x, y, w, h);
}


bool drawAndCheckImageButton(DISPLAY_T* display, String path, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
  drawImageButton(display, path, x, y, w, h, color);
  return isTouchInZone(x, y, w, h);
}


bool drawAndCheckButton(DISPLAY_T* display, String text, int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
  drawButton(display, text, x, y, w, h, color);
  return isTouchInZone(x, y, w, h);
}



#define KEYBOARD_PADDING 2
#define KEYBOARD_TYPING_AREA_HEIGHT 50
#define KEYBOARD_LAYERS 1
#define KEYBOARD_ROWS 4
#define KEYBOARD_COLS 13
#define KEY_BACKSPACE 1
#define KEY_ENTER 2
#define KEY_SHIFT 3
static char keyboardMatrix[KEYBOARD_LAYERS][KEYBOARD_ROWS][KEYBOARD_COLS] = {
  { // Normal layer
    {'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '[', ']', KEY_BACKSPACE},
    {'q', 'w', 'e', 'r', 't', 'z', 'u', 'i', 'o', 'p', '+', '{', '}'},
    {'a', 's', 'd', 'f', 'g', 'h', 'i', 'j', 'k', 'l', '@', '~', KEY_ENTER},
    {'y', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '-', ' ', '\0', KEY_SHIFT},
  }
}; 
static uint32_t currentKeyboardLayer = 0;
void drawKeyboard(DISPLAY_T* display, uint16_t keyColor, uint16_t textColor) {
  int16_t keyW = SCREEN_WIDTH/KEYBOARD_COLS;
  int16_t keyH = (SCREEN_HEIGHT-KEYBOARD_TYPING_AREA_HEIGHT)/KEYBOARD_ROWS;
  for (int16_t row=0; row<KEYBOARD_ROWS; row++) {
    for (int16_t col=0; col<KEYBOARD_COLS; col++) {
      char c = keyboardMatrix[currentKeyboardLayer][row][col];
      if (c>32) {
        String character = " ";
        character.setCharAt(0, c);
        drawButton(display, character, keyW*col+KEYBOARD_PADDING, KEYBOARD_TYPING_AREA_HEIGHT+keyH*row+KEYBOARD_PADDING, keyW-2*KEYBOARD_PADDING, keyH-2*KEYBOARD_PADDING, keyColor, textColor);
      } else if (c==KEY_BACKSPACE) {
        drawButton(display, "<-", keyW*col+KEYBOARD_PADDING, KEYBOARD_TYPING_AREA_HEIGHT+keyH*row+KEYBOARD_PADDING, keyW-2*KEYBOARD_PADDING, keyH-2*KEYBOARD_PADDING, keyColor, textColor);
      }
    }
  }
}

void checkKeyboard(DISPLAY_T* display, String* output, uint32_t maxCharacters, uint16_t keyColor, uint16_t textColor) {
  *output = "";
  int16_t keyW = SCREEN_WIDTH/KEYBOARD_COLS;
  int16_t keyH = (SCREEN_HEIGHT-KEYBOARD_TYPING_AREA_HEIGHT)/KEYBOARD_ROWS;
  while (output->length()<maxCharacters) {
    for (int16_t row=0; row<KEYBOARD_ROWS; row++) {
      for (int16_t col=0; col<KEYBOARD_COLS; col++) {
        if (checkButton(keyW*col, KEYBOARD_TYPING_AREA_HEIGHT+keyH*row, keyW, keyH)) {
          display->fillSprite(TFT_BLACK);
          drawKeyboard(display, keyColor, textColor);
          *output = *output + keyboardMatrix[currentKeyboardLayer][row][col];
          uint8_t textDatumBak = display->getTextDatum();
          display->setTextDatum(TL_DATUM);
          uint32_t textColorBak = display->textcolor;
          display->setTextColor(textColor);
          display->drawString(*output, 10, 10);
          Serial.print("Drawing output: ");
          Serial.println(*output);
          display->setTextDatum(textDatumBak);
          display->setTextColor(textColorBak);
          display->pushSpriteFast(0,0);
          while (touch.pressed()) {}
        }
      }
    }
  }
}

// Message/error frames own their whole panel frame (fill + text + chrome +
// present), so they record unconditionally — the fork body stays as the
// recorder-OOM fallback, never a message-less frame. print() draws at the raw
// cursor ignoring datum; L_BASELINE nets gfxDrawString's free-font baseline
// shift (the [shaded]-proven pattern), and println's '\n' advances textsize *
// Font5x7Fixed.yAdvance (8) — the second line sits one advance below.
void checkFailWithMessage(String message) {
  if (message.isEmpty()) return;
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    tft.fillScreen(TFT_BLACK);
    while (true) {
      spr.fillSprite(TFT_BLACK);
      spr.setCursor(1, 32);
      spr.setTextSize(1);
      spr.println("FEHLER:");
      spr.println(message);
      doSystemTasks();
      spr.pushSprite(0, 0);
      handleSerial();
    };
  }
  tft.fillScreen(TFT_BLACK);
  const bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  while (true) {
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "FEHLER:", 1, 32,
                      spr.textcolor, 1, L_BASELINE);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, message.c_str(), 1, 40,
                      spr.textcolor, 1, L_BASELINE);
    doSystemTasks();
    presentRecordedFrame3D();
    handleSerial();
  }
}

void checkSoftFailWithMessage(String message, uint8_t textSize) {
  if (message.isEmpty()) return;
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    tft.fillScreen(TFT_BLACK);
    spr.fillSprite(TFT_BLACK);
    spr.setCursor(1, 30);
    spr.setTextSize(textSize);
    spr.println("FEHLER:");
    spr.println(message);
    spr.pushSpriteFast(0, 0);
    delay(5000);
    return;
  }
  tft.fillScreen(TFT_BLACK);
  const bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "FEHLER:", 1, 30,
                    spr.textcolor, textSize, L_BASELINE);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, message.c_str(), 1,
                    30 + (int32_t)textSize * 8, spr.textcolor, textSize, L_BASELINE);
  presentRecordedFrame3D();
  gfx2d::gfxRecorderReset(rec);
  gfxChromeRecord3D = savedChromeFlag;
  delay(5000);
}

void displayFullscreenMessage(String message, uint8_t textSize) {
  if (!gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024)) {
    spr.fillSprite(TFT_BLACK);
    doSystemTasks();
    spr.setCursor(1, 30);
    spr.setTextSize(textSize);
    spr.println(message);
    spr.pushSpriteFast(0, 0);
    return;
  }
  const bool savedChromeFlag = gfxChromeRecord3D;
  gfxChromeRecord3D = true;
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
  doSystemTasks();
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, message.c_str(), 1, 30,
                    spr.textcolor, textSize, L_BASELINE);
  presentRecordedFrame3D();
  gfx2d::gfxRecorderReset(rec);
  gfxChromeRecord3D = savedChromeFlag;
}

static bool touchPressed = false;
void displayDigitSelector(int32_t* digit, int32_t min, int32_t max, uint32_t digits, int32_t x, int32_t y) {
  *digit = _max(_min(*digit, max), min);
  String digitString = String(*digit);
  digitString = leftPad(digitString, digits, "0");
  spr.setTextDatum(CC_DATUM);
  spr.setTextSize(2);
  spr.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
  gfx2d::Gfx2DRecorder* rec = gfxChromeRecord3D ? &gfx2d::gfx2dAppRecorder() : nullptr;
  if (rec) {
    gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, x, y, 50, 50, COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::gfxRecFillRect(*rec, gfx2d::GFX2D_LAYER_UNDER, x+2, y+2, 46, 46, COLOR_BUTTON_PRIMARY);
    gfx2d::gfxRecText(*rec, gfx2d::GFX2D_LAYER_UNDER, digitString.c_str(), x+25, y+17,
                      spr.textcolor, spr.textsize, spr.textdatum);
  } else {
    spr.fillRect(x, y, 50, 50, COLOR_BUTTON_PRIMARY_FRAME);
    spr.fillRect(x+2, y+2, 46, 46, COLOR_BUTTON_PRIMARY);
    spr.drawString(digitString, x+25, y+17);
  }
  if (*digit < max) {
    if (rec) {
      gfx2d::gfxRecTriangle(*rec, gfx2d::GFX2D_LAYER_UNDER, x, y-5, x+25, y-35, x+50, y-5, COLOR_BUTTON_PRIMARY_FRAME);
      gfx2d::gfxRecTriangle(*rec, gfx2d::GFX2D_LAYER_UNDER, x+4, y-7, x+25, y-32, x+46, y-7, COLOR_BUTTON_PRIMARY);
    } else {
      spr.fillTriangle(x, y-5, x+25, y-35, x+50, y-5, COLOR_BUTTON_PRIMARY_FRAME);
      spr.fillTriangle(x+4, y-7, x+25, y-32, x+46, y-7, COLOR_BUTTON_PRIMARY);
    }
    if (!touchPressed && isTouchInZone(x, y-35, 50, 25)) {
      (*digit)++;
      touchPressed = true;
    }
  }
  if (*digit > min) {
    if (rec) {
      gfx2d::gfxRecTriangle(*rec, gfx2d::GFX2D_LAYER_UNDER, x, y+55, x+25, y+80, x+50, y+55, COLOR_BUTTON_PRIMARY_FRAME);
      gfx2d::gfxRecTriangle(*rec, gfx2d::GFX2D_LAYER_UNDER, x+4, y+57, x+25, y+78, x+46, y+57, COLOR_BUTTON_PRIMARY);
    } else {
      spr.fillTriangle(x, y+55, x+25, y+80, x+50, y+55, COLOR_BUTTON_PRIMARY_FRAME);
      spr.fillTriangle(x+4, y+57, x+25, y+78, x+46, y+57, COLOR_BUTTON_PRIMARY);
    }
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
  // chrome + present) — record it while the recorder attaches; OOM falls back
  // to the fork path for the loop.
  const bool recordedFrame = gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  const bool savedChromeFlag = gfxChromeRecord3D;
  if (recordedFrame) gfxChromeRecord3D = true;
  struct MenuFlagGuard {
    bool saved;
    ~MenuFlagGuard() { gfxChromeRecord3D = saved; }
  } menuFlagGuard{savedChromeFlag};
  while (true) {
    if (gfxChromeRecord3D) {
      gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      doSystemTasks();
    } else {
      spr.fillSprite(TFT_BLACK);
      doSystemTasks();
    }
    displayDigitSelector(&hour, 0, 23, 2, 10, 105);
    displayDigitSelector(&minute, 0, 59, 2, 65, 105);

    displayDigitSelector(&day, 1, getDaysInMonth(month, year), 2, 140, 105);
    displayDigitSelector(&month, 1, 12, 2, 195, 105);
    displayDigitSelector(&year, 2026, 2100, 4, 250, 105);

    spr.setTextDatum(CC_DATUM);
    spr.setTextSize(2);
    if (gfxChromeRecord3D) {
      gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Uhrzeit", 60, 40,
                        spr.textcolor, spr.textsize, spr.textdatum);
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "Datum", 220, 40,
                        spr.textcolor, spr.textsize, spr.textdatum);
      spr.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 120, 200, 80, 40, COLOR_BUTTON_PRIMARY_FRAME);
      gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_UNDER, 125, 205, 70, 30, COLOR_BUTTON_PRIMARY);
      gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "OK", 160, 212,
                        spr.textcolor, spr.textsize, spr.textdatum);
    } else {
      spr.drawString("Uhrzeit", 60, 40);
      spr.drawString("Datum", 220, 40);
      spr.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
      spr.fillRect(120, 200, 80, 40, COLOR_BUTTON_PRIMARY_FRAME);
      spr.fillRect(125, 205, 70, 30, COLOR_BUTTON_PRIMARY);
      spr.drawString("OK", 160, 212);
    }
    
    if (isTouchInZone(120, 200, 80, 40)) {
      break;
    } else if (!isTouchInZone(0, 0, 320, 240)) {
      touchPressed = false;
    }
    
    if (gfxChromeRecord3D) {
      presentRecordedFrame3D();
    } else {
      spr.pushSpriteFast(0, 0);
    }
  }

  setTime(year, month, day, hour, minute, 0);
  spr.setTextDatum(TL_DATUM);
}
