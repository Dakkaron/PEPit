#include "monsterMigration.hpp"
#include "hardware/sdHandler.h"
#include <SD_MMC.h>
#include <FS.h>
#include <vector>
#include <algorithm>
#include <string.h>
#include <stdlib.h>

#define MIGRATE_READ_CHUNK_LEN 512
#define MIGRATE_LINE_BUF_LEN 512
#define MIGRATE_MONSTERS_PER_CHUNK 80

namespace {

struct MigratedAttack {
  String id;
  int32_t animFrames = 0;
  String imagePath;
  String attackFunction;
};

struct MigratedMonster {
  int32_t id = 0;
  String name;
  String imagePath;
  String attackIdentifier;
  std::vector<int32_t> evolves;
  bool basicMonster = false;
  int32_t safariRarity = 0;
};

// The old gameconfig.ini can exceed INI_IMAGE_MAX_LEN (the 386-monster game
// is ~150 KB), so getIniSection's image path is unavailable — scan the file
// in chunks and hand complete lines (LF or CRLF tolerated) to a callback.
struct LineSplitter {
  char line[MIGRATE_LINE_BUF_LEN];
  uint32_t len = 0;
  bool skipLf = false;
  // An overlong line would truncate silently and corrupt data (imagePath,
  // evolvesTo); the callers must fail the migration instead.
  bool overflowed = false;

  bool feedChar(char c) {
    if (skipLf) {
      skipLf = false;
      if (c == '\n') return false;
    }
    if (c == '\n' || c == '\r') {
      if (c == '\r') skipLf = true;
      line[len] = 0;
      len = 0;
      return true;
    }
    if (len < MIGRATE_LINE_BUF_LEN - 2) {
      line[len++] = c;
    } else {
      overflowed = true;
    }
    return false;
  }

  // A last line without a trailing newline only becomes visible here.
  bool flushLine() {
    if (len == 0) return false;
    line[len] = 0;
    len = 0;
    return true;
  }
};

// evolvesTo is a CSV of monster ids; the old loader treated 0 as "no
// evolution", and the lua data format spells that as an empty list.
void parseEvolves(const String& value, std::vector<int32_t>& out) {
  out.clear();
  const char* p = value.c_str();
  while (*p != 0) {
    char* end = nullptr;
    long token = strtol(p, &end, 10);
    if (end != p) {
      if (token != 0) out.push_back((int32_t)token);
      p = end;
    } else {
      p++;
    }
    while (*p != 0 && *p != ',') p++;
    if (*p == ',') p++;
  }
}

struct MigrationParser {
  String gameName;
  String prefsNamespace;
  int32_t monsterCount = 0;
  int32_t maxMonsterCount = 0;
  std::vector<MigratedAttack> attacks;
  std::vector<MigratedMonster> monsters;
  int32_t curAttack = -1;
  int32_t curMonster = -1;
  bool inGameSection = false;

  void feedLine(const char* raw) {
    const char* start = raw;
    while (*start == ' ' || *start == '\t') start++;
    uint32_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t' || start[len - 1] == '\r')) len--;
    if (len == 0 || start[0] == ';' || start[0] == '#') return;
    if (start[0] == '[') {
      curAttack = -1;
      curMonster = -1;
      inGameSection = false;
      if (len < 2 || start[len - 1] != ']') return;
      char sectionBuf[96];
      uint32_t nameLen = len - 2;
      if (nameLen >= sizeof(sectionBuf)) nameLen = sizeof(sectionBuf) - 1;
      memcpy(sectionBuf, start + 1, nameLen);
      sectionBuf[nameLen] = 0;
      String section(sectionBuf);
      if (section.equals("game")) {
        inGameSection = true;
      } else if (section.startsWith("attack_")) {
        String id = section.substring(7);
        for (uint32_t i = 0; i < attacks.size(); i++) {
          if (attacks[i].id.equals(id)) {
            curAttack = i;
            return;
          }
        }
        MigratedAttack attack;
        attack.id = id;
        attacks.push_back(attack);
        curAttack = attacks.size() - 1;
      } else if (section.startsWith("monster_")) {
        const char* digits = section.c_str() + 8;
        char* end = nullptr;
        long id = strtol(digits, &end, 10);
        if (*end != 0 || end == digits || id < 0) return;
        for (uint32_t i = 0; i < monsters.size(); i++) {
          if (monsters[i].id == id) {
            curMonster = i;
            return;
          }
        }
        MigratedMonster monster;
        monster.id = id;
        monsters.push_back(monster);
        curMonster = monsters.size() - 1;
      }
      return;
    }
    const char* eq = strchr(start, '=');
    if (eq == nullptr) return;
    char keyBuf[64];
    uint32_t keyLen = eq - start;
    if (keyLen >= sizeof(keyBuf)) keyLen = sizeof(keyBuf) - 1;
    memcpy(keyBuf, start, keyLen);
    keyBuf[keyLen] = 0;
    // The firmware's INI reader trims key tails and value heads; trimming all
    // four sides here is a superset, so "key = value" configs migrate too.
    while (keyLen > 0 && (keyBuf[keyLen - 1] == ' ' || keyBuf[keyLen - 1] == '\t')) keyLen--;
    keyBuf[keyLen] = 0;
    String key(keyBuf);
    const char* valueStart = eq + 1;
    const char* valueEnd = start + len;
    while (valueStart < valueEnd && (*valueStart == ' ' || *valueStart == '\t')) valueStart++;
    uint32_t valueLen = (uint32_t)(valueEnd - valueStart);
    while (valueLen > 0 && (valueStart[valueLen - 1] == ' ' || valueStart[valueLen - 1] == '\t')) valueLen--;
    char valueBuf[256];
    if (valueLen >= sizeof(valueBuf)) valueLen = sizeof(valueBuf) - 1;
    memcpy(valueBuf, valueStart, valueLen);
    valueBuf[valueLen] = 0;
    String value(valueBuf);

    if (inGameSection) {
      if (key.equals("name")) gameName = value;
      else if (key.equals("prefsNamespace")) prefsNamespace = value;
      else if (key.equals("monsterCount")) monsterCount = atoi(value.c_str());
      else if (key.equals("maxMonsterCount")) maxMonsterCount = atoi(value.c_str());
    } else if (curAttack >= 0) {
      MigratedAttack& attack = attacks[curAttack];
      if (key.equals("animFrames")) attack.animFrames = atoi(value.c_str());
      else if (key.equals("imagePath")) attack.imagePath = value;
      else if (key.equals("attackFunction")) attack.attackFunction = value;
    } else if (curMonster >= 0) {
      MigratedMonster& monster = monsters[curMonster];
      if (key.equals("name")) monster.name = value;
      else if (key.equals("imagePath")) monster.imagePath = value;
      else if (key.equals("attackIdentifier")) monster.attackIdentifier = value;
      else if (key.equals("basicMonster")) monster.basicMonster = value.equals("True") || value.equals("true") || value.equals("1");
      else if (key.equals("safariRarity")) monster.safariRarity = atoi(value.c_str());
      else if (key.equals("evolvesTo")) parseEvolves(value, monster.evolves);
    }
  }
};

int32_t findAttack(const std::vector<MigratedAttack>& attacks, const String& id) {
  for (uint32_t i = 0; i < attacks.size(); i++) {
    if (attacks[i].id.equals(id)) return i;
  }
  return -1;
}

bool writeString(File& file, const String& text, String* errorMessage) {
  if (file.write((const uint8_t*)text.c_str(), text.length()) != text.length()) {
    errorMessage->concat("Failed to write to SD card\n");
    return false;
  }
  return true;
}

void appendEscaped(String& out, const String& s) {
  const char* src = s.c_str();
  for (uint32_t i = 0; i < s.length(); i++) {
    char c = src[i];
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
}

bool readBmpFrameSize(const String& path, int32_t animFrames, int32_t* frameW, int32_t* frameH, String* errorMessage) {
  File file = SD_MMC.open(path);
  if (!file) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(path);
    errorMessage->concat(" for reading\n");
    return false;
  }
  uint8_t header[26];
  size_t bytesRead = file.read(header, sizeof(header));
  file.close();
  if (bytesRead != sizeof(header) || header[0] != 'B' || header[1] != 'M') {
    errorMessage->concat("Not a BMP file: ");
    errorMessage->concat(path);
    errorMessage->concat("\n");
    return false;
  }
  uint32_t width = header[18] | ((uint32_t)header[19] << 8) | ((uint32_t)header[20] << 16) | ((uint32_t)header[21] << 24);
  uint32_t height = header[22] | ((uint32_t)header[23] << 8) | ((uint32_t)header[24] << 16) | ((uint32_t)header[25] << 24);
  *frameW = (int32_t)width / animFrames;
  *frameH = (int32_t)height;
  return true;
}

struct SkeletonCopyCtx {
  int32_t monsterCount = 0;
  int32_t maxMonsterCount = 0;
  int32_t chunkCount = 0;
  bool foundMonsterCount = false;
  bool foundMaxMonsterCount = false;
  bool foundChunks = false;
};

bool patchInitLuaLine(const char* line, File& dst, SkeletonCopyCtx* ctx, String* errorMessage) {
  String in(line);
  String out;
  if (in.startsWith("monsterCount = ")) {
    out.concat("monsterCount = ");
    out.concat(String(ctx->monsterCount));
    ctx->foundMonsterCount = true;
  } else if (in.startsWith("maxMonsterCount = ")) {
    out.concat("maxMonsterCount = ");
    out.concat(String(ctx->maxMonsterCount));
    ctx->foundMaxMonsterCount = true;
  } else if (in.startsWith("MonsterDataChunks = ")) {
    out.concat("MonsterDataChunks = ");
    out.concat(String(ctx->chunkCount));
    ctx->foundChunks = true;
  } else {
    out = in;
  }
  out += '\n';
  return writeString(dst, out, errorMessage);
}

bool copyInitLuaPatched(const String& srcPath, const String& dstPath, SkeletonCopyCtx* ctx, String* errorMessage) {
  File src = SD_MMC.open(srcPath);
  if (!src) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(srcPath);
    errorMessage->concat("\n");
    return false;
  }
  File dst = SD_MMC.open(dstPath, FILE_WRITE, true);
  if (!dst) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(dstPath);
    errorMessage->concat(" for writing\n");
    src.close();
    return false;
  }
  char readBuf[MIGRATE_READ_CHUNK_LEN];
  LineSplitter splitter;
  bool done = false;
  bool ok = true;
  while (!done && ok) {
    size_t bytesRead = src.read((uint8_t*)readBuf, MIGRATE_READ_CHUNK_LEN);
    if (bytesRead == 0) {
      done = true;
      break;
    }
    for (size_t k = 0; k < bytesRead && ok; k++) {
      if (splitter.feedChar(readBuf[k])) {
        ok = patchInitLuaLine(splitter.line, dst, ctx, errorMessage);
      }
    }
  }
  if (ok && splitter.flushLine()) {
    ok = patchInitLuaLine(splitter.line, dst, ctx, errorMessage);
  }
  src.close();
  dst.close();
  if (!ok) return false;
  if (splitter.overflowed) {
    errorMessage->concat(srcPath);
    errorMessage->concat(" has a line longer than ");
    errorMessage->concat(String(MIGRATE_LINE_BUF_LEN - 2));
    errorMessage->concat(" chars\n");
    return false;
  }
  if (!ctx->foundMonsterCount || !ctx->foundMaxMonsterCount || !ctx->foundChunks) {
    errorMessage->concat("init.lua is missing the monsterCount/maxMonsterCount/MonsterDataChunks anchors\n");
    return false;
  }
  return true;
}

bool copyFileRaw(const String& srcPath, const String& dstPath, String* errorMessage) {
  File src = SD_MMC.open(srcPath);
  if (!src) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(srcPath);
    errorMessage->concat("\n");
    return false;
  }
  File dst = SD_MMC.open(dstPath, FILE_WRITE, true);
  if (!dst) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(dstPath);
    errorMessage->concat(" for writing\n");
    src.close();
    return false;
  }
  char readBuf[MIGRATE_READ_CHUNK_LEN];
  bool ok = true;
  size_t bytesRead;
  while (ok && (bytesRead = src.read((uint8_t*)readBuf, MIGRATE_READ_CHUNK_LEN)) > 0) {
    if (dst.write((const uint8_t*)readBuf, bytesRead) != bytesRead) {
      errorMessage->concat("Failed to write to ");
      errorMessage->concat(dstPath);
      errorMessage->concat("\n");
      ok = false;
    }
  }
  src.close();
  dst.close();
  return ok;
}

bool copyTree(const String& srcDir, const String& dstDir, SkeletonCopyCtx* ctx, String* errorMessage) {
  File dir = SD_MMC.open(srcDir);
  if (!dir || !dir.isDirectory()) {
    errorMessage->concat("Failed to open skeleton directory ");
    errorMessage->concat(srcDir);
    errorMessage->concat("\n");
    return false;
  }
  bool isDir = false;
  String entry = dir.getNextFileName(&isDir);
  while (!entry.isEmpty()) {
    const char* slash = strrchr(entry.c_str(), '/');
    String name = slash != nullptr ? String(slash + 1) : entry;
    String srcChild = srcDir + "/" + name;
    String dstChild = dstDir + "/" + name;
    bool ok;
    if (isDir) {
      ok = SD_MMC.exists(dstChild.c_str()) || SD_MMC.mkdir(dstChild.c_str());
      if (ok) ok = copyTree(srcChild, dstChild, ctx, errorMessage);
    } else if (name.equals("init.lua")) {
      ok = copyInitLuaPatched(srcChild, dstChild, ctx, errorMessage);
    } else {
      ok = copyFileRaw(srcChild, dstChild, errorMessage);
    }
    if (!ok) {
      dir.close();
      return false;
    }
    entry = dir.getNextFileName(&isDir);
  }
  dir.close();
  return true;
}

bool parseGameIni(const String& iniPath, MigrationParser* parser, String* errorMessage) {
  File file = SD_MMC.open(iniPath);
  if (!file) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(iniPath);
    errorMessage->concat("\n");
    return false;
  }
  char readBuf[MIGRATE_READ_CHUNK_LEN];
  LineSplitter splitter;
  bool done = false;
  while (!done) {
    size_t bytesRead = file.read((uint8_t*)readBuf, MIGRATE_READ_CHUNK_LEN);
    if (bytesRead == 0) {
      done = true;
      break;
    }
    for (size_t k = 0; k < bytesRead; k++) {
      if (splitter.feedChar(readBuf[k])) {
        parser->feedLine(splitter.line);
      }
    }
  }
  if (splitter.flushLine()) {
    parser->feedLine(splitter.line);
  }
  file.close();
  if (splitter.overflowed) {
    errorMessage->concat(iniPath);
    errorMessage->concat(" has a line longer than ");
    errorMessage->concat(String(MIGRATE_LINE_BUF_LEN - 2));
    errorMessage->concat(" chars\n");
    return false;
  }
  return true;
}

bool validateMigration(const MigrationParser& parser, const String& gamePath, String* errorMessage) {
  if (parser.monsterCount < 1) {
    errorMessage->concat("monsterCount missing or < 1\n");
    return false;
  }
  if (parser.maxMonsterCount < 1) {
    errorMessage->concat("maxMonsterCount missing or < 1\n");
    return false;
  }
  bool usableMonster = false;
  for (uint32_t i = 0; i < parser.monsters.size(); i++) {
    if (!parser.monsters[i].name.isEmpty() && !parser.monsters[i].imagePath.isEmpty()) {
      usableMonster = true;
      break;
    }
  }
  if (!usableMonster) {
    errorMessage->concat("No [monster_N] section with name and imagePath found\n");
    return false;
  }
  if (findAttack(parser.attacks, "catch_ball") < 0) {
    errorMessage->concat("Missing [attack_catch_ball] section\n");
    return false;
  }
  if (findAttack(parser.attacks, "rare_candy") < 0) {
    errorMessage->concat("Missing [attack_rare_candy] section\n");
    return false;
  }
  for (uint32_t i = 0; i < parser.monsters.size(); i++) {
    const MigratedMonster& monster = parser.monsters[i];
    // The skeleton derives every monster sprite from monster.path, so an
    // empty or missing image breaks the game at runtime — fail here instead.
    if (monster.imagePath.isEmpty()) {
      errorMessage->concat("Monster ");
      errorMessage->concat(String(monster.id));
      errorMessage->concat(" has no imagePath\n");
      return false;
    }
    if (!SD_MMC.exists((gamePath + "/" + monster.imagePath).c_str())) {
      errorMessage->concat("Monster ");
      errorMessage->concat(String(monster.id));
      errorMessage->concat(" image not found: ");
      errorMessage->concat(monster.imagePath);
      errorMessage->concat("\n");
      return false;
    }
    if (monster.attackIdentifier.isEmpty()) {
      errorMessage->concat("Monster ");
      errorMessage->concat(String(monster.id));
      errorMessage->concat(" has no attackIdentifier\n");
      return false;
    }
    if (findAttack(parser.attacks, monster.attackIdentifier) < 0) {
      errorMessage->concat("Monster ");
      errorMessage->concat(String(monster.id));
      errorMessage->concat(" references unknown attack ");
      errorMessage->concat(monster.attackIdentifier);
      errorMessage->concat("\n");
      return false;
    }
  }
  for (uint32_t i = 0; i < parser.attacks.size(); i++) {
    const MigratedAttack& attack = parser.attacks[i];
    if (attack.animFrames < 1) continue;
    if (attack.imagePath.isEmpty()) {
      errorMessage->concat("Attack ");
      errorMessage->concat(attack.id);
      errorMessage->concat(" has animFrames >= 1 but no imagePath\n");
      return false;
    }
    if (!SD_MMC.exists((gamePath + "/" + attack.imagePath).c_str())) {
      errorMessage->concat("Attack ");
      errorMessage->concat(attack.id);
      errorMessage->concat(" image not found: ");
      errorMessage->concat(attack.imagePath);
      errorMessage->concat("\n");
      return false;
    }
  }
  return true;
}

bool writeAttacksLua(const String& gamePath, const String& dataDir, const std::vector<MigratedAttack>& attacks, String* errorMessage) {
  String path = dataDir + "/attacks.lua";
  File file = SD_MMC.open(path.c_str(), FILE_WRITE, true);
  if (!file) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(path);
    errorMessage->concat(" for writing\n");
    return false;
  }
  bool ok = true;
  for (uint32_t i = 0; i < attacks.size() && ok; i++) {
    const MigratedAttack& attack = attacks[i];
    int32_t frameW = 0;
    int32_t frameH = 0;
    String outPath;
    if (attack.animFrames >= 1 && !attack.imagePath.isEmpty()) {
      if (!readBmpFrameSize(gamePath + "/" + attack.imagePath, attack.animFrames, &frameW, &frameH, errorMessage)) {
        ok = false;
        break;
      }
      outPath = attack.imagePath;
    }
    String line;
    line.concat("Attacks[\"");
    appendEscaped(line, attack.id);
    line.concat("\"] = {id=\"");
    appendEscaped(line, attack.id);
    line.concat("\", frames=");
    line.concat(attack.animFrames);
    line.concat(", path=\"");
    appendEscaped(line, outPath);
    line.concat("\", fn=\"");
    appendEscaped(line, attack.attackFunction);
    line.concat("\", frameW=");
    line.concat(frameW);
    line.concat(", frameH=");
    line.concat(frameH);
    line.concat("}\n");
    ok = writeString(file, line, errorMessage);
  }
  file.close();
  return ok;
}

bool writeMonsterChunks(const String& dataDir, std::vector<MigratedMonster>& monsters, int32_t chunkCount, String* errorMessage) {
  std::sort(monsters.begin(), monsters.end(), [](const MigratedMonster& a, const MigratedMonster& b) {
    return a.id < b.id;
  });
  bool ok = true;
  for (int32_t chunk = 1; chunk <= chunkCount && ok; chunk++) {
    uint32_t first = (uint32_t)((chunk - 1) * MIGRATE_MONSTERS_PER_CHUNK);
    uint32_t last = first + MIGRATE_MONSTERS_PER_CHUNK;
    if (last > monsters.size()) last = monsters.size();
    String path = dataDir + "/monsters" + String(chunk) + ".lua";
    File file = SD_MMC.open(path.c_str(), FILE_WRITE, true);
    if (!file) {
      errorMessage->concat("Failed to open ");
      errorMessage->concat(path);
      errorMessage->concat(" for writing\n");
      ok = false;
      break;
    }
    for (uint32_t i = first; i < last && ok; i++) {
      const MigratedMonster& monster = monsters[i];
      String line;
      line.concat("Monsters[");
      line.concat(monster.id);
      line.concat("] = {name=\"");
      appendEscaped(line, monster.name);
      line.concat("\", path=\"");
      appendEscaped(line, monster.imagePath);
      line.concat("\", basic=");
      line.concat(monster.basicMonster ? "true" : "false");
      line.concat(", rarity=");
      line.concat(monster.safariRarity);
      line.concat(", attackId=\"");
      appendEscaped(line, monster.attackIdentifier);
      line.concat("\", evolves={");
      for (uint32_t e = 0; e < monster.evolves.size(); e++) {
        if (e > 0) line += ',';
        line.concat(monster.evolves[e]);
      }
      line.concat("}}\n");
      ok = writeString(file, line, errorMessage);
    }
    file.close();
  }
  return ok;
}

bool writeGameConfig(const String& path, const MigrationParser& parser, String* errorMessage) {
  // Written to a .new sidecar and committed with rename: the original config
  // is never truncated, so a failed write — or power loss mid-write — leaves
  // the template=monster config intact and retryable on the next scan.
  const String tmpPath = path + ".new";
  File file = SD_MMC.open(tmpPath.c_str(), FILE_WRITE, true);
  if (!file) {
    errorMessage->concat("Failed to open ");
    errorMessage->concat(tmpPath);
    errorMessage->concat(" for writing\n");
    return false;
  }
  String line = "[game]\n";
  bool ok = writeString(file, line, errorMessage);
  if (ok) {
    line = "name = ";
    line.concat(parser.gameName);
    line += '\n';
    ok = writeString(file, line, errorMessage);
  }
  if (ok) {
    // strictMode makes the skeleton's empty-data bail (init.lua error())
    // fatal — without it the game runs on with nil PlayerMonster and spams
    // per-frame lua errors instead of stopping with the diagnostic.
    line = "strictMode = true\n";
    ok = writeString(file, line, errorMessage);
  }
  if (ok) {
    line = "monsterCount = ";
    line.concat(parser.monsterCount);
    line += '\n';
    ok = writeString(file, line, errorMessage);
  }
  if (ok) {
    line = "maxMonsterCount = ";
    line.concat(parser.maxMonsterCount);
    line += '\n';
    ok = writeString(file, line, errorMessage);
  }
  if (ok) {
    line = "prefsNamespace = ";
    line.concat(parser.prefsNamespace);
    line += '\n';
    ok = writeString(file, line, errorMessage);
  }
  const char* scriptLines[] = {
    "pepShortScriptPath = mainGame.lua\n",
    "pepLongScriptPath = mainGame.lua\n",
    "pepEqualScriptPath = mainGame.lua\n",
    "trampolineScriptPath = safari.lua\n",
    "progressionMenuScriptPath = progressionMenu.lua\n",
  };
  for (uint32_t i = 0; i < sizeof(scriptLines) / sizeof(scriptLines[0]) && ok; i++) {
    line = scriptLines[i];
    ok = writeString(file, line, errorMessage);
  }
  if (ok) {
    // template = lua is written last: it is what makes the game selectable,
    // so every data line above must be on disk before it.
    line = "template = lua\n";
    ok = writeString(file, line, errorMessage);
  }
  file.close();
  if (!ok) {
    SD_MMC.remove(tmpPath.c_str());
    return false;
  }
  if (SD_MMC.rename(tmpPath.c_str(), path.c_str())) return true;
  // rename refused (a core without overwrite semantics): delete+rename with a
  // PSRAM backup so the original can be restored if that also fails.
  char* backup = readFileToNewPSBuffer(path.c_str());
  if (backup == nullptr) {
    // No backup possible: keep the original config intact and fail retryable.
    SD_MMC.remove(tmpPath.c_str());
    errorMessage->concat("Failed to commit ");
    errorMessage->concat(path);
    errorMessage->concat("\n");
    return false;
  }
  SD_MMC.remove(path.c_str());
  if (SD_MMC.rename(tmpPath.c_str(), path.c_str())) {
    if (backup != nullptr) free(backup);
    return true;
  }
  if (backup != nullptr) {
    File restore = SD_MMC.open(path.c_str(), FILE_WRITE, true);
    if (!restore) {
      errorMessage->concat("Failed to reopen ");
      errorMessage->concat(path);
      errorMessage->concat(" for restore\n");
    } else {
      size_t backupLen = strlen(backup);
      if (restore.write((const uint8_t*)backup, backupLen) != backupLen) {
        errorMessage->concat("Failed to restore ");
        errorMessage->concat(path);
        errorMessage->concat("\n");
      }
      restore.close();
    }
    free(backup);
  }
  SD_MMC.remove(tmpPath.c_str());
  errorMessage->concat("Failed to commit ");
  errorMessage->concat(path);
  errorMessage->concat("\n");
  return false;
}

}  // namespace

bool migrateMonsterGame(const String& gamePathIn, String* errorMessage) {
  String gamePath = gamePathIn;
  while (gamePath.length() > 1 && gamePath.endsWith("/")) {
    gamePath = gamePath.substring(0, gamePath.length() - 1);
  }

  if (!SD_MMC.exists((String(MONSTER_SKELETON_DIR) + "/init.lua").c_str())) {
    errorMessage->concat("Monster skeleton ");
    errorMessage->concat(MONSTER_SKELETON_DIR);
    errorMessage->concat(" missing\n");
    return false;
  }

  MigrationParser parser;
  if (!parseGameIni(gamePath + "/gameconfig.ini", &parser, errorMessage)) {
    return false;
  }
  if (!validateMigration(parser, gamePath, errorMessage)) {
    return false;
  }

  int32_t chunkCount = (int32_t)((parser.monsters.size() + MIGRATE_MONSTERS_PER_CHUNK - 1) / MIGRATE_MONSTERS_PER_CHUNK);
  if (chunkCount < 1) chunkCount = 1;

  SkeletonCopyCtx ctx;
  ctx.monsterCount = parser.monsterCount;
  ctx.maxMonsterCount = parser.maxMonsterCount;
  ctx.chunkCount = chunkCount;
  if (!copyTree(MONSTER_SKELETON_DIR, gamePath, &ctx, errorMessage)) {
    return false;
  }

  String dataDir = gamePath + "/data";
  if (!SD_MMC.exists(dataDir.c_str()) && !SD_MMC.mkdir(dataDir.c_str())) {
    errorMessage->concat("Failed to create directory ");
    errorMessage->concat(dataDir);
    errorMessage->concat("\n");
    return false;
  }
  if (!writeAttacksLua(gamePath, dataDir, parser.attacks, errorMessage)) {
    return false;
  }
  if (!writeMonsterChunks(dataDir, parser.monsters, chunkCount, errorMessage)) {
    return false;
  }
  if (!writeGameConfig(gamePath + "/gameconfig.ini", parser, errorMessage)) {
    return false;
  }
  return true;
}