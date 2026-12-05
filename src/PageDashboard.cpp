#include "SmartTankState.h"
#include "Theme.h"
#include "PumpController.h"
#include "Management.h"
#include "TimeService.h"
#include "WeatherService.h"
#include <math.h>

// Fixed TFT-safe regions:
//   portrait  240x320: status 0..40, time/weather 45..88,
//                      tank 94..237, pump 244..298, footer 300..319
//   landscape 320x240: status 0..40, hero 45..181,
//                      pump 187..219, footer 220..239
namespace {
void text(int x, int y, const String& str, int size, uint16_t fg, uint16_t bg) {
  canvas.setTextSize(size);
  canvas.setTextColor(fg, bg);
  canvas.setCursor(x, y);
  canvas.print(str);
}
void card(int x, int y, int w, int h, const Theme& t) {
  canvas.fillRoundRect(x, y, w, h, 10, t.panel);
  canvas.drawRoundRect(x, y, w, h, 10, t.selBg);
}
String shorten(const String& str, unsigned max) {
  if (str.length() <= max) return str;
  return str.substring(0, max - 2) + "..";
}
bool sensorOnline() {
  return remoteConnected && sensorReadingValid && waterLevelValid;
}
bool fillingNow() {
  return manualPumpState || manualOverrideActive || autoPumpState == AUTO_FILLING;
}
void drawWaterTank(int x, int y, int w, int h, const Theme& t) {
  const int top = y + 7;
  const int bottom = y + h - 5;
  const int innerX = x + 5, innerW = w - 10;
  const int innerTop = top + 5, innerBottom = bottom - 5;
  const int innerH = innerBottom - innerTop;

  // Raised lid, smooth casing and glassy interior.
  canvas.fillRoundRect(x + 9, y + 1, w - 18, 8, 3, t.accent);
  canvas.fillRoundRect(x, top, w, bottom - top + 1, 12, t.muted);
  canvas.fillRoundRect(x + 3, top + 3, w - 6, bottom - top - 5, 9, t.tankEmpty);
  canvas.drawRoundRect(x, top, w, bottom - top + 1, 12, t.selBg);

  if (sensorOnline() || loraLastValidPacketNumber > 0) {
    const float pct = constrain(waterLevelPercent, 0.0f, 100.0f);
    const int fill = (int)(innerH * pct / 100.0f);
    if (fill > 0) {
      // A moving 2px water surface gives continuous visual feedback without
      // modifying the actual measured level or causing fictitious sensor rise.
      const float phase = (float)(millis() % 10000UL) * 0.0065f;
      const int baseY = innerBottom - fill;
      for (int px = innerX; px < innerX + innerW; ++px) {
        const int wave = fill > 3 ?
          (int)roundf(1.6f * sinf(phase + (px - innerX) * 0.17f)) : 0;
        int surface = baseY + wave;
        if (surface < innerTop) surface = innerTop;
        if (surface > innerBottom) surface = innerBottom;
        canvas.drawFastVLine(px, surface, innerBottom - surface + 1, t.tankWater);
        if (fill > 3 && ((px - innerX) & 3) == 0)
          canvas.drawPixel(px, surface, t.accent);
      }
      // Glass reflection, kept within liquid bounds.
      if (fill > 10)
        canvas.drawFastVLine(innerX + 5, baseY + 5, fill - 9, t.accent);
    }
  }

  // Tick marks in the frame, independent of the actual water level.
  for (int mark = 1; mark <= 3; ++mark) {
    int yy = innerTop + (innerH * mark) / 4;
    canvas.drawFastHLine(x + w - 12, yy, 6, t.fg);
  }
  canvas.fillRoundRect(x + w / 2 - 12, bottom, 24, 5, 2, t.accent);
}
// Lightweight condition pictograms drawn directly on TFT; no fonts/assets.
void drawWeatherIcon(int x,int y,int code,const Theme& t) {
  const uint16_t sun=t.warn, cloud=t.fg, rain=t.accent;
  const bool clear=code==0;
  const bool partial=code==1||code==2;
  const bool cloudy=code==3 || code==45 || code==48;
  const bool wet=(code>=51&&code<=67)||(code>=80&&code<=82);
  const bool snowy=(code>=71&&code<=77)||(code>=85&&code<=86);
  const bool storm=code>=95;
  if(clear||partial) {
    const int sx=partial?x-5:x,sy=partial?y-4:y;
    canvas.fillCircle(sx,sy,4,sun);
    for(int i=0;i<8;i++){
      const float a=i*PI/4;
      canvas.drawLine(sx+(int)(6*cosf(a)),sy+(int)(6*sinf(a)),
                      sx+(int)(9*cosf(a)),sy+(int)(9*sinf(a)),sun);
    }
  }
  if(!clear) {
    // Two rounded lobes and a base form a compact cloud silhouette.
    canvas.fillCircle(x-4,y,5,cloud);
    canvas.fillCircle(x+3,y-3,6,cloud);
    canvas.fillRoundRect(x-9,y,21,7,3,cloud);
  }
  if(wet||storm){
    for(int i=0;i<3;i++) canvas.drawLine(x-6+i*6,y+9,x-8+i*6,y+13,rain);
  }else if(snowy){
    for(int i=0;i<3;i++) canvas.fillCircle(x-6+i*6,y+11,1,rain);
  }
  if(storm){
    canvas.drawLine(x+2,y+7,x-1,y+12,sun);
    canvas.drawLine(x-1,y+12,x+4,y+12,sun);
    canvas.drawLine(x+4,y+12,x,y+17,sun);
  }
  if(cloudy && (code==45||code==48))
    canvas.drawFastHLine(x-8,y+11,17,t.muted);
}
// Draw a warning triangle in the same TFT sprite as the dashboard.
void warningTriangle(int cx, int cy, int radius, uint16_t color) {
  for (int offset=-1; offset<=1; ++offset) {
    canvas.drawLine(cx+offset, cy-radius, cx-radius+offset, cy+radius, color);
    canvas.drawLine(cx+offset, cy-radius, cx+radius+offset, cy+radius, color);
    canvas.drawFastHLine(cx-radius, cy+radius+offset, radius*2+1, color);
  }
  canvas.fillRoundRect(cx-1, cy-radius/4, 3, radius/2+2, 1, color);
  canvas.fillCircle(cx, cy+radius/2+1, 2, color);
}
String warningClock() {
  if (pumpManualRetryTrialActive()) return "CHECKING FLOW";
  if (autoPumpState == AUTO_FILLING) return "RETRY RUNNING";
  if (autoPumpState != AUTO_RETRY_WAIT) return "CHECK SUPPLY";
  const uint32_t sec=pumpRetryRemainingSeconds();
  char buf[24];
  snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu",
           (unsigned long)(sec/3600UL),
           (unsigned long)((sec/60UL)%60UL),
           (unsigned long)(sec%60UL));
  return String(buf);
}
const char* pumpLabel() {
  if (pumpManualRetryPending()) return pumpManualRetryTrialActive() ? "MANUAL TEST" : "MANUAL RETRY";
  if (manualOverrideActive) return "MANUAL RUN";
  if (autoPumpState == AUTO_FILLING)
    return alarmFillSessionActive() ? "SCHEDULE FILL" : "AUTO FILL";
  if (autoPumpState == AUTO_RETRY_WAIT) return "RETRY WAIT";
  if (autoPumpState == AUTO_WAIT_SENSOR) return "WAIT SENSOR";
  if (manualPumpState) return "PUMP ON";
  return managementAllowsAuto() ? "AUTO READY" : "PUMP OFF";
}
uint16_t pumpTint(const Theme& t) {
  if (pumpRetryWarningActive()) return t.err;
  if (autoPumpState == AUTO_RETRY_WAIT || manualOverrideActive) return t.warn;
  if (fillingNow()) return t.ok;
  return t.accent;
}
String manualCountdown() {
  const uint32_t seconds = manualOverrideRemainingSeconds();
  char value[22];
  snprintf(value, sizeof(value), "OFF IN %02lu:%02lu",
      (unsigned long)(seconds / 60), (unsigned long)(seconds % 60));
  return String(value);
}
String retryLabel(bool compact) {
  if (pumpManualRetryTrialActive()) return "CHECKING WATER";
  if (autoPumpState == AUTO_FILLING) return "RETRY RUNNING";
  if (autoPumpState != AUTO_RETRY_WAIT) return "CHECK WATER SUPPLY";
  const uint32_t seconds = pumpRetryRemainingSeconds();
  char buf[48];
  if (pumpRetryAwaitingUserTime()) return "SET RETRY TIME";
  if (pumpRetryManualTimeEnabled() && pumpFailedAttemptCount() >= 4) {
    if (compact)
      snprintf(buf, sizeof(buf), "NEXT %02u:%02u %02lu:%02lu",
          pumpRetryManualHour(), pumpRetryManualMinute(),
          (unsigned long)(seconds / 60), (unsigned long)(seconds % 60));
    else
      snprintf(buf, sizeof(buf), "NEXT RETRY %02u:%02u IN %02lu:%02lu",
          pumpRetryManualHour(), pumpRetryManualMinute(),
          (unsigned long)(seconds / 60), (unsigned long)(seconds % 60));
  } else
    snprintf(buf, sizeof(buf), compact ? "NEXT %02lu:%02lu" : "NEXT RETRY IN %02lu:%02lu",
        (unsigned long)(seconds / 60), (unsigned long)(seconds % 60));
  return String(buf);
}
String noRiseCountdown() {
  const uint32_t sec = pumpNoRiseRemainingSeconds();
  if (!sec) return "PUMP ACTIVE";
  char buf[28];
  snprintf(buf, sizeof(buf), "RISE CHECK %02lu:%02lu",
           (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(buf);
}
void footer(const Theme& t) {
  canvas.fillRect(0, H - 20, W, 20, t.footerBg);
  canvas.drawFastHLine(0, H - 20, W, t.selBg);
  text(8, H - 13, "PRESS MENU   TURN BRIGHTNESS", 1, t.fg, t.footerBg);
}
void drawPortrait(const Theme& t, const WeatherSnapshot& weather) {
  card(8, 46, 224, 42, t);
  text(17, 53, "LOCAL TIME", 1, t.muted, t.panel);
  text(16, 65, timeFormatHHMM(), 2, t.accent, t.panel);
  canvas.drawFastVLine(109, 53, 28, t.selBg);
  if (pumpRetryWarningActive()) {
    warningTriangle(130, 66, 11, t.err);
    text(147, 51, "NO WATER RISE", 1, t.err, t.panel);
    text(147, 69, warningClock(), 1, t.fg, t.panel);
  } else {
    text(121, 52, shorten(String(weather.city[0] ? weather.city : "SET CITY"), 15),
        1, t.muted, t.panel);
    if (weather.valid) {
      char temp[20]; snprintf(temp, sizeof(temp), "%.0f C", weather.temperatureC);
      text(121, 66, temp, 2, t.fg, t.panel);
      drawWeatherIcon(215, 64, weather.weatherCode, t);
    } else text(121, 68, "WEATHER --", 1, t.warn, t.panel);
  }

  card(8, 95, 224, 142, t);
  text(18, 104, "LIVE WATER LEVEL", 1, t.muted, t.panel);
  drawWaterTank(23, 120, 75, 103, t);
  text(111, 128, "WATER LEVEL", 1, t.muted, t.panel);
  if (sensorOnline() || loraLastValidPacketNumber > 0) {
    char percent[16]; snprintf(percent, sizeof(percent), "%.0f%%", waterLevelPercent);
    text(108, 147, percent, 3, t.fg, t.panel);
    char litres[30];
    snprintf(litres, sizeof(litres), "%.0f/%.0f L",
        waterVolumeLitres, tankCapacityLitres);
    text(111, 185, litres, 1, t.muted, t.panel);
  } else {
    text(108, 148, "--%", 3, t.warn, t.panel);
    text(111, 186, "SENSOR WAIT", 1, t.warn, t.panel);
  }
  text(111, 207, remoteConnected ? "LoRa CONNECTED" :
       (loraLastValidPacketNumber ? "LAST KNOWN LEVEL" : "LoRa DISCONNECTED"),
      1, remoteConnected ? t.ok : t.err, t.panel);

  const bool warn = pumpRetryWarningActive();
  const uint16_t bg = warn ? t.err : t.panel;
  canvas.fillRoundRect(8, 244, 224, 55, 9, bg);
  text(17, 250, warn ? "WATER SUPPLY ALERT" : "PUMP STATUS",
      1, warn ? TFT_WHITE : t.muted, bg);
  text(17, 266, warn ? "NO WATER COMING" : pumpLabel(), 2,
      warn ? TFT_WHITE : pumpTint(t), bg);
  text(17, 287, warn ? shorten(retryLabel(false), 33) :
      (manualOverrideActive ? manualCountdown() :
       (fillingNow() ? noRiseCountdown() : String("PUMP STANDBY"))), 1,
      warn ? TFT_WHITE : t.muted, bg);
}
void drawLandscape(const Theme& t, const WeatherSnapshot& weather) {
  card(8, 46, 154, 134, t);
  text(18, 55, "LIVE WATER LEVEL", 1, t.muted, t.panel);
  drawWaterTank(20, 68, 66, 101, t);
  if (sensorOnline() || loraLastValidPacketNumber > 0) {
    char pct[16]; snprintf(pct, sizeof(pct), "%.0f%%", waterLevelPercent);
    text(94, 85, pct, 2, t.fg, t.panel);
    char litres[20]; snprintf(litres, sizeof(litres), "%.0f L", waterVolumeLitres);
    text(94, 112, litres, 1, t.muted, t.panel);
  } else text(94, 86, "--%", 2, t.warn, t.panel);
  text(94, 145, remoteConnected ? "LoRa OK" :
       (loraLastValidPacketNumber ? "STALE" : "LoRa X"), 1,
      remoteConnected ? t.ok : t.err, t.panel);

  card(170, 46, 142, 61, t);
  text(181, 54, "LOCAL TIME", 1, t.muted, t.panel);
  text(180, 70, timeFormatHHMM(), 2, t.accent, t.panel);
  text(263, 81, timeNtpSynced() ? "NTP" : "WAIT", 1, t.muted, t.panel);

  card(170, 114, 142, 66, t);
  if (pumpRetryWarningActive()) {
    warningTriangle(197, 146, 18, t.err);
    text(224, 125, "NO WATER", 1, t.err, t.panel);
    text(224, 139, "RISE!", 1, t.err, t.panel);
    text(224, 156, warningClock(), 1, t.fg, t.panel);
  } else {
    text(181, 123, shorten(String(weather.city[0] ? weather.city : "SET CITY"), 17),
        1, t.muted, t.panel);
    if (weather.valid) {
      char temperature[20];
      snprintf(temperature, sizeof(temperature), "%.0f C", weather.temperatureC);
      text(181, 139, temperature, 2, t.fg, t.panel);
      drawWeatherIcon(287, 142, weather.weatherCode, t);
      text(181, 163, shorten(String(weatherConditionLabel(weather.weatherCode)), 13), 1, t.accent, t.panel);
    } else text(181, 144, "WEATHER OFFLINE", 1, t.warn, t.panel);
  }

  const bool warn = pumpRetryWarningActive();
  const uint16_t bg = warn ? t.err : t.panel;
  canvas.fillRoundRect(8, 188, 304, 30, 8, bg);
  text(17, 196, warn ? "NO WATER RISE" : pumpLabel(), 1,
      warn ? TFT_WHITE : pumpTint(t), bg);
  text(155, 196, warn ? retryLabel(true) :
      (manualOverrideActive ? manualCountdown() :
       (fillingNow() ? "PUMP ACTIVE" : "PUMP STANDBY")), 1,
      warn ? TFT_WHITE : t.muted, bg);
}
} // namespace

void drawDashboard() {
  if (!displayReady || W <= 0 || H <= 0) return;
  const Theme& t = themeGet();
  const WeatherSnapshot weather = weatherServiceSnapshot();
  canvas.fillSprite(t.bg);
  drawHeader();
  if (W > H) drawLandscape(t, weather);
  else drawPortrait(t, weather);
  footer(t);
  canvas.pushSprite(0, 0);
}
