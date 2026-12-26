#include <esp_rom_crc.h>
#include "serialHandler.h"
#include "prefsHandler.h"
#include "powerHandler.h"
#include "sdHandler.h"
#include "autoSelection.h"
#include "hardware/panel.hpp"
#include "games/games.h"
#include "systemStateHandler.h"

static uint8_t* blockBuffer = nullptr;

uint8_t* getBlockBuffer() {
  if (blockBuffer == nullptr) {
    blockBuffer = (uint8_t*) heap_caps_malloc(FILE_BUFFER_BLOCK_SIZE+1, MALLOC_CAP_SPIRAM);
    if (blockBuffer == nullptr) {
      blockBuffer = new uint8_t[FILE_BUFFER_BLOCK_SIZE+1];
    }
  }
  return blockBuffer;
}

void readFileToSerialSlow(Transport& t, const char *path, bool readAsHex, bool printFileSize) {
  t.print("Reading file: ");
  t.println(path);

  File file = SD_MMC.open(path);
  if (!file) {
    t.println("Failed to open file for reading");
    return;
  }

  uint8_t byteNr = 0;
  if (printFileSize) {
    t.printlnNumber(file.size());
  }
  t.println("Read from file: ");
  while (file.available()) {
    if (readAsHex) {
      char hexBuffer[3];
      sprintf(hexBuffer, "%02x", file.read());
      t.print(hexBuffer);
      t.print(" ");
      byteNr++;
      if (byteNr % 16 == 0) {
        t.println();
      }
    } else {
      t.write((uint8_t) file.read());
    }
  }
  t.println();
}

void readFileToSerial(Transport& t, const char *path, bool readAsHex, bool printFileSize) {
  t.print("Reading file: ");
  t.println(path);

  File file = SD_MMC.open(path);
  if (!file) {
    t.println("Failed to open file for reading");
    return;
  }

  uint8_t byteNr = 0;
  uint32_t fileSize = file.size();
  if (printFileSize) {
    t.printlnNumber(fileSize);
  }
  t.println("Read from file: ");
  uint8_t* fileBuffer = getBlockBuffer();
  while (file.available() > 0) {
    int32_t got = (int32_t) file.read(fileBuffer, FILE_BUFFER_BLOCK_SIZE);
    if (got <= 0) {
      break;
    }
    if (readAsHex) {
      for (int32_t i=0;i<got;i++) {
        char hexBuffer[3];
        sprintf(hexBuffer, "%02x", fileBuffer[i]);
        t.print(hexBuffer);
        t.print(" ");
        byteNr++;
        if (byteNr % 16 == 0) {
          t.println();
        }
      }
    } else {
      t.write(fileBuffer, got);
    }
  }
  t.println();
}

bool dirExists(const char *dirname) {
  File root = SD_MMC.open(dirname);
  if (!root) {
    return false;
  }
  return root.isDirectory();
}


void listDir(Transport& t, const char *dirname, uint8_t levels) {
  t.print("Listing directory: ");
  t.println(dirname);

  File root = SD_MMC.open(dirname);
  if (!root) {
    t.println("Failed to open directory");
    return;
  }
  if (!root.isDirectory()) {
    t.println("Not a directory");
    return;
  }

  File file = root.openNextFile();
  while (file) {
    String fileName = file.name();
    if (fileName.endsWith("System Volume Information")) {
      // Skipping pesky System Volume Information folder
    } else if (file.isDirectory()) {
      t.print("  DIR : ");
      t.println(fileName.c_str());
      if (levels) {
        listDir(t, file.path(), levels - 1);
      }
    } else {
      t.print("  FILE: ");
      t.print(fileName.c_str());
      t.print("  SIZE: ");
      t.printlnNumber(file.size());
    }
    file = root.openNextFile();
  }
  t.println();
  t.print("$ ");
}

void handleUploadFileBlocksMode(Transport& t) {
  t.println("Upload blocks mode");
  String path = t.readLine();
  t.print("Writing to file: '");
  t.print(path.c_str());
  t.println("'");

  uint32_t remainingFileLength = atoi(t.readLine().c_str());
  t.print("Number of bytes: '");
  t.printNumber(remainingFileLength);
  t.println("'");

  uint8_t* fileBuffer = getBlockBuffer();

  if (SD_MMC.exists(path + ".tmp")) {
    t.println("Deleting existing tmp file");
    SD_MMC.remove(path + ".tmp");
  }

  File file = SD_MMC.open(path + ".tmp", FILE_WRITE, true);
  t.println("Starting transmission");
  t.flush();
  t.setTimeout(10000);
  uint32_t chunkLength = 1;
  uint8_t headerBuffer[9];
  int32_t lastBlockId = -1;
  int32_t* receivedBlockId = (int32_t*)headerBuffer;
  uint32_t* receivedCrc = (uint32_t*)(headerBuffer+4);
  while (chunkLength>0) {
    if (t.readBytes(headerBuffer, 8) == 0 && !t.connected()) {
      break;
    }
    chunkLength = _min(remainingFileLength, FILE_BUFFER_BLOCK_SIZE);
    if (t.readBytes(fileBuffer, chunkLength) == 0 && !t.connected()) {
      break;
    }
    uint32_t crc = esp_rom_crc32_le(0, (const uint8_t*)fileBuffer, chunkLength);
    if (*receivedBlockId == lastBlockId) { // Block was resent because "SUCCESSFUL_CRC_CHECK" response got lost, thus resending "SUCCESSFUL_CRC_CHECK"
      t.println("SUCCESSFUL_CRC_CHECK");
      t.flush();
    } else if (crc == *receivedCrc) {
      t.println("SUCCESSFUL_CRC_CHECK");
      t.flush();
      file.write(fileBuffer, chunkLength);
      lastBlockId = *receivedBlockId;
      remainingFileLength -= chunkLength;
    } else {
      t.println("REQUEST_RESEND_CRC_CHECK");
      t.flush();
    }
  }
  t.println("SUCCESSFUL_CRC_CHECK");
  t.flush();

  file.close();
  t.println();
  t.println("Done writing tmp file");

  if (SD_MMC.exists(path)) {
    t.println("Deleting existing file");
    SD_MMC.remove(path);
  }

  SD_MMC.rename(path + ".tmp", path);
  t.println("Renamed tmp file to final file");
  invalidateFileCaches();
}

void handleUploadFileModeMedium(Transport& t) {
  t.println("Upload mode");
  String path = t.readLine();
  t.print("Writing to file: '");
  t.print(path.c_str());
  t.println("'");

  uint32_t fileLength = atoi(t.readLine().c_str());
  t.print("Number of bytes: '");
  t.printNumber(fileLength);
  t.println("'");

  uint8_t* fileBuffer = (uint8_t*) heap_caps_malloc(fileLength+1, MALLOC_CAP_SPIRAM);
  if (fileBuffer == nullptr) {
    t.println("Error: could not allocate file buffer");
    return;
  }

  if (SD_MMC.exists(path)) {
    t.println("Deleting existing file");
    SD_MMC.remove(path);
  }

  File file = SD_MMC.open(path, FILE_WRITE, true);

  int32_t remainingBytes = fileLength;
  while (remainingBytes>0) {
    if (t.available()>0) {
      char readCharacter = (char) t.read();
      t.printChar(readCharacter);
      fileBuffer[fileLength-remainingBytes] = (uint8_t) readCharacter;
      remainingBytes--;
      if (remainingBytes%1024 == 0) {
        t.printlnNumber(remainingBytes);
        vTaskDelay(1); // watchdog
      }
    }
    if (!t.connected()) {
      break;
    }
  }
  fileBuffer[fileLength] = 0;

  t.println("[Result:]");
  t.print((char*)fileBuffer);
  t.println("[Result end]");

  file.write(fileBuffer, fileLength);

  free(fileBuffer);
  file.close();
  t.println();
  t.println("Done writing file");
  invalidateFileCaches();
}

void handleUploadFileModeSlow(Transport& t) {
  t.println("Upload mode");
  String path = t.readLine();
  t.print("Writing to file: '");
  t.print(path.c_str());
  t.println("'");

  uint32_t fileLength = atoi(t.readLine().c_str());
  t.print("Number of bytes: '");
  t.printNumber(fileLength);
  t.println("'");

  uint32_t bytesRead = 0;
  if (SD_MMC.exists(path)) {
    t.println("Deleting existing file");
    SD_MMC.remove(path);
  }

  File file = SD_MMC.open(path, FILE_WRITE, true);
  while (bytesRead<fileLength) {
    if (t.available() > 0) {
      char readCharacter = (char) t.read();
      file.print(readCharacter);
      t.printChar(readCharacter);
      bytesRead++;
      if (bytesRead % 100 == 0) {
        t.println();
        t.printlnNumber(bytesRead);
      }
    }
    if (!t.connected()) {
      break;
    }
  }
  file.close();
  t.println();
  t.println("Done writing file");
  invalidateFileCaches();
}

void handlePrintVersion(Transport& t) {
  t.print("PEPit Version '");
  t.print(VERSION);
  t.println("'");
}

void handleLs(Transport& t) {
  String line = t.readLine();
  if (line.indexOf(" ")==-1) {
    listDir(t, line.c_str(), 0);
  } else {
    String path = line.substring(0,line.indexOf(" "));
    uint32_t levels = atoi(line.substring(line.indexOf(" ")+1).c_str());
    listDir(t, path.c_str(), levels);
  }
}

void handleMkdir(Transport& t) {
  String line = t.readLine();
  String path = line.substring(0,line.indexOf(" "));
  if (!SD_MMC.mkdir(path)) {
    t.println("Error: could not create directory!");
  }
}

void handleRmdir(Transport& t) {
  String line = t.readLine();
  String path = line.substring(0,line.indexOf(" "));
  if (!SD_MMC.rmdir(path)) {
    t.println("Error: could not delete directory!");
  }
  invalidateFileCaches();
}

void handleRm(Transport& t) {
  String line = t.readLine();
  String path = line.substring(0,line.indexOf(" "));
  if (!SD_MMC.remove(path)) {
    t.println("Error: could not delete file!");
  }
  invalidateFileCaches();
}

// startgame <profile> <game> arms the menu stages for programmatic selection. The
// profile may be quoted when it contains a space; the rest of the line is the game.
// "-" or a missing half leaves that stage interactive (see armFromSelectionLine).
void handleStartGame(Transport& t) {
  armFromSelectionLine(t.readLine().c_str());
}

void handleCommands(Transport& t, CommandReader& commandReader) {
  if (t.available() > 0) {
    char charRead = (char) t.read();
    commandReader.buffer[commandReader.characterCount++] = charRead;
    t.printChar(charRead);
    commandReader.buffer[commandReader.characterCount] = 0;
    if (strcasecmp(commandReader.buffer, "ulb ") == 0) {
      handleUploadFileBlocksMode(t);
    } else if (strcasecmp(commandReader.buffer, "ver ") == 0) {
      handlePrintVersion(t);
    } else if (strcasecmp(commandReader.buffer, "ls ") == 0) {
      handleLs(t);
    } else if (strcasecmp(commandReader.buffer, "ls\n") == 0) {
      listDir(t, "/", 0);
    } else if (strcasecmp(commandReader.buffer, "cat ") == 0) {
      readFileToSerial(t, t.readLine().c_str(), false, false);
    } else if (strcasecmp(commandReader.buffer, "catl ") == 0) {
      readFileToSerial(t, t.readLine().c_str(), false, true);
    } else if (strcasecmp(commandReader.buffer, "catx ") == 0) {
      readFileToSerial(t, t.readLine().c_str(), true, false);
    } else if (strcasecmp(commandReader.buffer, "catxl ") == 0) {
      readFileToSerial(t, t.readLine().c_str(), true, true);
    } else if (strcasecmp(commandReader.buffer, "mkdir ") == 0) {
      handleMkdir(t);
    } else if (strcasecmp(commandReader.buffer, "rmdir ") == 0) {
      handleRmdir(t);
    } else if (strcasecmp(commandReader.buffer, "rm ") == 0) {
      handleRm(t);
    } else if (strcasecmp(commandReader.buffer, "printnamespaces ") == 0) {
      printNamespaces();
    } else if (strcasecmp(commandReader.buffer, "dumpnamespaces ") == 0) {
      dumpNamespaceContents();
    } else if (strcasecmp(commandReader.buffer, "clearprefs ") == 0) {
      clearPreferencesExceptSystem();
    } else if (strcasecmp(commandReader.buffer, "backupprefs ") == 0) {
      backupAllPrefs();
    } else if (strcasecmp(commandReader.buffer, "restoreprefs ") == 0) {
      t.println("Called restoring prefs");
      restorePrefsBackup();
    } else if (strcasecmp(commandReader.buffer, "startgame ") == 0) {
      handleStartGame(t);
    } else if (strcasecmp(commandReader.buffer, "reset ") == 0) {
      deepSleepReset();
    } else if (strcasecmp(commandReader.buffer, "panelinit ") == 0) {
      // Field diagnostic for a blank/white frozen panel: re-runs the panel
      // software reset + init sequence without rebooting the firmware. If the
      // picture comes back, the panel had lost its init state; if it stays
      // blank, the fault is electrical.
      t.println("Re-initialising TFT panel");
      panelInit();
    }

    if (charRead == 32 || charRead == 0 || charRead == 10) { // Check for space, \n or \0
      for (uint32_t i=0;i<16;i++) {
        commandReader.buffer[i] = 0;
      }
      commandReader.characterCount = 0;
    }

    if (commandReader.characterCount>15) {
      commandReader.characterCount = 0;
    }
  }
}

SerialTransport serialTransport;
static CommandReader serialCommandReader;

void handleSerial() {
  // While a Lua game is running its ReadSerial() owns the USB CDC stream; the
  // console below reads one byte per loop and would split/corrupt agent
  // commands, so it yields for the duration of gameplay.
  if (isLuaGame() && getSystemState() == STATE_GAME_RUNNING) return;
  handleCommands(serialTransport, serialCommandReader);
}
