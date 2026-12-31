#include "prefsHandler.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "base64.hpp"
#include "sdHandler.h"

#define PREFS_BACKUP_FILE_PATH "/prefsBackup.bin"

#define PREFS_BUFFER_LENGTH 10240
#define PREFS_READ_CHUNK_LEN 512

Preferences prefs;
static String gamePrefsNamespace;

// readBytesUntil reads one byte per SD call, which makes the prefs restore a few
// hundred small SD transactions per stored entry.
struct ChunkedLineReader {
  File* file;
  uint8_t buffer[PREFS_READ_CHUNK_LEN];
  size_t len;
  size_t pos;
  bool eof;
};

static void initChunkedLineReader(ChunkedLineReader* reader, File* file) {
  reader->file = file;
  reader->len = 0;
  reader->pos = 0;
  reader->eof = false;
}

static size_t readUntil(ChunkedLineReader* reader, char term, char* out, size_t maxLen) {
  size_t count = 0;
  while (count < maxLen) {
    if (reader->pos >= reader->len) {
      if (reader->eof) {
        break;
      }
      reader->len = reader->file->read(reader->buffer, PREFS_READ_CHUNK_LEN);
      reader->pos = 0;
      if (reader->len == 0) {
        reader->eof = true;
        break;
      }
    }
    char c = (char)reader->buffer[reader->pos++];
    if (c == term) {
      break;
    }
    out[count++] = c;
  }
  out[count] = 0;
  return count;
}

void printNamespaces() {
  Serial.println("Namespaces in NVS:\n");
  nvs_iterator_t it;
  nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &it);
  if (it == NULL) {
    Serial.println("No entries found in NVS.");
    return;
  }

  while (it != NULL) {
    nvs_entry_info_t info;
    nvs_entry_info(it, &info);
    Serial.print(info.namespace_name);
    Serial.print(" - ");
    Serial.println(info.key);
    nvs_entry_next(&it);
  }

  prefs.begin("touch");
  Serial.print("Free before entities: ");
  Serial.println(prefs.freeEntries());
  prefs.remove("levels");
  prefs.remove("nitro");
  Serial.print("Free after entities:  ");
  Serial.println(prefs.freeEntries());
  prefs.end();
}

void setGamePrefsNamespace(String name) {
  gamePrefsNamespace = name;
  prefs.begin(name.c_str());
}

void applyGamePrefsNamespace() {
  if (gamePrefsNamespace.isEmpty()) {
    return;
  }
  prefs.begin(gamePrefsNamespace.c_str());
}

void clearPreferencesExceptSystem() {
  Serial.println("Clearing preferences except screen calibration.");
  uint8_t calibBytes[16];
  prefs.begin("system");
  prefs.getBytes("touch", calibBytes, sizeof(calibBytes));
  prefs.clear();
  prefs.end();

  nvs_flash_erase();
  nvs_flash_init();
  
  // Reinitialize the preferences to keep the touch calibration
  prefs.begin("system");
  prefs.putBytes("touch", calibBytes, sizeof(calibBytes));
  prefs.end();
}

void dumpNamespaceContents() {
  Serial.println("Dumping namespaces in Base64:");
  nvs_iterator_t it;
  nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &it);
  if (it == NULL) {
    Serial.println("No entries found in NVS.");
    return;
  }

  while (it != NULL) {
    nvs_entry_info_t info;
    nvs_entry_info(it, &info);
    if (!strcmp(info.namespace_name, "dhcp_state") ||
        !strcmp(info.namespace_name, "phy") ||
        !strcmp(info.namespace_name, "nvs.net80211")) {
      nvs_entry_next(&it);
      continue;
    }
    Serial.print(info.namespace_name);
    prefs.begin(info.namespace_name, true);
    Serial.print(" - ");
    Serial.print(info.key);
    Serial.print(" - ");
    Serial.print(info.type);
    Serial.print(" - ");
    switch (info.type) {
      case NVS_TYPE_U8:
        Serial.print(prefs.getUChar(info.key));
        break;
      case NVS_TYPE_I8:
        Serial.print(prefs.getChar(info.key));
        break;
      case NVS_TYPE_U16:
        Serial.print(prefs.getUShort(info.key));
        break;
      case NVS_TYPE_I16:
        Serial.print(prefs.getShort(info.key));
        break;
      case NVS_TYPE_U32:
        Serial.print(prefs.getUInt(info.key));
        break;
      case NVS_TYPE_I32:
        Serial.print(prefs.getInt(info.key));
        break;
      case NVS_TYPE_U64:
        Serial.print(prefs.getULong64(info.key));
        break;
      case NVS_TYPE_I64:
        Serial.print(prefs.getLong64(info.key));
        break;
      case NVS_TYPE_STR: {
        char strBuffer[256];
        size_t len = prefs.getString(info.key, strBuffer, sizeof(strBuffer));
        if (len > 0) {
          strBuffer[len] = '\0'; // Null-terminate the string
          Serial.print(strBuffer);
        } else {
          Serial.print("(empty)");
        }
        break;
      }
      case NVS_TYPE_BLOB: {
        size_t blobLen = prefs.getBytesLength(info.key);
        if (blobLen > 0) {
          uint8_t *blobBuffer = (uint8_t *)heap_caps_malloc(blobLen, MALLOC_CAP_SPIRAM);
          if (blobBuffer) {
            prefs.getBytes(info.key, blobBuffer, blobLen);
            unsigned char* encodedBlob = (unsigned char*)heap_caps_malloc(blobLen * 2, MALLOC_CAP_SPIRAM);
            encode_base64((const unsigned char*)blobBuffer, blobLen, encodedBlob);
            Serial.print((char*)encodedBlob);
            free(blobBuffer);
            free(encodedBlob);
          } else {
            Serial.print("(blob allocation failed)");
          }
        } else {
          Serial.print("(empty blob)");
        }
        break;
      }
      default:
        Serial.print("(unknown type)");
        break;
    }
    Serial.println();
    prefs.end();
    nvs_entry_next(&it);
  }
  Serial.println("End of prefs dump.");
}

void clearPreferences() {
  nvs_flash_erase();
  nvs_flash_init();
  Serial.println("Preferences cleared.");
}

boolean backupAllPrefs() {
  Serial.println("Backing up prefs.");
  nvs_iterator_t it;
  nvs_entry_find(NVS_DEFAULT_PART_NAME, NULL, NVS_TYPE_ANY, &it);
  if (it == NULL) {
    Serial.println("No entries found in NVS.");
    return false;
  }

  char* writeBuffer = (char*)heap_caps_malloc(PREFS_BUFFER_LENGTH, MALLOC_CAP_SPIRAM);
  if (writeBuffer == nullptr) {
    Serial.println("Could not allocate prefs backup buffer.");
    return false;
  }
  size_t writeLen = 0;
  File file = SD_MMC.open(PREFS_BACKUP_FILE_PATH, FILE_WRITE, true);

  auto appendField = [&](const char* data, size_t len) {
    if (writeLen + len > PREFS_BUFFER_LENGTH) {
      file.write((const uint8_t*)writeBuffer, writeLen);
      writeLen = 0;
    }
    if (len > PREFS_BUFFER_LENGTH) {
      file.write((const uint8_t*)data, len);
      return;
    }
    memcpy(writeBuffer + writeLen, data, len);
    writeLen += len;
  };
  while (it != NULL) {
    nvs_entry_info_t info;
    nvs_entry_info(it, &info);
    if (!strcmp(info.namespace_name, "dhcp_state") ||
        !strcmp(info.namespace_name, "phy") ||
        !strcmp(info.namespace_name, "nvs.net80211") ||
        !(strcmp(info.namespace_name, "system") && strcmp(info.key, "touch"))) {
      nvs_entry_next(&it);
      continue;
    }
    appendField(info.namespace_name, strlen(info.namespace_name));
    prefs.begin(info.namespace_name, true);
    appendField("~", 1);
    appendField(info.key, strlen(info.key));
    appendField("~", 1);
    char typeStr[8];
    int typeLen = snprintf(typeStr, sizeof(typeStr), "%u", (unsigned)info.type);
    appendField(typeStr, typeLen);
    appendField("~", 1);
    String value = "";
    switch (info.type) {
      case NVS_TYPE_U8:
        value = prefs.getUChar(info.key);
        break;
      case NVS_TYPE_I8:
        value = prefs.getChar(info.key);
        break;
      case NVS_TYPE_U16:
        value = prefs.getUShort(info.key);
        break;
      case NVS_TYPE_I16:
        value = prefs.getShort(info.key);
        break;
      case NVS_TYPE_U32:
        value = prefs.getUInt(info.key);
        break;
      case NVS_TYPE_I32:
        value = prefs.getInt(info.key);
        break;
      case NVS_TYPE_U64:
        value = prefs.getULong64(info.key);
        break;
      case NVS_TYPE_I64:
        value = prefs.getLong64(info.key);
        break;
      case NVS_TYPE_STR: {
        char* strBuffer = (char*)heap_caps_malloc(PREFS_BUFFER_LENGTH, MALLOC_CAP_SPIRAM);
        unsigned char* base64Buffer = (unsigned char*)heap_caps_malloc(PREFS_BUFFER_LENGTH * 2, MALLOC_CAP_SPIRAM);
        size_t len = prefs.getString(info.key, strBuffer, PREFS_BUFFER_LENGTH);
        strBuffer[len] = '\0'; // Null-terminate the string
        encode_base64((const unsigned char*)strBuffer, strlen(strBuffer), base64Buffer);
        value = (char*)base64Buffer;
        free(strBuffer);
        free(base64Buffer);
        break;
      }
      case NVS_TYPE_BLOB: {
        size_t blobLen = prefs.getBytesLength(info.key);
        if (blobLen > 0) {
          uint8_t* blobBuffer = (uint8_t*)heap_caps_malloc(blobLen, MALLOC_CAP_SPIRAM);
          if (blobBuffer) {
            prefs.getBytes(info.key, blobBuffer, blobLen);
            unsigned char* base64Buffer = (unsigned char*)heap_caps_malloc(blobLen * 2, MALLOC_CAP_SPIRAM);
            encode_base64((const unsigned char*)blobBuffer, blobLen, base64Buffer);
            value = (char*)base64Buffer;
            free(blobBuffer);
            free(base64Buffer);
          } else {
            Serial.print("(blob allocation failed)");
          }
        } else {
          Serial.print("(empty blob)");
        }
        break;
      }
      default:
        Serial.print("(unknown type)");
        break;
    }
    appendField(value.c_str(), value.length());
    appendField("\n", 1);
    prefs.end();
    nvs_entry_next(&it);
  }
  if (writeLen > 0) {
    file.write((const uint8_t*)writeBuffer, writeLen);
  }
  free(writeBuffer);
  file.close();
  Serial.println("End of prefs dump.");
  return true;
}

bool restorePrefsBackup() {
  Serial.println("Restoring prefs");
  if (!SD_MMC.exists(PREFS_BACKUP_FILE_PATH)) {
    Serial.printf("Error: Could not restore prefs backup: backup file %s not found!\n", PREFS_BACKUP_FILE_PATH);
    return false;
  }
  File file = SD_MMC.open(PREFS_BACKUP_FILE_PATH, FILE_READ);

  ChunkedLineReader reader;
  initChunkedLineReader(&reader, &file);

  char* buffer = (char*)heap_caps_malloc(PREFS_BUFFER_LENGTH, MALLOC_CAP_SPIRAM);
  if (buffer == nullptr) {
    Serial.println("Could not allocate prefs restore buffer.");
    file.close();
    return false;
  }

  while (true) {
    int32_t readBytes = readUntil(&reader, '~', buffer, PREFS_BUFFER_LENGTH-1);
    if (readBytes <= 0) {
      break;
    }
    String prefsNamespace = buffer;
    
    readBytes = readUntil(&reader, '~', buffer, PREFS_BUFFER_LENGTH-1);
    String keyStr = buffer;
    const char* key = keyStr.c_str();
    
    readBytes = readUntil(&reader, '~', buffer, PREFS_BUFFER_LENGTH-1);
    nvs_type_t type = (nvs_type_t)atoi(buffer);
    
    size_t bufferSize = readUntil(&reader, '\n', buffer, PREFS_BUFFER_LENGTH-1);
    
    prefs.begin(prefsNamespace.c_str());
    Serial.print("'");
    Serial.print(prefsNamespace);
    Serial.print("' ~ '");
    Serial.print(key);
    Serial.print("' ~ '");
    switch (type) {
      case NVS_TYPE_U8:
        prefs.putUChar(key, (uint8_t)atoi(buffer));
        Serial.print(prefs.getUChar(key));
        break;
      case NVS_TYPE_I8:
        prefs.putChar(key, (int8_t)atoi(buffer));
        Serial.print(prefs.getChar(key));
        break;
      case NVS_TYPE_U16:
        prefs.putUShort(key, (uint16_t)atoi(buffer));
        Serial.print(prefs.getUShort(key));
        break;
      case NVS_TYPE_I16:
        prefs.putShort(key, (int16_t)atoi(buffer));
        Serial.print(prefs.getShort(key));
        break;
      case NVS_TYPE_U32:
        prefs.putUInt(key, (uint32_t)atoi(buffer));
        Serial.print(prefs.getUInt(key));
        break;
      case NVS_TYPE_I32:
        prefs.putInt(key, atoi(buffer));
        Serial.print(prefs.getInt(key));
        break;
      case NVS_TYPE_U64:
        prefs.putULong64(key, (uint64_t)atol(buffer));
        Serial.print(prefs.getULong(key));
        break;
      case NVS_TYPE_I64:
        prefs.putLong64(key, (int64_t)atol(buffer));
        Serial.print(prefs.getLong(key));
        break;
      case NVS_TYPE_STR: {
        char* strBuffer = (char*)heap_caps_malloc(bufferSize, MALLOC_CAP_SPIRAM);
        if (strBuffer) {
          int32_t strLen = decode_base64((unsigned char*)buffer, (unsigned char*)strBuffer);
          strBuffer[strLen] = 0;
          prefs.putString(key, String(strBuffer));
          free(strBuffer);
          Serial.print(prefs.getString(key));
        } else {
          Serial.print("(string allocation failed)");
        }
        break;
      }
      case NVS_TYPE_BLOB: {
        if (bufferSize > 0) {
          uint8_t* blobBuffer = (uint8_t*)heap_caps_malloc(bufferSize, MALLOC_CAP_SPIRAM);
          if (blobBuffer) {
            int32_t bytesSize = decode_base64((unsigned char*) buffer, (unsigned char*) blobBuffer);
            blobBuffer[bytesSize] = 0;
            prefs.putBytes(key, blobBuffer, bytesSize);
            free(blobBuffer);
          } else {
            Serial.print("(blob allocation failed)");
          }
        } else {
          Serial.print("(empty blob)");
        }
        break;
      }
      default:
        Serial.print("(unknown type)");
        break;
    }
    Serial.println("'");
    prefs.end();
  }
  free(buffer);
  return true;
}
