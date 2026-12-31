/*
 * PEPitCompat — Unit tests: native monster game migration (src/games/monsterMigration.cpp)
 *
 * Fixture games use unique directory names per test case: the lua script
 * cache (lua_dofile) is keyed by path and replays cached chunks, so the same
 * path with different fixture contents across test cases would silently run
 * the wrong script.
 */

#include "catch_amalgamated.hpp"

#include <filesystem>
#include <string>

#include "Arduino.h"
#include "SD_MMC.h"
#include "sdHandler.h"
#include "games/monsterMigration.hpp"
#include "games/games.h"
#include "games/gameLua.h"
#include "gfx2d.hpp"
#include "hardware/gfxHandler.hpp"
#include "hardware/MyFont.h"
#include "physioProtocolHandler.h"
#include "systemconfig.h"
#include "test_helpers.h"

extern GfxContext* luaFramebuffer;  // not in gameLua.h; test_lua_game_frame does the same
extern bool luaStrictMode;             // not in gameLua.h; initGames_lua sets it from the config

namespace {

const uint32_t ALL4 = REQUIRED_TASK_TYPE_SHORTBLOWS |
                      REQUIRED_TASK_TYPE_LONGBLOWS |
                      REQUIRED_TASK_TYPE_EQUALBLOWS |
                      REQUIRED_TASK_TYPE_TRAMPOLINE;

// 24-bit uncompressed BMP — the layout the firmware's BMP loader accepts.
std::string makeBmp(int w, int h) {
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
  s += "BM";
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
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      s.push_back((char)((x + y) & 0xFF));  // B
      s.push_back((char)((x * 2) & 0xFF));  // G
      s.push_back((char)((y * 2) & 0xFF));  // R
    }
    for (int p = w * 3; p < rowBytes; p++) s.push_back((char)0);
  }
  return s;
}

void seedSkeleton(const std::filesystem::path& root) {
  std::filesystem::create_directories(root / "lua" / "monster");
  std::filesystem::copy(MONSTER_SKELETON_SRC, root / "lua" / "monster",
                        std::filesystem::copy_options::recursive);
  // The skeleton's Lua references interface/safari/trainer art that went with
  // the stray native game (IP must not ship), and strictMode makes every
  // LoadSprite failure fatal — seed IP-free placeholders so the game inits.
  // Test-only; never shipped.
  pepit_test::writeSdFile(root, "lua/monster/gfx/interface/ball_caught_indicator.bmp", makeBmp(16, 16));
  for (int i = 1; i <= 4; i++) {
    pepit_test::writeSdFile(root, "lua/monster/gfx/safari/Bush1_" + std::to_string(i) + ".bmp", makeBmp(24, 16));
  }
  // 4 frames: mainGame.lua animates the trainer up to frame index 3.
  pepit_test::writeSdFile(root, "lua/monster/gfx/trainer/brendan.bmp", makeBmp(64, 256));
}

// 3 monsters (index 0 + a gap at 2), evolvesTo with "0" and multi-token CSV,
// attacks catch_ball/rare_candy/scratch + a frames=0 attack without image.
const char* NATIVE_INI =
    "[game]\n"
    "name=Legacy Monsters\n"
    "template=monster\n"
    "monsterCount=3\n"
    "maxMonsterCount=4\n"
    "prefsNamespace=game-legacy\n"
    "\n"
    "[monster_0]\n"
    "name=Nullie\n"
    "imagePath=gfx/monsters/m0\n"
    "evolvesTo=0\n"
    "basicMonster=True\n"
    "safariRarity=0\n"
    "attackIdentifier=scratch\n"
    "babyMonster=True\n"
    "\n"
    "[monster_1]\n"
    "name=Blubby\n"
    "imagePath=gfx/monsters/m1\n"
    "evolvesTo=3\n"
    "basicMonster=1\n"
    "safariRarity=2\n"
    "attackIdentifier=scratch\n"
    "\n"
    "[monster_3]\n"
    "name=Flami\n"
    "imagePath=gfx/monsters/m3\n"
    "evolvesTo=1, 3\n"
    "basicMonster=False\n"
    "safariRarity=1\n"
    "attackIdentifier=rare_candy\n"
    "\n"
    "[attack_scratch]\n"
    "animFrames=2\n"
    "imagePath=gfx/attacks/scratch.bmp\n"
    "attackFunction=scratch\n"
    "\n"
    "[attack_catch_ball]\n"
    "animFrames=3\n"
    "imagePath=gfx/attacks/ball.bmp\n"
    "attackFunction=catch\n"
    "\n"
    "[attack_rare_candy]\n"
    "animFrames=1\n"
    "imagePath=gfx/attacks/candy.bmp\n"
    "attackFunction=rareCandy\n"
    "\n"
    "[attack_confusion]\n"
    "animFrames=0\n"
    "attackFunction=confusion\n";

void seedNativeGame(const std::filesystem::path& root, const std::string& gameDir,
                    const std::string& ini, bool withAttackBmps) {
  pepit_test::writeSdFile(root, gameDir + "/gameconfig.ini", ini);
  // validateMigration existence-checks every monster imagePath; the skeleton
  // derives anim_front.bmp/back.bmp from it, so seed the real layout.
  for (const char* m : {"gfx/monsters/m0", "gfx/monsters/m1", "gfx/monsters/m3"}) {
    pepit_test::writeSdFile(root, gameDir + "/" + m + "/anim_front.bmp", makeBmp(64, 64));
    pepit_test::writeSdFile(root, gameDir + "/" + m + "/back.bmp", makeBmp(64, 64));
  }
  if (withAttackBmps) {
    pepit_test::writeSdFile(root, gameDir + "/gfx/attacks/scratch.bmp", makeBmp(64, 32));
    pepit_test::writeSdFile(root, gameDir + "/gfx/attacks/ball.bmp", makeBmp(48, 48));
    pepit_test::writeSdFile(root, gameDir + "/gfx/attacks/candy.bmp", makeBmp(32, 32));
  }
}

// gfxContext carries the production text state; save/restore keeps one test's
// state from leaking into the next (mirrors test_lua_game_frame).
struct GfxContextGuard {
  GfxContextGuard() : saved(gfxContext) {
    gfxContext.setTextColor(TFT_WHITE);
    gfxContext.setTextSize(1);
    gfxContext.setTextDatum(TL_DATUM);
    gfxContext.setCursor(0, 0);
    gfxContext.setFreeFont(&Font5x7Fixed);
  }
  ~GfxContextGuard() { gfxContext = saved; }
private:
  GfxContext saved;
};

// initGames sets the process-global luaStrictMode from the migrated config;
// restore it so later TUs don't inherit modal-on-error behavior (a script
// error there would hang the binary instead of failing a REQUIRE).
struct StrictModeGuard {
  StrictModeGuard() : saved(luaStrictMode) {}
  ~StrictModeGuard() { luaStrictMode = saved; }
  bool saved;
};

// REQUIRE aborts skip manual restore lines; the guard restores on every
// exit path so a failing case cannot leak globals into later ones.
struct StateGuard {
  StateGuard() : dev(systemConfig.devServer), blow(blowData), jump(jumpData) {
    systemConfig.devServer = false;
  }
  ~StateGuard() {
    systemConfig.devServer = dev;
    blowData = blow;
    jumpData = jump;
  }
private:
  bool dev;
  BlowData blow;
  JumpData jump;
};

}  // namespace

TEST_CASE("migrateMonsterGame: happy path rewrites config, data files and scripts", "[monster-migration]") {
  auto root = pepit_test::makeSdRoot("monster_migrate_happy");
  seedSkeleton(root);
  seedNativeGame(root, "games/happyGame", NATIVE_INI, true);

  String err;
  REQUIRE(migrateMonsterGame("/games/happyGame/", &err) == true);
  REQUIRE(err.isEmpty());

  const std::string config = pepit_test::readSdFile(root, "games/happyGame/gameconfig.ini");
  REQUIRE(config.find("template = lua") != std::string::npos);
  REQUIRE(config.find("strictMode = true") != std::string::npos);
  REQUIRE(config.find("name = Legacy Monsters") != std::string::npos);
  REQUIRE(config.find("prefsNamespace = game-legacy") != std::string::npos);
  REQUIRE(config.find("monsterCount = 3") != std::string::npos);
  REQUIRE(config.find("maxMonsterCount = 4") != std::string::npos);
  REQUIRE(config.find("pepShortScriptPath = mainGame.lua") != std::string::npos);
  REQUIRE(config.find("pepLongScriptPath = mainGame.lua") != std::string::npos);
  REQUIRE(config.find("pepEqualScriptPath = mainGame.lua") != std::string::npos);
  REQUIRE(config.find("trampolineScriptPath = safari.lua") != std::string::npos);
  REQUIRE(config.find("progressionMenuScriptPath = progressionMenu.lua") != std::string::npos);
  REQUIRE(config.find("\r") == std::string::npos);

  const std::string attacks = pepit_test::readSdFile(root, "games/happyGame/data/attacks.lua");
  REQUIRE(attacks ==
      "Attacks[\"scratch\"] = {id=\"scratch\", frames=2, path=\"gfx/attacks/scratch.bmp\", fn=\"scratch\", frameW=32, frameH=32}\n"
      "Attacks[\"catch_ball\"] = {id=\"catch_ball\", frames=3, path=\"gfx/attacks/ball.bmp\", fn=\"catch\", frameW=16, frameH=48}\n"
      "Attacks[\"rare_candy\"] = {id=\"rare_candy\", frames=1, path=\"gfx/attacks/candy.bmp\", fn=\"rareCandy\", frameW=32, frameH=32}\n"
      "Attacks[\"confusion\"] = {id=\"confusion\", frames=0, path=\"\", fn=\"confusion\", frameW=0, frameH=0}\n");

  // attacks.lua references the attack BMPs in place (the migration does not
  // copy them), so the byte-compare pins that migration leaves the seeded
  // binary assets untouched — and that every referenced path still exists.
  for (const auto& bmp : {std::make_pair("gfx/attacks/scratch.bmp", makeBmp(64, 32)),
                          std::make_pair("gfx/attacks/ball.bmp", makeBmp(48, 48)),
                          std::make_pair("gfx/attacks/candy.bmp", makeBmp(32, 32))}) {
    INFO(bmp.first);
    REQUIRE(pepit_test::readSdFile(root, std::string("games/happyGame/") + bmp.first) == bmp.second);
  }

  const std::string monsters1 = pepit_test::readSdFile(root, "games/happyGame/data/monsters1.lua");
  REQUIRE(monsters1 ==
      "Monsters[0] = {name=\"Nullie\", path=\"gfx/monsters/m0\", basic=true, rarity=0, attackId=\"scratch\", evolves={}}\n"
      "Monsters[1] = {name=\"Blubby\", path=\"gfx/monsters/m1\", basic=true, rarity=2, attackId=\"scratch\", evolves={3}}\n"
      "Monsters[3] = {name=\"Flami\", path=\"gfx/monsters/m3\", basic=false, rarity=1, attackId=\"rare_candy\", evolves={1,3}}\n");
  REQUIRE(pepit_test::readSdFile(root, "games/happyGame/data/monsters2.lua").empty());

  const std::string initLua = pepit_test::readSdFile(root, "games/happyGame/init.lua");
  REQUIRE(initLua.find("monsterCount = 3\n") != std::string::npos);
  REQUIRE(initLua.find("maxMonsterCount = 4\n") != std::string::npos);
  REQUIRE(initLua.find("MonsterDataChunks = 1\n") != std::string::npos);
  REQUIRE(initLua.find("386") == std::string::npos);

  for (const char* script : {"mainGame.lua", "safari.lua", "progressionMenu.lua", "end.lua"}) {
    REQUIRE(!pepit_test::readSdFile(root, std::string("games/happyGame/") + script).empty());
  }
  REQUIRE(!pepit_test::readSdFile(root, "games/happyGame/gfx/question.bmp").empty());
  const std::string menu = pepit_test::readSdFile(root, "games/happyGame/progressionMenu.lua");
  REQUIRE(menu.find("Monsterdex") != std::string::npos);
  REQUIRE(menu.find("Pok") == std::string::npos);
}

TEST_CASE("buildGameCache: a native monster game converts on scan and becomes selectable", "[monster-migration]") {
  auto root = pepit_test::makeSdRoot("monster_migrate_select");
  seedSkeleton(root);
  seedNativeGame(root, "games/selectGame", NATIVE_INI, true);

  String err;
  REQUIRE(pepit_test::readSdFile(root, "games/selectGame/gameconfig.ini").find("template=monster") != std::string::npos);
  REQUIRE(getNumberOfGames(&err, ALL4) == 1);
  REQUIRE(err.isEmpty());

  const std::string config = pepit_test::readSdFile(root, "games/selectGame/gameconfig.ini");
  REQUIRE(config.find("template = lua") != std::string::npos);
  String pathErr;
  REQUIRE(getGamePath(0, ALL4, &pathErr) == "/games/selectGame/");
  REQUIRE(pathErr.isEmpty());
}

TEST_CASE("buildGameCache: two native games in one scan both convert", "[monster-migration]") {
  auto root = pepit_test::makeSdRoot("monster_migrate_two");
  seedSkeleton(root);
  seedNativeGame(root, "games/twoGameA", NATIVE_INI, true);
  std::string iniB = NATIVE_INI;
  iniB.replace(iniB.find("name=Legacy Monsters"), 20, "name=Gl\xC3\xBChwurf");
  iniB.replace(iniB.find("prefsNamespace=game-legacy"), 26, "prefsNamespace=game-two-b");
  seedNativeGame(root, "games/twoGameB", iniB, true);

  String err;
  REQUIRE(getNumberOfGames(&err, ALL4) == 2);
  REQUIRE(err.isEmpty());
  REQUIRE(pepit_test::readSdFile(root, "games/twoGameA/gameconfig.ini").find("template = lua") != std::string::npos);
  const std::string configB = pepit_test::readSdFile(root, "games/twoGameB/gameconfig.ini");
  REQUIRE(configB.find("template = lua") != std::string::npos);
  REQUIRE(configB.find("Gl\xC3\xBChwurf") != std::string::npos);  // UTF-8 name passes through untouched
  REQUIRE(configB.find("prefsNamespace = game-two-b") != std::string::npos);
}

TEST_CASE("migrateMonsterGame: failure paths leave the game native and invisible", "[monster-migration]") {
  {
    auto root = pepit_test::makeSdRoot("monster_migrate_noskel");
    seedNativeGame(root, "games/noSkelGame", NATIVE_INI, true);
    String err;
    REQUIRE(migrateMonsterGame("/games/noSkelGame/", &err) == false);
    REQUIRE(std::string(err.c_str()).find("Monster skeleton /lua/monster missing") != std::string::npos);
    REQUIRE(pepit_test::readSdFile(root, "games/noSkelGame/gameconfig.ini").find("template=monster") != std::string::npos);
    REQUIRE(pepit_test::readSdFile(root, "games/noSkelGame/mainGame.lua").empty());
    String selErr;
    REQUIRE(getNumberOfGames(&selErr, ALL4) == 0);
  }
  {
    auto root = pepit_test::makeSdRoot("monster_migrate_noball");
    seedSkeleton(root);
    std::string ini = NATIVE_INI;
    size_t pos = ini.find("[attack_catch_ball]");
    ini.erase(pos, ini.find("\n\n", pos + 10) - pos + 2);
    seedNativeGame(root, "games/noBallGame", ini, true);
    String err;
    REQUIRE(migrateMonsterGame("/games/noBallGame/", &err) == false);
    REQUIRE(std::string(err.c_str()).find("catch_ball") != std::string::npos);
    REQUIRE(pepit_test::readSdFile(root, "games/noBallGame/gameconfig.ini").find("template=monster") != std::string::npos);
    String selErr;
    REQUIRE(getNumberOfGames(&selErr, ALL4) == 0);
  }
  {
    auto root = pepit_test::makeSdRoot("monster_migrate_unknownatk");
    seedSkeleton(root);
    std::string ini = NATIVE_INI;
    ini.replace(ini.find("attackIdentifier=scratch"), 24, "attackIdentifier=nope");
    seedNativeGame(root, "games/unknownAtkGame", ini, true);
    String err;
    REQUIRE(migrateMonsterGame("/games/unknownAtkGame/", &err) == false);
    REQUIRE(std::string(err.c_str()).find("unknown attack nope") != std::string::npos);
    REQUIRE(pepit_test::readSdFile(root, "games/unknownAtkGame/gameconfig.ini").find("template=monster") != std::string::npos);
    String selErr;
    REQUIRE(getNumberOfGames(&selErr, ALL4) == 0);
  }
  {
    auto root = pepit_test::makeSdRoot("monster_migrate_noimg");
    seedSkeleton(root);
    seedNativeGame(root, "games/noImgGame", NATIVE_INI, false);  // config says scratch.bmp exists, file does not
    String err;
    REQUIRE(migrateMonsterGame("/games/noImgGame/", &err) == false);
    REQUIRE(std::string(err.c_str()).find("image not found") != std::string::npos);
    REQUIRE(pepit_test::readSdFile(root, "games/noImgGame/gameconfig.ini").find("template=monster") != std::string::npos);
  }
}

TEST_CASE("converted monster game: init + one frame per lua path run without lua errors", "[monster-migration][smoke]") {
  auto root = pepit_test::makeSdRoot("monster_migrate_smoke");
  seedSkeleton(root);
  seedNativeGame(root, "games/smokeGame", NATIVE_INI, true);
  String err;
  REQUIRE(migrateMonsterGame("/games/smokeGame/", &err) == true);
  REQUIRE(err.isEmpty());

  GfxContextGuard g;
  gfx2d::gfxSetFreeFont((const gfx2d::Gfx2DFont*)&Font5x7Fixed);
  luaDisplay = &gfxContext;
  luaFramebuffer = &gfxContext;
  StrictModeGuard smg;
  String initErr;
  initGames("/games/smokeGame/", &initErr);
  REQUIRE(initErr.isEmpty());
  REQUIRE(isLuaGame());
  StateGuard sg;

  // The migration itself is a pure file transformation and the happy-path
  // case pins its outputs; one frame per distinct Lua path (shortblow,
  // longblow, trampoline, menu) proves the converted game inits and draws
  // on the skeleton's main task scripts — no other suite case executes the
  // monster skeleton's safari/progression scripts (end.lua's exit path is
  // not exercised here). The full blow-count matrix is deliberately not
  // re-run.
  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_SHORTBLOWS;
  blowData.ms = 10200;
  blowData.blowStartMs = blowData.ms - 900;
  blowData.blowEndMs = blowData.ms - 400;
  blowData.targetDurationMs = 1000;
  blowData.totalBlowCount = 4;
  blowData.blowCount = 2;
  blowData.lastBlowStatus = 1;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  String frameErr;
  drawShortBlowGame(&gfxContext, &blowData, &frameErr);
  INFO("shortblow frame");
  REQUIRE(frameErr.isEmpty());
  // Ops gate: the draw wrappers discard lua_dofile's error string, so a
  // missing/failed script would otherwise pass silently — but it also records
  // no ops. On-device only script compile/runtime errors under strictMode
  // reach the FEHLER modal; a load failure stays silent there too, so this
  // gate is the only catcher.
  REQUIRE(gfx2d::gfx2dAppRecorder().cmdCount > 0);

  blowData = BlowData{};
  blowData.taskType = PROFILE_TASK_TYPE_LONGBLOWS;
  blowData.ms = 20400;
  blowData.blowStartMs = blowData.ms - 900;
  blowData.blowEndMs = blowData.ms - 400;
  blowData.targetDurationMs = 1000;
  blowData.totalBlowCount = 4;
  blowData.blowCount = 2;
  blowData.lastBlowStatus = 1;
  blowData.taskNumber = 1;
  blowData.cycleNumber = 1;
  blowData.totalTaskNumber = 2;
  String longErr;
  drawLongBlowGame(&gfxContext, &blowData, &longErr);
  INFO("longblow frame");
  REQUIRE(longErr.isEmpty());
  REQUIRE(gfx2d::gfx2dAppRecorder().cmdCount > 0);

  jumpData = JumpData{};
  jumpData.ms = 5000;
  jumpData.msLeft = 65000;
  jumpData.totalTime = 120000;
  jumpData.jumpCount = 7;
  jumpData.taskNumber = 1;
  jumpData.cycleNumber = 1;
  jumpData.totalTaskNumber = 2;
  String trampErr;
  drawTrampolineGame(&gfxContext, &jumpData, &trampErr);
  INFO("trampoline frame");
  REQUIRE(trampErr.isEmpty());
  REQUIRE(gfx2d::gfx2dAppRecorder().cmdCount > 0);

  String menuErr;
  REQUIRE(displayProgressionMenu(&gfxContext, &menuErr));
  INFO("progression menu frame");
  REQUIRE(menuErr.isEmpty());
}