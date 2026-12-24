/*
 * PEPitCompat — game-selection page parity: the recorded page ops must
 * strip-present into the panel buffer exactly as they replay full-frame
 * (Step 5b: the fork page path is gone; the replay is the reference).
 * Exercises the menu infrastructure: keyed menu-sprite mirrors (0xf81f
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
#include "constants.h"
#include "hardware/MyFont.h"
#include "sdl_panel.hpp"
#include "engine3d.hpp"
#include "updateHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

// Seam into physioProtocolHandler.cpp (defined there without a header — this
// change stays within two files): the task-change screen's per-frame record
// logic, OK-button deadline latching included.
void recordRotateScreenFrame(uint32_t& displayOkButtonMs, bool& okButtonVisible, uint32_t nowMs,
                             int imageSlot, bool imageReady, const String& changeMessage,
                             uint16_t textColor);

// Seams into touchHandler.cpp (defined there without a header — same pattern
// as recordRotateScreenFrame): the recorded calibration corner + completion
// frames.
void recordTouchCalibrationFrame(int32_t point, uint16_t textColor);
void recordTouchCalibrationDoneFrame(uint16_t textColor);

// Seams into main.cpp (defined there without a header — same pattern): the
// boot splash frames + the PSRAM-backed splash.bmp slot loader.
void recordSplashGreetingFrame();
int loadSplashBmpSprite(const char* path);
void recordSplashBmpFrame(int slot);
void recordSplashVersionFrame(const String& text, uint16_t textColor, int bmpSlot);
void recordSplashClearFrame();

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

// forkText carries the production text state (initGfxHandler's white/size-1/
// TL datum + the free font); save/restore keeps one test's state from leaking
// into the next.
struct ForkTextGuard {
  ForkTextGuard() : saved(forkText) {
    forkText.setTextColor(TFT_WHITE);
    forkText.setTextSize(1);
    forkText.setTextDatum(TL_DATUM);
    forkText.setCursor(0, 0);
    forkText.setFreeFont(&Font5x7Fixed);
  }
  ~ForkTextGuard() { forkText = saved; }
private:
  ForkTextState saved;
};

void seedMenuFixtures(const std::filesystem::path& root) {
  // Two visible games; the long names exercise the word-wrap stack (>13
  // chars). Logo background = 0xf81f (magenta) — the menu sprite key, so the
  // key-drop path is genuinely exercised on both stacks.
  for (int i = 0; i < 2; i++) {
    const std::string n = std::to_string(i);
    const std::string name = i == 0 ? "Blas Test Spiel" : "Kurzer Name";
    pepit_test::writeSdFile(root, "games/game" + n + "/gameconfig.ini",
                            "[game]\nname=" + name + "\ntemplate=race\nprefsNamespace=menu-test-" + n + "\nisHidden=false\n");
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

TEST_CASE("game selection page: recorded strip present == full-frame replay",
          "[gfx][menu]") {
  auto root = pepit_test::makeSdRoot("menu_page");
  seedMenuFixtures(root);
  ForkTextGuard g;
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
    // Pass A: the page's recorded ops replayed full-frame (single pass, no
    // band clipping) — the reference for the strip present.
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    drawGameSelectionPage(&forkText, 0, 2, true, true, 0, joystickSelection, &err);
    REQUIRE(err.isEmpty());
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
    gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the recorded page strip-presented into the panel buffer.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    drawGameSelectionPage(&forkText, 0, 2, true, true, 0, joystickSelection, &err);
    REQUIRE(err.isEmpty());
    presentRecordedFrame3D();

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

TEST_CASE("profile selection page: recorded strip present == full-frame replay",
          "[gfx][menuprofile]") {
  auto root = pepit_test::makeSdRoot("menu_profile_page");
  seedProfileFixtures(root);
  ForkTextGuard g;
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
      gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
      gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      drawProfileSelectionPage(&forkText, 0, 2, true, true, status, joystickSelection, &err);
      REQUIRE(err.isEmpty());
      std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
      gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
      gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

      std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
      gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
      drawProfileSelectionPage(&forkText, 0, 2, true, true, status, joystickSelection, &err);
      REQUIRE(err.isEmpty());
      presentRecordedFrame3D();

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
  ForkTextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Static content (fixed digit, no touch on host) — no retry window needed.
  for (int32_t value : {0, 15, 23}) {
    int32_t digit = value;
    // Pass A: reference — the raw primitives the recorded ops mirror 1:1
    // (box + digit text + the up/down triangles that fall inside min/max).
    // CC_DATUM/size 2/primary text, as displayDigitSelector sets.
    forkText.setTextDatum(CC_DATUM);
    forkText.setTextSize(2);
    forkText.setTextColor(COLOR_BUTTON_PRIMARY_TEXT);
    String digitString = String(value);
    if (digitString.length() < 2) digitString = "0" + digitString;
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
    gfx2d::fillRect(tA, 10, 105, 50, 50, COLOR_BUTTON_PRIMARY_FRAME);
    gfx2d::fillRect(tA, 12, 107, 46, 46, COLOR_BUTTON_PRIMARY);
    {
      gfx2d::TextStyle st;
      st.color = forkText.textcolor;
      st.bgColor = st.color;
      st.size = forkText.textsize;
      st.datum = forkText.textdatum;
      gfx2d::gfxDrawString(tA, digitString.c_str(), 35, 122, st);
    }
    if (value < 23) {
      gfx2d::fillTriangle(tA, 10, 100, 35, 70, 60, 100, COLOR_BUTTON_PRIMARY_FRAME);
      gfx2d::fillTriangle(tA, 14, 98, 35, 73, 56, 98, COLOR_BUTTON_PRIMARY);
    }
    if (value > 0) {
      gfx2d::fillTriangle(tA, 10, 160, 35, 185, 60, 160, COLOR_BUTTON_PRIMARY_FRAME);
      gfx2d::fillTriangle(tA, 14, 162, 35, 183, 56, 162, COLOR_BUTTON_PRIMARY);
    }

    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    gfx2d::gfxRecBG(rec, gfx2d::GFX2D_LAYER_UNDER, TFT_BLACK);
    displayDigitSelector(&digit, 0, 23, 2, 10, 105);
    REQUIRE(digit == value);  // no touch => no change
    presentRecordedFrame3D();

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

TEST_CASE("game description frame: recorded strip present == full-frame replay",
          "[gfx][description]") {
  auto root = pepit_test::makeSdRoot("game_description");
  // A game with a scrollable description: # (size 2), - (bullet), * (yellow
  // segment), indented + plain lines — enough lines that the scrollbar draws.
  pepit_test::writeSdFile(root, "games/descGame/gameconfig.ini",
                          "[game]\nname=Desc Game\ntemplate=race\nprefsNamespace=desc-test\nisHidden=false\n");
  std::string desc = "#Desc Game Title\n- Blows are *important* here\n";
  for (int i = 0; i < 16; i++) {
    desc += "- bullet point number " + std::to_string(i) + "\n";
  }
  desc += "  Indented continuation line\nPlain white closing line\n";
  pepit_test::writeSdFile(root, "games/descGame/description.txt", desc);

  ForkTextGuard g;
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
    // Pass A: the frame's recorded ops (the frame helper records its own BG)
    // replayed full-frame — the reference for the strip present.
    gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
    drawGameDescriptionFrameForTest(&forkText, gamePath, 0, focusedButton);
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
    gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
    gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

    // Pass B: the recorded frame strip-presented into the panel buffer.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    drawGameDescriptionFrameForTest(&forkText, gamePath, 0, focusedButton);
    presentRecordedFrame3D();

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

TEST_CASE("execution list frame: recorded strip present == full-frame replay",
          "[gfx][execlist]") {
  auto root = pepit_test::makeSdRoot("exec_list");
  // Arrow sprites (keyed 0xf81f background, like the menu logos).
  pepit_test::writeSdFile(root, "gfx/arrow_up.bmp", makeBmp(24, 24, 255, 0, 255, 200, 200, 40));
  pepit_test::writeSdFile(root, "gfx/arrow_down.bmp", makeBmp(24, 24, 255, 0, 255, 40, 200, 200));
  ForkTextGuard g;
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
  // Pass A: the list's recorded ops replayed full-frame (the list records no
  // BG of its own — the zero-filled reference stands in for the black).
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  displayExecutionList(&forkText, log, &err);
  REQUIRE(err.isEmpty());
  std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
  gfx2d::Target refTarget = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
  gfx2d::gfxReplay(rec, refTarget, gfx2d::GFX2D_PASS_UNDER | gfx2d::GFX2D_PASS_OVER, 0);

  // Pass B: the recorded frame strip-presented into the panel buffer.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  gfx2d::gfxRecorderReset(rec);
  displayExecutionList(&forkText, log, &err);
  REQUIRE(err.isEmpty());
  presentRecordedFrame3D();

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
// Win-screen tail smoke test: the unified recorder loop in drawFinished draws
// the win image (gfx2d blit, 0x0000 key) + update modal (fillRect/text) as one
// whole recorded frame. The legacy fork path drew the win image via drawBmpSlice
// (tft.pushImage) and the modal via tft.*, then the spr.pushSpriteFast loops
// overwrote them — so there is no correct legacy frame to parity against. This
// verifies the gfx2d frame content (win image blit + modal, recorded UNDER/OVER
// and strip-presented) equals the same content drawn with the direct gfx2d
// primitives (keyed sprite blit / fillRect / gfxDrawString) — the kernels the
// recorded ops replay through.
TEST_CASE("win screen frame content: recorded gfx2d == direct-primitive reference",
          "[gfx][winscreen][content]") {
  auto root = pepit_test::makeSdRoot("win_screen_content");
  // Win image: green field (visible as the border around the modal) + red
  // center block. Update icon: black (0x0000) background keyed out over the
  // modal + yellow center.
  pepit_test::writeSdFile(root, "gfx/winscreen_test.bmp", makeBmp(320, 240, 0, 200, 0, 200, 0, 0));
  pepit_test::writeSdFile(root, "gfx/systemupdate.bmp", makeBmp(16, 16, 0, 0, 0, 255, 255, 0));
  ForkTextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);

  // gfx2d sprites (0x0000 key == drawBmpSlice's parseBitmapLine(TFT_BLACK) +
  // tft.pushImage(..., 0x0000)).
  const int winSlot = gfx2d::gfxSpriteFindFree();
  REQUIRE(winSlot >= 0);
  REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(winSlot), "/gfx/winscreen_test.bmp", 0, 0x0000));
  const int iconSlot = gfx2d::gfxSpriteFindFree();
  REQUIRE(iconSlot >= 0);
  REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(iconSlot), "/gfx/systemupdate.bmp", 0, 0x0000));

  // Pass A: reference — win image + icon via keyed gfx2d blits (0x0000 key,
  // == loadBmp+pushToSprite), modal via direct fillRect/gfxDrawString.
  std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
  gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
  gfx2d::gfxBlitSprite(tA, gfx2d::gfxSpriteAt(winSlot), 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  gfx2d::fillRect(tA, 25, 25, 270, 190, 0x001F);
  gfx2d::fillRect(tA, 30, 30, 260, 180, 0x94b2);
  gfx2d::gfxBlitSprite(tA, gfx2d::gfxSpriteAt(iconSlot), 144, 35, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  {
    gfx2d::TextStyle st;
    st.color = 0xFFFF;
    st.bgColor = st.color;
    st.size = 2;
    st.datum = 1;  // TC_DATUM, as the modal's drawString state
    gfx2d::gfxDrawString(tA, "Update verfügbar", 160, 80, st);
    gfx2d::fillRect(tA, 60, 110, 200, 45, COLOR_BUTTON_PRIMARY);
    gfx2d::gfxDrawString(tA, "Update jetzt starten", 160, 125, st);
    gfx2d::fillRect(tA, 60, 160, 200, 45, COLOR_BUTTON_PRIMARY);
    gfx2d::gfxDrawString(tA, "Neustart", 160, 175, st);
  }

  // Pass B: the recorded gfx2d frame — win image UNDER + modal OVER (the exact
  // op sequence drawFinished's unified loop records), strip-presented.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, winSlot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 25, 25, 270, 190, 0x001F);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 30, 30, 260, 180, 0x94b2);
  gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_OVER, iconSlot, 144, 35, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Update verfügbar", 160, 80, 0xFFFF, 2, 1);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 60, 110, 200, 45, COLOR_BUTTON_PRIMARY);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Update jetzt starten", 160, 125, 0xFFFF, 2, 1);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 60, 160, 200, 45, COLOR_BUTTON_PRIMARY);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "Neustart", 160, 175, 0xFFFF, 2, 1);
  presentRecordedFrame3D();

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

  gfx2d::gfx2dAppRecorderRelease();
}
// Rotate-screen smoke test: the unified recorder loop in displayPhysioRotateScreen
// draws the task-change image (gfx2d blit, 0x0000 key) UNDER and the message +
// OK button OVER as one recorded frame. The legacy fork path drew the image via
// drawBmp (a direct tft.pushImage one-shot) that the spr.pushSpriteFast loops
// overwrote — the image was never visible — so there is no correct legacy frame
// to parity against. This verifies (a) the recorder fed the panel (0 sentinel),
// (b) the image's non-key region now shows (the intentional fix), and (c) every
// pixel outside that region — message text + OK-button geometry — equals the
// direct-primitive reference exactly.
TEST_CASE("rotate screen frame content: recorded gfx2d shows image, text/button == reference",
          "[gfx][rotate][content]") {
  auto root = pepit_test::makeSdRoot("rotate_screen_content");
  // Task-change image: black (0x0000 key) background + green center block
  // (makeBmp fg rect: x in [80, 240), y in [60, 180)).
  pepit_test::writeSdFile(root, "gfx/rotate_test.bmp", makeBmp(320, 240, 0, 0, 0, 0, 255, 0));
  ForkTextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);

  const int slot = gfx2d::gfxSpriteFindFree();
  REQUIRE(slot >= 0);
  REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(slot), "/gfx/rotate_test.bmp", 0, 0x0000));

  const String message = "Task wechseln";

  // Pass A: reference — black + message + OK button (no-joystick variant),
  // size 4, TL datum, drawn with the direct primitives.
  std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
  gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
  {
    gfx2d::TextStyle st;
    st.color = 0xFFFF;
    st.bgColor = st.color;
    st.size = 4;
    st.datum = TL_DATUM;
    gfx2d::gfxDrawString(tA, message.c_str(), 5, 5, st);
  }
  gfx2d::fillRect(tA, 230, 170, 80, 60, 0x18db);
  {
    gfx2d::TextStyle st;
    st.color = 0xFFFF;
    st.bgColor = st.color;
    st.size = 4;
    st.datum = TL_DATUM;
    gfx2d::gfxDrawString(tA, "OK", 245, 185, st);
  }

  // Pass B: the recorded gfx2d frame — image blit UNDER + message/OK-button
  // OVER (the exact op sequence displayPhysioRotateScreen's loop records),
  // strip-presented.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));
  gfx2d::Gfx2DRecorder& rec = gfx2d::gfx2dAppRecorder();
  gfx2d::gfxRecorderReset(rec);
  gfx2d::gfxRecBlit(rec, gfx2d::GFX2D_LAYER_UNDER, slot, 0, 0, 0x0000, 1.0f, 0, 0, -1, -1, GFX2D_TRANSP_MASK);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, message.c_str(), 5, 5, 0xFFFF, 4, TL_DATUM);
  gfx2d::gfxRecFillRect(rec, gfx2d::GFX2D_LAYER_OVER, 230, 170, 80, 60, 0x18db);
  gfx2d::gfxRecText(rec, gfx2d::GFX2D_LAYER_OVER, "OK", 245, 185, 0xFFFF, 4, TL_DATUM);
  presentRecordedFrame3D();

  // (a) the recorder fed the panel.
  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
  }
  INFO("sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);

  // (b) the image is now visible: the BMP's green region shows through —
  // except where the OK button (drawn OVER in both passes) covers it.
  const uint16_t fgColor = 0xE007;  // panel-order RGB565 of (0, 255, 0) == swapBytes16(0x07E0)
  int fgPixels = 0;
  for (int y = 60; y < 180; y++) {
    for (int x = 80; x < 240; x++) {
      if (x >= 230 && y >= 170) continue;  // OK-button overlap
      REQUIRE(sdl_tft_buffer[(size_t)y * kMenuW + x] == fgColor);
      fgPixels++;
    }
  }
  INFO("image-visible pixels checked: " << fgPixels);
  REQUIRE(fgPixels > 0);

  // (c) outside the image region the recorded frame == the fork reference
  // exactly (message + button geometry unchanged); inside it Pass B
  // intentionally differs (the image now shows) — counted, not equated.
  int diffs = 0;
  int imageRegionDiffs = 0;
  for (int y = 0; y < kMenuH; y++) {
    for (int x = 0; x < kMenuW; x++) {
      const bool inImageRegion = (x >= 80 && x < 240 && y >= 60 && y < 180);
      if (ref[(size_t)y * kMenuW + x] != sdl_tft_buffer[(size_t)y * kMenuW + x]) {
        if (inImageRegion) imageRegionDiffs++;
        else diffs++;
      }
    }
  }
  INFO("diffs outside image region: " << diffs << ", inside (intentional): " << imageRegionDiffs);
  REQUIRE(diffs == 0);
  REQUIRE(imageRegionDiffs > 0);

  gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(slot));
  gfx2d::gfx2dAppRecorderRelease();
}
// Regression guard for the OK-button latch: the recorder wipes the frame list
// on every gfxRecorderReset, so the button must be re-recorded EVERY frame once
// the 5 s deadline passes — a one-shot flag shows it for exactly one frame and
// then it vanishes. Drives the production per-frame logic (recordRotateScreenFrame)
// with a scripted clock: before deadline -> due -> later frame.
TEST_CASE("rotate screen OK button latches across recorded frames",
          "[gfx][rotate][content]") {
  auto root = pepit_test::makeSdRoot("rotate_screen_latch");
  pepit_test::writeSdFile(root, "gfx/rotate_test.bmp", makeBmp(320, 240, 0, 0, 0, 0, 255, 0));
  ForkTextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);

  const int slot = gfx2d::gfxSpriteFindFree();
  REQUIRE(slot >= 0);
  REQUIRE(gfx2d::gfxSpriteLoadBmp(gfx2d::gfxSpriteAt(slot), "/gfx/rotate_test.bmp", 0, 0x0000));

  const String message = "Task wechseln";
  // Probe inside the OK-button rect (230,170,80,60): 0x18db (panel order
  // 0xDB18 == swapBytes16) in BOTH the joystick and no-joystick variants (the
  // inner rect covers it), outside the image's fg block (x < 240) and out of
  // the message's reach (y <= ~36).
  const size_t probe = (size_t)220 * kMenuW + 300;
  const uint16_t okButtonColor = 0xDB18;  // panel-order 0x18db

  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  uint32_t displayOkButtonMs = 1000 + 5000;
  bool okButtonVisible = false;

  // Frame 1 — before the deadline: no button; the probe shows the keyed image
  // background (stripBG3D == 0x0000), proving the strip covered the pixel.
  recordRotateScreenFrame(displayOkButtonMs, okButtonVisible, 1000, slot, true, message, 0xFFFF);
  presentRecordedFrame3D();
  REQUIRE(!okButtonVisible);
  REQUIRE(sdl_tft_buffer[probe] == 0x0000);

  // Frame 2 — deadline passed: the button appears and latches on.
  recordRotateScreenFrame(displayOkButtonMs, okButtonVisible, 6001, slot, true, message, 0xFFFF);
  presentRecordedFrame3D();
  REQUIRE(okButtonVisible);
  REQUIRE(sdl_tft_buffer[probe] == okButtonColor);

  // Frame 3 — later frame with the deadline consumed: a one-shot flag would
  // drop the button here; the latch must keep it in the frame.
  recordRotateScreenFrame(displayOkButtonMs, okButtonVisible, 6002, slot, true, message, 0xFFFF);
  presentRecordedFrame3D();
  REQUIRE(okButtonVisible);
  REQUIRE(sdl_tft_buffer[probe] == okButtonColor);

  gfx2d::gfxSpriteFree(gfx2d::gfxSpriteAt(slot));
  gfx2d::gfx2dAppRecorderRelease();
}
// Touch-calibration frame parity: the recorded frames (BG + circle + prompt /
// completion texts) must reproduce the fork's corner circle exactly. The
// prompt text is an ACCEPTED FreeFont substitution for the legacy font-2
// drawString (32px Font16 -> 14px Font5x7Fixed at size 2), so text is only
// verified to render, never pixel-compared against the fork.
TEST_CASE("touch calibration frames: recorded circle == fork reference, text renders, panel fed",
          "[gfx][calibration][content]") {
  ForkTextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Legacy corner order (switch cases 0..3): centers + radius 10, white.
  static const int32_t cx[4] = {0, 0, 320, 320};
  static const int32_t cy[4] = {240, 0, 0, 240};

  for (int point = 0; point < 4; point++) {
    // Pass A: reference — black + circle only (the legacy prompt text is
    // intentionally substituted, so it stays out of the reference).
    std::vector<uint16_t> ref((size_t)kMenuW * kMenuH, 0);
    gfx2d::Target tA = gfx2d::makeTarget(ref.data(), (int16_t)kMenuW, (int16_t)kMenuH);
    gfx2d::drawCircle(tA, cx[point], cy[point], 10, TFT_WHITE);

    // Pass B: the recorded frame (the exact op sequence
    // recordTouchCalibrationFrame records), strip-presented.
    std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
    recordTouchCalibrationFrame(point, 0xFFFF);
    presentRecordedFrame3D();

    int sentinelPixels = 0;
    for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
      if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
    }
    INFO("point " << point << " sentinel pixels: " << sentinelPixels);
    REQUIRE(sentinelPixels == 0);

    // Outside the prompt-text band (y 116..138) recorded == fork exactly:
    // black BG + the circle. The band never touches a corner circle, so the
    // font substitution cannot affect this comparison.
    int diffs = 0;
    int firstX = -1, firstY = -1;
    for (int y = 0; y < kMenuH; y++) {
      if (y >= 116 && y <= 138) continue;
      for (int x = 0; x < kMenuW; x++) {
        const uint16_t a = ref[(size_t)y * kMenuW + x];
        const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
        if (a != b) {
          diffs++;
          if (firstX < 0) { firstX = x; firstY = y; }
        }
      }
    }
    INFO("point " << point << " diffs outside text band: " << diffs
                  << ", first at (" << firstX << "," << firstY << ")");
    REQUIRE(diffs == 0);

    // The substituted prompt renders: non-black pixels inside the band.
    int textPixels = 0;
    for (int y = 116; y <= 138; y++) {
      for (int x = 0; x < kMenuW; x++) {
        if (sdl_tft_buffer[(size_t)y * kMenuW + x] != 0x0000) textPixels++;
      }
    }
    INFO("point " << point << " text pixels: " << textPixels);
    REQUIRE(textPixels > 0);
  }

  // Completion frame: two text lines, no circle. Black everywhere outside the
  // two text bands; both lines render inside them.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordTouchCalibrationDoneFrame(0xFFFF);
  presentRecordedFrame3D();

  int sentinelPixels = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) sentinelPixels++;
  }
  INFO("done-frame sentinel pixels: " << sentinelPixels);
  REQUIRE(sentinelPixels == 0);

  int outsideDiffs = 0;
  for (int y = 0; y < kMenuH; y++) {
    if ((y >= 116 && y <= 138) || (y >= 156 && y <= 178)) continue;
    for (int x = 0; x < kMenuW; x++) {
      if (sdl_tft_buffer[(size_t)y * kMenuW + x] != 0x0000) outsideDiffs++;
    }
  }
  INFO("done-frame diffs outside text bands: " << outsideDiffs);
  REQUIRE(outsideDiffs == 0);

  int line1Pixels = 0, line2Pixels = 0;
  for (int y = 116; y <= 138; y++) {
    for (int x = 0; x < kMenuW; x++) {
      if (sdl_tft_buffer[(size_t)y * kMenuW + x] != 0x0000) line1Pixels++;
    }
  }
  for (int y = 156; y <= 178; y++) {
    for (int x = 0; x < kMenuW; x++) {
      if (sdl_tft_buffer[(size_t)y * kMenuW + x] != 0x0000) line2Pixels++;
    }
  }
  INFO("done-frame line1 pixels: " << line1Pixels << ", line2 pixels: " << line2Pixels);
  REQUIRE(line1Pixels > 0);
  REQUIRE(line2Pixels > 0);

  gfx2d::gfx2dAppRecorderRelease();
}
// Boot-splash frame content: the recorded setup() frames (greeting texts /
// keyed BMP blit / version text over the PERSISTED BMP / BG clear) must
// strip-present correctly — no 0xCD sentinel left, glyphs and BMP pixels land
// where the ops say. The version frame keeps splash.bmp on screen (strict
// parity) and runs three times: production (black-on-black text == invisible,
// the pre-existing bug migrated as-is), the sprite-less load-failure fallback
// (all-black), and a white variant that proves the TR_DATUM size-2 placement.
TEST_CASE("splash frames: greeting text, bmp blit, version parity, clear wipe",
          "[gfx][splash][content]") {
  auto root = pepit_test::makeSdRoot("splash_frames");
  pepit_test::writeSdFile(root, "gfx/splash.bmp", makeBmp(320, 240, 0, 0, 0, 0, 255, 0));
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  initSDLBuffer();
  REQUIRE(sdl_tft_buffer != nullptr);
  REQUIRE(gfx2d::gfx2dAppRecorderAttach(96 * 1024, 16 * 1024));

  // Frame 1 — greeting: white size-2 texts at (10,10)/(10,25), black BG.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordSplashGreetingFrame();
  presentRecordedFrame3D();

  int greetingSentinel = 0, greetingText = 0, greetingOffColor = 0, greetingOutOfBox = 0;
  for (int y = 0; y < kMenuH; y++) {
    for (int x = 0; x < kMenuW; x++) {
      const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
      if (b == 0xCD) {
        greetingSentinel++;
      } else if (b != 0x0000) {
        greetingText++;
        if (b != 0xFFFF) greetingOffColor++;
        if (x < 10 || x >= 120 || y < 10 || y >= 50) greetingOutOfBox++;
      }
    }
  }
  INFO("greeting sentinel: " << greetingSentinel << ", text: " << greetingText
      << ", off-color: " << greetingOffColor << ", out-of-box: " << greetingOutOfBox);
  REQUIRE(greetingSentinel == 0);
  REQUIRE(greetingText > 0);
  REQUIRE(greetingOffColor == 0);
  REQUIRE(greetingOutOfBox == 0);

  // Frame 2 — splash.bmp through the PSRAM wrapper: keyed blit over the black
  // BG shows the fg block (panel order 0xE007 == swapBytes16 of 0x07E0); the
  // slot must be NON-owning so gfxSpriteFree + free() never double-frees. The
  // sprite stays alive through frame 3 (strict parity: splash.bmp persists
  // through the version delay), so it is freed only after the last use.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  const int bmpSlot = loadSplashBmpSprite("/gfx/splash.bmp");
  REQUIRE(bmpSlot >= 0);
  gfx2d::Sprite& bmpSprite = gfx2d::gfxSpriteAt(bmpSlot);
  REQUIRE(bmpSprite.owned == false);
  uint16_t* bmpPixels = bmpSprite.pixels;
  recordSplashBmpFrame(bmpSlot);
  presentRecordedFrame3D();

  int bmpSentinel = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) bmpSentinel++;
  }
  INFO("bmp-frame sentinel: " << bmpSentinel);
  REQUIRE(bmpSentinel == 0);
  REQUIRE(sdl_tft_buffer[(size_t)120 * kMenuW + 160] == 0xE007);  // fg block center
  REQUIRE(sdl_tft_buffer[(size_t)10 * kMenuW + 10] == 0x0000);    // bg corner (keyed)

  // Frame 3 — version over the persisted BMP: the fg block still shows and
  // the frame holds only BMP colors (the black text lands over the keyed bg;
  // black-on-black == invisible, the pre-existing bug, as-is).
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordSplashVersionFrame("Version " + String(VERSION), TFT_BLACK, bmpSlot);
  presentRecordedFrame3D();

  int versionSentinel = 0, versionOffBmp = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    const uint16_t b = sdl_tft_buffer[i];
    if (b == 0xCD) versionSentinel++;
    else if (b != 0x0000 && b != 0xE007) versionOffBmp++;
  }
  INFO("version-frame sentinel: " << versionSentinel << ", off-bmp: " << versionOffBmp);
  REQUIRE(versionSentinel == 0);
  REQUIRE(versionOffBmp == 0);
  REQUIRE(sdl_tft_buffer[(size_t)120 * kMenuW + 160] == 0xE007);  // BMP persisted

  // Load-failure fallback: no sprite -> version text over BG only (all-black,
  // invisible text as-is).
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordSplashVersionFrame("Version " + String(VERSION), TFT_BLACK, -1);
  presentRecordedFrame3D();

  int versionNoBmpSentinel = 0, versionNoBmpVisible = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) versionNoBmpSentinel++;
    else if (sdl_tft_buffer[i] != 0x0000) versionNoBmpVisible++;
  }
  INFO("version-no-bmp sentinel: " << versionNoBmpSentinel << ", visible: "
      << versionNoBmpVisible);
  REQUIRE(versionNoBmpSentinel == 0);
  REQUIRE(versionNoBmpVisible == 0);

  // Frame 3 variant — white text proves the TR_DATUM size-2 op renders in the
  // top-right band and nowhere else, over the persisted BMP.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordSplashVersionFrame("Version " + String(VERSION), TFT_WHITE, bmpSlot);
  presentRecordedFrame3D();

  int versionVariantIn = 0, versionVariantOut = 0, versionVariantSentinel = 0;
  for (int y = 0; y < kMenuH; y++) {
    for (int x = 0; x < kMenuW; x++) {
      const uint16_t b = sdl_tft_buffer[(size_t)y * kMenuW + x];
      if (b == 0xCD) {
        versionVariantSentinel++;
      } else if (b == 0xFFFF) {
        if (y < 20 && x >= 140) versionVariantIn++;
        else versionVariantOut++;
      }
    }
  }
  INFO("version-variant in-band: " << versionVariantIn << ", out-of-band: "
      << versionVariantOut << ", sentinel: " << versionVariantSentinel);
  REQUIRE(versionVariantSentinel == 0);
  REQUIRE(versionVariantIn > 0);
  REQUIRE(versionVariantOut == 0);

  gfx2d::gfxSpriteFree(bmpSprite);
  REQUIRE(gfx2d::gfxSpriteAt(bmpSlot).pixels == nullptr);
  free(bmpPixels);

  // Frame 4 — BG-only clear: every pixel black, sentinel gone.
  std::memset(sdl_tft_buffer, 0xCD, (size_t)kMenuW * kMenuH * sizeof(uint16_t));
  recordSplashClearFrame();
  presentRecordedFrame3D();

  int clearSentinel = 0, clearVisible = 0;
  for (size_t i = 0; i < (size_t)kMenuW * kMenuH; i++) {
    if (sdl_tft_buffer[i] == 0xCD) clearSentinel++;
    else if (sdl_tft_buffer[i] != 0x0000) clearVisible++;
  }
  INFO("clear-frame sentinel: " << clearSentinel << ", visible: " << clearVisible);
  REQUIRE(clearSentinel == 0);
  REQUIRE(clearVisible == 0);

  gfx2d::gfx2dAppRecorderRelease();
}
