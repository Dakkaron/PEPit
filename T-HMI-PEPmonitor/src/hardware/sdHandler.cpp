#include "sdHandler.h"
#ifndef PEPIT_COMPAT
#include <esp_heap_caps.h>
#endif
#include <strings.h>
#include "gfxHandler.hpp"
#include "joystickHandler.h"
#include "pins.h"
#include "prefsHandler.h"
#include "games/monsterMigration.hpp"

uint32_t numberOfWinScreens;
static bool hiddenGamePresent = false;

static std::vector<GameCacheEntry> gameCache;
static std::vector<String> winScreenCachePaths;
static String winScreenCacheGamePath;
static char* profileIniImage = nullptr;
static uint32_t profileIniImageLen = 0;

void invalidateGameCache() {
  // swap with an empty vector so the entry storage is released too, not just the size
  std::vector<GameCacheEntry>().swap(gameCache);
}

void releaseProfileIniCache() {
  free(profileIniImage);
  profileIniImage = nullptr;
  profileIniImageLen = 0;
}

static void releaseWinScreenCache() {
  std::vector<String>().swap(winScreenCachePaths);
  winScreenCacheGamePath = "";
  numberOfWinScreens = 0;
}

// The game list is only needed by the selection screens, and the win screen list
// only until the next game starts, so both are dropped as soon as the game is chosen.
void releaseSelectionCaches() {
  invalidateGameCache();
  releaseWinScreenCache();
}

void invalidateFileCaches() {
  releaseSelectionCaches();
  releaseProfileIniCache();
}

// FAT path lookups are case insensitive, so listing comparisons have to be too.
// Only the file name is compared: the directory was opened with the spelling the ini
// used, and FAT resolves that spelling case-insensitively, so the stored name of the
// directory itself must not be part of the comparison.
static bool listingHasFile(const std::vector<String>& listing, const char* fileName) {
  for (const String& entry : listing) {
    const char* entryPath = entry.c_str();
    const char* slash = strrchr(entryPath, '/');
    if (strcasecmp(slash ? slash + 1 : entryPath, fileName) == 0) {
      return true;
    }
  }
  return false;
}

enum DirListingResult {
  DIR_LISTING_OK,
  DIR_LISTING_NOT_FOUND,
  DIR_LISTING_NOT_A_DIR
};

// One listing replaces the per-file SD_MMC.exists() calls (a stat plus a FATFS
// open/close each), and getNextFileName avoids the per-entry open() openNextFile does.
static DirListingResult listDirectoryPaths(const String& dirPath, std::vector<String>& listing, bool dirsOnly) {
  listing.clear();
  File dir = SD_MMC.open(dirPath);
  if (!dir) {
    return DIR_LISTING_NOT_FOUND;
  }
  if (!dir.isDirectory()) {
    return DIR_LISTING_NOT_A_DIR;
  }
  bool isDir = false;
  String entryPath = dir.getNextFileName(&isDir);
  while (!entryPath.isEmpty()) {
    if (isDir == dirsOnly) {
      listing.push_back(entryPath);
    }
    entryPath = dir.getNextFileName(&isDir);
  }
  dir.close();
  return DIR_LISTING_OK;
}

struct GameDirListing {
  std::vector<String> gameDir;
  std::vector<String> subDir;
  String listedSubDir;
};

static bool gameFileExists(GameDirListing* listing, const String& gamePath, const String& relPath) {
  int16_t slash = relPath.lastIndexOf('/');
  if (slash < 0) {
    return listingHasFile(listing->gameDir, relPath.c_str());
  }
  String subDirPath = gamePath + relPath.substring(0, slash + 1);
  if (listing->listedSubDir != subDirPath) {
    listDirectoryPaths(subDirPath, listing->subDir, false);
    listing->listedSubDir = subDirPath;
  }
  return listingHasFile(listing->subDir, relPath.c_str() + slash + 1);
}

// Reads the whole profiles.ini once: it gets opened again for every profile section,
// and re-scanning it per profile is what makes the profile menu slow.
static const char* profileIniImageData() {
  if (profileIniImage != nullptr) {
    return profileIniImage;
  }
  File file = SD_MMC.open(PROFILE_DATA_INI_PATH);
  if (!file) {
    return nullptr;
  }
  uint32_t fileSize = file.size();
  if (fileSize == 0 || fileSize > INI_IMAGE_MAX_LEN) {
    file.close();
    return nullptr;
  }
  char* data = (char*)heap_caps_malloc(fileSize + 1, MALLOC_CAP_SPIRAM);
  if (data == nullptr) {
    file.close();
    return nullptr;
  }
  size_t readLen = file.readBytes(data, fileSize);
  file.close();
  if (readLen != (size_t)fileSize) {
    Serial.print("Short read on ");
    Serial.print(PROFILE_DATA_INI_PATH);
    Serial.print(": got ");
    Serial.print(readLen);
    Serial.print(" of ");
    Serial.println(fileSize);
    free(data);
    return nullptr;
  }
  data[fileSize] = 0;
  profileIniImage = data;
  profileIniImageLen = fileSize;
  return profileIniImage;
}

// Index must match the REQUIRED_TASK_TYPE bit of the same name.
static String* gameScriptPathField(GameConfig* gameConfig, uint32_t bit) {
  switch (bit) {
    case 0: return &gameConfig->pepShortScriptPath;
    case 1: return &gameConfig->pepLongScriptPath;
    case 2: return &gameConfig->pepEqualScriptPath;
    case 3: return &gameConfig->trampolineScriptPath;
    case 4: return &gameConfig->inhalationScriptPath;
    case 5: return &gameConfig->inhalationPepScriptPath;
    default: return &gameConfig->progressionMenuScriptPath;
  }
}

static void readGameConfigWithListing(String gamePath, GameConfig* gameConfig, String* errorMessage, GameDirListing* gameDirListing);

void buildGameCache(String* errorMessage) {
  if (!gameCache.empty()) {
    return;
  }
  Serial.println("caching games...");
  std::vector<String> gameDirs;
  DirListingResult rootListing = listDirectoryPaths(GAMES_ROOT_DIR, gameDirs, true);
  if (rootListing == DIR_LISTING_NOT_FOUND) {
    errorMessage->concat("Failed to open /games directory!\n");
    Serial.println(*errorMessage);
    return;
  }
  if (rootListing == DIR_LISTING_NOT_A_DIR) {
    errorMessage->concat("/games is not a directory!\n");
    Serial.println(*errorMessage);
    return;
  }
  GameDirListing listing;
  for (const String& gameDirPath : gameDirs) {
    String gamePath = gameDirPath + "/";
    GameCacheEntry entry;
    entry.gamePath = gamePath;
    listDirectoryPaths(gamePath, listing.gameDir, false);
    listing.listedSubDir = "";
    entry.gameIniExists = listingHasFile(listing.gameDir, GAME_CONFIG_INI_NAME);
    String ignoreErrors;
    if (entry.gameIniExists) {
      readGameConfigWithListing(gamePath, &entry.config, &ignoreErrors, &listing);
      if (!ignoreErrors.isEmpty()) {
        Serial.println(ignoreErrors);
      }
    }
    if (entry.gameIniExists && entry.config.templateName == MONSTER_TEMPLATE_NAME) {
      String migrateErrors;
      if (migrateMonsterGame(gamePath, &migrateErrors)) {
        listDirectoryPaths(gamePath, listing.gameDir, false);
        listing.listedSubDir = "";
        String reloadedErrors;
        readGameConfigWithListing(gamePath, &entry.config, &reloadedErrors, &listing);
        if (!reloadedErrors.isEmpty()) {
          Serial.println(reloadedErrors);
        }
      } else {
        Serial.println(migrateErrors);
      }
    }
    uint32_t gameTaskTypes = 0;
    if (entry.config.templateName == "race") {
      gameTaskTypes = REQUIRED_TASK_TYPE_SHORTBLOWS | REQUIRED_TASK_TYPE_LONGBLOWS | REQUIRED_TASK_TYPE_EQUALBLOWS | REQUIRED_TASK_TYPE_TRAMPOLINE;
    } else {
      for (uint32_t bit = 0; bit < GAME_SCRIPT_PATH_COUNT; bit++) {
        String* scriptPath = gameScriptPathField(&entry.config, bit);
        if (!scriptPath->isEmpty() && gameFileExists(&listing, gamePath, *scriptPath)) {
          gameTaskTypes |= (1 << bit);
        }
      }
    }
    entry.gameTaskTypes = gameTaskTypes;
    if (entry.gameIniExists && entry.config.isHidden) {
      hiddenGamePresent = true;
    }
    gameCache.push_back(entry);
  }
  Serial.print("Cached games: ");
  Serial.println(gameCache.size());
}

static const GameCacheEntry* findCachedGame(const String& gamePath) {
  String path = gamePath;
  if (!path.endsWith("/")) {
    path += "/";
  }
  for (const GameCacheEntry& entry : gameCache) {
    if (entry.gamePath == path) {
      return &entry;
    }
  }
  return nullptr;
}

const GameCacheEntry* getCachedGame(const String& gamePath, String* errorMessage) {
  buildGameCache(errorMessage);
  return findCachedGame(gamePath);
}

void initSD(String* errorMessage) {
  Serial.println("Initializing SD...");
  SD_MMC.setPins(SD_SCLK_PIN, SD_MOSI_PIN, SD_MISO_PIN);
  bool rlst = SD_MMC.begin("/sdcard", true);
  if (!rlst) {
    Serial.println("SD init failed");
    Serial.println("? No detected SdCard");
    errorMessage->concat("SD Karte nicht lesbar!\n");
    return;
  } else {
    Serial.println("SD init success");
    Serial.printf("? Detected SdCard insert: %.2f GB\r\n", SD_MMC.cardSize() / 1024.0 / 1024.0 / 1024.0);
  }
  invalidateFileCaches();
  Serial.println("done");
}

void checkForPrefsReset() {
  if (SD_MMC.exists("/resetSaves")) {
    Serial.println("Prefs reset requested!");
    SD_MMC.remove("/resetSaves");
    clearPreferencesExceptSystem();
    Serial.println("Prefs reset done!");
  }
}

bool stringIsTrue(String str, bool defaultValue) {
  str.trim();
  str.toLowerCase();
  if (str == "false" || str == "0") {
    return false;
  } else if (str == "true" || str == "1") {
    return true;
  } else {
    return defaultValue;
  }
}

void readSystemConfig(SystemConfig* systemConfig, String* errorMessage) {
  // Stacks are always internal RAM, so the ini buffer must be an explicit PSRAM allocation
  char* resBuffer = (char*) heap_caps_malloc(1024*3, MALLOC_CAP_SPIRAM);
  if (resBuffer == nullptr) {
    errorMessage->concat("Could not allocate config buffer\n");
    return;
  }
  String ignoreErrors = "";
  #ifndef INIT_MODE
    getIniSection(SYSTEM_CONFIG_INI_PATH, "[system]", resBuffer, 1024*3, errorMessage);
    getIniValueFromSection(resBuffer, "wifiSSID", &(systemConfig->wifiSsid), &ignoreErrors);
    getIniValueFromSection(resBuffer, "wifiPassword", &(systemConfig->wifiPassword),  &ignoreErrors);
    getIniValueFromSection(resBuffer, "wifiSSID2", &(systemConfig->wifiSsid2),  &ignoreErrors);
    getIniValueFromSection(resBuffer, "wifiPassword2", &(systemConfig->wifiPassword2),  &ignoreErrors);
    getIniValueFromSection(resBuffer, "wifiSSID3", &(systemConfig->wifiSsid3),  &ignoreErrors);
    getIniValueFromSection(resBuffer, "wifiPassword3", &(systemConfig->wifiPassword3),  &ignoreErrors);
    Serial.println("Loaded Wifi config:");
    Serial.println("1: "+systemConfig->wifiSsid + "/" + systemConfig->wifiPassword);
    Serial.println("2: "+systemConfig->wifiSsid2 + "/" + systemConfig->wifiPassword2);
    Serial.println("3: "+systemConfig->wifiSsid3 + "/" + systemConfig->wifiPassword3);
    systemConfig->touchScreenZThreshold = 2.5*(100-getIntIniValueFromSection(resBuffer, "touchScreenSensitivity", &ignoreErrors));
    systemConfig->simulateTrampoline    = getBoolIniValueFromSection(resBuffer, "simulateTrampoline", &ignoreErrors, false);
    systemConfig->simulateBlows         = getBoolIniValueFromSection(resBuffer, "simulateBlowing", &ignoreErrors, false);
    systemConfig->simulateInhalation    = getBoolIniValueFromSection(resBuffer, "simulateInhalation", &ignoreErrors, false);
    systemConfig->debugLogBlowPressure  = getBoolIniValueFromSection(resBuffer, "debugLogBlowPressure", &ignoreErrors, false);
    systemConfig->debugLogTrampoline    = getBoolIniValueFromSection(resBuffer, "debugLogTrampoline", &ignoreErrors, false);
    systemConfig->debugLogRender3D      = getBoolIniValueFromSection(resBuffer, "debugLogRender3D", &ignoreErrors, false);
    systemConfig->renderI80Push3D       = getBoolIniValueFromSection(resBuffer, "renderI80Push3D", &ignoreErrors, true);
    systemConfig->renderSplitXf3D       = getBoolIniValueFromSection(resBuffer, "renderSplitXf3D", &ignoreErrors, true);
    systemConfig->logExecutions         = getBoolIniValueFromSection(resBuffer, "logExecutions", errorMessage, false);
    systemConfig->timezoneOffset        = 60*getIntIniValueFromSection(resBuffer, "timezoneOffset", &ignoreErrors, 0);
    systemConfig->leftHandMode          = getBoolIniValueFromSection(resBuffer, "leftHandMode", &ignoreErrors, true);
    systemConfig->manometerMode         = getBoolIniValueFromSection(resBuffer, "manometerMode", &ignoreErrors, false);
    systemConfig->devServer             = getBoolIniValueFromSection(resBuffer, "devServer", &ignoreErrors, false);
    Serial.println("Simulate blowing: "+String(systemConfig->simulateBlows));
    Serial.println("Simulate trampoline: "+String(systemConfig->simulateTrampoline));
    Serial.println("Dev server: "+String(systemConfig->devServer));
  #else
    systemConfig->wifiSsid = INIT_MODE_WIFI_SSID;
    systemConfig->wifiPassword = INIT_MODE_WIFI_PASS;
    systemConfig->timezoneOffset        = 0;
  #endif
  free(resBuffer);
  
  
}

// The header test has to mirror getIniSection exactly: the whole line must be the
// section name, so no leading or trailing whitespace, and a \r counts as the line end.
static uint32_t countProfileSectionsInImage(const char* image) {
  uint32_t count = 0;
  char expected[24];
  const char* pos = image;
  while (*pos != 0) {
    if (*pos == '\r' || *pos == '\n') {
      pos++;
      continue;
    }
    snprintf(expected, sizeof(expected), "[profile_%u]", (unsigned)count);
    uint16_t expectedLen = strlen(expected);
    if (strncmp(pos, expected, expectedLen) == 0 && (pos[expectedLen] == 0 || pos[expectedLen] == '\r' || pos[expectedLen] == '\n')) {
      count++;
    }
    while (*pos != 0 && *pos != '\n') {
      pos++;
    }
    if (*pos == '\n') {
      pos++;
    }
  }
  return count;
}

uint32_t getNumberOfProfiles(String* errorMessage) {
  uint32_t count = 0;
  const char* image = profileIniImageData();
  if (image != nullptr) {
    count = countProfileSectionsInImage(image);
  } else {
    String ignoreErrors = "";
    char resBuffer[1024];
    while (ignoreErrors.isEmpty()) {
      getIniSection(PROFILE_DATA_INI_PATH, "[profile_" + String(count) + "]", resBuffer, 1024, &ignoreErrors);
      if (ignoreErrors.isEmpty()) {
        count++;
      }
    }
  }
  #ifndef INIT_MODE
    if (count == 0) {
      errorMessage->concat("No profiles found!\n");
    }
  #endif
  return count;
}

void readProfileData(uint32_t profileId, ProfileData* profileData, String* errorMessage) {
  char resBuffer[2048];
  #ifdef INIT_MODE
    return;
  #endif
  getIniSection(PROFILE_DATA_INI_PATH, "[profile_" + String(profileId) + "]", resBuffer, 2048, errorMessage);
  getIniValueFromSection(resBuffer, "name",      &(profileData->name), errorMessage);
  getIniValueFromSection(resBuffer, "imagePath", &(profileData->imagePath), errorMessage);
  profileData->cycles = getIntIniValueFromSection(resBuffer, "cycles", errorMessage, 1);
  for (uint8_t taskId=0; taskId<10; taskId++) {
    if (!isKeyInSection(resBuffer, "task_" + String(taskId) + "_type")) {
      break;
    }
    String taskType;
    getIniValueFromSection(resBuffer, "task_" + String(taskId) + "_type", &taskType, errorMessage);
    if (taskType == "pepShort" || taskType == "shortBlows") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_SHORTBLOWS;
    } else if (taskType == "pepLong" || taskType == "longBlows") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_LONGBLOWS;
    } else if (taskType == "pepEqual" || taskType == "equalBlows") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_EQUALBLOWS;
    } else if (taskType == "trampoline") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_TRAMPOLINE;
    } else if (taskType == "inhalation") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_INHALATION;
    } else if (taskType == "inhalationPep") {
      profileData->taskType[taskId] = PROFILE_TASK_TYPE_INHALATIONPEP;
    } else {
      errorMessage->concat("Unknown task type "+taskType+". Needs to be either of pepShort, pepLong, pepEqual or trampoline.\n");
      checkFailWithMessage(*errorMessage);
    }
    String ignoreErrors;
    if (profileData->taskType[taskId] == PROFILE_TASK_TYPE_LONGBLOWS ||
        profileData->taskType[taskId] == PROFILE_TASK_TYPE_EQUALBLOWS || 
        profileData->taskType[taskId] == PROFILE_TASK_TYPE_SHORTBLOWS) {
      profileData->taskMinStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_minStrength", errorMessage);
      profileData->taskNegativeStrength[taskId] = false;
      profileData->taskTargetStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_targetStrength", errorMessage);
      profileData->taskRepetitions[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_repetitions", errorMessage);
      profileData->taskTime[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_time", errorMessage);
    } else if (profileData->taskType[taskId] == PROFILE_TASK_TYPE_INHALATION) {
      profileData->taskMinStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_minStrength", errorMessage);
      profileData->taskTargetStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_targetStrength", errorMessage);
      profileData->taskRepetitions[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_minRepetitions", errorMessage);
      profileData->taskTime[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_time", errorMessage);
      profileData->taskNegativeStrength[taskId] = true;
    } else if (profileData->taskType[taskId] == PROFILE_TASK_TYPE_INHALATIONPEP) {
      profileData->taskRepetitions[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_minRepetitions", errorMessage);

      profileData->taskMinStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_inhalationMinStrength", errorMessage);
      profileData->taskTargetStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_inhalationTargetStrength", errorMessage);
      profileData->taskTime[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_inhalationTime", errorMessage);
      profileData->taskNegativeStrength[taskId] = true;

      profileData->taskMinStrength2[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_exhalationMinStrength", errorMessage);
      profileData->taskTargetStrength2[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_exhalationTargetStrength", errorMessage);
      profileData->taskTime2[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_exhalationTime", errorMessage);
      profileData->taskNegativeStrength2[taskId] = false;
    } else if (profileData->taskType[taskId] == PROFILE_TASK_TYPE_TRAMPOLINE) {
      profileData->taskTime[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_time", errorMessage);
      profileData->taskMinStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_minJumpHeight", &ignoreErrors, 250);
      profileData->taskTargetStrength[taskId] = getIntIniValueFromSection(resBuffer, "task_"+String(taskId)+"_targetJumpHeight", &ignoreErrors, 500);
    }
    getIniValueFromSection(resBuffer, "task_"+String(taskId)+"_changeImagePath", &(profileData->taskChangeImagePath[taskId]), &ignoreErrors);
    getIniValueFromSection(resBuffer, "task_"+String(taskId)+"_changeText", &(profileData->taskChangeMessage[taskId]), &ignoreErrors);
    checkFailWithMessage(*errorMessage);
    profileData->tasks++; 
  }
  if (profileData->tasks == 0) {
    errorMessage->concat("No tasks found in profile ");
    errorMessage->concat(profileId);
    errorMessage->concat(".\n");
  }
}

static bool entrySupportsTaskTypes(const GameCacheEntry& entry, uint32_t requiredTaskTypes) {
  if (!entry.gameIniExists || entry.config.isHidden) {
    return false;
  }
  if (entry.config.requiresJoystick && !isJoystickPresent()) {
    return false;
  }
  return (requiredTaskTypes & ~entry.gameTaskTypes) == 0;
}

bool gameIsHidden(String gamePath, String* errorMessage) {
  const GameCacheEntry* cached = getCachedGame(gamePath, errorMessage);
  if (cached == nullptr) {
    return false;
  }
  return cached->config.isHidden;
}

bool gameSupportsTaskTypesAndIsNotHidden(String gamePath, uint32_t requiredTaskTypes, String* errorMessage) {
  const GameCacheEntry* cached = getCachedGame(gamePath, errorMessage);
  if (cached == nullptr) {
    return false;
  }
  return entrySupportsTaskTypes(*cached, requiredTaskTypes);
}

uint16_t getNumberOfGames(String* errorMessage, uint32_t requiredTaskTypes) {
  Serial.println("getNumberOfGames()");
  buildGameCache(errorMessage);
  if (!errorMessage->isEmpty()) {
    return 0;
  }
  uint16_t gameCount = 0;
  for (const GameCacheEntry& entry : gameCache) {
    if (!entry.gameIniExists) {
      Serial.println("NOT A GAME!");
      continue;
    }
    Serial.print("Found game directory ");
    Serial.println(entry.gamePath);
    if (entrySupportsTaskTypes(entry, requiredTaskTypes)) {
      gameCount++;
    } else if (entry.config.isHidden) {
      Serial.println("Game " + entry.gamePath + " is hidden.");
      hiddenGamePresent = true;
    } else {
      Serial.println("Game " + entry.gamePath + " does not support requred task types.");
    }
  }
  return gameCount;
}

String getGamePath(int16_t gameId, uint32_t requiredTaskTypes, String* errorMessage) {
  Serial.println("getGamePath()");
  buildGameCache(errorMessage);
  if (!errorMessage->isEmpty()) {
    return "";
  }
  Serial.printf("Game ID: %i\n", gameId);
  uint16_t gameCount = 0;
  for (const GameCacheEntry& entry : gameCache) {
    if (!entry.gameIniExists) {
      continue;
    }
    if (gameId == HIDDEN_GAME_ID) {
      if (entry.config.isHidden) {
        Serial.printf("Hidden game ini returned: %s\n", entry.gamePath.c_str());
        return entry.gamePath;
      }
      continue;
    }
    if (entrySupportsTaskTypes(entry, requiredTaskTypes)) {
      if (gameCount == gameId) {
        Serial.printf("Game ini returned: %s\n", entry.gamePath.c_str());
        return entry.gamePath;
      }
      gameCount++;
    }
  }
  checkFailWithMessage("ERROR: Game not found!");
  return "";
}

void readGameConfig(String gamePath, GameConfig* gameConfig, String* errorMessage) {
  readGameConfigWithListing(gamePath, gameConfig, errorMessage, nullptr);
}

static void readGameConfigWithListing(String gamePath, GameConfig* gameConfig, String* errorMessage, GameDirListing* gameDirListing) {
  char resBuffer[1024];
  if (!gamePath.endsWith("/")) {
    gamePath += "/";
  }
  getIniSection(gamePath+GAME_CONFIG_INI_NAME, "[game]", resBuffer, 1024, errorMessage);
  getIniValueFromSection(resBuffer, "name",           &(gameConfig->name),           errorMessage);
  getIniValueFromSection(resBuffer, "template",       &(gameConfig->templateName),   errorMessage);
  getIniValueFromSection(resBuffer, "prefsNamespace", &(gameConfig->prefsNamespace), errorMessage);
  String ignoreErrors;
  getIniValueFromSection(resBuffer, "pepShortScriptPath",        &(gameConfig->pepShortScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "pepLongScriptPath",         &(gameConfig->pepLongScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "pepEqualScriptPath",        &(gameConfig->pepEqualScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "inhalationPepScriptPath",   &(gameConfig->inhalationPepScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "inhalationScriptPath",      &(gameConfig->inhalationScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "trampolineScriptPath",      &(gameConfig->trampolineScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "progressionMenuScriptPath", &(gameConfig->progressionMenuScriptPath), &ignoreErrors);
  getIniValueFromSection(resBuffer, "winScreenScriptPath",       &(gameConfig->winScreenScriptPath), &ignoreErrors);
  gameConfig->isHidden = getBoolIniValueFromSection(resBuffer, "isHidden", &ignoreErrors, false);
  Serial.print(" -> ");
  Serial.println(gameConfig->isHidden);
  gameConfig->requiresJoystick = getBoolIniValueFromSection(resBuffer, "requiresJoystick", &ignoreErrors, false);
  Serial.print(" -> ");
  Serial.println(gameConfig->requiresJoystick);

  bool winScreenScriptExists;
  if (gameDirListing != nullptr) {
    winScreenScriptExists = gameFileExists(gameDirListing, gamePath, gameConfig->winScreenScriptPath);
  } else {
    winScreenScriptExists = SD_MMC.exists(gamePath+gameConfig->winScreenScriptPath);
  }
  if (!winScreenScriptExists) {
    gameConfig->winScreenScriptPath = "";
  }
}

#define INI_READ_CHUNK_LEN 512

struct IniSectionScanner {
  const String* section;
  char* resultBuffer;
  char* resultLinePointer;
  uint16_t resultUsed;
  uint16_t resultCapacity;
  char lineBuffer[INI_LINE_BUFFER_LEN];
  int16_t i;
  bool inCorrectSection;
  bool sectionFinished;
};

static void initIniSectionScanner(IniSectionScanner* scanner, const String* section, char* resultBuffer, uint16_t len) {
  scanner->section = section;
  scanner->resultBuffer = resultBuffer;
  scanner->resultLinePointer = resultBuffer;
  scanner->resultUsed = 0;
  scanner->resultCapacity = len;
  scanner->i = 0;
  scanner->inCorrectSection = false;
  scanner->sectionFinished = false;
  resultBuffer[0] = 0;
}

static void feedIniSectionScanner(IniSectionScanner* scanner, const char* data, uint32_t len, bool lastChunk) {
  for (uint32_t k = 0; k < len && !scanner->sectionFinished; k++) {
    if (scanner->i < INI_LINE_BUFFER_LEN - 2) {
      scanner->lineBuffer[scanner->i] = data[k];
      scanner->lineBuffer[scanner->i+1] = 0;
      if (lastChunk && k == len-1 && scanner->lineBuffer[scanner->i] != '\n') { // Add a \n at the end of the file if it's missing
        scanner->lineBuffer[scanner->i+1] = '\n';
        scanner->lineBuffer[scanner->i+2] = 0;
        scanner->i = scanner->i + 1;
      }
      if (scanner->lineBuffer[scanner->i] == '\n' || scanner->lineBuffer[scanner->i] == '\r') {
        scanner->lineBuffer[scanner->i] = '\n';
        if (scanner->lineBuffer[0] != '#' && scanner->inCorrectSection) {
          if (scanner->lineBuffer[0] == '[') {
            scanner->sectionFinished = true; // Correct section finished
            break;
          }
          if (scanner->resultUsed + scanner->i + 2 <= scanner->resultCapacity) {
            strcpy(scanner->resultLinePointer, scanner->lineBuffer);
            scanner->resultLinePointer += scanner->i+1;
            scanner->resultLinePointer[0] = 0;
            scanner->resultUsed += scanner->i+1;
          }
        } else if (scanner->lineBuffer[0] == '[') {
          if (strcmp(scanner->section->c_str(), scanner->lineBuffer) == 0) {
            scanner->inCorrectSection = true;
          }
        }
        scanner->i = -1;
        scanner->lineBuffer[0] = 0;
      }
      scanner->i++;
    }
  }
}

static void reportMissingIniSection(IniSectionScanner* scanner, const String& iniPath, String* errorMessage) {
  if (!scanner->inCorrectSection) {
    errorMessage->concat("Section ");
    errorMessage->concat(*scanner->section);
    errorMessage->concat(" not found in INI file ");
    errorMessage->concat(iniPath);
    errorMessage->concat("\n");
    Serial.println(*errorMessage);
  }
}

void getIniSection(String iniPath, String section, char* resultBuffer, uint16_t len, String* errorMessage) {
  if (section.c_str()[0] != '[') {
    section = "[" + section + "]";
  }
  section = section + "\n";

  IniSectionScanner scanner;
  initIniSectionScanner(&scanner, &section, resultBuffer, len);

  if (iniPath == PROFILE_DATA_INI_PATH) {
    const char* image = profileIniImageData();
    if (image != nullptr) {
      feedIniSectionScanner(&scanner, image, profileIniImageLen, true);
      reportMissingIniSection(&scanner, iniPath, errorMessage);
      return;
    }
  }

  File file = SD_MMC.open(iniPath);
  if (!file) {
    errorMessage->concat("Failed to open INI file ");
    errorMessage->concat(iniPath);
    errorMessage->concat("\n");
    Serial.println(*errorMessage);
    return;
  }
  uint32_t fileSize = file.size();
  uint32_t bytesRead = 0;
  if (fileSize > 0 && fileSize <= INI_IMAGE_MAX_LEN) {
    char* image = (char*)heap_caps_malloc(fileSize + 1, MALLOC_CAP_SPIRAM);
    if (image != nullptr) {
      bytesRead = file.readBytes(image, fileSize);
      if (bytesRead == fileSize) {
        file.close();
        image[fileSize] = 0;
        feedIniSectionScanner(&scanner, image, fileSize, true);
        free(image);
        reportMissingIniSection(&scanner, iniPath, errorMessage);
        return;
      }
      // A short read is not the end of the file: feed what arrived and let the
      // chunked loop continue from the current position.
      if (bytesRead > 0) {
        feedIniSectionScanner(&scanner, image, bytesRead, false);
      }
      free(image);
    }
  }
  char readBuffer[INI_READ_CHUNK_LEN];
  while (bytesRead < fileSize && !scanner.sectionFinished) {
    size_t readLen = file.read((uint8_t*)readBuffer, INI_READ_CHUNK_LEN);
    if (readLen == 0) {
      break;
    }
    bytesRead += readLen;
    feedIniSectionScanner(&scanner, readBuffer, readLen, bytesRead >= fileSize);
  }
  file.close();
  reportMissingIniSection(&scanner, iniPath, errorMessage);
}

bool isKeyInSection(char* sectionData, String key) {
  String output;
  String errorMessage;
  getIniValueFromSection(sectionData, key, &output, &errorMessage);
  return errorMessage.isEmpty();
}

void getIniValue(String iniPath, String section, String key, String* output, String* errorMessage) {
  char resBuffer[INI_BUFFER_LEN];
  getIniSection(iniPath, section, resBuffer, INI_BUFFER_LEN, errorMessage);
  if (!errorMessage->isEmpty()) {
    output->clear();
  } else {
    getIniValueFromSection(resBuffer, key, output, errorMessage);
  }
}

int32_t getIntIniValueFromSection(char* sectionData, String key, String* errorMessage, int32_t def) {
  String output;
  getIniValueFromSection(sectionData, key, &output, errorMessage);
  if (output.isEmpty()) {
    return def;
  } else {
    return atoi(output.c_str());
  }
}

bool getBoolIniValueFromSection(char* sectionData, String key, String* errorMessage, bool def) {
  String output;
  getIniValueFromSection(sectionData, key, &output, errorMessage);
  return stringIsTrue(output, def);
}

void getIniValueFromSection(char* sectionData, String key, String* output, String* errorMessage) {
  int16_t lineStartMarker = 0;
  int16_t keyEndMarker = -1;
  int16_t valStartMarker = -1;
  int16_t i = 0;
  char buffer[INI_LINE_BUFFER_LEN];
  while (sectionData[i]!=0) {
    if (sectionData[i] == '\n') {
      if (keyEndMarker!=-1) {
        if (key.length() == keyEndMarker-lineStartMarker+1 && strncmp(key.c_str(), sectionData + lineStartMarker, key.length()) == 0) {
          int16_t valLen = i-valStartMarker;
          if (valLen < 0) {
            valLen = 0;
          } else if (valLen > INI_LINE_BUFFER_LEN - 1) {
            valLen = INI_LINE_BUFFER_LEN - 1;
          }
          strncpy(buffer, sectionData + valStartMarker, valLen);
          buffer[valLen] = 0;
          output->clear();
          output->concat(buffer);
          return;
        }
      }
      lineStartMarker = i+1;
      keyEndMarker = -1;
      valStartMarker = -1;
    } else if (sectionData[i] == '=') {
      uint16_t v = i-1;
      while (v>0 && (sectionData[v] == ' ' || sectionData[v] == '\t')) {
        v--;
      }
      keyEndMarker = v;
      v = i+1;
      while (sectionData[v] == ' ' || sectionData[v] == '\t') {
        v++;
      }
      valStartMarker = v;
    }
    i++;
  }
  errorMessage->concat("Key ");
  errorMessage->concat(key);
  errorMessage->concat(" not found in INI section.\n");
  output->clear();
}

// Win screens get listed once per game and the paths stay in RAM for the whole game,
// so winning again costs no SD access.
static const std::vector<String>* listWinScreens(String gamePath, String* errorMessage) {
  if (!gamePath.endsWith("/")) {
    gamePath += "/";
  }
  if (winScreenCacheGamePath == gamePath) {
    return &winScreenCachePaths;
  }
  String gameWinScreenDir = gamePath + WIN_SCREEN_PATH;
  Serial.printf("Searching directory for winscreens: %s\n", gameWinScreenDir.c_str());

  DirListingResult listing = listDirectoryPaths(gameWinScreenDir, winScreenCachePaths, false);
  if (listing == DIR_LISTING_NOT_FOUND) {
    errorMessage->concat("Failed to open directory ");
    errorMessage->concat(gameWinScreenDir);
    errorMessage->concat("\n");
    releaseWinScreenCache();
    Serial.println(*errorMessage);
    return &winScreenCachePaths;
  }
  if (listing == DIR_LISTING_NOT_A_DIR) {
    errorMessage->concat(gameWinScreenDir);
    errorMessage->concat(" is not a directory!\n");
    releaseWinScreenCache();
    Serial.println(*errorMessage);
    return &winScreenCachePaths;
  }

  winScreenCacheGamePath = gamePath;
  numberOfWinScreens = winScreenCachePaths.size();
  return &winScreenCachePaths;
}

void scanForWinScreens(String gamePath, String* errorMessage) {
  numberOfWinScreens = listWinScreens(gamePath, errorMessage)->size();
}

String getRandomWinScreenPath(String gamePath, String* errorMessage) {
  const std::vector<String>* winScreens = listWinScreens(gamePath, errorMessage);
  if (winScreens->empty()) {
    return "";
  }
  uint32_t selectedWinScreenNumber = random(0, winScreens->size());
  Serial.printf("Getting winscreen number %lu/%u: %s\n", selectedWinScreenNumber, (unsigned)winScreens->size(), winScreens->at(selectedWinScreenNumber).c_str());
  return winScreens->at(selectedWinScreenNumber);
}

char* readFileToNewPSBuffer(const char *path) {
  File file = SD_MMC.open(path);
  if (!file) {
    Serial.print("Failed to open file");
    Serial.print(path);
    Serial.println(" for reading");
    return nullptr;
  }

  uint32_t fileSize = file.size();
  //Serial.println("File size: "+String(fileSize));
  char* buffer = (char*)heap_caps_malloc(fileSize+1, MALLOC_CAP_SPIRAM);
  if (buffer == nullptr) {
    Serial.print("Failed to allocate ");
    Serial.print(fileSize);
    Serial.print(" bytes to read ");
    Serial.println(path);
    file.close();
    return nullptr;
  }
  size_t readLen = file.readBytes(buffer, fileSize);
  file.close();
  if (readLen != (size_t)fileSize) {
    Serial.print("Short read on ");
    Serial.print(path);
    Serial.print(": got ");
    Serial.print(readLen);
    Serial.print(" of ");
    Serial.println(fileSize);
    free(buffer);
    return nullptr;
  }
  buffer[fileSize] = 0;
  return buffer;
}

#define FILE_READ_CHUNK_LEN 512

String readFileLineToString(const char *path, uint32_t lineNr) {
  File file = SD_MMC.open(path);
  if (!file) {
    Serial.print("Failed to open file");
    Serial.print(path);
    Serial.println(" for reading");
    return "";
  }

  uint32_t currentLineNr = 0;
  String s;
  char readBuffer[FILE_READ_CHUNK_LEN];
  size_t readLen;
  while ((readLen = file.read((uint8_t*)readBuffer, FILE_READ_CHUNK_LEN)) > 0) {
    for (size_t k = 0; k < readLen; k++) {
      char charRead = readBuffer[k];
      if (charRead == '\n') {
        currentLineNr++;
        if (currentLineNr > lineNr) {
          file.close();
          return s;
        }
      } else if (currentLineNr == lineNr) {
        s += charRead;
      }
    }
  }
  file.close();
  return s;
}

void writeStringToFile(const char *path, String val) {
  File file = SD_MMC.open(path, FILE_WRITE, true);
  Serial.println("Writing to file "+String(path) + ": " + val);
  if (!file) {
    Serial.print("Failed to open file");
    Serial.print(path);
    Serial.println(" for writing!");
  }
  file.write((uint8_t*)val.c_str(), val.length());
  file.close();
}

void writeIntToFile(const char *path, int32_t val) {
  writeStringToFile(path, String(val));
}

int32_t readIntFromFile(const char *path) {
  return readIntFromFile(path, 0);
}

int32_t readIntFromFile(const char *path, uint32_t lineNr) {
  String data = readFileLineToString(path, lineNr);
  if (data.equals("")) {
    return 0;
  }
  return data.toInt();
}

void logExecutionToSD(ProfileData* profileData, String ntpDateString, String ntpTimeString, uint32_t successes, uint32_t fails, uint32_t duration, String* errorMessage) {
  bool writeHeader = !SD_MMC.exists(EXECUTION_LOG_PATH);
  File file = SD_MMC.open(EXECUTION_LOG_PATH, FILE_APPEND);
  if (!file) {
    errorMessage->concat("Failed to open "+String(EXECUTION_LOG_PATH)+" for writing!\n");
    return;
  }
  if (writeHeader) {
    file.println("profileName;executionDate;executionTime;successes;fails;duration");
  }
  char logLine[256];
  snprintf(logLine, sizeof(logLine), "%s;%s;%s;%u;%u;%u\n", profileData->name.c_str(), ntpDateString.c_str(), ntpTimeString.c_str(),
           (unsigned)successes, (unsigned)fails, (unsigned)duration);
  file.write((const uint8_t*)logLine, strlen(logLine));
  file.close();
}
