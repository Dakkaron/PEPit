#include "gameMonsterCatcher.h"
#include "gfx2d.hpp"

static String monsterCatcherGamePath;
static String monsterCatcherGameIniPath;
static uint16_t maxMonsterCount;
static uint16_t monsterCount;

static TFT_eSprite playerSprite[] = {TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft)};
static TFT_eSprite enemySprite[] = {TFT_eSprite(&tft), TFT_eSprite(&tft)};
static TFT_eSprite safariBushSprite[] {TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft), TFT_eSprite(&tft)};
static TFT_eSprite ballCaughtIndicator = TFT_eSprite(&tft);
static MonsterData playerMonsterData;
static MonsterData enemyMonsterData;
static uint8_t* monsterLevels;
static String loadedAttacks[2] = {"",""}; //-1 == no attack loaded
static TFT_eSprite* attackSprites[2] = {nullptr, nullptr};

// gfx2d sprite mirrors of the fork sprite assets: the recorded path (frame
// flag set) blits from these slots, the legacy path from the TFT_eSprite
// arrays above. Slots are allocated once per game load and kept for the
// process lifetime; the load sites reload them in place (gfxSpriteLoad*
// frees the old pixels first). The gfx2d pool has no per-game ownership,
// so a finished game's slots stay claimed until it loads again — a
// transitional footprint, cleaned up with the legacy path.
static int32_t playerGfxSlot[4] = {-1, -1, -1, -1};
static int32_t enemyGfxSlot[2] = {-1, -1};
static int32_t bushGfxSlot[4] = {-1, -1, -1, -1};
static int32_t ballGfxSlot = -1;
static int32_t attackGfxSlot[2][8] = {
    {-1, -1, -1, -1, -1, -1, -1, -1},
    {-1, -1, -1, -1, -1, -1, -1, -1},
};

static void loadPlayerMonsterId(String* errorMessage);
static void savePlayerMonsterId();

// Release the previous session's slots so a re-init reclaims them; slots that
// were never loaded stayed free for other games, and freeing an empty record
// is a no-op.
static void freeGfxSlots(int32_t* slots, int16_t count) {
  for (int16_t i = 0; i < count; i++) {
    if (slots[i] >= 0) gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(slots[i]));
  }
}

// Reserved runs (gfxSpriteFindFreeRun claims the slots immediately): anim
// frames need contiguous records, and an assigned-but-unloaded slot must not
// be handed to another allocator (chrome icons) — a later run load would then
// overwrite the icon's pixels and the stale icon slot would blit garbage.
static void allocMonsterGfxSlots() {
  freeGfxSlots(playerGfxSlot, 4);
  freeGfxSlots(enemyGfxSlot, 2);
  freeGfxSlots(bushGfxSlot, 4);
  if (ballGfxSlot >= 0) gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(ballGfxSlot));
  for (int8_t s = 0; s < 2; s++) freeGfxSlots(attackGfxSlot[s], 8);
  ballGfxSlot = -1;

  int32_t run = gfx2d::gfxSpriteFindFreeRun(4);
  for (int16_t i = 0; i < 4; i++) playerGfxSlot[i] = run >= 0 ? run + i : -1;
  run = gfx2d::gfxSpriteFindFreeRun(2);
  for (int16_t i = 0; i < 2; i++) enemyGfxSlot[i] = run >= 0 ? run + i : -1;
  run = gfx2d::gfxSpriteFindFreeRun(4);
  for (int16_t i = 0; i < 4; i++) bushGfxSlot[i] = run >= 0 ? run + i : -1;
  ballGfxSlot = gfx2d::gfxSpriteFindFreeRun(1);
  for (int8_t s = 0; s < 2; s++) {
    run = gfx2d::gfxSpriteFindFreeRun(8);
    for (int16_t i = 0; i < 8; i++) attackGfxSlot[s][i] = run >= 0 ? run + i : -1;
  }
}

// key < 0 => the fork's opaque pushToSprite; else its keyed (transparent)
// variant. A negative slot drops the sprite on the recorded path (pool
// exhausted or load failed); gfxBlitSprite no-ops on null pixels anyway.
static void gmcBlit(DISPLAY_T* display, TFT_eSprite& sp, int32_t slot,
                    int32_t x, int32_t y, int32_t key) {
  if (gfxChromeRecord3D) {
    if (slot < 0) return;
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    if (key < 0) {
      gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, slot, x, y, -1, 1.0f,
                        0, 0, -1, -1, 0);
    } else {
      gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, slot, x, y, key, 1.0f,
                        0, 0, -1, -1, GFX2D_TRANSP_MASK);
    }
  } else {
    if (key < 0) {
      sp.pushToSprite(display, x, y);
    } else {
      sp.pushToSprite(display, x, y, (uint16_t)key);
    }
  }
}

// Fork loadBmpAnim mirrors: load the same BMP frames into the gfx2d run
// (record order matches the fork's frame order). Skipped when a slot is
// unavailable. attackIdx frames cap at 8 (the fork's loadAttackSprites ref
// array size).
static void gmcLoadPlayerGfx(const String& path, int16_t frames, int16_t slotBase) {
  for (int16_t i = 0; i < frames; i++) {
    if (playerGfxSlot[slotBase + i] < 0) return;
  }
  gfx2d::gfxSpriteLoadAnimBmp(&gfx2d::gfxSpriteAt(playerGfxSlot[slotBase]),
                              frames, path.c_str(), 0, 0x0000);
}

static void gmcLoadEnemyGfx(const String& path, int16_t frames) {
  for (int16_t i = 0; i < frames; i++) {
    if (enemyGfxSlot[i] < 0) return;
  }
  gfx2d::gfxSpriteLoadAnimBmp(&gfx2d::gfxSpriteAt(enemyGfxSlot[0]),
                              frames, path.c_str(), 0, 0x0000);
}

static void gmcLoadAttackGfx(uint8_t attackIdx, const String& path,
                             int16_t frames, uint8_t options) {
  if (frames > 8) frames = 8;
  for (int16_t i = 0; i < frames; i++) {
    if (attackGfxSlot[attackIdx][i] < 0) return;
  }
  gfx2d::gfxSpriteLoadAnimBmp(&gfx2d::gfxSpriteAt(attackGfxSlot[attackIdx][0]),
                              frames, path.c_str(),
                              options ? GFX2D_FLIPPED_H : 0, 0x0000);
}

// animFrame may exceed the 8 mirrored frames (malformed ini): the fork reads
// its created-but-unloaded sprites there; the mirror drops instead.
static int32_t attackGfxSlotAt(uint8_t attackIdx, int32_t frame) {
  return (frame >= 0 && frame < 8) ? attackGfxSlot[attackIdx][frame] : -1;
}


static uint16_t getRandomPreviouslyCaughtMonster() {
  uint16_t monsterId = 0;
  while (true) {
    monsterId = random(0, monsterCount);
    if (monsterLevels[monsterId] > 0) {
      return monsterId;
    }
    vTaskDelay(1); // watchdog
  }
}

static uint16_t countMonstersCaught() {
  uint16_t caughtMonsters = 0;
  for (uint32_t i = 0; i<monsterCount; i++) {
    if (monsterLevels[i] > 0) {
      caughtMonsters++;
    }
  }
  return caughtMonsters;
}

static uint8_t attackDodgeBoilerplate(BlowData* blowData, bool playerIsAttacking) {
    if (blowData->lastBlowStatus == LAST_BLOW_FAILED) {
      if (playerIsAttacking) {
        return DRAW_PLAYER_ALIVE | DRAW_ENEMY_DODGE;
      } else {
        return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
      }
    } else {
      if (playerIsAttacking) {
        return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
      } else {
        return DRAW_PLAYER_DODGE | DRAW_ENEMY_ALIVE;
      }
    }
}

uint8_t attackFunction_confusion(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    return attackDodgeBoilerplate(blowData, playerIsAttacking);
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  if (animTime<1900) {
    tft.invertDisplay(!((animTime / 250) % 2));
  } else {
    tft.invertDisplay(0);
  }
  return 0;
}

uint8_t attackFunction_catch(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    if (blowData->lastBlowStatus == LAST_BLOW_FAILED) {
      return DRAW_PLAYER_ALIVE | DRAW_ENEMY_DODGE;
    } else if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
      return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
    } else {
      return DRAW_PLAYER_ALIVE;
    }
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  if (animTime<500) {
    int16_t animOffset = (500-animTime) / 4;
    gmcBlit(display, attackSprites[0][0], attackGfxSlot[0][0], 200+16-animOffset, 50-32+(animOffset/3), 0x0000);
  } else if (animTime<1000) {
    gmcBlit(display, attackSprites[0][1], attackGfxSlot[0][1], 200+16, 50+32, 0x0000);
  } else if (animTime<1500) {
    int16_t animOffset = (1500-animTime) / 8;
    gmcBlit(display, attackSprites[0][0], attackGfxSlot[0][0], 200+11+((animTime/250)% 3)*5, 50+32-animOffset, 0x0000);
  } else {
    gmcBlit(display, attackSprites[0][0], attackGfxSlot[0][0], 200+11+((animTime/250)% 3)*5, 50+32, 0x0000);
  }
  return 0;
}

uint8_t attackFunction_rareCandy(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    if (blowData->lastBlowStatus == LAST_BLOW_FAILED) {
      return DRAW_PLAYER_ALIVE | DRAW_ENEMY_DODGE;
    } else if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
      return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
    } else {
      return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
    }
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  if (animTime<1000) {
    int16_t animOffset = (1000-animTime) / 7;
    gmcBlit(display, attackSprites[0][0], attackGfxSlot[0][0], 200+16-animOffset, 50+32+(animOffset/3), 0x0000);
  } else {
    gmcBlit(display, attackSprites[0][0], attackGfxSlot[0][0], 200+11+((animTime/250)% 3)*5, 50+32, 0x0000);
  }
  return 0;
}

uint8_t attackFunction_ember(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    return attackDodgeBoilerplate(blowData, playerIsAttacking);
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  uint8_t animCount = _max(1, playerIsAttacking ? playerMonsterData.attack.animFrames : enemyMonsterData.attack.animFrames);
  uint16_t msPerAnimFrame = _max(1, 2000 / animCount);
  uint8_t animFrame = animCount - 1 - _min(animCount - 1, animTime / msPerAnimFrame);
  if (playerIsAttacking) {
    if (animTime<1000) {
      int16_t animOffset = (1000-animTime) / 7;
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+16-animOffset, 50+32+(animOffset/3), 0x0000);
    } else {
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+6+((animTime/250)% 3)*10, 50+32, 0x0000);
    }
  } else {
    if (animTime<1000) {
      int16_t animOffset = (1000-animTime) / 7;
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50+16+animOffset, 100+32-(animOffset/3), 0x0000);
    } else {
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50 + 6 + ((animTime / 250) % 3) * 10, 100+32, 0x0000);
    }
  }
  return 0; // On draw==true, the return value is ignored;
}

uint8_t attackFunction_throwFastAnim(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    return attackDodgeBoilerplate(blowData, playerIsAttacking);
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  uint8_t animCount = _max(1, playerIsAttacking ? playerMonsterData.attack.animFrames : enemyMonsterData.attack.animFrames);
  uint8_t animFrame = (animTime / 100) % animCount;
  if (playerIsAttacking) {
    if (animTime<1000) {
      int16_t animOffset = (1000-animTime) / 7;
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+16-animOffset, 50+32+(animOffset/3), 0x0000);
    } else {
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+6+((animTime/250)% 3)*10, 50+32, 0x0000);
    }
  } else {
    if (animTime<1000) {
      int16_t animOffset = (1000-animTime) / 7;
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50+16+animOffset, 100+32-(animOffset/3), 0x0000);
    } else {
      gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50 + 6 + ((animTime / 250) % 3) * 10, 100+32, 0x0000);
    }
  }
  return 0; // On draw==true, the return value is ignored;
}

uint8_t attackFunction_scratch(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    return attackDodgeBoilerplate(blowData, playerIsAttacking);
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  uint8_t animCount = _max(1, playerIsAttacking ? playerMonsterData.attack.animFrames : enemyMonsterData.attack.animFrames);
  uint8_t animFrame = (animTime / 100) % animCount;
  if (playerIsAttacking) {
    gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+6+((animTime/250)% 3)*10, 50+32, 0x0000);
  } else {
    gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50 + 6 + ((animTime / 250) % 3) * 10, 100+32, 0x0000);
  }
  return 0; // On draw==true, the return value is ignored;
}

uint8_t attackFunction_lightning(DISPLAY_T* display, BlowData* blowData, bool playerIsAttacking, int32_t animTime, bool draw) {
  if (!draw) {
    return attackDodgeBoilerplate(blowData, playerIsAttacking);
  }
  if (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW) {
    return DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }
  uint8_t animCount = _max(1, playerIsAttacking ? playerMonsterData.attack.animFrames : enemyMonsterData.attack.animFrames);
  uint8_t animFrame = (animTime / 100) % animCount;
  if (playerIsAttacking) {
    gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 200+16, 50+16, 0x0000);
  } else {
    gmcBlit(display, attackSprites[!playerIsAttacking][animFrame], attackGfxSlotAt(!playerIsAttacking, animFrame), 50+16, 100+16, 0x0000);
  }
  return 0; // On draw==true, the return value is ignored;
}

static void loadAttackSprites(AttackData* attack, uint8_t slot) {
  Serial.print("Loading attack ");
  Serial.print(attack->identifier);
  Serial.print(" into slot ");
  Serial.println(slot);
  if (loadedAttacks[slot] == attack->identifier) {
    Serial.print("Attack ");
    Serial.print(attack->identifier);
    Serial.print(" already loaded into slot ");
    Serial.print(slot);
    Serial.println(".");
    return;
  }
  loadedAttacks[slot] = attack->identifier;
  TFT_eSprite* attackSpriteRefs[] = {
    &attackSprites[slot][0],
    &attackSprites[slot][1],
    &attackSprites[slot][2],
    &attackSprites[slot][3],
    &attackSprites[slot][4],
    &attackSprites[slot][5],
    &attackSprites[slot][6],
    &attackSprites[slot][7],
  };
  loadBmpAnim(attackSpriteRefs, monsterCatcherGamePath + attack->imagePath, attack->animFrames, slot==1 ? FLIPPED_H : 0);
  gmcLoadAttackGfx(slot, monsterCatcherGamePath + attack->imagePath, attack->animFrames, slot==1 ? FLIPPED_H : 0);
}

static void loadAttackSprites(String attackId, uint8_t slot, String* errorMessage) {
  AttackData attackData;
  loadAttackData(monsterCatcherGameIniPath, &attackData, attackId, errorMessage);
  if (!errorMessage->isEmpty()) {
    return;
  }
  loadAttackSprites(&attackData, slot);
}

static void drawCombat(DISPLAY_T* display, BlowData* blowData, uint8_t numberOfAttacks, AttackFunctionType attackFunctions[], bool isCatch, bool drawPlayerHpBar, String* errorMessage) {
  bool isPlayerTurn = !(blowData->blowCount % 2);
  uint8_t currentAttackFunction = blowData->blowCount % numberOfAttacks;
  uint8_t drawCombattantSprites;
  int32_t animTime = ((int32_t)blowData->ms) - ((int32_t)blowData->blowEndMs);
  if (attackFunctions[currentAttackFunction] != NULL && (blowData->blowEndMs > 0)) {
    uint8_t attackFunctionId = (blowData->lastBlowStatus==LAST_BLOW_FAILED ? blowData->blowCount + 1 : blowData->blowCount) % numberOfAttacks;
    drawCombattantSprites = attackFunctions[attackFunctionId](display, blowData, isPlayerTurn, animTime, false);
  } else {
    drawCombattantSprites = DRAW_PLAYER_ALIVE | DRAW_ENEMY_ALIVE;
  }

  uint8_t playerAnimSprite = isCatch ? _min(3, animTime / 100) : 0;

  uint16_t hpPerFail = 100 / 10;
  uint16_t hp = 100 - hpPerFail * blowData->fails;
  if (hp<=0 && (animTime >= 2000 || blowData->lastBlowStatus == NEW_BLOW)) {
      hp = 100;
      blowData->fails = 0;
      loadMonsterData(monsterCatcherGameIniPath, &playerMonsterData, getRandomPreviouslyCaughtMonster(), errorMessage);
      TFT_eSprite* playerSpriteRefs[] = { // Reload player anim at the beginning of the round
        &playerSprite[0],
        &playerSprite[1]
      };
      loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + playerMonsterData.imagePath, 1, 0);
      gmcLoadPlayerGfx(monsterCatcherGamePath + playerMonsterData.imagePath, 1, 0);
      loadAttackSprites(&(playerMonsterData.attack), 0);
      savePlayerMonsterId();
  }
  if (hp<=0) {
    int16_t yOffset = _min(150, animTime / 3);
    gmcBlit(display, playerSprite[playerAnimSprite], playerGfxSlot[playerAnimSprite], 50, 100 + yOffset, -1);
  } else if (drawCombattantSprites & DRAW_PLAYER_ALIVE || (drawCombattantSprites & DRAW_PLAYER_DODGE && animTime >= 2000)) {
    gmcBlit(display, playerSprite[playerAnimSprite], playerGfxSlot[playerAnimSprite], 50, 100, -1);
  } else if (drawCombattantSprites & DRAW_PLAYER_DODGE) {
    int16_t xOffset = _min(50, animTime / 10);
    gmcBlit(display, playerSprite[playerAnimSprite], playerGfxSlot[playerAnimSprite], 50 - xOffset, 100, -1);
  }
  if (drawPlayerHpBar) {
    drawProgressBar(display, _max(1, 100 - hpPerFail * blowData->fails), 100, 10, 158, 100, 10);
  }

  /*if ((drawCombattantSprites & DRAW_PLAYER_DEAD) || (altKillBitmap == NULL && drawCombattantSprites & DRAW_PLAYER_ALTERNATE)) {
    drawBitmap(display, 1, GAME_DRAW_Y, explosion_bmp);
  }
  if (altKillBitmap != NULL && drawCombattantSprites & DRAW_PLAYER_ALTERNATE) {
    drawBitmap(display, 1, GAME_DRAW_Y, altKillBitmap);
  }*/
  if (drawCombattantSprites & DRAW_ENEMY_ALIVE || (drawCombattantSprites & DRAW_ENEMY_DODGE && animTime >= 2000)) {
    gmcBlit(display, enemySprite[(blowData->ms / 500) % 2], enemyGfxSlot[(blowData->ms / 500) % 2], 200, 50, -1);
  } else if (drawCombattantSprites & DRAW_ENEMY_DODGE) {
    int16_t xOffset = _min(50, animTime / 10);
    gmcBlit(display, enemySprite[(blowData->ms / 500) % 2], enemyGfxSlot[(blowData->ms / 500) % 2], 200 + xOffset, 50, -1);
  }
  if (monsterLevels[enemyMonsterData.id] > 0) {
    gmcBlit(display, ballCaughtIndicator, ballGfxSlot, 190, 32, -1);
  }
  display->setCursor(200, 33);
  display->setTextSize(2);
  display->print(enemyMonsterData.name);
  if (gfxChromeRecord3D) {
    // print() draws at the raw cursor ignoring datum; L_BASELINE nets the
    // gfxDrawString free-font baseline shift to zero (the printShaded pattern,
    // [shaded]-proven). Size mirrors the setTextSize(2) the fork path runs.
    gfx2d::gfxRecText(gfx2d::gfx2dAppRecorder(), gfx2d::GFX2D_LAYER_UNDER,
                      enemyMonsterData.name.c_str(), 200, 33, spr.textcolor,
                      spr.textsize, L_BASELINE);
  }
  uint16_t hpPerCycle = 100 / blowData->totalBlowCount;
  drawProgressBar(display, hpPerCycle*2*((blowData->totalBlowCount-blowData->blowCount + 1)/2), 100, 200, 20, 100, 10);
  /*if (drawCombattantSprites & DRAW_ENEMY_DEAD || (altKillBitmap == NULL && drawCombattantSprites & DRAW_ENEMY_ALTERNATE)) {
    drawBitmap(display, SCREEN_WIDTH-1, GAME_DRAW_Y, explosion_bmp, BITMAP_HRIGHT_ALIGN);
  }
  if (altKillBitmap != NULL && drawCombattantSprites & DRAW_ENEMY_ALTERNATE) {
    drawBitmap(display, SCREEN_WIDTH-1, GAME_DRAW_Y, altKillBitmap, BITMAP_HRIGHT_ALIGN);
  }*/
  if (attackFunctions[currentAttackFunction] != NULL && (blowData->blowEndMs > 0)) {
    attackFunctions[blowData->blowCount % numberOfAttacks](display, blowData, isPlayerTurn, animTime, true);
  }
}

static void loadPlayerMonsterId(String* errorMessage) {
  uint8_t read = 0;
  read = prefs.getInt("playerMonsterId", 1);
  Serial.print(F("Loaded monster ID: "));
  Serial.println(read);
  loadMonsterData(monsterCatcherGameIniPath, &playerMonsterData, (uint16_t)_max(1, read % (monsterCount+1)), errorMessage);
  Serial.print(F("Corrected to: "));
  Serial.println(playerMonsterData.id);
}

static void savePlayerMonsterId() {
  Serial.print(F("Saving monster id: "));
  Serial.println(playerMonsterData.id);
  if (monsterLevels[playerMonsterData.id] == 0) {
    monsterLevels[playerMonsterData.id] = 1;
    prefs.putBytes("levels", monsterLevels, maxMonsterCount);
  }
  prefs.putInt("playerMonsterId", playerMonsterData.id);
}

// Monster Combat game
void drawLongBlowGame_monsterCatcher(DISPLAY_T* display, BlowData* blowData, String* errorMessage) {
  static int32_t lastTaskMonsterSelected = -1;
  static int16_t caughtMonsters;
  if (playerMonsterData.id == 0) {
    loadPlayerMonsterId(errorMessage);
  }
  uint32_t currentTaskNumber = blowData->taskNumber + blowData->cycleNumber*blowData->cycleNumber;
  if (enemyMonsterData.id == 0 || currentTaskNumber > lastTaskMonsterSelected) {
    caughtMonsters = countMonstersCaught();
    TFT_eSprite* playerSpriteRefs[] = { // Reload player anim at the beginning of the round
      &playerSprite[0],
      &playerSprite[1]
    };
    loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + playerMonsterData.imagePath + "/back.bmp", 1, 0);
    gmcLoadPlayerGfx(monsterCatcherGamePath + playerMonsterData.imagePath + "/back.bmp", 1, 0);
    loadAttackSprites(&(playerMonsterData.attack), 0);

    lastTaskMonsterSelected = currentTaskNumber;
    Serial.print(F("Choosing new enemy: "));
    loadMonsterData(monsterCatcherGameIniPath, &enemyMonsterData, getRandomMonsterId(monsterCatcherGameIniPath, errorMessage), errorMessage);
    Serial.println(enemyMonsterData.id);
    TFT_eSprite* enemySpriteRefs[] = {
      &enemySprite[0],
      &enemySprite[1]
    };
    loadBmpAnim(enemySpriteRefs, monsterCatcherGamePath + enemyMonsterData.imagePath + "/anim_front.bmp", 2);
    gmcLoadEnemyGfx(monsterCatcherGamePath + enemyMonsterData.imagePath + "/anim_front.bmp", 2);
    loadAttackSprites(&(enemyMonsterData.attack), 1);
  }
  AttackFunctionType attackFunctions[2];
  attackFunctions[0] = playerMonsterData.attack.attackFunction;
  attackFunctions[1] = enemyMonsterData.attack.attackFunction;
  drawCombat(display, blowData, 2, attackFunctions, false, true, errorMessage);
  display->setTextSize(2);
  display->setCursor(230, 200);
  if (caughtMonsters<100) {
    display->print(" ");
  }
  if (caughtMonsters<10) {
    display->print(" ");
  }
  display->print(caughtMonsters);
  display->print("/");
  display->print(monsterCount);
  display->setTextSize(1);
  display->drawString("gefangen", 240, 220);
  if (gfxChromeRecord3D) {
    // The sequential size-2 print() pieces collapse to one string at the raw
    // cursor — print() ignores datum, so L_BASELINE nets the gfxDrawString
    // baseline shift to zero (the printShaded pattern); "gefangen" mirrors a
    // drawString call and keeps the live datum. Sizes mirror the setTextSize
    // calls the fork path runs above.
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    String counter;
    if (caughtMonsters<100) {
      counter += " ";
    }
    if (caughtMonsters<10) {
      counter += " ";
    }
    counter += String(caughtMonsters);
    counter += "/";
    counter += String(monsterCount);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, counter.c_str(), 230, 200,
                      spr.textcolor, 2, L_BASELINE);
    gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_UNDER, "gefangen", 240, 220,
                      spr.textcolor, 1, spr.textdatum);
  }
}


void drawEqualBlowGame_monsterCatcher(DISPLAY_T* display, BlowData* blowData, String* errorMessage) {
  int32_t animTime = ((int32_t)blowData->ms) - ((int32_t)blowData->blowEndMs);
  if (blowData->blowCount <= blowData->totalBlowCount-3 && animTime<2000) {
    drawLongBlowGame_monsterCatcher(display, blowData, errorMessage);
  } else if (blowData->blowCount <= blowData->totalBlowCount-2) {
    drawLongBlowGame_monsterCatcher(display, blowData, errorMessage);
  } else {
    drawShortBlowGame_monsterCatcher(display, blowData, errorMessage);
  }
}

// Monster Catching/Evolving game
void drawShortBlowGame_monsterCatcher(DISPLAY_T* display, BlowData* blowData, String* errorMessage) {
  static int8_t catchCheckForTask = -1;
  static int8_t catchCheckForBlow = -1;
  static uint16_t playerEvolutionTarget;
  static bool catchMonsterModeEvolution = false;

  int32_t currentTaskNumber = blowData->taskNumber + blowData->cycleNumber*blowData->cycleNumber;

  if (currentTaskNumber > catchCheckForTask) { // Init task
    Serial.println("Init new task");
    bool enemyCanBeCaught = enemyMonsterData.isBasicMonster;
    playerEvolutionTarget = playerMonsterData.evolvesTo;
    TFT_eSprite* playerSpriteRefs[] = {
      &playerSprite[0],
      &playerSprite[1],
      &playerSprite[2],
      &playerSprite[3],
    };
    loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2);
    gmcLoadPlayerGfx(monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2, 0);
    if (playerEvolutionTarget != 0 && enemyCanBeCaught) {
      while (touch.pressed()) {
        vTaskDelay(1); // watchdog
      }
      while (true) {
        // Transitional: the selection modal self-presents complete frames on
        // spr (fill + pushSpriteFast) — it owns its present path, so it stays
        // legacy until the frame buffers retire. The recorded frame that
        // follows strip-presents over its last frame.
        display->fillSprite(TFT_BLACK);
        display->fillRect(15,55,130,130,TFT_BLUE);
        playerSprite[(blowData->ms/250) % 2].pushToSprite(display, 48, 88);
        display->fillRect(160,55,130,130,TFT_BLUE);
        enemySprite[(blowData->ms/250) % 2].pushToSprite(display, 193, 88);
        display->pushSpriteFast(0,0);
        if (touch.pressed()) {
          Serial.println("Touch pressed");
          if (isTouchInZone(15,55,130,130)) {
            Serial.println("Selection Evolution");
            catchMonsterModeEvolution = true;
            break;
          } else if (isTouchInZone(145,55,130,130)) {
            Serial.println("Selection Catch");
            catchMonsterModeEvolution = false;
            break;
          }
        }
        vTaskDelay(1); // watchdog
      }
    } else if (playerEvolutionTarget != 0) {
      Serial.println("Defaulting to evolution");
      catchMonsterModeEvolution = true;
    } else {
      Serial.println("Defaulting to catch");
      if (!enemyCanBeCaught) {
        Serial.println("Missingno!");
        loadMonsterData(monsterCatcherGameIniPath, &enemyMonsterData, 0, errorMessage); //MissingNo easteregg if player cannot evolve and enemy cannot be caught.
      }
      catchMonsterModeEvolution = false;
    }
    if (catchMonsterModeEvolution) {
      enemyMonsterData = playerMonsterData;
      loadAttackSprites(ATTACK_IDENTIFIER_RARE_CANDY, 0, errorMessage);
    } else {
      loadAttackSprites(ATTACK_IDENTIFIER_CATCH_BALL, 0, errorMessage);
    }
    loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + TRAINER_ANIM_PATH, 4);
    gmcLoadPlayerGfx(monsterCatcherGamePath + TRAINER_ANIM_PATH, 4, 0);
    TFT_eSprite* enemySpriteRefs[] = {
      &enemySprite[0],
      &enemySprite[1]
    };
    loadBmpAnim(enemySpriteRefs, monsterCatcherGamePath + enemyMonsterData.imagePath + "/anim_front.bmp", 2);
    gmcLoadEnemyGfx(monsterCatcherGamePath + enemyMonsterData.imagePath + "/anim_front.bmp", 2);
  }

  if (catchCheckForBlow && blowData->blowCount == blowData->totalBlowCount) {
      catchCheckForBlow = blowData->blowCount;
      if (catchMonsterModeEvolution) {
        loadMonsterData(monsterCatcherGameIniPath, &playerMonsterData, playerEvolutionTarget, errorMessage);
      } else {
        if (enemyMonsterData.id==0) {
          while (!enemyMonsterData.isBasicMonster) {
            loadMonsterData(monsterCatcherGameIniPath, &enemyMonsterData, getRandomMonsterId(monsterCatcherGameIniPath, errorMessage), errorMessage);
            vTaskDelay(1); // watchdog
          }
        }
        loadMonsterData(monsterCatcherGameIniPath, &playerMonsterData, enemyMonsterData.id, errorMessage);
      }
      savePlayerMonsterId();
      TFT_eSprite* playerSpriteRefs[] = {
        &playerSprite[0],
        &playerSprite[1]
      };
      loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2);
      gmcLoadPlayerGfx(monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2, 0);
    }

  if (blowData->blowCount == blowData->totalBlowCount) { // If is monster evolution, display evolved monster on last round
    gmcBlit(display, playerSprite[(blowData->ms/250)%2], playerGfxSlot[(blowData->ms/250)%2], SCREEN_WIDTH/2-16, SCREEN_HEIGHT/2-16, 0x0000);
    return;
  }

  catchCheckForTask = currentTaskNumber;
  AttackFunctionType attackFunctions[1];
  if (catchMonsterModeEvolution) {
    attackFunctions[0] = attackFunction_rareCandy;
  } else {
    attackFunctions[0] = attackFunction_catch;
  }
  drawCombat(display, blowData, 1, attackFunctions, true, false, errorMessage);
}

static void loadBushes(uint8_t nr) {
  Serial.print("Loading bushes ");
  Serial.println(nr);
  for (int8_t i = 0; i<4; i++) {
    String setNr = String(nr);
    String filePath = String(i+1);
    filePath = monsterCatcherGamePath + "gfx/safari/Bush" + setNr + "_" + filePath + ".bmp";
    loadBmp(&safariBushSprite[i], filePath);
    if (bushGfxSlot[i] >= 0) {
      gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(bushGfxSlot[i]), filePath.c_str(), 0, 0x0000);
    }
  }
}

// Safari Zone game
void drawTrampolineGame_monsterCatcher(DISPLAY_T* display, JumpData* jumpData, String* errorMessage) {
  static int16_t jumpCountLoaded = -1;
  static bool winLoaded = false;
  if (!winLoaded && jumpData->msLeft<0) {
    Serial.println("Win hit");
    winLoaded = true;
    loadMonsterData(monsterCatcherGameIniPath, &playerMonsterData, getSafariMonster(monsterCatcherGameIniPath,_min(3, 1 + (jumpData->jumpCount / 100)), errorMessage), errorMessage);
    TFT_eSprite* playerSpriteRefs[] = {
      &playerSprite[0],
      &playerSprite[1],
      &playerSprite[2],
      &playerSprite[3],
    };
    savePlayerMonsterId();
    loadBmpAnim(playerSpriteRefs, monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2);
    gmcLoadPlayerGfx(monsterCatcherGamePath + playerMonsterData.imagePath + "/anim_front.bmp", 2, 0);
  }
  if (jumpData->msLeft<0) {
    gmcBlit(display, playerSprite[(jumpData->ms/250)%2], playerGfxSlot[(jumpData->ms/250)%2], SCREEN_WIDTH/2-16, SCREEN_HEIGHT/2-16, 0x0000);
    return;
  }
  if (jumpData->jumpCount>jumpCountLoaded) {
    Serial.println("Loading new bushes");
    jumpCountLoaded += 50;
    loadBushes(_min(10,_max(1,1+(jumpData->jumpCount/50))));
  }
  int16_t bushYShift = jumpData->currentlyJumping ? 10*((jumpData->ms / 500) % 2) : 0;
  gmcBlit(display, safariBushSprite[0], bushGfxSlot[0], 180, 80 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[0], bushGfxSlot[0], 80, 80 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[1], bushGfxSlot[1], 120, 101 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[2], bushGfxSlot[2], 170, 123 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[3], bushGfxSlot[3], 115, 141 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[3], bushGfxSlot[3], 100, 141 + bushYShift, 0x00);
  gmcBlit(display, safariBushSprite[3], bushGfxSlot[3], 200, 141 + bushYShift, 0x00);
}


void drawInhalationGame_monsterCatcher(DISPLAY_T* display, BlowData* blowData, String* errorMessage) {
  // Not implemented
}

void drawInhalationBlowGame_monsterCatcher(DISPLAY_T* display, BlowData* blowData, String* errorMessage) {
  // Not implemented
}

void initGames_monsterCatcher(String gamePath, GameConfig* gameConfig, String* errorMessage) {
  Serial.print("Game path: ");
  Serial.println(gamePath);
  monsterCatcherGamePath = gamePath;
  monsterCatcherGameIniPath = gamePath + "gameconfig.ini";
  allocMonsterGfxSlots();

  for (int8_t i=0;i<2;i++) {
    attackSprites[i] = (TFT_eSprite*) heap_caps_malloc(sizeof(TFT_eSprite) * ATTACK_SPRITE_NUMBER, MALLOC_CAP_SPIRAM);
    if (attackSprites[i] == NULL) {
      Serial.println("Failed to allocate attack sprites in PSRAM!");
      checkFailWithMessage("Failed to allocate attack sprites in PSRAM!");
      return;
    }

    for (size_t j = 0; j < ATTACK_SPRITE_NUMBER; ++j) {
      new (&attackSprites[i][j]) TFT_eSprite(&tft); 
    }
  }

  maxMonsterCount = getMaxMonsterCount(monsterCatcherGameIniPath, errorMessage);
  monsterCount = getMonsterCount(monsterCatcherGameIniPath, errorMessage);
  monsterLevels = (uint8_t*)calloc(maxMonsterCount, sizeof(uint8_t));
  setGamePrefsNamespace(gameConfig->prefsNamespace.c_str());
  if (prefs.getBytes("levels", monsterLevels, maxMonsterCount) == 0) {
    for (int16_t i=0; i<maxMonsterCount; i++) {
      monsterLevels[i] = 0;
    }
    monsterLevels[1] = 1;
  }
  for (int8_t i=0; i<4; i++) {
    playerSprite[i].createSprite(64, 64);
    playerSprite[i].setColorDepth(16); //redundant
  }
  for (int8_t i=0; i<2; i++) {
    enemySprite[i].createSprite(64, 64);
    enemySprite[i].setColorDepth(16); //redundant
    for (int8_t j = 0; j<ATTACK_SPRITE_NUMBER; j++) {
      attackSprites[i][j].createSprite(32,32);
    }
  }
  safariBushSprite[0].createSprite(124,96);
  safariBushSprite[1].createSprite(104,75);
  safariBushSprite[2].createSprite(75,58);
  safariBushSprite[3].createSprite(59,40);
  for (int8_t i = 0; i<4; i++) {
    safariBushSprite[i].setColorDepth(16);
  }
  loadBushes(1);
  ballCaughtIndicator.createSprite(7,7);
  ballCaughtIndicator.setColorDepth(16);
  loadBmp(&ballCaughtIndicator, monsterCatcherGamePath + "gfx/interface/ball_caught_indicator.bmp");
  if (ballGfxSlot >= 0) {
    gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(ballGfxSlot),
                            (monsterCatcherGamePath + "gfx/interface/ball_caught_indicator.bmp").c_str(),
                            0, 0x0000);
  }
}

bool displayProgressionMenu_monsterCatcher(DISPLAY_T* display, String* errorMessage) {
  // TODO: display a paginized view of pokemon
  return false;
}