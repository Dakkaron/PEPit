#ifndef __WIFI_HANDLER_H__
#define __WIFI_HANDLER_H__

#include "Arduino.h"
#include "constants.h"

#define WIFI_CONNECTION_SEARCHING 0
#define WIFI_CONNECTION_NOWIFI 1
#define WIFI_CONNECTION_OK 2

#define WIFI_RETRY_COUNT 10
#define TRAMPOLINE_RETRY_COUNT 3

typedef std::function<void(size_t, size_t)> THandlerFunction_Progress;

bool isNtpTimePossible();
bool isTimeAvailable();
void getFormattedTime(String* ntpDateString, String* ntpTimeString, String* errorMessage);
void setTimeFromString(const char* datetime);
void setTime(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second);

void downloadFile(String url, String filename, String* errorMessage, THandlerFunction_Progress progressCallback);
String downloadFileToString(String url, String* errorMessage);

uint8_t getWifiStatus();
String getWifiIpAddress();

uint8_t startWifi();


#endif /* __WIFI_HANDLER_H__ */