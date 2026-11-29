#ifndef __SERIAL_HANDLER_H__
#define __SERIAL_HANDLER_H__

#include <Arduino.h>
#include <SD_MMC.h>
#include <FS.h>
#include <SPI.h>
#include <SD.h>
#include "constants.h"
#include "transport.h"

struct CommandReader {
  char buffer[16];
  uint32_t characterCount = 0;
};

void handleCommands(Transport& transport, CommandReader& commandReader);
void handleSerial();

#endif /* __SERIAL_HANDLER_H__ */
