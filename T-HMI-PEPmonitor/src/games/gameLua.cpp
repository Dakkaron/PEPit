#include "gameLua.h"
#include "constants.h"
#include <esp_timer.h>
#include "hardware/sdHandler.h"
#include "hardware/gfxHandler.hpp"
#include "hardware/higherLevelGfxHandler.hpp"
#include "engine3d.hpp"
#include "gfx2d.hpp"
#include "hardware/prefsHandler.h"
#include "hardware/joystickHandler.h"

static String luaGamePath;
lua_State* luaState;

GfxContext* luaFramebuffer = nullptr;
GfxContext* luaDisplay = nullptr;
bool luaProgressionMenuRunning;
bool luaWinScreenRunning;
bool luaStrictMode = false;
bool luaCacheGameCode = false;
static GameConfig gameConfig;

/* Frame-order layer mapping (spec 4.6): the Lua API has no layer argument,
 * so 2D recorded before RenderWorld() is UNDER (below the 3D world), after
 * it is OVER (HUD over the world). */
static bool gLuaWorld3DRendered = false;

static uint8_t luaGfxLayer() {
  return gLuaWorld3DRendered ? gfx2d::GFX2D_LAYER_OVER : gfx2d::GFX2D_LAYER_UNDER;
}

/* Offscreen draw target (SetDrawTargetSprite): gfx2d sprite pixels drawn
 * immediately (pre-render — never recorded into the frame stream). Screen
 * draws always record, so the immediate path only ever targets the offscreen
 * sprite. */
static bool gLuaOffscreen = false;
static gfx2d::Target gLuaOffscreenTarget;
static int16_t gLuaOffscreenSprite = -1;

static gfx2d::Target luaCurrentTarget() {
  return gLuaOffscreenTarget;
}

static void luaFrameStart() {
  gLuaWorld3DRendered = false;
  gLuaOffscreen = false;
  gLuaOffscreenSprite = -1;
  // Spec 4.6: 4096-command budget; pools >2 KB land in PSRAM on device
  // (CONFIG_SPIRAM_USE_MALLOC, ALWAYSINTERNAL=2048). The pool stays attached
  // across frames — freeing + reallocating 112 KB per frame is pure churn;
  // the reset below clears the list each frame.
  gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024);
  gfx2d::gfxRecorderReset(gfx2d::gfx2dAppRecorder());
}

// Times the per-frame game-script run for the engine3d "other" breakdown
// (W3D_PART_SCRIPT). The script is compile-cached, so this is pure VM time and
// includes the RenderWorld call.
static void runTimedGameScript(const String& path) {
  int64_t t0 = esp_timer_get_time();
  lua_dofile(path);
  addWorld3DPartUs3D(W3D_PART_SCRIPT, (int32_t)(esp_timer_get_time() - t0));
}

RoadColors roadColors;
RoadDrawFlags roadDrawFlags;
RoadDimensions roadDimensions;

#define SPRITE_COUNT_LIMIT 200

struct SpriteMetadata {
  uint32_t frameW;
  uint32_t frameH;
  int32_t maskingColor;
};

static SpriteMetadata spriteMetadata[SPRITE_COUNT_LIMIT];


/* Firmware road structs -> gfx2d mirrors (field-for-field; gfx2d stays
 * firmware-free). */
static void luaRoadColorsCopy(gfx2d::Gfx2DRoadColors& g) {
  g.pavementA = roadColors.pavementA; g.pavementB = roadColors.pavementB;
  g.embankmentA = roadColors.embankmentA; g.embankmentB = roadColors.embankmentB;
  g.grassA = roadColors.grassA; g.grassB = roadColors.grassB;
  g.wallA = roadColors.wallA; g.wallB = roadColors.wallB;
  g.railA = roadColors.railA; g.railB = roadColors.railB;
  g.lamp = roadColors.lamp; g.mountain = roadColors.mountain;
  g.centerLine = roadColors.centerLine; g.sky = roadColors.sky;
}
static void luaRoadFlagsCopy(gfx2d::Gfx2DRoadDrawFlags& g) {
  g.drawMountain = roadDrawFlags.drawMountain;
  g.drawLamps = roadDrawFlags.drawLamps;
  g.drawRails = roadDrawFlags.drawRails;
  g.drawCenterLine = roadDrawFlags.drawCenterLine;
  g.drawTunnelDoors = roadDrawFlags.drawTunnelDoors;
}
static void luaRoadDimsCopy(gfx2d::Gfx2DRoadDimensions& g) {
  g.roadWidth = roadDimensions.roadWidth;
  g.embankmentWidth = roadDimensions.embankmentWidth;
  g.centerlineWidth = roadDimensions.centerlineWidth;
  g.railingDistance = roadDimensions.railingDistance;
  g.railingHeight = roadDimensions.railingHeight;
  g.railingThickness = roadDimensions.railingThickness;
  g.lampHeight = roadDimensions.lampHeight;
}


static String findScriptRedirectPath(char* input) {
  String scriptString = String(input);
  scriptString.trim();
  if (scriptString.indexOf("\n")!=-1 || scriptString.indexOf(";")!=-1 || scriptString.indexOf("\r")!=-1) {
    return String(""); // Not a one-line redirect
  }
  if (!scriptString.startsWith("RunScript(\"") || !scriptString.endsWith("\")")) {
    return String("");
  }
  String redirectPath = scriptString.substring(11, scriptString.length()-2);
  if (redirectPath.indexOf("\"")!=-1) {
    return String("");
  }
  
  return luaGamePath + redirectPath;
}

String lua_dofile(const String path, bool dontCache) {
  static char* script[10];
  static String cachedPath[10];
  static int compiledRef[10] = {LUA_NOREF, LUA_NOREF, LUA_NOREF, LUA_NOREF, LUA_NOREF,
                                LUA_NOREF, LUA_NOREF, LUA_NOREF, LUA_NOREF, LUA_NOREF};
  String result;
  gLuaOffscreen = false;       // each script run starts on the screen target
  gLuaOffscreenSprite = -1;
  int cacheSlot = -1;
  if (luaCacheGameCode && !dontCache) {
    //Serial.println("Caching enalbed");
    for (int i=0;i<10;i++) {
      if (cachedPath[i] == path) {
        cacheSlot = i;
        //Serial.println("Found cached script "+path+" in slot "+String(cacheSlot));
        break;
      }
    }
    if (cacheSlot == -1) {
      for (int i=0;i<10;i++) {
        if (cachedPath[i].isEmpty()) {
          cacheSlot = i;
          //Serial.println("Caching script "+path+" in slot "+String(cacheSlot));
          
          Serial.print("Collect garbage before caching script, free RAM before: ");
          Serial.println(ESP.getFreeHeap());
          lua_gc(luaState, LUA_GCCOLLECT, 0);
          Serial.print("Free RAM after: ");
          Serial.println(ESP.getFreeHeap());
          
          if (script[cacheSlot] != nullptr) {
            free(script[cacheSlot]);
          }
          if (compiledRef[cacheSlot] != LUA_NOREF) {
            luaL_unref(luaState, LUA_REGISTRYINDEX, compiledRef[cacheSlot]);
            compiledRef[cacheSlot] = LUA_NOREF;
          }
          script[cacheSlot] = readFileToNewPSBuffer(path.c_str());
          cachedPath[cacheSlot] = path;
          if (script[cacheSlot] == nullptr) {
            result = "Failed to load lua script "+path;
            return result;
          }
          break;
        }
      }
    }
    if (cacheSlot == -1) {
      //Serial.println("Cache full, removing oldest script "+cachedPath[0]);
      for (int i=0;i<9;i++) {
        if (script[i] != nullptr) {
          free(script[i]);
        }
        script[i] = script[i+1];
        cachedPath[i] = cachedPath[i+1];
        compiledRef[i] = compiledRef[i+1]; // registry refs are slot independent
      }
      if (script[9] != nullptr) {
        free(script[9]);
        script[9] = nullptr;
      }
      if (compiledRef[9] != LUA_NOREF) {
        luaL_unref(luaState, LUA_REGISTRYINDEX, compiledRef[9]);
        compiledRef[9] = LUA_NOREF;
      }
      cacheSlot = 9;
      script[cacheSlot] = readFileToNewPSBuffer(path.c_str());
      cachedPath[cacheSlot] = path;
      if (script[cacheSlot] == nullptr) {
        result = "Failed to load lua script "+path;
        return result;
      }
    }
    if (compiledRef[cacheSlot] != LUA_NOREF) {
      lua_rawgeti(luaState, LUA_REGISTRYINDEX, compiledRef[cacheSlot]);
      if (lua_pcall(luaState, 0, LUA_MULTRET, 0)) {
        result = "# lua error:\n" + String(lua_tostring(luaState, -1));
        lua_pop(luaState, 1);
        Serial.println("Error in lua file "+path+": " + result);
        if (luaStrictMode) {
          checkFailWithMessage("Error in lua file "+path+": " + result);
        }
      }
      return result;
    }
    if (script[cacheSlot] == nullptr) {
      script[cacheSlot] = readFileToNewPSBuffer(path.c_str());
      if (script[cacheSlot] == nullptr) {
        result = "Failed to load lua script "+path;
        return result;
      }
    }
    String redirectPath = findScriptRedirectPath(script[cacheSlot]);
    if (!redirectPath.isEmpty()) {
      result = lua_dofile(redirectPath);
      free(script[cacheSlot]);
      script[cacheSlot] = nullptr;
      return result;
    }
    if (luaL_loadstring(luaState, script[cacheSlot])) {
      result = "# lua error:\n" + String(lua_tostring(luaState, -1));
      lua_pop(luaState, 1);
      Serial.println("Error in lua file "+path+": " + result);
      if (luaStrictMode) {
        checkFailWithMessage("Error in lua file "+path+": " + result);
      }
      free(script[cacheSlot]);
      script[cacheSlot] = nullptr;
      return result;
    }
    // A failed compile stores NOREF, so the next frame retries from disk.
    compiledRef[cacheSlot] = luaL_ref(luaState, LUA_REGISTRYINDEX);
    free(script[cacheSlot]);
    script[cacheSlot] = nullptr;
    lua_rawgeti(luaState, LUA_REGISTRYINDEX, compiledRef[cacheSlot]);
    if (lua_pcall(luaState, 0, LUA_MULTRET, 0)) {
      result = "# lua error:\n" + String(lua_tostring(luaState, -1));
      lua_pop(luaState, 1);
      Serial.println("Error in lua file "+path+": " + result);
      if (luaStrictMode) {
        checkFailWithMessage("Error in lua file "+path+": " + result);
      }
    }
    return result;
  } else {
    //Serial.println("Caching disabled");
    // Slot 0 is shared with the cache — release whatever pair it held before
    // reusing it, otherwise cachedPath[0] keeps matching a freed script buffer.
    if (script[0] != nullptr) {
      free(script[0]);
      script[0] = nullptr;
    }
    cachedPath[0] = "";
    script[0] = readFileToNewPSBuffer(path.c_str());
    cacheSlot = 0;
    if (script[cacheSlot] == nullptr) {
      result = "Failed to load lua script "+path;
      return result;
    }
  }
  String redirectPath = findScriptRedirectPath(script[cacheSlot]);
  if (!redirectPath.isEmpty()) {
    result = lua_dofile(redirectPath);
  } else if (luaL_dostring(luaState, script[cacheSlot])) {
    result = "# lua error:\n" + String(lua_tostring(luaState, -1));
    lua_pop(luaState, 1);
    Serial.println("Error in lua file "+path+": " + result);
    if (luaStrictMode) {
      checkFailWithMessage("Error in lua file "+path+": " + result);
    }
  }
  if (!luaCacheGameCode || dontCache) {
    if (script[cacheSlot] != nullptr) {
      free(script[cacheSlot]);
      script[cacheSlot] = nullptr;
    }
  }
  return result;
}

String lua_dofile(const String path) {
  return lua_dofile(path, false);
}


String lua_dostring(const char* script, String marker, bool strictMode) {
  String result;
  if (luaL_dostring(luaState, script)) {
    result += "# lua error:\n" + String(lua_tostring(luaState, -1));
    lua_pop(luaState, 1);
    Serial.println("Error in lua string: " + result + "\n(" + marker + ")");
    if (luaStrictMode) {
      checkFailWithMessage("Error in lua string: " + result + "\n(" + marker + ")");
    }
  }
  return result;
}

String lua_dostring(const char* script, String marker) {
  return lua_dostring(script, marker, luaStrictMode);
}


static int lua_wrapper_disableCaching(lua_State* luaState) {
  luaCacheGameCode = false;
  return 0;
}

static int lua_wrapper_serialPrint(lua_State* luaState) {
  Serial.print(luaL_checkstring(luaState, 1));
  return 0;
}


static int lua_wrapper_serialPrintln(lua_State* luaState) {
  Serial.println(luaL_checkstring(luaState, 1));
  return 0;
}

// Non-blocking serial command channel for agent/test control: drains the USB
// CDC rx buffer and returns the next complete line (without the newline), or
// nil when none is pending. Partial lines are kept across calls.
// File-scope so initGames_lua can drop a partial line between games.
static char luaSerialLine[192];
static uint32_t luaSerialLineLen = 0;

static int lua_wrapper_readSerial(lua_State* luaState) {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r' || luaSerialLineLen >= sizeof(luaSerialLine) - 1) {
      if (luaSerialLineLen == 0) continue; // skip stray/empty lines
      luaSerialLine[luaSerialLineLen] = 0;
      lua_pushstring(luaState, luaSerialLine);
      luaSerialLineLen = 0;
      // Buffer-full flush: the trigger char starts the fresh line instead of
      // being dropped along with the overlong one.
      if (c != '\n' && c != '\r') {
        luaSerialLine[luaSerialLineLen++] = c;
      }
      return 1;
    }
    luaSerialLine[luaSerialLineLen++] = c;
  }
  return 0;
}

static int lua_wrapper_runScript(lua_State* luaState) {
  String path = luaGamePath + luaL_checkstring(luaState, 1);
  lua_dofile(path);
  /*String script = readFileToString((path).c_str());
  if (script.isEmpty()) {
    Serial.println("Error: Failed to load script "+path);
    return 0;
  }
  String error = lua_dostring(script.c_str(), "runScript()", false);
  if (!error.isEmpty()) {
    Serial.println("Error in script " + path + ": " + error);
  }*/
  return 0;
}

static int lua_wrapper_loadSprite(lua_State* luaState) {
  Serial.print("Load BMP sprite ");
  String path = luaGamePath + luaL_checkstring(luaState, 1);
  Serial.println(path);
  int32_t options = luaL_optinteger(luaState, 2, 0);
  int32_t maskingColor = luaL_optinteger(luaState, 3, -1);

  Serial.print("Collect garbage before loading sprite, free RAM before: ");
  Serial.println(ESP.getFreeHeap());
  lua_gc(luaState, LUA_GCCOLLECT, 0);
  Serial.print("Free RAM after: ");
  Serial.println(ESP.getFreeHeap());

  int32_t slot = gfx2d::gfxSpriteFindFree();
  if (slot < 0) {
    Serial.println("Failed to find sprite slot for sprite "+path);
    if (luaStrictMode) {
      checkFailWithMessage("Failed to find sprite slot for sprite "+path);
    }
    lua_pushinteger(luaState, -1);
    return 1;
  }
  // gfx2d owns the pixels now. With no caller-supplied mask, pass 0x0000 —
  // not 0xFFFF — as the key, which keeps alpha/dither BMPs loading with the
  // expected pixels.
  uint16_t gfxMask = (maskingColor != -1) ? (uint16_t)maskingColor : 0x0000;
  gfx2d::Sprite& sp = gfx2d::gfxSpriteAt(slot);
  if (!gfx2d::gfxSpriteLoadBmp(sp, path.c_str(), (uint8_t)options, gfxMask)) {
    Serial.println("Failed to load sprite "+path);
    if (luaStrictMode) {
      checkFailWithMessage("Failed to load sprite "+path);
    }
    lua_pushinteger(luaState, -1);
    return 1;
  }
  spriteMetadata[slot].frameW = sp.w;
  spriteMetadata[slot].frameH = sp.h;
  spriteMetadata[slot].maskingColor = maskingColor;
  Serial.print("Found sprite slot: ");
  Serial.println(slot);
  lua_pushinteger(luaState, slot);
  return 1;
}

static int lua_wrapper_freeSprite(lua_State* luaState) {
  Serial.print("Free BMP sprite ");
  int16_t handle = luaL_checkinteger(luaState, 1);
  Serial.println(handle);
  if (handle>=0 && handle<SPRITE_COUNT_LIMIT && gfx2d::gfxSpriteCreated(handle)) {
    if (gLuaOffscreen && gLuaOffscreenSprite == handle) {
      gLuaOffscreen = false;
      gLuaOffscreenSprite = -1;
    }
    gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(handle));
  }
  return 0;
}

static int lua_wrapper_loadAnimSprite(lua_State* luaState) {
  Serial.print("Load animated BMP sprite ");
  String path = luaGamePath + luaL_checkstring(luaState, 1);
  Serial.println(path);
  int32_t options = luaL_optinteger(luaState, 4, 0);
  int32_t maskingColor = luaL_optinteger(luaState, 5, -1);

  //Serial.print("Collect garbage before loading sprite, free RAM before: ");
  Serial.println(ESP.getFreeHeap());
  lua_gc(luaState, LUA_GCCOLLECT, 0);
  //Serial.print("Free RAM after: ");
  Serial.println(ESP.getFreeHeap());

  int32_t slot = gfx2d::gfxSpriteFindFree();
  if (slot < 0) {
    Serial.println("Failed to find sprite slot");
    lua_pushinteger(luaState, -1);
    return 1;
  }
  uint16_t gfxMask = (maskingColor != -1) ? (uint16_t)maskingColor : 0x0000;
  gfx2d::Sprite& sp = gfx2d::gfxSpriteAt(slot);
  if (!gfx2d::gfxSpriteLoadBmp(sp, path.c_str(), (uint8_t)options, gfxMask)) {
    Serial.println("Failed to load sprite "+path);
    if (luaStrictMode) {
      checkFailWithMessage("Failed to load sprite "+path);
    }
    lua_pushinteger(luaState, -1);
    return 1;
  }
  spriteMetadata[slot].frameW = luaL_checknumber(luaState, 2);
  spriteMetadata[slot].frameH = luaL_checknumber(luaState, 3);
  if (spriteMetadata[slot].frameW > sp.w) {
    Serial.printf("ERROR: Frame width (%d) is larger than sprite width (%d)!", (int)spriteMetadata[slot].frameW, sp.w);
    gfx2d::gfxSpriteFree(sp);
    lua_pushinteger(luaState, -1);
    return 1;
  }
  if (spriteMetadata[slot].frameH > sp.h) {
    Serial.printf("ERROR: Frame height (%d) is larger than sprite height (%d)!", (int)spriteMetadata[slot].frameH, sp.h);
    gfx2d::gfxSpriteFree(sp);
    lua_pushinteger(luaState, -1);
    return 1;
  }
  spriteMetadata[slot].maskingColor = maskingColor;
  sp.frameW = (int16_t)spriteMetadata[slot].frameW;
  sp.frameH = (int16_t)spriteMetadata[slot].frameH;
  sp.frameCols = sp.frameW > 0 ? sp.w / sp.frameW : 0;
  sp.frameCount = sp.frameH > 0 && sp.frameCols > 0 ? (sp.h / sp.frameH) * sp.frameCols : 0;
  Serial.print("Found sprite slot: ");
  Serial.println(slot);
  lua_pushinteger(luaState, slot);
  return 1;
}

static bool isHandleValid(int32_t handle) {
  if ((handle<0) || (handle>=SPRITE_COUNT_LIMIT) || (!gfx2d::gfxSpriteCreated(handle))) {
    Serial.println("ERROR: invalid sprite handle!");
    if (luaStrictMode) {
      checkFailWithMessage("ERROR: invalid sprite handle!");
    }
    return false;
  }
  return true;
}

static int lua_wrapper_drawSprite(lua_State* luaState) {
  //Serial.print("Draw sprite ");
  int16_t handle = luaL_checkinteger(luaState, 1);
  //Serial.println(handle);
  Vector2D tPos;
  tPos.x = luaL_checknumber(luaState, 2);
  tPos.y = luaL_checknumber(luaState, 3);
  Vector2D scale;
  scale.x = 1.0f;
  scale.y = 1.0f;
  float angle=0.0f, alpha=1.0f;
  uint32_t flags=0;
  int32_t frame=-1;
  if (lua_istable(luaState, 4)) { // opts value is present
    lua_getfield(luaState, 4, "scaleX");scale.x = luaL_optnumber(luaState, -1, 1.0f);lua_pop(luaState, 1);
    lua_getfield(luaState, 4, "scaleY");scale.y = luaL_optnumber(luaState, -1, 1.0f);lua_pop(luaState, 1);
    lua_getfield(luaState, 4, "angle"); angle   = luaL_optnumber(luaState, -1, 0.0f);lua_pop(luaState, 1);
    lua_getfield(luaState, 4, "frame"); frame   = luaL_optnumber(luaState, -1, -1);lua_pop(luaState, 1);
    lua_getfield(luaState, 4, "flags"); flags   = luaL_optnumber(luaState, -1, 0);lua_pop(luaState, 1);
    lua_getfield(luaState, 4, "alpha"); alpha   = luaL_optnumber(luaState, -1, 1.0f);lua_pop(luaState, 1);
  }
  if (!isHandleValid(handle)) {
    return 0;
  }
  int32_t maskingColor = spriteMetadata[handle].maskingColor;
  flags |= TRANSP_MASK;
  if (!gLuaOffscreen) {
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    uint8_t layer = luaGfxLayer();
    if (frame < 0) {
      if (scale.x == 1.0f && scale.y == 1.0f && angle == 0.0f) {
        gfx2d::gfxRecBlit(rec, layer, handle, (int32_t)tPos.x, (int32_t)tPos.y,
                          maskingColor, alpha, 0, 0, -1, -1, flags);
      } else if (angle == 0.0f) {
        gfx2d::gfxRecBlitScaled(rec, layer, handle, tPos.x, tPos.y, scale.x, scale.y,
                                 flags, maskingColor, gfx2d::gfxSpriteAt(handle).w,
                                 gfx2d::gfxSpriteAt(handle).h, 0, 1.0f);
      } else {
        float s = sin(angle);
        float c = cos(angle);
        gfx2d::Gfx2DMatrix2D m = {c * scale.x, -s, s, c * scale.y};
        gfx2d::gfxRecBlitXform(rec, layer, handle, tPos.x, tPos.y, m, flags,
                               maskingColor, gfx2d::gfxSpriteAt(handle).w,
                               gfx2d::gfxSpriteAt(handle).h, 0, alpha);
      }
    } else {
      int32_t sw = spriteMetadata[handle].frameW;
      int32_t sh = spriteMetadata[handle].frameH;
      if (sw <= 0 || sh <= 0) return 0;
      int32_t cols = gfx2d::gfxSpriteAt(handle).w / sw;
      if (cols <= 0) return 0;
      int32_t col = frame % cols;
      int32_t row = frame / cols;
      if (scale.x == 1.0f && scale.y == 1.0f && angle == 0.0f && frame == 0) {
        gfx2d::gfxRecBlit(rec, layer, handle, (int32_t)tPos.x, (int32_t)tPos.y,
                          maskingColor, alpha, sw * col, sh * row, sw, sh, flags);
      } else if (angle == 0.0f) {
        gfx2d::gfxRecBlitScaled(rec, layer, handle, tPos.x, tPos.y, scale.x, scale.y,
                                flags, maskingColor, (int16_t)sw, (int16_t)sh,
                                (int16_t)frame, alpha);
      } else {
        float s = sin(angle);
        float c = cos(angle);
        gfx2d::Gfx2DMatrix2D m = {c * scale.x, -s, s, c * scale.y};
        gfx2d::gfxRecBlitXform(rec, layer, handle, tPos.x, tPos.y, m, flags,
                               maskingColor, (int16_t)sw, (int16_t)sh, (int16_t)frame,
                               1.0f);
      }
    }
    return 0;
  }
  // Immediate path (offscreen sprite target only), mirroring the record
  // branch above.
  gfx2d::Target t = luaCurrentTarget();
  const gfx2d::Sprite& spr = gfx2d::gfxSpriteAt(handle);
  if (frame<0) {
    if (scale.x==1.0f && scale.y==1.0f && angle==0.0f) {
      gfx2d::gfxBlitSprite(t, spr, (int32_t)tPos.x, (int32_t)tPos.y, maskingColor, alpha, 0, 0, -1, -1, flags);
    } else if (angle==0.0f) {
      gfx2d::Gfx2DVector2D pos = {tPos.x, tPos.y}, sc = {scale.x, scale.y};
      gfx2d::gfxBlitSpriteScaled(t, spr, &pos, &sc, flags, maskingColor, spr.w, spr.h, 0, 1.0f);
    } else {
      float s = sin(angle), c = cos(angle);
      gfx2d::Gfx2DMatrix2D m = {c * scale.x, -s, s, c * scale.y};
      gfx2d::Gfx2DVector2D pos = {tPos.x, tPos.y};
      gfx2d::gfxBlitSpriteTransformed(t, spr, &pos, &m, flags, (int16_t)maskingColor, spr.w, spr.h, 0, alpha);
    }
  } else {
    int32_t sw = spriteMetadata[handle].frameW;
    int32_t sh = spriteMetadata[handle].frameH;
    if (sw <= 0 || sh <= 0) return 0;
    int32_t cols = spr.w / sw;
    if (cols <= 0) return 0;
    int32_t col = frame % cols;
    int32_t row = frame / cols;
    if (scale.x==1.0f && scale.y==1.0f && angle==0.0f && frame==0) {
      gfx2d::gfxBlitSprite(t, spr, (int32_t)tPos.x, (int32_t)tPos.y, maskingColor, alpha, sw*col, sh*row, sw, sh, flags);
    } else if (angle==0.0f) {
      gfx2d::Gfx2DVector2D pos = {tPos.x, tPos.y}, sc = {scale.x, scale.y};
      gfx2d::gfxBlitSpriteScaled(t, spr, &pos, &sc, flags, maskingColor, (int16_t)sw, (int16_t)sh, (int16_t)frame, alpha);
    } else {
      float s = sin(angle), c = cos(angle);
      gfx2d::Gfx2DMatrix2D m = {c * scale.x, -s, s, c * scale.y};
      gfx2d::Gfx2DVector2D pos = {tPos.x, tPos.y};
      gfx2d::gfxBlitSpriteTransformed(t, spr, &pos, &m, flags, (int16_t)maskingColor, (int16_t)sw, (int16_t)sh, (int16_t)frame, 1.0f);
    }
  }
  return 0;
}

static int lua_wrapper_setDrawTargetSprite(lua_State* luaState) {
  int16_t handle = luaL_checkinteger(luaState, 1);
  if (!isHandleValid(handle)) {
    gLuaOffscreen = false;
    gLuaOffscreenSprite = -1;
    return 0;
  }
  gfx2d::Sprite& sp = gfx2d::gfxSpriteAt(handle);
  gLuaOffscreenTarget = gfx2d::makeTarget(sp.pixels, sp.w, sp.h);
  gLuaOffscreen = true;
  gLuaOffscreenSprite = handle;
  return 0;
}

static int lua_wrapper_setDrawTargetFramebuffer(lua_State* luaState) {
  luaDisplay = luaFramebuffer;
  gLuaOffscreen = false;
  gLuaOffscreenSprite = -1;
  return 0;
}

static int lua_wrapper_spriteHeight(lua_State* luaState) {
  int16_t handle = luaL_checkinteger(luaState, 1);
  if (!isHandleValid(handle)) {
    return 0;
  }
  lua_pushinteger(luaState, spriteMetadata[handle].frameH);
  return 1;
}

static int lua_wrapper_spriteWidth(lua_State* luaState) {
  int16_t handle = luaL_checkinteger(luaState, 1);
  if (!isHandleValid(handle)) {
    return 0;
  }
  lua_pushinteger(luaState, spriteMetadata[handle].frameW);
  return 1;
}

static int lua_wrapper_drawMode7(lua_State* luaState) {
  int16_t textureHandle = luaL_checkinteger(luaState, 1);
  if ((textureHandle<0) || (textureHandle>=SPRITE_COUNT_LIMIT) || (!gfx2d::gfxSpriteCreated(textureHandle))) {
    Serial.println("ERROR: Could not draw mode7: invalid sprite handle!");
    if (luaStrictMode) {
      checkFailWithMessage("ERROR: Could not draw mode7: invalid sprite handle!");
    }
    return 0;
  }
  Vector2D cameraPos;
  cameraPos.x = luaL_checknumber(luaState, 2);
  cameraPos.y = luaL_checknumber(luaState, 3);
  float cameraHeight = luaL_checknumber(luaState, 4);
  float yawAngle = luaL_checknumber(luaState, 5);
  float zoom = luaL_checknumber(luaState, 6);
  float horizonHeight = luaL_checknumber(luaState, 7);
  float startY = luaL_checknumber(luaState, 8);
  float endY = luaL_checknumber(luaState, 9);
  if (!gLuaOffscreen) {
    gfx2d::gfxRecMode7(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), textureHandle,
                       cameraPos.x, cameraPos.y, cameraHeight, yawAngle, zoom,
                       horizonHeight, (int32_t)startY, (int32_t)endY);
    return 0;
  }
  gfx2d::gfxDrawMode7(luaCurrentTarget(), textureHandle, cameraPos.x, cameraPos.y,
                      cameraHeight, yawAngle, zoom, horizonHeight,
                      (int32_t)startY, (int32_t)endY);
  return 0;
}

static int lua_wrapper_mode7WorldToScreen(lua_State* luaState) {
  Vector2D worldPos;
  worldPos.x = luaL_checknumber(luaState, 1);
  worldPos.y = luaL_checknumber(luaState, 2);
  Vector2D cameraPos;
  cameraPos.x = luaL_checknumber(luaState, 3);
  cameraPos.y = luaL_checknumber(luaState, 4);
  float cameraHeight = luaL_checknumber(luaState, 5);
  float yawAngle = luaL_checknumber(luaState, 6);
  float zoom = luaL_checknumber(luaState, 7);
  float horizonHeight = luaL_checknumber(luaState, 8);
  float startY = luaL_checknumber(luaState, 9);
  float endY = luaL_checknumber(luaState, 10);
  Vector3D output;
  mode7WorldToScreen(&worldPos, &cameraPos, cameraHeight, yawAngle, zoom, horizonHeight, startY, endY, &output);
  lua_pushinteger(luaState, (int32_t)output.x);
  lua_pushinteger(luaState, (int32_t)output.y);
  lua_pushnumber(luaState, output.z);
  return 3;
}

static int lua_wrapper_drawString(lua_State* luaState) {
  String str = luaL_checkstring(luaState, 1);
  str.replace("€", "¶"); // Substitute € for ¶, because the € sign is very far down the
                         // unicode table, so ¶ is used as a stand-in for € to save space.
  char* s = (char*)malloc(strlen(str.c_str())+1);
  strcpy(s, str.c_str());
  int32_t x = luaL_checknumber(luaState, 2);
  int32_t y = luaL_checknumber(luaState, 3);
  char* token = strtok(s, "\n");
  int32_t fontHeight = luaDisplay->fontHeight();
  while (token != NULL) {
    if (gLuaOffscreen) {
      gfx2d::TextStyle style;
      style.color = luaDisplay->textcolor;
      // bgColor = textcolor: opaque text, no box.
      style.bgColor = luaDisplay->textcolor;
      style.size = luaDisplay->textsize;
      style.datum = luaDisplay->textdatum;
      gfx2d::gfxDrawString(gLuaOffscreenTarget, token, x, y, style);
    } else {
      gfx2d::gfxRecText(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), token, x, y,
                        luaDisplay->textcolor, luaDisplay->textsize, luaDisplay->textdatum);
    }
    y += fontHeight;
    token = strtok(NULL, "\n");
  }
  free(s);
  return 0;
}

static int lua_wrapper_drawStringShaded(lua_State* luaState) {
  String str = luaL_checkstring(luaState, 1);
  str.replace("€", "¶");
  char* s = (char*)malloc(strlen(str.c_str())+1);
  strcpy(s, str.c_str());
  int32_t x = luaL_checknumber(luaState, 2);
  int32_t y = luaL_checknumber(luaState, 3);
  int8_t strength = (int8_t)luaL_checknumber(luaState, 4);
  uint16_t shadeColor = (uint16_t)luaL_checkinteger(luaState, 5);
  char* token = strtok(s, "\n");
  int32_t fontHeight = luaDisplay->fontHeight();
  while (token != NULL) {
    if (gLuaOffscreen) {
      gfx2d::TextStyle style;
      style.color = luaDisplay->textcolor;
      // bgColor = textcolor: opaque text, no box.
      style.bgColor = luaDisplay->textcolor;
      style.size = luaDisplay->textsize;
      style.datum = luaDisplay->textdatum;
      gfx2d::gfxDrawStringShaded(gLuaOffscreenTarget, token, x, y, strength, style,
                                 shadeColor);
    } else {
      gfx2d::gfxRecTextShaded(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), token, x, y,
                              strength, luaDisplay->textcolor, shadeColor,
                              luaDisplay->textsize, luaDisplay->textdatum);
    }
    y += fontHeight;
    token = strtok(NULL, "\n");
  }
  free(s);
  return 0;
}

static int lua_wrapper_drawRect(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t w = luaL_checknumber(luaState, 3);
  int16_t h = luaL_checknumber(luaState, 4);
  uint16_t color = luaL_checknumber(luaState, 5);
  if (gLuaOffscreen) {
    gfx2d::drawRect(gLuaOffscreenTarget, x, y, w, h, color);
    return 0;
  }
  gfx2d::gfxRecDrawRect(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, w, h, color);
  return 0;
}

static int lua_wrapper_fillRect(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t w = luaL_checknumber(luaState, 3);
  int16_t h = luaL_checknumber(luaState, 4);
  uint16_t color = luaL_checknumber(luaState, 5);
  if (gLuaOffscreen) {
    gfx2d::fillRect(gLuaOffscreenTarget, x, y, w, h, color);
    return 0;
  }
  gfx2d::gfxRecFillRect(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, w, h, color);
  return 0;
}

static int lua_wrapper_drawCircle(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t r = luaL_checknumber(luaState, 3);
  uint16_t color = luaL_checknumber(luaState, 4);
  if (gLuaOffscreen) {
    gfx2d::drawCircle(gLuaOffscreenTarget, x, y, r, color);
    return 0;
  }
  gfx2d::gfxRecCircle(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, r, color);
  return 0;
}

static int lua_wrapper_fillCircle(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t r = luaL_checknumber(luaState, 3);
  uint16_t color = luaL_checknumber(luaState, 4);
  if (gLuaOffscreen) {
    gfx2d::fillCircle(gLuaOffscreenTarget, x, y, r, color);
    return 0;
  }
  gfx2d::gfxRecFCircle(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, r, color);
  return 0;
}

static int lua_wrapper_drawLine(lua_State* luaState) {
  int16_t x0 = luaL_checknumber(luaState, 1);
  int16_t y0 = luaL_checknumber(luaState, 2);
  int16_t x1 = luaL_checknumber(luaState, 3);
  int16_t y1 = luaL_checknumber(luaState, 4);
  uint16_t color = luaL_checknumber(luaState, 5);
  int16_t rx0 = x0 < x1 ? x0 : x1, rx1 = x0 < x1 ? x1 : x0;
  int16_t ry0 = y0 < y1 ? y0 : y1, ry1 = y0 < y1 ? y1 : y0;
  if (gLuaOffscreen) {
    gfx2d::drawLine(gLuaOffscreenTarget, x0, y0, x1, y1, color);
    return 0;
  }
  gfx2d::gfxRecLine(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x0, y0, x1, y1, color);
  return 0;
}

static int lua_wrapper_drawFastHLine(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t w = luaL_checknumber(luaState, 3);
  uint16_t color = luaL_checknumber(luaState, 4);
  if (gLuaOffscreen) {
    gfx2d::drawFastHLine(gLuaOffscreenTarget, x, y, w, color);
    return 0;
  }
  gfx2d::gfxRecHLine(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, w, color);
  return 0;
}

static int lua_wrapper_drawFastVLine(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t h = luaL_checknumber(luaState, 3);
  uint16_t color = luaL_checknumber(luaState, 4);
  if (gLuaOffscreen) {
    gfx2d::drawFastVLine(gLuaOffscreenTarget, x, y, h, color);
    return 0;
  }
  gfx2d::gfxRecVLine(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, h, color);
  return 0;
}

static int lua_wrapper_fillSprite(lua_State* luaState) {
  uint16_t color = luaL_checknumber(luaState, 1);
  if (gLuaOffscreen) {
    gfx2d::fillScreen(gLuaOffscreenTarget, color);
    return 0;
  }
  gfx2d::gfxRecBG(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), color);
  return 0;
}

static int lua_wrapper_setTextColor(lua_State* luaState) {
  uint16_t color = luaL_checknumber(luaState, 1);
  luaDisplay->setTextColor(color);
  return 0;
}

static int lua_wrapper_setTextSize(lua_State* luaState) {
  uint8_t size = luaL_checknumber(luaState, 1);
  luaDisplay->setTextSize(size);
  return 0;
}

static int lua_wrapper_setTextDatum(lua_State* luaState) {
  uint8_t datum = luaL_checknumber(luaState, 1);
  luaDisplay->setTextDatum(datum);
  return 0;
}

static int lua_wrapper_setCursor(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  luaDisplay->setCursor(x, y);
  return 0;
}

// Cursor walk: '\n' resets x to 0 and advances y by fontHeight; the final x
// approximates the per-glyph xAdvance sum with textWidth of the last line
// (last-char measure).
static void walkPrintCursor(const String& s, int32_t* cx, int32_t* cy) {
  *cx = luaDisplay->getCursorX();
  *cy = luaDisplay->getCursorY();
  int32_t lastLineStart = 0;
  const char* p = s.c_str();
  for (int32_t i = 0; p[i]; i++) {
    if (p[i] == '\n') {
      *cx = 0;
      *cy += luaDisplay->fontHeight();
      lastLineStart = i + 1;
    }
  }
  int32_t tw = luaDisplay->textWidth(p + lastLineStart);
  if (tw <= 0) {
    tw = (int32_t)((int32_t)s.length() - lastLineStart) * (luaDisplay->textsize * 6 + 1);
  }
  *cx += tw;
}

// Immediate offscreen counterpart of recordTextLines — identical per-line
// layout, so sprite-target draws match screen draws.
static void luaPrintDrawLines(const String& s, int32_t x, int32_t y) {
  gfx2d::TextStyle style;
  style.color = luaDisplay->textcolor;
  style.bgColor = luaDisplay->textcolor;
  style.size = luaDisplay->textsize;
  style.datum = L_BASELINE;
  const int32_t advance = (int32_t)luaDisplay->textsize * (gfxContext.font ? gfxContext.font->yAdvance : 8);
  const int32_t len = s.length();
  int32_t lineStart = 0;
  int32_t line = 0;
  while (lineStart <= len) {
    const int32_t nl = s.indexOf('\n', lineStart);
    const int32_t lineEnd = (nl < 0) ? len : nl;
    if (lineEnd > lineStart) {
      gfx2d::gfxDrawString(gLuaOffscreenTarget, s.substring(lineStart, lineEnd).c_str(),
                           line == 0 ? x : 0, y + line * advance, style);
    }
    if (nl < 0) break;
    lineStart = nl + 1;
    line++;
  }
}

static int lua_wrapper_print(lua_State* luaState) {
  String s = luaL_checkstring(luaState, 1);
  s.replace("€", "¶"); // Substitute € for ¶, because the € sign is very far down the
                       // unicode table, so ¶ is used as a stand-in for € to save space.
  // Text draws at the raw cursor ignoring datum (L_BASELINE
  // nets gfxDrawString's baseline shift to zero); recordTextLines mirrors
  // the '\n' line structure. Consecutive Print calls rely on the cursor
  // advance, which approximates the per-glyph sum with the last line's
  // textWidth — a few-px drift per call is the accepted cosmetic trade.
  if (gLuaOffscreen) {
    luaPrintDrawLines(s, luaDisplay->getCursorX(), luaDisplay->getCursorY());
  } else {
    recordTextLines(s, luaDisplay->getCursorX(), luaDisplay->getCursorY(),
                    luaDisplay->textcolor, luaDisplay->textsize, luaGfxLayer());
  }
  int32_t cx, cy;
  walkPrintCursor(s, &cx, &cy);
  luaDisplay->setCursor((int16_t)cx, (int16_t)cy);
  return 0;
}

static int lua_wrapper_println(lua_State* luaState) {
  String s = luaL_checkstring(luaState, 1);
  s.replace("€", "¶"); // Substitute € for ¶, because the € sign is very far down the
                       // unicode table, so ¶ is used as a stand-in for € to save space.
  // Same as Print; the cursor then resets to x=0 and y advances by one
  // fontHeight (the equivalent of a trailing '\n').
  if (gLuaOffscreen) {
    luaPrintDrawLines(s, luaDisplay->getCursorX(), luaDisplay->getCursorY());
  } else {
    recordTextLines(s, luaDisplay->getCursorX(), luaDisplay->getCursorY(),
                    luaDisplay->textcolor, luaDisplay->textsize, luaGfxLayer());
  }
  int32_t cx, cy;
  walkPrintCursor(s, &cx, &cy);
  luaDisplay->setCursor(0, (int16_t)(cy + luaDisplay->fontHeight()));
  return 0;
}

static int lua_wrapper_prefsSetString(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  String value = luaL_checkstring(luaState, 2);
  prefs.putString(key.c_str(), value.c_str());
  prefs.end();
  applyGamePrefsNamespace();
  return 0;
}

static int lua_wrapper_prefsGetString(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  String def = luaL_optstring(luaState, 2, "");
  String value = prefs.getString(key.c_str(), def.c_str());
  lua_pushstring(luaState, value.c_str());
  return 1;
}

static int lua_wrapper_prefsSetInt(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  int value = luaL_checknumber(luaState, 2);
  prefs.putInt(key.c_str(), value);
  prefs.end();
  applyGamePrefsNamespace();
  return 0;
}

static int lua_wrapper_prefsGetInt(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  int def = luaL_optinteger(luaState, 2, 0);
  int value = prefs.getInt(key.c_str(), def);
  lua_pushinteger(luaState, value);
  return 1;
}

static int lua_wrapper_prefsSetNumber(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  float value = luaL_checknumber(luaState, 2);
  prefs.putFloat(key.c_str(), value);
  prefs.end();
  applyGamePrefsNamespace();
  return 0;
}

static int lua_wrapper_prefsGetNumber(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  float def = luaL_optnumber(luaState, 2, 0.0);
  float value = prefs.getFloat(key.c_str(), def);
  lua_pushnumber(luaState, value);
  return 1;
}

static int lua_wrapper_prefsGetBytes(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  if (!prefs.isKey(key.c_str())) {
    lua_pushnil(luaState);
    return 1;
  }
  size_t len = prefs.getBytesLength(key.c_str());
  if (len > 8192) len = 8192; // Cap to keep large blobs out of the Lua stack
  uint8_t* buf = (uint8_t*)malloc(len ? len : 1);
  size_t readLen = prefs.getBytes(key.c_str(), buf, len);
  lua_pushlstring(luaState, (const char*)buf, readLen);
  free(buf);
  return 1;
}

static int lua_wrapper_prefsSetBytes(lua_State* luaState) {
  String key = luaL_checkstring(luaState, 1);
  size_t len = 0;
  const char* data = luaL_checklstring(luaState, 2, &len);
  prefs.putBytes(key.c_str(), data, len);
  prefs.end();
  applyGamePrefsNamespace();
  return 0;
}

static int lua_wrapper_constrain(lua_State* luaState) {
  float val = luaL_checknumber(luaState, 1);
  float min = luaL_checknumber(luaState, 2);
  float max = luaL_checknumber(luaState, 3);
  lua_pushnumber(luaState, constrain(val, min, max));
  return 1;
}

static int lua_wrapper_closeProgressionMenu(lua_State* luaState) {
  luaProgressionMenuRunning = false;
  return 0;
}

static int lua_wrapper_closeWinScreen(lua_State* luaState) {
  luaWinScreenRunning = false;
  return 0;
}

static int lua_wrapper_isTouchInZone(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t w = luaL_checknumber(luaState, 3);
  int16_t h = luaL_checknumber(luaState, 4);
  bool result = isTouchInZone(x, y, w, h);
  lua_pushboolean(luaState, result);
  return 1;
}

static int lua_wrapper_isTapInZone(lua_State* luaState) {
  int16_t x = luaL_checknumber(luaState, 1);
  int16_t y = luaL_checknumber(luaState, 2);
  int16_t w = luaL_checknumber(luaState, 3);
  int16_t h = luaL_checknumber(luaState, 4);
  bool result = isTapInZone(x, y, w, h);
  lua_pushboolean(luaState, result);
  return 1;
}

static int lua_wrapper_getTouchX(lua_State* luaState) {
  lua_pushinteger(luaState, touch.X());
  return 1;
}

static int lua_wrapper_getTouchY(lua_State* luaState) {
  lua_pushinteger(luaState, touch.Y());
  return 1;
}

static int lua_wrapper_getFreeRAM(lua_State* luaState) {
  lua_pushinteger(luaState, ESP.getFreeHeap());
  return 1;
}

static int lua_wrapper_getFreePSRAM(lua_State* luaState) {
  lua_pushinteger(luaState, ESP.getFreePsram());
  return 1;
}

static int lua_wrapper_getFreeSpriteSlots(lua_State* luaState) {
  int32_t count = 0;
  for (int32_t i=0;i<SPRITE_COUNT_LIMIT;i++) {
    if (gfx2d::gfxSpriteCreated(i)) {
      count++;
    }
  }
  lua_pushinteger(luaState, SPRITE_COUNT_LIMIT-count);
  return 1;
}

static int lua_wrapper_setRoadColors(lua_State* luaState) {
  roadColors.pavementA = luaL_checknumber(luaState, 1);
  roadColors.pavementB = luaL_checknumber(luaState, 2);
  roadColors.embankmentA = luaL_checknumber(luaState, 3);
  roadColors.embankmentB = luaL_checknumber(luaState, 4);
  roadColors.grassA = luaL_checknumber(luaState, 5);
  roadColors.grassB = luaL_checknumber(luaState, 6);
  roadColors.wallA = luaL_checknumber(luaState, 7);
  roadColors.wallB = luaL_checknumber(luaState, 8);
  roadColors.railA = luaL_checknumber(luaState, 9);
  roadColors.railB = luaL_checknumber(luaState, 10);
  roadColors.lamp = luaL_checknumber(luaState, 11);
  roadColors.mountain = luaL_checknumber(luaState, 12);
  roadColors.centerLine = luaL_checknumber(luaState, 13);
  return 0;
}

static int lua_wrapper_setRoadDrawFlags(lua_State* luaState) {
  roadDrawFlags.drawMountain = lua_toboolean(luaState, 1);
  roadDrawFlags.drawLamps = lua_toboolean(luaState, 2);
  roadDrawFlags.drawRails = lua_toboolean(luaState, 3);
  roadDrawFlags.drawCenterLine = lua_toboolean(luaState, 4);
  roadDrawFlags.drawTunnelDoors = lua_toboolean(luaState, 5);
  return 0;
}

static int lua_wrapper_setRoadDimensions(lua_State* luaState) {
  roadDimensions.roadWidth = luaL_checknumber(luaState, 1);
  roadDimensions.embankmentWidth = luaL_checknumber(luaState, 2);
  roadDimensions.centerlineWidth = luaL_checknumber(luaState, 3);
  roadDimensions.railingDistance = luaL_checknumber(luaState, 4);
  roadDimensions.railingHeight = luaL_checknumber(luaState, 5);
  roadDimensions.railingThickness = luaL_checknumber(luaState, 6);
  roadDimensions.lampHeight = luaL_checknumber(luaState, 7);
  return 0;
}

static int lua_wrapper_drawRaceOutdoor(lua_State* luaState) {
  float x = luaL_checknumber(luaState, 1);
  int32_t y = (int32_t)luaL_checknumber(luaState, 2);
  float w = luaL_checknumber(luaState, 3);
  int32_t roadYOffset = (int32_t)luaL_checknumber(luaState, 4);
  float lastX = luaL_checknumber(luaState, 5);
  float lastW = luaL_checknumber(luaState, 6);
  if (!gLuaOffscreen) {
    gfx2d::Gfx2DRoadColors gc; luaRoadColorsCopy(gc);
    gfx2d::Gfx2DRoadDrawFlags gf; luaRoadFlagsCopy(gf);
    gfx2d::Gfx2DRoadDimensions gd; luaRoadDimsCopy(gd);
    gfx2d::gfxRecRaceOutdoor(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, w,
                             roadYOffset, lastX, lastW, gc, gf, gd);
    return 0;
  }
  gfx2d::Gfx2DRoadColors gc; luaRoadColorsCopy(gc);
  gfx2d::Gfx2DRoadDrawFlags gf; luaRoadFlagsCopy(gf);
  gfx2d::Gfx2DRoadDimensions gd; luaRoadDimsCopy(gd);
  gfx2d::Target t = luaCurrentTarget();
  gfx2d::gfxDrawRaceOutdoor(t, x, y, w, roadYOffset, lastX, lastW, gc, gf, gd);
  return 0;
}

static int lua_wrapper_drawRaceTunnel(lua_State* luaState) {
  float x = luaL_checknumber(luaState, 1);
  int32_t y = (int32_t)luaL_checknumber(luaState, 2);
  float w = luaL_checknumber(luaState, 3);
  int32_t roadYOffset = (int32_t)luaL_checknumber(luaState, 4);
  float lastX = luaL_checknumber(luaState, 5);
  float lastW = luaL_checknumber(luaState, 6);
  if (!gLuaOffscreen) {
    gfx2d::Gfx2DRoadColors gc; luaRoadColorsCopy(gc);
    gfx2d::Gfx2DRoadDrawFlags gf; luaRoadFlagsCopy(gf);
    gfx2d::Gfx2DRoadDimensions gd; luaRoadDimsCopy(gd);
    gfx2d::gfxRecRaceTunnel(gfx2d::gfx2dAppRecorder(), luaGfxLayer(), x, y, w,
                            roadYOffset, lastX, lastW, gc, gf, gd);
    return 0;
  }
  gfx2d::Gfx2DRoadColors gc; luaRoadColorsCopy(gc);
  gfx2d::Gfx2DRoadDrawFlags gf; luaRoadFlagsCopy(gf);
  gfx2d::Gfx2DRoadDimensions gd; luaRoadDimsCopy(gd);
  gfx2d::Target t = luaCurrentTarget();
  gfx2d::gfxDrawRaceTunnel(t, x, y, w, roadYOffset, lastX, lastW, gc, gf, gd);
  return 0;
}

static int lua_wrapper_calculateRoadProperties(lua_State* luaState) {
  float x;
  float w;
  int32_t roadYOffset;
  calculateRoadProperties(
    luaL_checknumber(luaState, 1), // y
    luaL_checknumber(luaState, 2), // distance
    luaL_checknumber(luaState, 3), // horizonY
    luaL_checknumber(luaState, 4), // baselineY
    luaL_checknumber(luaState, 5), // roadXOffset
    &x, &w, &roadYOffset,
    (int)luaL_optinteger(luaState, 6, ROAD_SCROLL_WORLD)
  );
  lua_pushnumber(luaState, x);
  lua_pushnumber(luaState, w);
  lua_pushinteger(luaState, roadYOffset);
  return 3;
}

static int lua_wrapper_projectRoadPointToScreen(lua_State* luaState) {
  float x;
  float y;
  float scale;
  projectRoadPointToScreen(
    luaL_checknumber(luaState, 1), // roadX
    luaL_checknumber(luaState, 2), // roadZ
    luaL_checknumber(luaState, 3), // horizonY
    luaL_checknumber(luaState, 4), // baselineY
    luaL_checknumber(luaState, 5), // roadXOffset
    &x, &y, &scale
  );
  lua_pushnumber(luaState, x);
  lua_pushnumber(luaState, y);
  lua_pushnumber(luaState, scale);
  return 3;
}

static int lua_wrapper_isJoystickPresent(lua_State* luaState) {
  lua_pushnumber(luaState, isJoystickPresent());
  return 1;
}

static int lua_wrapper_getJoystickXY(lua_State* luaState) {
  float x;
  float y;
  getJoystickXY(&x, &y);
  lua_pushnumber(luaState, x);
  lua_pushnumber(luaState, y);
  return 2;
}

static int lua_wrapper_getJoystickX(lua_State* luaState) {
  float x;
  float y;
  getJoystickXY(&x, &y);
  lua_pushnumber(luaState, x);
  return 1;
}

static int lua_wrapper_getJoystickY(lua_State* luaState) {
  float x;
  float y;
  getJoystickXY(&x, &y);
  lua_pushnumber(luaState, y);
  return 1;
}

static int lua_wrapper_getJoystickButton(lua_State* luaState) {
  lua_pushboolean(luaState, getJoystickButton());
  return 1;
}

static void *l_alloc_psram (void *ud, void *ptr, size_t osize, size_t nsize) {
  (void)ud; (void)osize;  /* not used */
  if (nsize == 0) {
    free(ptr);
    return NULL;
  }
  else
    return heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM);
}

static int panic (lua_State *L) {
  const char *msg = (lua_type(L, -1) == LUA_TSTRING)
                  ? lua_tostring(L, -1)
                  : "error object is not a string";
  lua_writestringerror("PANIC: unprotected error in call to Lua API (%s)\n",
                        msg);
  return 0;  /* return to Lua to abort */
}

static void warnfoff (void *ud, const char *message, int tocont);
static void warnfon (void *ud, const char *message, int tocont);
static void warnfcont (void *ud, const char *message, int tocont);

static int checkcontrol (lua_State *L, const char *message, int tocont) {
  if (tocont || *(message++) != '@')  /* not a control message? */
    return 0;
  else {
    if (strcmp(message, "off") == 0)
      lua_setwarnf(L, warnfoff, L);  /* turn warnings off */
    else if (strcmp(message, "on") == 0)
      lua_setwarnf(L, warnfon, L);   /* turn warnings on */
    return 1;  /* it was a control message */
  }
}

static void warnfcont (void *ud, const char *message, int tocont) {
  lua_State *L = (lua_State *)ud;
  lua_writestringerror("%s", message);  /* write message */
  if (tocont)  /* not the last part? */
    lua_setwarnf(L, warnfcont, L);  /* to be continued */
  else {  /* last part */
    lua_writestringerror("%s", "\n");  /* finish message with end-of-line */
    lua_setwarnf(L, warnfon, L);  /* next call is a new message */
  }
}

static void warnfon (void *ud, const char *message, int tocont) {
  if (checkcontrol((lua_State *)ud, message, tocont))  /* control message? */
    return;  /* nothing else to be done */
  lua_writestringerror("%s", "Lua warning: ");  /* start a new warning */
  warnfcont(ud, message, tocont);  /* finish processing */
}

static void warnfoff (void *ud, const char *message, int tocont) {
  checkcontrol((lua_State *)ud, message, tocont);
}



static uint8_t luaColorArg(lua_State* luaState, int32_t index) {
  int32_t value = luaL_checkinteger(luaState, index);
  if (value < 0) value = 0;
  if (value > 255) value = 255;
  return (uint8_t)value;
}

// Emissive channel, with -1 kept as the "inherit the mesh" sentinel
static int16_t luaEmissiveArg(lua_State* luaState, int32_t index) {
  int32_t value = luaL_checkinteger(luaState, index);
  if (value < -1) value = -1;
  if (value > 255) value = 255;
  return (int16_t)value;
}

static int lua_wrapper_loadMesh(lua_State* luaState) {
  String path = luaGamePath + luaL_checkstring(luaState, 1);
  lua_pushinteger(luaState, loadMesh3D(path));
  return 1;
}

static int lua_wrapper_createCube(lua_State* luaState) {
  lua_pushinteger(luaState, createMesh3DCube());
  return 1;
}

static int lua_wrapper_createSphere(lua_State* luaState) {
  float radius = luaL_checknumber(luaState, 1);
  int32_t segments = luaL_optinteger(luaState, 2, 12);
  lua_pushinteger(luaState, createMesh3DSphere(radius, (uint8_t)segments));
  return 1;
}

static int lua_wrapper_createQuad(lua_State* luaState) {
  float width = luaL_checknumber(luaState, 1);
  float height = luaL_checknumber(luaState, 2);
  lua_pushinteger(luaState, createMesh3DPlane(width, height));
  return 1;
}

static int lua_wrapper_createPlane(lua_State* luaState) {
  int32_t keyColor = luaL_optinteger(luaState, 2, -1);
  int32_t lit = luaL_optinteger(luaState, 3, 1);
  int32_t verts = luaL_optinteger(luaState, 4, 48);
  lua_pushinteger(luaState, createPlane3D(luaL_checkinteger(luaState, 1), keyColor, lit != 0, verts));
  return 1;
}

static int lua_wrapper_freeMesh(lua_State* luaState) {
  lua_pushboolean(luaState, freeMesh3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_setMeshColor(lua_State* luaState) {
  setMeshColor3D(luaL_checkinteger(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3), luaColorArg(luaState, 4));
  return 0;
}

static int lua_wrapper_setMeshEmissive(lua_State* luaState) {
  setMeshEmissive3D(luaL_checkinteger(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3), luaColorArg(luaState, 4));
  return 0;
}

static int lua_wrapper_loadTexture(lua_State* luaState) {
  String path = luaGamePath + luaL_checkstring(luaState, 1);
  lua_pushinteger(luaState, loadTexture3D(path));
  return 1;
}

static int lua_wrapper_freeTexture(lua_State* luaState) {
  lua_pushboolean(luaState, freeTexture3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_setMeshTexture(lua_State* luaState) {
  setMeshTexture3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_setMeshFlipped(lua_State* luaState) {
  setMeshFlipped3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2) != 0);
  return 0;
}

static int lua_wrapper_setMeshNormalTexture(lua_State* luaState) {
  setMeshNormalTexture3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_createEntity(lua_State* luaState) {
  lua_pushinteger(luaState, createEntity3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_createPivot(lua_State* luaState) {
  lua_pushinteger(luaState, createPivot3D());
  return 1;
}

static int lua_wrapper_moveEntity(lua_State* luaState) {
  moveEntity3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_freeEntity(lua_State* luaState) {
  lua_pushboolean(luaState, freeEntity3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_positionEntity(lua_State* luaState) {
  positionEntity3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_rotateEntity(lua_State* luaState) {
  rotateEntity3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_turnEntity(lua_State* luaState) {
  turnEntity3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_scaleEntity(lua_State* luaState) {
  scaleEntity3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_entityColor(lua_State* luaState) {
  entityColor3D(luaL_checkinteger(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3), luaColorArg(luaState, 4));
  return 0;
}

static int lua_wrapper_entityEmissive(lua_State* luaState) {
  entityEmissive3D(luaL_checkinteger(luaState, 1), luaEmissiveArg(luaState, 2), luaEmissiveArg(luaState, 3), luaEmissiveArg(luaState, 4));
  return 0;
}

static int lua_wrapper_setEntityTexture(lua_State* luaState) {
  setEntityTexture3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_hideEntity(lua_State* luaState) {
  hideEntity3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2) != 0);
  return 0;
}

static int lua_wrapper_linkEntity(lua_State* luaState) {
  lua_pushboolean(luaState, linkEntity3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2)));
  return 1;
}

static int lua_wrapper_entityOrder(lua_State* luaState) {
  entityOrder3D(luaL_checkinteger(luaState, 1), (int8_t)luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_createCamera(lua_State* luaState) {
  lua_pushinteger(luaState, createCamera3D());
  return 1;
}

static int lua_wrapper_freeCamera(lua_State* luaState) {
  lua_pushboolean(luaState, freeCamera3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_positionCamera(lua_State* luaState) {
  positionCamera3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_rotateCamera(lua_State* luaState) {
  rotateCamera3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_turnCamera(lua_State* luaState) {
  turnCamera3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_cameraZoom(lua_State* luaState) {
  cameraZoom3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2));
  return 0;
}

static int lua_wrapper_cameraRange(lua_State* luaState) {
  cameraRange3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3));
  return 0;
}

static int lua_wrapper_ambientLight(lua_State* luaState) {
  ambientLight3D(luaColorArg(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3));
  return 0;
}

static int lua_wrapper_createLight(lua_State* luaState) {
  uint8_t r = luaColorArg(luaState, 1);
  uint8_t g = luaColorArg(luaState, 2);
  uint8_t b = luaColorArg(luaState, 3);
  float x = luaL_checknumber(luaState, 4);
  float y = luaL_checknumber(luaState, 5);
  float z = luaL_checknumber(luaState, 6);
  float range = luaL_optnumber(luaState, 7, 0);
  int32_t type = luaL_optinteger(luaState, 8, LIGHT3D_TYPE_POINT);
  lua_pushinteger(luaState, createLight3D(r, g, b, x, y, z, range, (uint8_t)type));
  return 1;
}

static int lua_wrapper_freeLight(lua_State* luaState) {
  lua_pushboolean(luaState, freeLight3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_setLightDirection(lua_State* luaState) {
  setLightDirection3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_setLightCone(lua_State* luaState) {
  setLightCone3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3));
  return 0;
}

static int lua_wrapper_setLightColor(lua_State* luaState) {
  setLightColor3D(luaL_checkinteger(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3), luaColorArg(luaState, 4));
  return 0;
}

static int lua_wrapper_setLightRange(lua_State* luaState) {
  setLightRange3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2));
  return 0;
}

static int lua_wrapper_setShadingMode(lua_State* luaState) {
  setShadingMode3D(luaL_checkinteger(luaState, 1));
  return 0;
}

static int lua_wrapper_getShadingMode(lua_State* luaState) {
  lua_pushinteger(luaState, getShadingMode3D());
  return 1;
}

static int lua_wrapper_setEntityShadingMode(lua_State* luaState) {
  setEntityShadingMode3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_setLightBlockMode(lua_State* luaState) {
  setLightBlockMode3D((int)luaL_checkinteger(luaState, 1), (int)luaL_checkinteger(luaState, 2),
                      lua_toboolean(luaState, 3) != 0,
                      lua_gettop(luaState) >= 4 && lua_toboolean(luaState, 4),
                      lua_gettop(luaState) >= 5 && lua_toboolean(luaState, 5));
  return 0;
}

static int lua_wrapper_setWorld3DNormalFilter(lua_State* luaState) {
  setWorld3DNormalFilter3D(lua_toboolean(luaState, 1) != 0);
  return 0;
}

static int lua_wrapper_setPlaneNormalTexture(lua_State* luaState) {
  setPlaneNormalTexture3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2));
  return 0;
}

static int lua_wrapper_createBillboard(lua_State* luaState) {
  int32_t keyColor = luaL_optinteger(luaState, 2, -1);
  int32_t lit = luaL_optinteger(luaState, 3, 1);
  lua_pushinteger(luaState, createBillboard3D(luaL_checkinteger(luaState, 1), keyColor, lit != 0));
  return 1;
}

static int lua_wrapper_freeBillboard(lua_State* luaState) {
  lua_pushboolean(luaState, freeBillboard3D(luaL_checkinteger(luaState, 1)));
  return 1;
}

static int lua_wrapper_positionBillboard(lua_State* luaState) {
  positionBillboard3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3), luaL_checknumber(luaState, 4));
  return 0;
}

static int lua_wrapper_scaleBillboard(lua_State* luaState) {
  scaleBillboard3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2), luaL_checknumber(luaState, 3));
  return 0;
}

static int lua_wrapper_rotateBillboard(lua_State* luaState) {
  rotateBillboard3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2));
  return 0;
}

static int lua_wrapper_turnBillboard(lua_State* luaState) {
  turnBillboard3D(luaL_checkinteger(luaState, 1), luaL_checknumber(luaState, 2));
  return 0;
}

static int lua_wrapper_setBillboardEmissive(lua_State* luaState) {
  setBillboardEmissive3D(luaL_checkinteger(luaState, 1), luaColorArg(luaState, 2), luaColorArg(luaState, 3), luaColorArg(luaState, 4));
  return 0;
}

static int lua_wrapper_hideBillboard(lua_State* luaState) {
  hideBillboard3D(luaL_checkinteger(luaState, 1), luaL_checkinteger(luaState, 2) != 0);
  return 0;
}

static int lua_wrapper_renderWorld(lua_State* luaState) {
  gLuaWorld3DRendered = true;
  // Update now, defer presentation to frame end so OVER draws after
  // RenderWorld() also composite into the strips (spec 4.1).
  updateWorld3D();
  deferWorld3DFrame3D();
  return 0;
}

static int lua_wrapper_setViewport(lua_State* luaState) {
  int32_t x = luaL_checkinteger(luaState, 1);
  int32_t y = luaL_checkinteger(luaState, 2);
  int32_t w = luaL_checkinteger(luaState, 3);
  int32_t h = luaL_checkinteger(luaState, 4);
  setWorld3DViewport3D(x, y, w, h);
  return 0;
}

static int lua_wrapper_setZBufferEnabled(lua_State* luaState) {
  setWorld3DZBuffer3D(lua_toboolean(luaState, 1) != 0);
  return 0;
}

static int lua_wrapper_freeAll3D(lua_State* luaState) {
  resetWorld3D();
  return 0;
}


void initLua() {
  static bool bindingsInitiated = false;
  if (bindingsInitiated) {
    return;
  }
  luaState = lua_newstate(l_alloc_psram, NULL);
  lua_atpanic(luaState, &panic);
  lua_setwarnf(luaState, warnfoff, luaState);
  luaopen_base(luaState);
  luaopen_table(luaState);
  lua_setglobal(luaState, "table");
  luaopen_string(luaState);
  lua_setglobal(luaState, "string");
  luaopen_math(luaState);
  lua_setglobal(luaState, "math");

  lua_register(luaState, "SerialPrintln", (lua_CFunction) &lua_wrapper_serialPrintln);
  lua_register(luaState, "SerialPrint", (lua_CFunction) &lua_wrapper_serialPrint);
  lua_register(luaState, "ReadSerial", (lua_CFunction) &lua_wrapper_readSerial);
  lua_register(luaState, "RunScript", (lua_CFunction) &lua_wrapper_runScript);
  lua_register(luaState, "LoadSprite", (lua_CFunction) &lua_wrapper_loadSprite);
  lua_register(luaState, "LoadAnimSprite", (lua_CFunction) &lua_wrapper_loadAnimSprite);
  lua_register(luaState, "FreeSprite", (lua_CFunction) &lua_wrapper_freeSprite);
  lua_register(luaState, "DrawSprite", (lua_CFunction) &lua_wrapper_drawSprite);
  lua_register(luaState, "SetDrawTargetSprite", (lua_CFunction) &lua_wrapper_setDrawTargetSprite);
  lua_register(luaState, "SetDrawTargetFramebuffer", (lua_CFunction) &lua_wrapper_setDrawTargetFramebuffer);
  lua_register(luaState, "SpriteWidth", (lua_CFunction) &lua_wrapper_spriteWidth);
  lua_register(luaState, "SpriteHeight", (lua_CFunction) &lua_wrapper_spriteHeight);
  lua_register(luaState, "DrawMode7", (lua_CFunction) &lua_wrapper_drawMode7);
  lua_register(luaState, "Mode7WorldToScreen", (lua_CFunction) &lua_wrapper_mode7WorldToScreen);
  lua_register(luaState, "DrawString", (lua_CFunction) &lua_wrapper_drawString);
  lua_register(luaState, "DrawStringShaded", (lua_CFunction) &lua_wrapper_drawStringShaded);
  lua_register(luaState, "DrawRect", (lua_CFunction) &lua_wrapper_drawRect);
  lua_register(luaState, "FillRect", (lua_CFunction) &lua_wrapper_fillRect);
  lua_register(luaState, "DrawCircle", (lua_CFunction) &lua_wrapper_drawCircle);
  lua_register(luaState, "FillCircle", (lua_CFunction) &lua_wrapper_fillCircle);
  lua_register(luaState, "DrawLine", (lua_CFunction) &lua_wrapper_drawLine);
  lua_register(luaState, "DrawFastHLine", (lua_CFunction) &lua_wrapper_drawFastHLine);
  lua_register(luaState, "DrawFastVLine", (lua_CFunction) &lua_wrapper_drawFastVLine);
  lua_register(luaState, "FillSprite", (lua_CFunction) &lua_wrapper_fillSprite);
  lua_register(luaState, "SetTextColor", (lua_CFunction) &lua_wrapper_setTextColor);
  lua_register(luaState, "SetTextSize", (lua_CFunction) &lua_wrapper_setTextSize);
  lua_register(luaState, "SetTextDatum", (lua_CFunction) &lua_wrapper_setTextDatum);
  lua_register(luaState, "SetCursor", (lua_CFunction) &lua_wrapper_setCursor);
  lua_register(luaState, "Print", (lua_CFunction) &lua_wrapper_print);
  lua_register(luaState, "Println", (lua_CFunction) &lua_wrapper_println);
  lua_register(luaState, "PrefsSetString", (lua_CFunction) &lua_wrapper_prefsSetString);
  lua_register(luaState, "PrefsGetString", (lua_CFunction) &lua_wrapper_prefsGetString);
  lua_register(luaState, "PrefsSetInt", (lua_CFunction) &lua_wrapper_prefsSetInt);
  lua_register(luaState, "PrefsGetInt", (lua_CFunction) &lua_wrapper_prefsGetInt);
  lua_register(luaState, "PrefsSetNumber", (lua_CFunction) &lua_wrapper_prefsSetNumber);
  lua_register(luaState, "PrefsGetNumber", (lua_CFunction) &lua_wrapper_prefsGetNumber);
  lua_register(luaState, "PrefsGetBytes", (lua_CFunction) &lua_wrapper_prefsGetBytes);
  lua_register(luaState, "PrefsSetBytes", (lua_CFunction) &lua_wrapper_prefsSetBytes);
  lua_register(luaState, "CloseProgressionMenu", (lua_CFunction) &lua_wrapper_closeProgressionMenu);
  lua_register(luaState, "CloseWinScreen", (lua_CFunction) &lua_wrapper_closeWinScreen);
  lua_register(luaState, "Constrain", (lua_CFunction) &lua_wrapper_constrain);
  lua_register(luaState, "IsTouchInZone", (lua_CFunction) &lua_wrapper_isTouchInZone);
  lua_register(luaState, "IsTapInZone", (lua_CFunction) &lua_wrapper_isTapInZone);
  lua_register(luaState, "GetTouchX", (lua_CFunction) &lua_wrapper_getTouchX);
  lua_register(luaState, "GetTouchY", (lua_CFunction) &lua_wrapper_getTouchY);
  lua_register(luaState, "GetFreeRAM", (lua_CFunction) &lua_wrapper_getFreeRAM);
  lua_register(luaState, "GetFreePSRAM", (lua_CFunction) &lua_wrapper_getFreePSRAM);
  lua_register(luaState, "GetFreeSpriteSlots", (lua_CFunction) &lua_wrapper_getFreeSpriteSlots);
  lua_register(luaState, "DisableCaching", (lua_CFunction) &lua_wrapper_disableCaching);
  lua_register(luaState, "SetRoadColors", (lua_CFunction) &lua_wrapper_setRoadColors);
  lua_register(luaState, "SetRoadDrawFlags", (lua_CFunction) &lua_wrapper_setRoadDrawFlags);
  lua_register(luaState, "SetRoadDimensions", (lua_CFunction) &lua_wrapper_setRoadDimensions);
  lua_register(luaState, "DrawRaceOutdoor", (lua_CFunction) &lua_wrapper_drawRaceOutdoor);
  lua_register(luaState, "DrawRaceTunnel", (lua_CFunction) &lua_wrapper_drawRaceTunnel);
  lua_register(luaState, "CalculateRoadProperties", (lua_CFunction) &lua_wrapper_calculateRoadProperties);
  lua_register(luaState, "ProjectRoadPointToScreen", (lua_CFunction) &lua_wrapper_projectRoadPointToScreen);
  lua_register(luaState, "IsJoystickPresent", (lua_CFunction) &lua_wrapper_isJoystickPresent);
  lua_register(luaState, "GetJoystickXY", (lua_CFunction) &lua_wrapper_getJoystickXY);
  lua_register(luaState, "GetJoystickX", (lua_CFunction) &lua_wrapper_getJoystickX);
  lua_register(luaState, "GetJoystickY", (lua_CFunction) &lua_wrapper_getJoystickY);
  lua_register(luaState, "GetJoystickButton", (lua_CFunction) &lua_wrapper_getJoystickButton);

  String flags = "FLIPPED_H="+String(FLIPPED_H)+"\n"+\
                 "FLIPPED_V="+String(FLIPPED_V)+"\n"+\
                 "DITHER_TRANSPARENCY="+String(DITHER_TRANSPARENCY)+"\n"+\
                 "ALIGN_H_LEFT="+String(ALIGN_H_LEFT)+"\n"+\
                 "ALIGN_H_CENTER="+String(ALIGN_H_CENTER)+"\n"+\
                 "ALIGN_H_RIGHT="+String(ALIGN_H_RIGHT)+"\n"+\
                 "ALIGN_V_TOP="+String(ALIGN_V_TOP)+"\n"+\
                 "ALIGN_V_CENTER="+String(ALIGN_V_CENTER)+"\n"+\
                 "ALIGN_V_BOTTOM="+String(ALIGN_V_BOTTOM)+"\n"+\
                 "TRANSP_OFF="+String(TRANSP_OFF)+"\n"+\
                 "TRANSP_MASK="+String(TRANSP_MASK);
  lua_dostring(flags.c_str(), "init()");
  lua_register(luaState, "LoadMesh", (lua_CFunction) &lua_wrapper_loadMesh);
  lua_register(luaState, "CreateCube", (lua_CFunction) &lua_wrapper_createCube);
  lua_register(luaState, "CreateSphere", (lua_CFunction) &lua_wrapper_createSphere);
  lua_register(luaState, "CreateQuad", (lua_CFunction) &lua_wrapper_createQuad);
  lua_register(luaState, "CreatePlane", (lua_CFunction) &lua_wrapper_createPlane);
  lua_register(luaState, "FreeMesh", (lua_CFunction) &lua_wrapper_freeMesh);
  lua_register(luaState, "SetMeshColor", (lua_CFunction) &lua_wrapper_setMeshColor);
  lua_register(luaState, "SetMeshEmissive", (lua_CFunction) &lua_wrapper_setMeshEmissive);
  lua_register(luaState, "LoadTexture", (lua_CFunction) &lua_wrapper_loadTexture);
  lua_register(luaState, "FreeTexture", (lua_CFunction) &lua_wrapper_freeTexture);
  lua_register(luaState, "SetMeshTexture", (lua_CFunction) &lua_wrapper_setMeshTexture);
  lua_register(luaState, "SetMeshNormalTexture", (lua_CFunction) &lua_wrapper_setMeshNormalTexture);
  lua_register(luaState, "SetMeshFlipped", (lua_CFunction) &lua_wrapper_setMeshFlipped);
  lua_register(luaState, "CreateEntity", (lua_CFunction) &lua_wrapper_createEntity);
  lua_register(luaState, "CreatePivot", (lua_CFunction) &lua_wrapper_createPivot);
  lua_register(luaState, "FreeEntity", (lua_CFunction) &lua_wrapper_freeEntity);
  lua_register(luaState, "MoveEntity", (lua_CFunction) &lua_wrapper_moveEntity);
  lua_register(luaState, "PositionEntity", (lua_CFunction) &lua_wrapper_positionEntity);
  lua_register(luaState, "RotateEntity", (lua_CFunction) &lua_wrapper_rotateEntity);
  lua_register(luaState, "TurnEntity", (lua_CFunction) &lua_wrapper_turnEntity);
  lua_register(luaState, "ScaleEntity", (lua_CFunction) &lua_wrapper_scaleEntity);
  lua_register(luaState, "EntityColor", (lua_CFunction) &lua_wrapper_entityColor);
  lua_register(luaState, "EntityEmissive", (lua_CFunction) &lua_wrapper_entityEmissive);
  lua_register(luaState, "SetEntityTexture", (lua_CFunction) &lua_wrapper_setEntityTexture);
  lua_register(luaState, "HideEntity", (lua_CFunction) &lua_wrapper_hideEntity);
  lua_register(luaState, "LinkEntity", (lua_CFunction) &lua_wrapper_linkEntity);
  lua_register(luaState, "EntityOrder", (lua_CFunction) &lua_wrapper_entityOrder);
  lua_register(luaState, "CreateCamera", (lua_CFunction) &lua_wrapper_createCamera);
  lua_register(luaState, "FreeCamera", (lua_CFunction) &lua_wrapper_freeCamera);
  lua_register(luaState, "PositionCamera", (lua_CFunction) &lua_wrapper_positionCamera);
  lua_register(luaState, "RotateCamera", (lua_CFunction) &lua_wrapper_rotateCamera);
  lua_register(luaState, "TurnCamera", (lua_CFunction) &lua_wrapper_turnCamera);
  lua_register(luaState, "CameraZoom", (lua_CFunction) &lua_wrapper_cameraZoom);
  lua_register(luaState, "CameraRange", (lua_CFunction) &lua_wrapper_cameraRange);
  lua_register(luaState, "AmbientLight", (lua_CFunction) &lua_wrapper_ambientLight);
  lua_register(luaState, "CreateLight", (lua_CFunction) &lua_wrapper_createLight);
  lua_register(luaState, "FreeLight", (lua_CFunction) &lua_wrapper_freeLight);
  lua_register(luaState, "SetLightDirection", (lua_CFunction) &lua_wrapper_setLightDirection);
  lua_register(luaState, "SetLightCone", (lua_CFunction) &lua_wrapper_setLightCone);
  lua_register(luaState, "SetLightColor", (lua_CFunction) &lua_wrapper_setLightColor);
  lua_register(luaState, "SetLightRange", (lua_CFunction) &lua_wrapper_setLightRange);
  lua_register(luaState, "SetShadingMode", (lua_CFunction) &lua_wrapper_setShadingMode);
  lua_register(luaState, "GetShadingMode", (lua_CFunction) &lua_wrapper_getShadingMode);
  lua_register(luaState, "SetEntityShadingMode", (lua_CFunction) &lua_wrapper_setEntityShadingMode);
  lua_register(luaState, "SetLightBlockMode", (lua_CFunction) &lua_wrapper_setLightBlockMode);
  lua_register(luaState, "SetWorld3DNormalFilter", (lua_CFunction) &lua_wrapper_setWorld3DNormalFilter);
  lua_register(luaState, "SetPlaneNormalTexture", (lua_CFunction) &lua_wrapper_setPlaneNormalTexture);
  lua_register(luaState, "CreateBillboard", (lua_CFunction) &lua_wrapper_createBillboard);
  lua_register(luaState, "FreeBillboard", (lua_CFunction) &lua_wrapper_freeBillboard);
  lua_register(luaState, "PositionBillboard", (lua_CFunction) &lua_wrapper_positionBillboard);
  lua_register(luaState, "ScaleBillboard", (lua_CFunction) &lua_wrapper_scaleBillboard);
  lua_register(luaState, "RotateBillboard", (lua_CFunction) &lua_wrapper_rotateBillboard);
  lua_register(luaState, "TurnBillboard", (lua_CFunction) &lua_wrapper_turnBillboard);
  lua_register(luaState, "SetBillboardEmissive", (lua_CFunction) &lua_wrapper_setBillboardEmissive);
  lua_register(luaState, "HideBillboard", (lua_CFunction) &lua_wrapper_hideBillboard);
  lua_register(luaState, "RenderWorld", (lua_CFunction) &lua_wrapper_renderWorld);
  lua_register(luaState, "SetViewport", (lua_CFunction) &lua_wrapper_setViewport);
  lua_register(luaState, "SetZBufferEnabled", (lua_CFunction) &lua_wrapper_setZBufferEnabled);
  lua_register(luaState, "FreeAll3D", (lua_CFunction) &lua_wrapper_freeAll3D);
  lua_pushinteger(luaState, LIGHT3D_TYPE_POINT);
  lua_setglobal(luaState, "POINTLIGHT");
  lua_pushinteger(luaState, LIGHT3D_TYPE_SPOT);
  lua_setglobal(luaState, "SPOTLIGHT");
  lua_pushinteger(luaState, LIGHT3D_TYPE_DIRECTIONAL);
  lua_setglobal(luaState, "DIRECTIONALLIGHT");
  lua_pushinteger(luaState, SHADING3D_VERTEX);
  lua_setglobal(luaState, "VERTEXSHADING");
  lua_pushinteger(luaState, SHADING3D_PERPIXEL);
  lua_setglobal(luaState, "PERPIXELSHADING");
  bindingsInitiated = true;
}

void initGames_lua(String gamePath, GameConfig* pGameConfig, String* errorMessage) {
  String ignoreErrorMessage;
  readGameConfig(gamePath, &gameConfig, errorMessage);
  // A partial serial line from a previous game must not splice into this one.
  luaSerialLineLen = 0;
  setWorld3DDebug3D(systemConfig.debugLogRender3D);
  setWorld3DSplitXf3D(systemConfig.renderSplitXf3D);
  resetWorld3D();
  // Games default to the area not covered by system UI and the pressure/time
  // bars; a game can change it with SetViewport(x, y, w, h).
  setWorld3DViewport3D(0, 21, SCREEN_WIDTH, SCREEN_HEIGHT - 72);
  initLua();
  String variablesString = "Ms="+String(millis())+"\n"+\
                    "LeftHandedMode="+String(systemConfig.leftHandMode ? "true\n" : "false\n");
  lua_dostring(variablesString.c_str(), "initGames_lua()");
  luaGamePath = gamePath;
  String luaGameIniPath = gamePath + "gameconfig.ini";
  String output;
  Serial.print("LUA GAME INI PATH: ");
  Serial.println(luaGameIniPath);
  getIniValue(luaGameIniPath, "[game]", "strictMode", &output, &ignoreErrorMessage);
  luaStrictMode = output.equalsIgnoreCase("true");
  luaCacheGameCode = true;

  setGamePrefsNamespace(gameConfig.prefsNamespace.c_str());

  lua_dofile(luaGamePath + "init.lua");
}

// Global setters for the framework's per-frame game-data feeds. The old path
// built a ~700-char String (26 heap round-trips) and lua_dostring'd it — the
// chunk compile+parse ran EVERY frame (blow=1.28ms measured). Same globals,
// same types; Pressure keeps full float precision instead of String(float)'s
// 2-decimal rounding (a sub-0.005 behavior delta, strictly more accurate).
static void blowGlobalBool(const char* name, bool v) {
  lua_pushboolean(luaState, v);
  lua_setglobal(luaState, name);
}
static void blowGlobalInt(const char* name, long long v) {
  lua_pushinteger(luaState, (lua_Integer)v);
  lua_setglobal(luaState, name);
}

// File-scope so luaResetBlowJumpTiming (test-only) can zero them between
// runs; the production path never resets — deltas must carry across frames.
static uint32_t sBlowLastMs = 0;
static int32_t sBlowLastKnownTaskNumber = -1;
static uint32_t sBlowLastRepetition = 0;
static uint32_t sJumpLastMs = 0;
static int32_t sJumpLastKnownTaskNumber = -1;
static uint32_t sJumpLastRepetition = 0;
static uint32_t sJumpLastBonusRepetition = 0;
static uint32_t sJumpLastJumpMs = 0;

void updateBlowData(BlowData* blowData) {
  int64_t blowT0 = esp_timer_get_time();
  int32_t taskNumber = blowData->taskNumber + blowData->cycleNumber * blowData->totalTaskNumber;
  bool isNewTask = taskNumber != sBlowLastKnownTaskNumber;
  blowGlobalBool("CurrentlyBlowing", blowData->currentlyBlowing);
  blowGlobalInt("Ms", blowData->ms);
  blowGlobalInt("MsDelta", isNewTask ? 1 : (long long)(blowData->ms - sBlowLastMs));
  blowGlobalInt("BlowStartMs", blowData->blowStartMs);
  blowGlobalInt("BlowEndMs", blowData->blowEndMs);
  blowGlobalInt("TargetDurationMs", blowData->targetDurationMs);
  blowGlobalInt("CycleNumber", blowData->cycleNumber);
  blowGlobalInt("TotalCycleNumber", blowData->totalCycleNumber);
  blowGlobalInt("CurrentRepetition", blowData->blowCount);
  blowGlobalBool("NewRepetition", blowData->blowCount > sBlowLastRepetition);
  blowGlobalInt("Repetitions", blowData->totalBlowCount);
  lua_pushnumber(luaState, blowData->pressure);
  lua_setglobal(luaState, "Pressure");
  blowGlobalInt("PeakPressure", blowData->peakPressure);
  blowGlobalInt("MinPressure", blowData->minPressure);
  blowGlobalInt("CumulativeError", blowData->cumulativeError);
  blowGlobalInt("Fails", blowData->fails);
  blowGlobalInt("TaskType", blowData->taskType);
  blowGlobalInt("LastBlowStatus", blowData->lastBlowStatus);
  blowGlobalInt("TotalTimeSpentBreathing", blowData->totalTimeSpentBreathing);
  blowGlobalInt("TaskStartMs", blowData->taskStartMs);
  blowGlobalInt("CumulatedTaskNumber",
               blowData->taskNumber + blowData->cycleNumber * blowData->totalTaskNumber);
  blowGlobalInt("TaskNumber", taskNumber);
  blowGlobalInt("TotalTaskNumber", blowData->totalTaskNumber);
  blowGlobalBool("IsNewTask", isNewTask);
  blowGlobalInt("BreathingScore", blowData->breathingScore);
  blowGlobalBool("LeftHandedMode", systemConfig.leftHandMode);
  sBlowLastKnownTaskNumber = taskNumber;
  sBlowLastMs = blowData->ms;
  sBlowLastRepetition = blowData->blowCount;
  addWorld3DPartUs3D(W3D_PART_BLOW, (int32_t)(esp_timer_get_time() - blowT0));
}

void updateJumpData(JumpData* jumpData) {
  int64_t jumpT0 = esp_timer_get_time();
  int32_t taskNumber = jumpData->taskNumber + jumpData->cycleNumber * jumpData->totalTaskNumber;
  bool isNewTask = taskNumber != sJumpLastKnownTaskNumber;
  if (jumpData->jumpCount > sJumpLastRepetition) {
    sJumpLastJumpMs = jumpData->ms;
  }
  blowGlobalInt("Ms", jumpData->ms);
  blowGlobalInt("MsDelta", isNewTask ? 1 : (long long)(jumpData->ms - sJumpLastMs));
  blowGlobalInt("CycleNumber", jumpData->cycleNumber);
  blowGlobalInt("TotalCycleNumber", jumpData->totalCycleNumber);
  blowGlobalInt("CumulatedTaskNumber",
               jumpData->taskNumber + jumpData->cycleNumber * jumpData->totalTaskNumber);
  blowGlobalInt("TaskNumber", taskNumber);
  blowGlobalInt("TotalTaskNumber", jumpData->totalTaskNumber);
  blowGlobalInt("TaskType", PROFILE_TASK_TYPE_TRAMPOLINE);
  blowGlobalInt("CurrentRepetition", jumpData->jumpCount);
  blowGlobalInt("CurrentBonusRepetition", jumpData->bonusJumpCount);
  blowGlobalBool("CurrentlyJumping", jumpData->currentlyJumping);
  blowGlobalBool("NewRepetition", jumpData->jumpCount > sJumpLastRepetition);
  blowGlobalBool("NewBonusRepetition", jumpData->bonusJumpCount > sJumpLastBonusRepetition);
  blowGlobalInt("MsLeft", jumpData->msLeft);
  blowGlobalInt("LastJumpMs", sJumpLastJumpMs);
  blowGlobalBool("LeftHandedMode", systemConfig.leftHandMode);
  sJumpLastKnownTaskNumber = taskNumber;
  sJumpLastMs = jumpData->ms;
  sJumpLastRepetition = jumpData->jumpCount;
  addWorld3DPartUs3D(W3D_PART_BLOW, (int32_t)(esp_timer_get_time() - jumpT0));
}

// Test seam: host tests drive these feeds in isolation, and the delta /
// repetition state above would otherwise leak across test cases. The
// production path never calls this.
void luaResetBlowJumpTiming() {
  sBlowLastMs = 0;
  sBlowLastKnownTaskNumber = -1;
  sBlowLastRepetition = 0;
  sJumpLastMs = 0;
  sJumpLastKnownTaskNumber = -1;
  sJumpLastRepetition = 0;
  sJumpLastBonusRepetition = 0;
  sJumpLastJumpMs = 0;
}

void luaResetLuaGamePath() { luaGamePath = ""; }

void drawShortBlowGame_lua(GfxContext* display, BlowData* blowData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateBlowData(blowData);
  runTimedGameScript(luaGamePath + gameConfig.pepShortScriptPath);
}

void drawLongBlowGame_lua(GfxContext* display, BlowData* blowData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateBlowData(blowData);
  runTimedGameScript(luaGamePath + gameConfig.pepLongScriptPath);
}

void drawEqualBlowGame_lua(GfxContext* display, BlowData* blowData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateBlowData(blowData);
  runTimedGameScript(luaGamePath + gameConfig.pepEqualScriptPath);
}

void drawTrampolineGame_lua(GfxContext* display, JumpData* jumpData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateJumpData(jumpData);
  runTimedGameScript(luaGamePath + gameConfig.trampolineScriptPath);
}

void drawInhalationGame_lua(GfxContext* display, BlowData* blowData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateBlowData(blowData);
  runTimedGameScript(luaGamePath + gameConfig.inhalationScriptPath);
}

void drawInhalationBlowGame_lua(GfxContext* display, BlowData* blowData, String* errorMessage) {
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  updateBlowData(blowData);
  runTimedGameScript(luaGamePath + gameConfig.inhalationPepScriptPath);
}

bool displayProgressionMenu_lua(GfxContext* display, String *errorMessage) {
  luaProgressionMenuRunning = true;
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  lua_dostring(("Ms="+String(millis())).c_str(), "displayProgressionMenu_lua()");
  String error = lua_dofile(luaGamePath + gameConfig.progressionMenuScriptPath);
  if (!error.isEmpty()) {
    errorMessage->concat(error);
    return false;
  }
  return luaProgressionMenuRunning;
}

void endGame_lua(String *errorMessage) {
  lua_dofile(luaGamePath + "end.lua", true);
  Serial.print("Collect garbage after running end script, free RAM before: ");
  Serial.println(ESP.getFreeHeap());
  lua_gc(luaState, LUA_GCCOLLECT, 0);
  Serial.print("Free RAM after: ");
  Serial.println(ESP.getFreeHeap());
}

bool displayWinScreen_lua(GfxContext* display, String *errorMessage) {
  if (gameConfig.winScreenScriptPath.isEmpty()) {
    Serial.println("No win screen script defined, skipping...");
    luaWinScreenRunning = false;
    return false;
  }
  luaWinScreenRunning = true;
  luaFrameStart();
  luaFramebuffer = display;
  if (luaDisplay == nullptr) {
    luaDisplay = display;
  }
  lua_dostring(("Ms="+String(millis())).c_str(), "displayWinScreen_lua()");
  String error = lua_dofile(luaGamePath + gameConfig.winScreenScriptPath);
  if (!error.isEmpty()) {
    errorMessage->concat(error);
    return false;
  }
  return luaWinScreenRunning;
}
