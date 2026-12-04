#include "PageScreensaver.h"
#include "SmartTankState.h"
#include "Theme.h"
#include "TimeService.h"
#include "TankSettings.h"
#include "DisplayEngine.h"
#include "UiTypography.h"
#include "PumpController.h"
#include <time.h>
#include <math.h>

// Drawn into the existing full-screen sprite. No extra frame buffer,
// filesystem font, or network operation is required.
namespace {
void printAt(int x,int y,const String& value,uint16_t color,uint16_t bg){
  canvas.setTextColor(color,bg);
  canvas.setCursor(x,y);
  canvas.print(value);
}
void drawMiniTank(int x,int y,int w,int h,const Theme& t){
  canvas.fillRoundRect(x,y,w,h,12,t.muted);
  canvas.fillRoundRect(x+3,y+3,w-6,h-6,10,t.tankEmpty);
  const bool valid=remoteConnected&&sensorReadingValid&&waterLevelValid
    &&isfinite(waterLevelPercent);
  if(valid){
    const int inset=7;
    const int ih=h-2*inset;
    const int pct=constrain((int)roundf(waterLevelPercent),0,100);
    const int waterH=ih*pct/100;
    if(waterH>0){
      canvas.fillRect(x+inset,y+inset+ih-waterH,w-2*inset,waterH,t.tankWater);
      canvas.drawFastHLine(x+inset,y+inset+ih-waterH,w-2*inset,t.accent);
    }
  }
  canvas.drawRoundRect(x,y,w,h,12,t.accent);
  canvas.fillRoundRect(x+w/2-16,y-4,32,6,3,t.accent);
}
}

void drawClockTankScreensaver(){
  const Theme& t=themeGet();
  const bool wide=W>H;
  canvas.fillSprite(t.bg);
  const int margin=wide?14:12;

  // Top status. The clock time and temperature style borrow the user's
  // seven-segment TFT clock reference without importing its GPIO code.
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  printAt(margin,8,uiFitFontText(tankDisplayName(),W/2-margin-6),t.muted,t.bg);
  time_t raw=time(nullptr);
  struct tm local={};
  if(timeIsValid())localtime_r(&raw,&local);
  char date[32]="CLOCK SYNC WAIT";
  if(timeIsValid())strftime(date,sizeof(date),"%a %d %b", &local);
  const String dateText=uiFitFontText(String(date),W/2-margin-6);
  const int dateWidth=canvas.textWidth(dateText);
  printAt(W-margin-dateWidth,8,dateText,t.fg,t.bg);

  const String clock=timeFormatHHMM();
  canvas.setFont(&fonts::Font7);
  canvas.setTextSize(1);
  if(canvas.textWidth(clock)>W-16)canvas.setFont(&fonts::Font4);
  const int clockWidth=canvas.textWidth(clock);
  const int clockX=(W-clockWidth)/2;
  const int clockY=wide?33:46;
  printAt(clockX<2?2:clockX,clockY,clock,timeIsValid()?t.fg:t.warn,t.bg);
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);

  // Seconds progress line (animated in software, independent of sensor).
  const int progressY=wide?102:122;
  canvas.fillRoundRect(margin,progressY,W-2*margin,3,1,t.selBg);
  if(timeIsValid()){
    const int seconds=local.tm_sec;
    canvas.fillRoundRect(margin,progressY,
      (W-2*margin)*(seconds+1)/60,3,1,t.accent);
  }

  const int panelY=wide?116:140;
  const int panelH=wide?105:156;
  canvas.fillRoundRect(margin,panelY,W-2*margin,panelH,10,t.panel);
  canvas.drawRoundRect(margin,panelY,W-2*margin,panelH,10,t.selBg);

  const int tankW=wide?61:87;
  const int tankX=margin+12;
  const int tankY=panelY+15;
  drawMiniTank(tankX,tankY,tankW,panelH-28,t);

  const int infoX=tankX+tankW+12;
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  printAt(infoX,panelY+13,"LIVE TANK",t.muted,t.panel);
  const bool valid=remoteConnected&&sensorReadingValid&&waterLevelValid
     &&isfinite(waterLevelPercent);
  char level[16];
  if(valid)snprintf(level,sizeof(level),"%.0f%%",waterLevelPercent);
  else snprintf(level,sizeof(level),"--%%");
  canvas.setFont(&fonts::Font4);
  canvas.setTextSize(1);
  printAt(infoX,panelY+(wide?32:42),level,valid?t.fg:t.warn,t.panel);
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  char litres[40];
  if(valid)snprintf(litres,sizeof(litres),"%.0f / %.0f L",waterVolumeLitres,tankCapacityLitres);
  else snprintf(litres,sizeof(litres),"LoRa: awaiting data");
  printAt(infoX,panelY+(wide?73:91),uiFitFontText(String(litres),W-infoX-margin-8),valid?t.muted:t.warn,t.panel);
  const char* pump=manualPumpState?"PUMP ON":autoPumpState==AUTO_RETRY_WAIT
    ?"RETRY WAIT":"PUMP OFF";
  printAt(infoX,panelY+(wide?88:117),pump,manualPumpState?t.ok:t.muted,t.panel);

  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  const char* hint="TURN KNOB TO WAKE";
  const int hintWidth=canvas.textWidth(hint);
  printAt((W-hintWidth)/2,H-18,hint,t.accent,t.bg);
  canvas.pushSprite(0,0);
}

void drawDisplayWakeIndicator(){
  if(!displayWakeNoticeActive()||!displayReady)return;
  const Theme& t=themeGet();
  const int w=W>H?181:174;
  const int x=(W-w)/2;
  const int y=H-45;
  canvas.fillRoundRect(x,y,w,25,8,t.ok);
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  const char* msg="DISPLAY AWAKE";
  canvas.setTextColor(t.accentText,t.ok);
  canvas.setCursor(x+(w-canvas.textWidth(msg))/2,y+5);
  canvas.print(msg);
  canvas.pushSprite(0,0);
}
