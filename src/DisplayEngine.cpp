#include "DisplayEngine.h"
#include "Scheduler.h"
#include "UiState.h"
#include "SmartTankState.h"
#include "PumpController.h"
#include <Preferences.h>
#include <Arduino.h>

extern void backlightSet(float brightness);

namespace {
Preferences prefs;
uint16_t timeoutSec=15;
uint8_t dimStep=10;
uint32_t lastActivity=0,lastTickMs=0;
uint8_t currentBrightness=100;
bool dimmed=false,sleepBacklightOff=false;
bool saverActive=false,sleepWindowAwake=false;
bool previouslyAlerted=false;
constexpr uint8_t BRIGHTNESS_FLOOR=40;

// Only the TFT/backlight goes into standby. Wi-Fi, LoRa, scheduled filling,
// pump interlocks and telemetry continue running exactly as before.
void applyBrightness(uint8_t percent) {
  currentBrightness=percent;
  dimmed=percent<100;
  backlightSet(percent/100.0f);
}
void showAwake(uint32_t now) {
  sleepBacklightOff=false;
  saverActive=false;
  sleepWindowAwake=inSleepWindow();
  lastActivity=now;
  applyBrightness(100);
  uiGoRoot();
  lastDisplayUpdate=0; // refresh the regular dashboard immediately
}
}

void displayEngineInit() {
  prefs.begin("display-config",false);
  timeoutSec=prefs.getUShort("tos",15);
  dimStep=prefs.getUChar("dim",10);
  prefs.end();
  if(dimStep<10)dimStep=10;
  if(dimStep>20)dimStep=20;
  if(timeoutSec>600)timeoutSec=600;
  lastActivity=millis();
  lastTickMs=0;
  sleepBacklightOff=false;
  sleepWindowAwake=false;
  saverActive=false;
  applyBrightness(100);
}
void displaySetTimeoutSeconds(uint16_t sec) {
  timeoutSec=sec>600?600:sec;
  prefs.begin("display-config",false);
  prefs.putUShort("tos",timeoutSec);
  prefs.end();
  if(timeoutSec==0&&!inSleepWindow())displayWake();
}
uint16_t displayGetTimeoutSeconds(){return timeoutSec;}
void displaySetDimStep(uint8_t percent){
  if(percent<10)percent=10;
  if(percent>20)percent=20;
  dimStep=percent;
  prefs.begin("display-config",false);
  prefs.putUChar("dim",percent);
  prefs.end();
}
uint8_t displayGetDimStep(){return dimStep;}
bool displayIsDimmed(){return dimmed;}
uint8_t displayBrightnessPercent(){return currentBrightness;}
bool displayScreensaverActive(){return saverActive;}
void displayAdjustBrightness(int8_t direction){
  if(saverActive||sleepBacklightOff)return;
  int next=currentBrightness+direction*10;
  if(next<BRIGHTNESS_FLOOR)next=BRIGHTNESS_FLOOR;
  if(next>100)next=100;
  saverActive=false;
  lastActivity=millis();
  applyBrightness((uint8_t)next);
}
void displayWake(){
  showAwake(millis());
}
void displayMarkActivity(){
  lastActivity=millis();
}
// Return true if input was used ONLY to wake the display.
// Important: first rotation must not simultaneously adjust brightness or menu.
bool displayHandleWakeInput(){
  if(!sleepBacklightOff&&!saverActive)return false;
  showAwake(millis());
  return true;
}

void displayEngineTick(){
  const uint32_t now=millis();
  const bool alarm=pumpRetryWarningActive();
  if (alarm && !previouslyAlerted) {
    // An actual dry-run stop is an important event. Show the full TFT
    // dashboard immediately, without waiting for a rotary action.
    showAwake(now);
  }
  previouslyAlerted=alarm;
  if (alarm && inSleepWindow()) {
    // Keep the shortage warning and tank visible at a conservative 40%
    // backlight during scheduled sleep; never turn the warning screen black.
    if (sleepBacklightOff) showAwake(now);
    if (currentBrightness != BRIGHTNESS_FLOOR)
      applyBrightness(BRIGHTNESS_FLOOR);
    return;
  }
  if((uint32_t)(now-lastTickMs)<250)return;
  lastTickMs=now;

  if(inSleepWindow()){
    // Enter the configured sleep window once, then stay dark until an input.
    // After rotary/button wake, use the ordinary idle timeout to sleep again.
    const uint32_t awakeMs=(timeoutSec?timeoutSec:15)*1000UL;
    if(!sleepWindowAwake ||
       (uint32_t)(now-lastActivity)>=awakeMs){
      if(!sleepBacklightOff){
        saverActive=false;
        sleepBacklightOff=true;
        sleepWindowAwake=false;
        applyBrightness(0);
      }
    }
    return;
  }
  // Sleep window ended: restore full brightness and dashboard.
  if(sleepBacklightOff||sleepWindowAwake){
    showAwake(now);
    sleepWindowAwake=false;
    return;
  }
  if(timeoutSec==0)return;
  if((uint32_t)(now-lastActivity)<(uint32_t)timeoutSec*1000UL)return;
  if(saverActive)return;

  // Go to the dashboard before automatic dimming, not during sleep.
  if(uiPage()!=Page::Dashboard)uiGoRoot();
  if(currentBrightness>BRIGHTNESS_FLOOR){
    const uint8_t next=currentBrightness>dimStep?
      (uint8_t)(currentBrightness-dimStep):BRIGHTNESS_FLOOR;
    applyBrightness(next<BRIGHTNESS_FLOOR?BRIGHTNESS_FLOOR:next);
  }else {
    // Never lower the backlight beneath 40% in ordinary inactivity mode:
    // switch to an informative live clock + tank screensaver instead.
    saverActive=true;
    lastDisplayUpdate=0; // show the clock as soon as we reach idle 40%
  }
  lastActivity=now;
}
