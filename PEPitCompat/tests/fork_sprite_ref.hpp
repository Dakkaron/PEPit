#ifndef FORK_SPRITE_REF_HPP
#define FORK_SPRITE_REF_HPP

// Fork-reference sprite cluster (BMP loader + pushToSprite/blend blits),
// extracted verbatim from gfxHandler.{hpp,cpp} at strip-streaming E2. The
// firmware no longer ships these; the host parity tests and the golden
// capture tool keep them as the fork-semantics reference that gfx2d's
// gfxSpriteLoad*/gfxBlit* are proven against. Host-only — never compiled
// into the firmware. The old fork sprite-display alias is spelled out as
// TFT_eSprite throughout.

#include <SD_MMC.h>
#include <FS.h>
#include <algorithm>
#include <cmath>
#include <TFT_eSPI.h>  // TFT_eSprite (the firmware no longer pulls this in)
#include "Arduino.h"
#include "constants.h"
#include "hardware/matrix.h"  // Vector2D/Matrix2D (gfxHandler.hpp no longer pulls this in)
#include "hardware/gfxHandler.hpp"  // FLIPPED_*/DITHER_*, ALIGN_*, TRANSP_MASK

// Overload set, declared before the bodies (the firmware .cpp relied on the
// gfxHandler.hpp declarations preceding its definitions; default args live
// here, not on the definitions).
inline bool loadBmp(TFT_eSprite* display, String filename);
inline bool loadBmp(TFT_eSprite* display, String filename, uint8_t options);
inline bool loadBmp(TFT_eSprite* display, String filename, uint8_t options, uint16_t maskingColor);
inline bool loadBmpAnim(TFT_eSprite** display, String filename, uint8_t animFrames);
inline bool loadBmpAnim(TFT_eSprite** display, String filename, uint8_t animFrames, uint8_t options);
inline bool loadBmpAnim(TFT_eSprite** displays, String filename, uint8_t animFrames, uint8_t options, uint16_t maskingColor);
inline void drawSprite(TFT_eSprite* display, TFT_eSprite* sprite, int32_t dstX, int32_t dstY, int32_t maskingColor, float alpha, int32_t srcX=0, int32_t srcY=0, int32_t srcW=-1, int32_t srcH=-1, int32_t flags=0);
inline void drawSpriteScaled(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha);
inline void drawSpriteScaled(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor);
inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha);
inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr);
inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, float alpha);

#define SWAP_BYTES(a) (((a & 0xFF) << 8) | ((a & 0xFF00) >> 8))
#define COMPOSE_RGB565(r, g, b) ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)

#define ALPHA_BLEND_PIXEL(origP, newP, alpha, invAlpha) ((uint32_t)(invAlpha * (origP & 0xF800) + alpha * (newP & 0xF800)) & 0xF800) | \
                                                        ((uint32_t)(invAlpha * (origP & 0x07E0) + alpha * (newP & 0x07E0)) & 0x07E0) | \
                                                        ((uint32_t)(invAlpha * (origP & 0x001F) + alpha * (newP & 0x001F)) & 0x001F)

#define BMP16_ALPHA_FLAG_OFFSET 0x43

inline uint16_t read16(fs::File &f) {
  uint16_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read(); // MSB
  return result;
}


inline uint32_t read32(fs::File &f) {
  uint32_t result;
  ((uint8_t *)&result)[0] = f.read(); // LSB
  ((uint8_t *)&result)[1] = f.read();
  ((uint8_t *)&result)[2] = f.read();
  ((uint8_t *)&result)[3] = f.read(); // MSB
  return result;
}

inline void parseBitmapLine(File* bmpFS, uint8_t* lineBuffer, uint16_t bytesPerPixel, uint16_t w, bool hasAlpha, uint16_t padding, uint16_t maskingColor, bool enableDitherTransparency, bool oddRow) {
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

inline bool loadBmp(TFT_eSprite* display, String filename) {
  return loadBmp(display, filename, 0);
}

inline bool loadBmp(TFT_eSprite* display, String filename, uint8_t options) {
  return loadBmpAnim(&display, filename, 1, options);
}

inline bool loadBmp(TFT_eSprite* display, String filename, uint8_t options, uint16_t maskingColor) {
  return loadBmpAnim(&display, filename, 1, options, maskingColor);
}

inline bool loadBmpAnim(TFT_eSprite** display, String filename, uint8_t animFrames) {
  return loadBmpAnim(display, filename, animFrames, 0);
}

inline bool loadBmpAnim(TFT_eSprite** displays, String filename, uint8_t animFrames, uint8_t options) {
  return loadBmpAnim(displays, filename, animFrames, options, TFT_BLACK);
}

/*
 * animFrames -> number of frames to export, 1 == no animation, still image
 */
inline bool loadBmpAnim(TFT_eSprite** displays, String filename, uint8_t animFrames, uint8_t options, uint16_t maskingColor) {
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

inline void drawSprite(TFT_eSprite* display, TFT_eSprite* sprite, int32_t dstX, int32_t dstY, int32_t maskingColor, float alpha, int32_t srcX, int32_t srcY, int32_t frameW, int32_t frameH, int32_t flags) {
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

inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, float alpha) {
  drawSpriteTransformed(display, sprite, pos, transform, flags, maskColor, sprite->width(), sprite->height(), 0, alpha);
}

inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr) {
  drawSpriteTransformed(display, sprite, pos, transform, flags, maskColor, frameWidth, frameHeight, frameNr, 1);
}

inline void drawSpriteTransformed(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* pos, Matrix2D* transform, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha) {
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

inline void drawSpriteScaled(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor) {
  drawSpriteScaled(display, sprite, position, scale, flags, maskColor, sprite->width(), sprite->height(), 0, 1);
}

inline void drawSpriteScaled(TFT_eSprite* display, TFT_eSprite* sprite, Vector2D* position, Vector2D* scale, uint32_t flags, uint16_t maskColor, int16_t frameWidth, int16_t frameHeight, int16_t frameNr, float alpha) {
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

#endif  // FORK_SPRITE_REF_HPP
