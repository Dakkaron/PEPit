/*
 * PEPitCompat — game-selection page parity: the recorded page (gfxRec* ops
 * strip-presented into the panel buffer) must equal the fork page drawn on
 * spr. Exercises the menu infrastructure: keyed menu-sprite mirrors (0xf81f
 * load-bake + blit key), the word-wrapped name stack (BC_DATUM centering),
 * and the selection highlight fillRects. requiredTaskTypes=0 matches any
 * non-hidden game, so the fixtures are minimal.
 */

#include "catch_amalgamated.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "Arduino.h"
#include "SD_MMC.h"
#include "gfx2d.hpp"
#include "gfxHandler.hpp"
#include "games/games.h"
#include "hardware/MyFont.h"
#include "TFT_eSPI.h"
#include "engine3d.hpp"
#include "updateHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

namespace {

constexpr int kMenuW = 320;
constexpr int kMenuH = 240;

// 24-bit BMP (BITMAPINFOHEADER, BI_RGB, bottom-up, rows padded to 4 bytes).
std::string makeBmp(int w, int h, uint8_t bgR, uint8_t bgG, uint8_t bgB,
                    uint8_t fgR, uint8_t fgG, uint8_t fgB) {
  auto put16 = [](std::string& s, uint16_t v) {
    s.push_back((char)(v & 0xFF));
    s.push_back((char)((v >> 8) & 0xFF));
  };
  auto put32 = [](std::string& s, uint32_t v) {
    s.push_back((char)(v & 0xFF));
    s.push_back((char)((v >> 8) & 0xFF));
    s.push_back((char)((v >> 16) & 0xFF));
    s.push_back((char)((v >> 24) & 0xFF));
  };
  const int rowBytes = (w * 3 + 3) & ~3;
  const int imgBytes = rowBytes * h;
  std::string s;
  s.push_back('B');
  s.push_back('M');
  put32(s, 14 + 40 + imgBytes);
  put16(s, 0);
  put16(s, 0);
  put32(s, 14 + 40);
  put32(s, 40);
  put32(s, (uint32_t)w);
  put32(s, (uint32_t)h);
  put16(s, 1);
  put16(s, 24);
  put32(s, 0);
  put32(s, (uint32_t)imgBytes);
  put32(s, 2835);
  put32(s, 2835);
  put32(s, 0);
  put32(s, 0);
  for (int y = h - 1; y >= 0; y--) {
    for (int x = 0; x < w; x++) {
      const bool fg = (x >= w / 4 && x < w - w / 4 && y >= h / 4 && y < h - h / 4);
      s.push_back((char)(fg ? fgB : bgB));
      s.push_back((char)(fg ? fgG : bgG));
      s.push_back((char)(fg ? fgR : bgR));
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
  return s;
}

struct SprGuard {
  SprGuard() {
    spr.setColorDepth(16);
    spr.createSprite(320, 240, 2);
    spr.frameBuffer(1);
    spr.fillSprite(TFT_BLACK);
    spr.setFreeFont(&Font5x7Fixed);
    spr.setTextColor(TFT_WHITE);
    spr.setTextSize(1);
    spr.setTextDatum(TL_DATUM);
  }
  ~SprGuard() { spr.deleteSprite(); }
};

struct ChromeFlagGuard {
  ~ChromeFlagGuard() { gfxChromeRecord3D = false; }
};

void seedMenuFixtures(const std::filesystem::path& root) {
  // Two visible games; the long names exercise the word-wrap stack (>13
  // chars). Logo background = 0xf81f (magenta) — the menu sprite key, so the
  // key-drop path is genuinely exercised on both stacks.
  for (int i = 0; i < 2; i++) {
    const std::string n = std::to_string(i);
    const std::string name = i == 0 ? "Blas Test Spiel" : "Kurzer Name";
    pepit_test::writeSdFile(root, "games/game" + n + "/gameconfig.ini",
                            "[game]\nname=" + name + "\ntemplate=monster\nprefsNamespace=menu-test-" + n + "\nisHidden=false\n");
    pepit_test::writeSdFile(root, "games/game" + n + "/logo.bmp",
                            makeBmp(32, 32, 255, 0, 255, 40 + i * 100, 160, 200));
  }
  // Page arrows (drawn with drawLeftArrow/drawRightArrow = true).
  pepit_test::writeSdFile(root, "gfx/arrow_left.bmp", makeBmp(24, 24, 255, 0, 255, 200, 200, 40));
  pepit_test::writeSdFile(root, "gfx/arrow_right.bmp", makeBmp(24, 24, 255, 0, 255, 40, 200, 200));
}

void seedProfileFixtures(const std::filesystem::path& root) {
  // Two profiles with keyed portraits + the page's menu icons.
  std::string ini;
  for (int i = 0; i < 2; i++) {
    const std::string name = i == 0 ? "Profil Ein Sehr Langer Name" : "P2";
    ini += "[profile_" + std::to_string(i) + "]\n";
    ini += "name=" + name + "\n";
    ini += "imagePath=gfx/profile" + std::to_string(i) + ".bmp\n";
    ini += "cycles=1\n";
    ini += "task_0_type=pepLong\n";
    ini += "task_0_minStrength=110\n";
    ini += "task_0_targetStrength=200\n";
    ini += "task_0_repetitions=10\n";
    ini += "task_0_time=5000\n";
    pepit_test::writeSdFile(root, "gfx/profile" + std::to_string(i) + ".bmp",
                            makeBmp(24, 24, 255, 0, 255, 60 + i * 90, 200, 120));
  }
  pepit_test::writeSdFile(root, "profiles.ini", ini);
  pepit_test::writeSdFile(root, "gfx/progressionmenu.bmp", makeBmp(16, 16, 255, 0, 255, 250, 120, 40));
  pepit_test::writeSdFile(root, "gfx/executionlist.bmp", makeBmp(16, 16, 255, 0, 255, 40, 120, 250));
  pepit_test::writeSdFile(root, "gfx/systemupdate.bmp", makeBmp(16, 16, 255, 0, 255, 120, 250, 120));
}

}  // namespace

TEST_CASE("game selection page: recorded strip present == fork page pixels",
          "[gfx][menu]") {
  auto root = pepit_test::makeSdRoot("menu_page");
  seedMenuFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  String err;
  initSelectionMetadata(2, 0, &err);
  REQUIRE(err.isEmpty());

  // Page content is static (fixed names/logos, no millis-driven text) — no
  // blink retry window needed; one shot per direction.
  for (uint32_t joystickSelection : {0u, 1u, 5u}) {
    // Pass A: the fork page on spr.
    spr.fillSprite(TFT_BLACK);
    gfxChromeRecord3D = false;
    drawGameSelectionPage(&spr, 0, 2, true, true, 0, joystickSelection, &err);
    REQUIRE(err.isEmpty());
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Pass B: the recorded page strip-presented into the panel buffer.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    gfxChromeRecord3D = true;
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    drawGameSelectionPage(&spr, 0, 2, true, true, 0, joystickSelection, &err);
    REQUIRE(err.isEmpty());
    presentRecordedFrame3D();
    gfxChromeRecord3D = false;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("joystickSelection " << joystickSelection << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t firstA = 0, firstB = 0;
    for (int y = 0; y < kMenuH; y++) {
      for (int x = 0; x < kMenuW; x++) {
        const uint16_t a = ref[(size_t)y * kMenuW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
            firstA = a;
            firstB = b;
          }
        }
      }
    }
    INFO("joystickSelection " << joystickSelection << ": " << diffs << " diffs, first at ("
                              << firstX << "," << firstY << ") a=0x" << std::hex << firstA
                              << " b=0x" << firstB << std::dec);
    REQUIRE(diffs == 0);
  }

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("profile selection page: recorded strip present == fork page pixels",
          "[gfx][menuprofile]") {
  auto root = pepit_test::makeSdRoot("menu_profile_page");
  seedProfileFixtures(root);
  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  String err;
  initProfileSelectionMetadata(2, &err);
  REQUIRE(err.isEmpty());

  // Both update statuses: NOT_AVAILABLE (plain page) and AVAILABLE (BR_DATUM
  // "System-Update verfügbar" text + icon). Page content is static — no blink
  // retry window needed.
  for (uint8_t status : {FIRMWARE_UPDATE_NOT_AVAILABLE, FIRMWARE_UPDATE_AVAILABLE}) {
    for (uint32_t joystickSelection : {0u, 1u}) {
      spr.fillSprite(TFT_BLACK);
      gfxChromeRecord3D = false;
      drawProfileSelectionPage(&spr, 0, 2, true, true, status, joystickSelection, &err);
      REQUIRE(err.isEmpty());
      std::vector<uint16_t> ref((size_t)kMenuW * kMenuH);
      REQUIRE(spr.getPointer() != nullptr);
      std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

      std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
      gfxChromeRecord3D = true;
      gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
      gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      drawProfileSelectionPage(&spr, 0, 2, true, true, status, joystickSelection, &err);
      REQUIRE(err.isEmpty());
      presentRecordedFrame3D();
      gfxChromeRecord3D = false;

      int sentinelPixels = 0;
      for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
        if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
      }
      INFO("status " << (int)status << " joystick " << joystickSelection
                     << ": sentinel pixels: " << sentinelPixels);
      REQUIRE(sentinelPixels == 0);

      int diffs = 0;
      int firstX = -1, firstY = -1;
      uint16_t firstA = 0, firstB = 0;
      for (int y = 0; y < kMenuH; y++) {
        for (int x = 0; x < kMenuW; x++) {
          const uint16_t a = ref[(size_t)y * kMenuW + x];
          const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
          if (a != b) {
            diffs++;
            if (firstX < 0) {
              firstX = x;
              firstY = y;
              firstA = a;
              firstB = b;
            }
          }
        }
      }
      INFO("status " << (int)status << " joystick " << joystickSelection << ": " << diffs
                     << " diffs, first at (" << firstX << "," << firstY << ") a=0x" << std::hex
                     << firstA << " b=0x" << firstB << std::dec);
      REQUIRE(diffs == 0);
    }
  }

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("datetime digit selector: recorded strip present == fork pixels",
          "[gfx][datetime]") {
  auto root = pepit_test::makeSdRoot("datetime_selector");
  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Static content (fixed digit, no touch on host) — no retry window needed.
  for (int32_t value : {0, 15, 23}) {
    int32_t digit = value;
    spr.fillSprite(TFT_BLACK);
    gfxChromeRecord3D = false;
    displayDigitSelector(&digit, 0, 23, 2, 10, 105);
    REQUIRE(digit == value);  // no touch => no change
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    gfxChromeRecord3D = true;
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    displayDigitSelector(&digit, 0, 23, 2, 10, 105);
    presentRecordedFrame3D();
    gfxChromeRecord3D = false;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("value " << value << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t firstA = 0, firstB = 0;
    for (int y = 0; y < kMenuH; y++) {
      for (int x = 0; x < kMenuW; x++) {
        const uint16_t a = ref[(size_t)y * kMenuW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
            firstA = a;
            firstB = b;
          }
        }
      }
    }
    INFO("value " << value << ": " << diffs << " diffs, first at (" << firstX << ","
                  << firstY << ") a=0x" << std::hex << firstA << " b=0x" << firstB << std::dec);
    REQUIRE(diffs == 0);
  }

  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("game description frame: recorded strip present == fork pixels",
          "[gfx][description]") {
  auto root = pepit_test::makeSdRoot("game_description");
  // A game with a scrollable description: # (size 2), - (bullet), * (yellow
  // segment), indented + plain lines — enough lines that the scrollbar draws.
  pepit_test::writeSdFile(root, "games/descGame/gameconfig.ini",
                          "[game]\nname=Desc Game\ntemplate=monster\nprefsNamespace=desc-test\nisHidden=false\n");
  std::string desc = "#Desc Game Title\n- Blows are *important* here\n";
  for (int i = 0; i < 16; i++) {
    desc += "- bullet point number " + std::to_string(i) + "\n";
  }
  desc += "  Indented continuation line\nPlain white closing line\n";
  pepit_test::writeSdFile(root, "games/descGame/description.txt", desc);

  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  const String gamePath = "/games/descGame/";
  // Both focus states (which button is highlighted); static content — no blink
  // window needed.
  for (int32_t focusedButton : {0, 1}) {
    // Pass A: the fork frame on spr (drawDescriptionFrame clears + draws).
    gfxChromeRecord3D = false;
    drawGameDescriptionFrameForTest(&spr, gamePath, 0, focusedButton);
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH);
    REQUIRE(spr.getPointer() != nullptr);
    std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

    // Pass B: the recorded frame strip-presented into the panel buffer.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    gfxChromeRecord3D = true;
    drawGameDescriptionFrameForTest(&spr, gamePath, 0, focusedButton);
    presentRecordedFrame3D();
    gfxChromeRecord3D = false;

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("focusedButton " << focusedButton << ": sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    int diffs = 0;
    int firstX = -1, firstY = -1;
    uint16_t firstA = 0, firstB = 0;
    for (int y = 0; y < kMenuH; y++) {
      for (int x = 0; x < kMenuW; x++) {
        const uint16_t a = ref[(size_t)y * kMenuW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) {
            firstX = x;
            firstY = y;
            firstA = a;
            firstB = b;
          }
        }
      }
    }
    INFO("focusedButton " << focusedButton << ": " << diffs << " diffs, first at ("
                          << firstX << "," << firstY << ") a=0x" << std::hex << firstA
                          << " b=0x" << firstB << std::dec);
    REQUIRE(diffs == 0);
  }

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}

TEST_CASE("execution list frame: recorded strip present == fork pixels",
          "[gfx][execlist]") {
  auto root = pepit_test::makeSdRoot("exec_list");
  // Arrow sprites (keyed 0xf81f background, like the menu logos).
  pepit_test::writeSdFile(root, "gfx/arrow_up.bmp", makeBmp(24, 24, 255, 0, 255, 200, 200, 40));
  pepit_test::writeSdFile(root, "gfx/arrow_down.bmp", makeBmp(24, 24, 255, 0, 255, 40, 200, 200));
  SprGuard g;
  ChromeFlagGuard flagGuard;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  const bool savedDevServer = systemConfig.devServer;
  systemConfig.devServer = false;
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // CSV: header (skipped by the startsWith check) + rows; the first two share
  // a date (grouped, no separator), the third differs (separator + date shown).
  // Static content (no touch on host => no scroll / deepSleepReset) — no blink
  // window needed. skipLines/totalLineCount compute on the first call and are
  // shared by both passes.
  char log[] = "profileName;executionDate;executionTime\n"
               "TestProfile;2026-12-23;14:30;3;1;5000\n"
               "TestProfile;2026-12-23;14:35;2;2;7000\n"
               "OtherProfile;2026-12-22;09:00;5;0;3000\n";

  String err;
  // Pass A: the fork frame on spr.
  gfxChromeRecord3D = false;
  displayExecutionList(&spr, log, &err);
  REQUIRE(err.isEmpty());
  std::vector<uint16_t> ref((size_t)kMenuW * kMenuH);
  REQUIRE(spr.getPointer() != nullptr);
  std::memcpy(ref.data(), spr.getPointer(), ref.size() * sizeof(uint16_t));

  // Pass B: the recorded frame strip-presented into the panel buffer.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  gfxChromeRecord3D = true;
  displayExecutionList(&spr, log, &err);
  REQUIRE(err.isEmpty());
  presentRecordedFrame3D();
  gfxChromeRecord3D = false;

  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);

  int diffs = 0;
  int firstX = -1, firstY = -1;
  uint16_t firstA = 0, firstB = 0;
  for (int y = 0; y < kMenuH; y++) {
    for (int x = 0; x < kMenuW; x++) {
      const uint16_t a = ref[(size_t)y * kMenuW + x];
      const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
      if (a != b) {
        diffs++;
        if (firstX < 0) {
          firstX = x;
          firstY = y;
          firstA = a;
          firstB = b;
        }
      }
    }
  }
  INFO(diffs << " diffs, first at (" << firstX << "," << firstY << ") a=0x" << std::hex
             << firstA << " b=0x" << firstB << std::dec);
  REQUIRE(diffs == 0);

  systemConfig.devServer = savedDevServer;
  gfx2d::gfx2dAppRecorderRelease();
}