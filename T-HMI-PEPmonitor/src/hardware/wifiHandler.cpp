#include "wifiHandler.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include "sdHandler.h"
#include "esp32-hal.h"
#include "hardware/prefsHandler.h"

static uint8_t wifiStatus = WIFI_CONNECTION_SEARCHING;
static bool timeSetManually = false;

uint8_t getWifiStatus() {
  return wifiStatus;
}

String getWifiIpAddress() {
#ifdef PEPIT_COMPAT
  return "";
#else
  if (wifiStatus != WIFI_CONNECTION_OK) {
    return "";
  }
  IPAddress ip = WiFi.localIP();
  String result;
  for (uint8_t i=0;i<4;i++) {
    if (i>0) {
      result += ".";
    }
    result += String(ip[i]);
  }
  return result;
#endif
}

uint8_t startWifi() {
  String ssid = "";
  String password = "";
  if (wifiStatus == WIFI_CONNECTION_OK) {
    return wifiStatus;
  }
  int32_t networksFound = WiFi.scanNetworks();
  for (int32_t wifiNumber=0; wifiNumber<MAX_WIFI_NETWORKS; wifiNumber++) {
    Serial.println("Starting WIFI");
    WiFi.mode(WIFI_STA);
    switch (wifiNumber) {
      case 0:
        ssid = systemConfig.wifiSsid;
        password = systemConfig.wifiPassword;
        break;
      case 1:
        ssid = systemConfig.wifiSsid2;
        password = systemConfig.wifiPassword2;
        break;
      case 2:
        ssid = systemConfig.wifiSsid3;
        password = systemConfig.wifiPassword3;
        break;
    }
    Serial.print(wifiNumber+1);
    Serial.print("/");
    Serial.println(MAX_WIFI_NETWORKS);
    Serial.println(ssid);
    Serial.println(password);
    bool wifiFound = false;
    for (int32_t i=0;i<networksFound;i++) {
      if (WiFi.SSID(i) == ssid) {
        wifiFound = true;
        break;
      }
    }
    if (!wifiFound) {
      Serial.println("Wifi not found");
      wifiStatus = WIFI_CONNECTION_NOWIFI;
      continue;
    }
    WiFi.begin(ssid, password);
    Serial.print("Connecting to WIFI");
    for (uint8_t i=0;i<WIFI_RETRY_COUNT;i++) {
      if (WiFi.status() != WL_CONNECTED) {
        Serial.print('.');
        delay(1000);
      } else {
        wifiStatus = WIFI_CONNECTION_OK;
        Serial.println("done");
        return wifiStatus;
      }
    }
    Serial.println("Failed to connect to WIFI "+ssid);
  }
  Serial.println("ENDING WIFI CONNECT");
  return wifiStatus;
}

static String leftPad(String s, uint16_t len, String c) {
  uint32_t charsToAdd = len-s.length();
  for (uint32_t i=0; i<charsToAdd; i++) {
    s = c + s;
  }
  return s;
}

bool isNtpTimePossible() {
  return !(systemConfig.wifiSsid.isEmpty() && systemConfig.wifiSsid2.isEmpty() && systemConfig.wifiSsid3.isEmpty());
}

bool isTimeAvailable() {
  struct tm timeinfo;
  return getLocalTime(&timeinfo, 0);
}

void getFormattedTime(String* ntpDateString, String* ntpTimeString, String* errorMessage) {
  static int32_t lastWifiStatus = -1;
  static bool getLocalTimeFailedBefore = false;
  static String lastSavedDatetimeString = "";
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 0)) {
    Serial.println("Failed to obtain time.");
    getLocalTimeFailedBefore = true;
    lastWifiStatus = wifiStatus;
    errorMessage->concat("Konnte Zeit nicht abrufen.\n");
    errorMessage->concat("Wahrscheinlich WLAN-Verbindungsproblem.\n");
    *ntpDateString = "N/A";
    *ntpTimeString = "N/A";
    return;
  }
  *ntpDateString = String(timeinfo.tm_year+1900) + "-" + leftPad(String(timeinfo.tm_mon+1), 2, "0") + "-" + leftPad(String(timeinfo.tm_mday), 2, "0");
  *ntpTimeString = leftPad(String(timeinfo.tm_hour), 2, "0") + ":" + leftPad(String(timeinfo.tm_min), 2, "0");

  String dateTimeString = *ntpDateString + " " +  *ntpTimeString + ":00";
  if (dateTimeString != lastSavedDatetimeString) {
    Serial.print("Saving date time string ");
    Serial.println(dateTimeString);
    prefs.end();
    prefs.begin("system");
    prefs.putBytes("lastDateTime", (const uint8_t*)dateTimeString.c_str(), 20);
    prefs.end();
    applyGamePrefsNamespace();
    lastSavedDatetimeString = dateTimeString;
  }
}

void setTimeFromString(const char* datetime) {
  struct tm tm = {};

  sscanf(datetime,
         "%d-%d-%d %d:%d:%d",
         &tm.tm_year,
         &tm.tm_mon,
         &tm.tm_mday,
         &tm.tm_hour,
         &tm.tm_min,
         &tm.tm_sec);

  tm.tm_year -= 1900;
  tm.tm_mon  -= 1;

  time_t t = mktime(&tm);

  struct timeval now = {
      .tv_sec = t,
      .tv_usec = 0
  };

  settimeofday(&now, nullptr);
  timeSetManually = true;
}

void setTime(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second) {
  struct tm tm = {};
  tm.tm_year = year-1900;
  tm.tm_mon = month-1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = second;

  time_t t = mktime(&tm);

  struct timeval now = {
      .tv_sec = t,
      .tv_usec = 0
  };

  settimeofday(&now, nullptr);
  timeSetManually = true;
}

void downloadFile(String url, String filename, String* errorMessage, THandlerFunction_Progress progressCallback) {
  // Get file stream from internet
  uint32_t connectionStatus = startWifi();
  if (connectionStatus == WIFI_CONNECTION_NOWIFI) {
    errorMessage->concat("Failed to download file from ");
    errorMessage->concat(url);
    errorMessage->concat(" because of missing WIFI connection");
    return;
  }

  HTTPClient httpClient;
  httpClient.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  Serial.println("downloadFile("+url+", "+filename+")");
  httpClient.begin(url);
  int httpCode = httpClient.GET();
  if (httpCode != 200) {
    errorMessage->concat("HTTP error: "+String(httpCode));
    return;
  }
  WiFiClient* stream = httpClient.getStreamPtr();

  // Download data and write into SD card
  size_t downloadedDataSize = 0;
  const size_t FILE_SIZE = httpClient.getSize();
  uint8_t* fileBuffer = (uint8_t*)heap_caps_malloc(FILE_DOWNLOAD_CHUNK_SIZE+1, MALLOC_CAP_SPIRAM);
  File file = SD_MMC.open(filename, FILE_WRITE, true);
  // File writes go through a stdio buffer whose size FatFS reports as its block size
  // (CONFIG_FATFS_VFS_FSTAT_BLKSIZE = 0 -> newlib BLKSIZ = 128 B). Left at the default every
  // 10 KB chunk here hits the card as ~80 128-byte window writes; 4 KB makes the card see the
  // chunks as they were built.
  file.setBufferSize(4096);
  Serial.println("Starting download");
  while (downloadedDataSize < FILE_SIZE) {
    size_t availableDataSize = stream->available();
    if (availableDataSize > 0) {
      uint32_t bytesToRead = _min(availableDataSize, FILE_DOWNLOAD_CHUNK_SIZE);
      Serial.println("Reading "+String(bytesToRead)+" bytes");
      stream->readBytes(fileBuffer, bytesToRead);
      file.write(fileBuffer, bytesToRead);
      downloadedDataSize += bytesToRead;
      Serial.println(String(downloadedDataSize)+" / "+String(FILE_SIZE));
      if (progressCallback) {
        progressCallback(downloadedDataSize, FILE_SIZE);
      }
    }
  }
  Serial.println("Downloaded file");
  free(fileBuffer);
}

String downloadFileToString(String url, String* errorMessage) {
  uint32_t connectionStatus = startWifi();
  if (connectionStatus == WIFI_CONNECTION_NOWIFI) {
    errorMessage->concat("Failed to start downloadFileToString from ");
    errorMessage->concat(url);
    errorMessage->concat(" because of missing WIFI connection");
    return "";
  }

  // Get file stream from internet
  HTTPClient httpClient;
  Serial.println("downloadFileToString()");
  httpClient.begin(url);
  int httpCode = httpClient.GET();
  if (httpCode != 200) {
    errorMessage->concat("HTTP error: "+String(httpCode));
    return "";
  }
  WiFiClient* stream = httpClient.getStreamPtr();

  // Download data and write into SD card
  size_t downloadedDataSize = 0;
  const size_t FILE_SIZE = httpClient.getSize();
  uint8_t* fileBuffer = (uint8_t*)heap_caps_malloc(FILE_DOWNLOAD_TO_STRING_MAX_SIZE+1, MALLOC_CAP_SPIRAM);
  String output = "";
  Serial.println("Starting download to string");
  while (downloadedDataSize < _min(FILE_SIZE, FILE_DOWNLOAD_TO_STRING_MAX_SIZE)) {
    size_t availableDataSize = stream->available();
    if (availableDataSize > 0) {
      uint32_t bytesToRead = _min(availableDataSize, FILE_DOWNLOAD_TO_STRING_MAX_SIZE);
      bytesToRead = _min(bytesToRead, FILE_DOWNLOAD_TO_STRING_MAX_SIZE-downloadedDataSize);
      Serial.println("Reading "+String(bytesToRead)+" bytes");
      stream->readBytes(fileBuffer, bytesToRead);
      fileBuffer[bytesToRead] = 0;
      output.concat((char*)fileBuffer);
      downloadedDataSize += bytesToRead;
      Serial.println(String(downloadedDataSize)+" / "+String(FILE_SIZE));
    }
  }
  Serial.println("Downloaded file to string");
  free(fileBuffer);
  return output;
}
