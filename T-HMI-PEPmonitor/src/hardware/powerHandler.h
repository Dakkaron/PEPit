#ifndef __POWER_HANDLER_H__
#define __POWER_HANDLER_H__
#include <Arduino.h>
#include <OneButton.h>
#include "pins.h"

extern OneButton buttonPwr;
extern OneButton buttonUsr;

void initializePowerHandler();
uint32_t readBatteryVoltage();
uint32_t readBatteryVoltageAveraged();
bool isSkipSplashScreen();
void deepSleepReset();
void restoreAfterDeepSleep();
void power_off();
void presentChargingFrame();

#endif /*__POWER_HANDLER_H__*/