#include "PageScreensaver.h"
#include "SmartTankState.h"
#include "Theme.h"
#include "TimeService.h"
#include "TankSettings.h"
#include "DisplayEngine.h"
#include "UiTypography.h"
#include "PumpController.h"
#include "WeatherService.h"
#include "WiFiManager.h"
#include <time.h>
#include <math.h>

// Clock-first information screensaver. Uses the existing TFT sprite and
// the asynchronous, cached weather snapshot; no HTTP requests in draw().
namespace {
void label(int x, int y, const String& s, uint16_t fg, uint16_t bg) {
  canvas.setTextColor(fg, bg);
  canvas.setCursor(x, y);
  canvas.print(s);
}
void fitted(int x, int y, String s, int width, uint16_t fg, uint16_t bg) {
  label(x, y, uiFitFontText(s, width), fg, bg);
}
bool tankValid() {
  return remoteConnected && sensorReadingValid && waterLevelValid &&
         isfinite(waterLevelPercent);
}
bool pumpRunning() {
  return manualPumpState || manualOverrideActive || autoPumpState == AUTO_FILLING;
}
void weatherSymbol(int x, int y, int code, uint16_t ink, uint16_t accent) {
  const bool clear = code == 0;
  const bool partial = code == 1 || code == 2;
  const bool wet = (code >= 51 && code <= 67) ||
                   (code >= 80 && code <= 82) || code >= 95;
  const bool snow = (code >= 71 && code <= 77) ||
                    (code >= 85 && code <= 86);
  if (clear || partial) {
    int sx = partial ? x - 5 : x;
    int sy = partial ? y - 4 : y;
    canvas.fillCircle(sx, sy, 7, accent);
    for (int a = 0; a < 8; ++a) {
      const float rad = (PI * a) / 4.0f;
      canvas.drawLine(sx + (int)(9 * cosf(rad)), sy + (int)(9 * sinf(rad)),
                      sx + (int)(13 * cosf(rad)), sy + (int)(13 * sinf(rad)), accent);
    }
  }
  if (!clear) {
    canvas.fillCircle(x - 5, y + 1, 7, ink);
    canvas.fillCircle(x + 4, y - 3, 9, ink);
    canvas.fillRoundRect(x - 14, y, 30, 10, 4, ink);
  }
  if (wet) {
    for (int i = 0; i < 3; ++i)
      canvas.drawLine(x - 9 + i * 9, y + 13, x - 12 + i * 9, y + 19, accent);
  } else if (snow) {
    for (int i = 0; i < 3; ++i)
      canvas.fillCircle(x - 8 + i * 9, y + 16, 2, accent);
  }
}
// Larger condition artwork sized for the uncluttered weather panel.
void weatherHero(int cx, int cy, int code, const Theme& t) {
  const bool night = timeIsValid() && ([]() {
    time_t current = time(nullptr);
    struct tm lt = {};
    localtime_r(&current, &lt);
    return lt.tm_hour < 6 || lt.tm_hour >= 18;
  })();
  const bool clear = code == 0 || code == 1;
  const bool partial = code == 2;
  if (clear || partial) {
    if (night) {
      // Solid crescent with a background-colour cutout, not a mirrored glyph.
      canvas.fillCircle(cx - 2, cy, 18, t.accent);
      canvas.fillCircle(cx + 7, cy - 7, 17, t.bg);
    } else {
      canvas.fillCircle(cx, cy, 12, t.accent);
      for (int a = 0; a < 8; ++a) {
        const float rad = PI * a / 4.0f;
        canvas.drawLine(cx + (int)(16 * cosf(rad)),
                        cy + (int)(16 * sinf(rad)),
                        cx + (int)(21 * cosf(rad)),
                        cy + (int)(21 * sinf(rad)), t.accent);
      }
    }
    if (clear) return;
  }
  // Cloud/rain icon scaled for the reference's generous icon area.
  const int cloudY = partial ? cy + 9 : cy;
  canvas.fillCircle(cx - 8, cloudY + 3, 10, t.fg);
  canvas.fillCircle(cx + 5, cloudY - 4, 13, t.fg);
  canvas.fillRoundRect(cx - 20, cloudY + 2, 42, 13, 6, t.fg);
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82) || code >= 95) {
    for (int i = 0; i < 3; ++i)
      canvas.drawLine(cx - 14 + i * 12, cloudY + 19,
                      cx - 18 + i * 12, cloudY + 25, t.accent);
  } else if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) {
    for (int i = 0; i < 3; ++i)
      canvas.fillCircle(cx - 13 + i * 12, cloudY + 23, 2, t.accent);
  }
}
// Low-resolution vector alert artwork: bold triangle and exclamation.
// All geometry is drawn in sprite memory, with no external image assets.
void shortageTriangle(int cx, int cy, int radius, uint16_t color) {
  const int top=cy-radius, bottom=cy+radius;
  const int left=cx-radius, right=cx+radius;
  for (int offset=-2; offset<=2; ++offset) {
    canvas.drawLine(cx+offset, top, left+offset, bottom, color);
    canvas.drawLine(cx+offset, top, right+offset, bottom, color);
    canvas.drawFastHLine(left, bottom+offset, 2*radius+1, color);
  }
  canvas.fillRoundRect(cx-2, cy-radius/4, 5, radius/2+3, 2, color);
  canvas.fillCircle(cx, cy+radius/2+1, 3, color);
}
String shortageCountdown() {
  if (pumpManualRetryTrialActive()) return "CHECKING WATER";
  if (autoPumpState == AUTO_FILLING) return "RETRY RUNNING";
  if (autoPumpState != AUTO_RETRY_WAIT) return "CHECK SUPPLY";
  const uint32_t seconds=pumpRetryRemainingSeconds();
  char buffer[24];
  snprintf(buffer, sizeof(buffer), "%02lu:%02lu:%02lu",
           (unsigned long)(seconds/3600UL),
           (unsigned long)((seconds/60UL)%60UL),
           (unsigned long)(seconds%60UL));
  return String(buffer);
}
void shortageWeatherArea(const Theme& t, int cx, int cy,
                         int textX, int textWidth, int titleY,
                         int timerY, int detailY) {
  shortageTriangle(cx, cy, 25, t.err);
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  fitted(textX, titleY, "NO WATER RISE", textWidth, t.err, t.bg);
  const String countdown=shortageCountdown();
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(2);
  if (canvas.textWidth(countdown) > textWidth) canvas.setTextSize(1);
  fitted(textX, timerY, countdown, textWidth, t.fg, t.bg);
  canvas.setTextSize(1);
  canvas.setFont(&fonts::Font2);
  fitted(textX, detailY, autoPumpState == AUTO_RETRY_WAIT ?
         "UNTIL NEXT RETRY" :
         pumpManualRetryTrialActive() ? "VERIFYING FLOW" :
         "WATER SUPPLY ALERT", textWidth, t.muted, t.bg);
}
void miniTank(int x, int y, int w, int h, uint16_t ink,
              uint16_t water, uint16_t background) {
  const int top = y + 6;
  const int innerX = x + 5, innerY = top + 5;
  const int innerW = w - 10, innerH = h - 16;
  canvas.fillRoundRect(x + w / 2 - 12, y, 24, 7, 2, ink);
  canvas.drawRoundRect(x, top, w, h - 7, 7, ink);
  if (tankValid() || loraLastValidPacketNumber > 0) {
    const int pct = constrain((int)roundf(waterLevelPercent), 0, 100);
    const int levelH = innerH * pct / 100;
    if (levelH > 0) {
      canvas.fillRect(innerX, innerY + innerH - levelH, innerW, levelH, water);
      canvas.drawFastHLine(innerX, innerY + innerH - levelH, innerW, ink);
    }
  } else {
    canvas.drawLine(x + 7, top + 8, x + w - 8, y + h - 7, ink);
  }
}
void clockText(int top, int bottom, uint16_t ink, uint16_t bg) {
  const String clock = timeFormatHHMM();
  // Use the built-in seven-segment Font7, enlarging only if it actually fits.
  canvas.setFont(&fonts::Font7);
  canvas.setTextSize(1);
  const int oneW = canvas.textWidth(clock);
  const int oneH = canvas.fontHeight();
  int scale = 1;
  if (oneW * 2 <= W - 20 && oneH * 2 <= bottom - top) scale = 2;
  canvas.setTextSize(scale);
  if (canvas.textWidth(clock) > W - 12) {
    canvas.setTextSize(1);
    if (canvas.textWidth(clock) > W - 12) canvas.setFont(&fonts::Font4);
  }
  const int x = (W - canvas.textWidth(clock)) / 2;
  const int y = top + ((bottom - top) - canvas.fontHeight()) / 2;
  label(x < 1 ? 1 : x, y < top ? top : y, clock, ink, bg);
  canvas.setTextSize(1);
  canvas.setFont(&fonts::Font2);
}
// Small signal-only icons at the upper-right corner in both orientations.
void statusSignals(const Theme& t) {
  const int bx = W - 58;
  if (loraInitialized && remoteConnected) {
    drawSignalBars(bx, 4, getSignalLevel(lastRSSI), getSignalColor(getSignalLevel(lastRSSI)));
  } else {
    canvas.drawLine(bx + 1, 7, bx + 16, 20, t.err);
    canvas.drawLine(bx + 16, 7, bx + 1, 20, t.err);
  }
  const int cx = W - 17;
  if (wifiManagerIsConnected()) {
    drawWifiIcon(cx, 13, getSignalLevel(wifiManagerGetRSSI()));
  } else {
    drawWifiArc(cx, 13, 9, t.muted);
    canvas.drawLine(cx - 5, 8, cx + 5, 19, t.err);
  }
}
void topStatus(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  const String city = weather.city[0] ? String(weather.city) : String("SET CITY");
  fitted(9, 7, city, W > H ? 102 : 74, t.muted, t.bg);
  const int dateX = W > H ? 125 : 83;
  fitted(dateX, 7, date, W - 77 - dateX, t.muted, t.bg);
  statusSignals(t);
}
void drawWide(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  const uint16_t bg = t.bg, ink = t.fg;
  const uint16_t subdued = t.muted;
  const uint16_t blue = t.accent;
  canvas.fillSprite(bg);
  topStatus(t, weather, date);

  clockText(27, 125, ink, bg);
  canvas.drawFastHLine(9, 127, W - 18, blue);
  canvas.drawFastHLine(9, 129, W - 18, blue);

  // The reference photo has weather on the left and a narrow forecast on
  // the right. The live tank takes the forecast's place.
  const int split = W * 56 / 100;
  canvas.drawFastVLine(split, 140, H - 149, subdued);

  if (pumpRetryWarningActive()) {
    shortageWeatherArea(t, 39, 177, 77, split-84, 148, 167, 203);
  } else {
    // Reference-style panel: big icon + dominant temperature on one row,
    // weather condition on the next, feels-like/humidity at the foot.
    weatherHero(38, 174, weather.valid ? weather.weatherCode : -1, t);
    canvas.setFont(&fonts::Font4);
    canvas.setTextSize(2);
    char temp[14];
    if (weather.valid) snprintf(temp, sizeof(temp), "%.0f", weather.temperatureC);
    else snprintf(temp, sizeof(temp), "--");
    const int maxTempW = split - 77;
    if (canvas.textWidth(temp) > maxTempW) canvas.setTextSize(1);
    label(73, 146, temp, ink, bg);
    const int temperatureEnd = 73 + canvas.textWidth(temp);
    canvas.setTextSize(1);
    canvas.setFont(&fonts::Font2);
    const int degreeX = temperatureEnd + 3;
    canvas.drawCircle(degreeX + 2, 155, 3, ink);
    label(degreeX + 9, 150, "C", ink, bg);

    canvas.setFont(&fonts::Font2);
    fitted(13, 201, weather.valid ? String(weatherConditionLabel(weather.weatherCode)) :
           String("WEATHER OFFLINE"), split - 25, subdued, bg);
    if (weather.valid && weather.detailsValid) {
      char details[42];
      snprintf(details, sizeof(details), "Feels %.0f  Hum %d%%",
               weather.feelsLikeC, weather.humidityPercent);
      fitted(13, 220, String(details), split - 22, subdued, bg);
    } else {
      fitted(13, 220, weather.valid ? "CURRENT CONDITIONS" : "CHECK CONNECTION",
             split - 22, subdued, bg);
    }
  }
  miniTank(split + 10, 145, 43, 76, ink, t.tankWater, bg);
  canvas.setFont(&fonts::Font4);
  char pct[16];
  if (tankValid() || loraLastValidPacketNumber > 0) snprintf(pct, sizeof(pct), "%.0f%%", waterLevelPercent);
  else snprintf(pct, sizeof(pct), "--%%");
  fitted(split + 59, 151, pct, W - split - 64, ink, bg);
  canvas.setFont(&fonts::Font2);
  fitted(split + 59, 184, "TANK", W - split - 64, subdued, bg);
  char volume[36];
  if (tankValid() || loraLastValidPacketNumber > 0) snprintf(volume, sizeof(volume), "%.0f/%.0f L",
                           waterVolumeLitres, tankCapacityLitres);
  else snprintf(volume, sizeof(volume), "SENSOR WAIT");
  fitted(split + 59, 206, volume, W - split - 64,
         tankValid() ? ink : subdued, bg);
  fitted(split + 10, 225, pumpRunning() ? "PUMP RUNNING" : "PUMP OFF",
         W - split - 20, pumpRunning() ? t.ok : subdued, bg);
}
void drawTall(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  const uint16_t bg = t.bg, ink = t.fg;
  const uint16_t subdued = t.muted, blue = t.accent;
  canvas.fillSprite(bg);
  topStatus(t, weather, date);
  clockText(37, 125, ink, bg);
  canvas.drawFastHLine(10, 128, W - 20, blue);
  canvas.drawFastHLine(10, 130, W - 20, blue);

  if (pumpRetryWarningActive()) {
    shortageTriangle(37, 163, 22, t.err);
    canvas.setFont(&fonts::Font2);
    canvas.setTextSize(1);
    fitted(70, 141, "NO WATER RISE", W-80, t.err, bg);
    const String countdown=shortageCountdown();
    canvas.setFont(&fonts::Font2);
    canvas.setTextSize(2);
    if (canvas.textWidth(countdown)>W-80) canvas.setTextSize(1);
    fitted(70, 159, countdown, W-80, ink, bg);
    canvas.setTextSize(1);
    canvas.setFont(&fonts::Font2);
    fitted(70, 187, autoPumpState == AUTO_RETRY_WAIT ?
           "NEXT RETRY COUNTDOWN" : "CHECK WATER SUPPLY",
           W-80, subdued, bg);
  } else {
    weatherSymbol(34, 160, weather.valid ? weather.weatherCode : -1, ink, blue);
    canvas.setFont(&fonts::Font4);
    char temp[20];
    if (weather.valid) snprintf(temp, sizeof(temp), "%.0f C", weather.temperatureC);
    else snprintf(temp, sizeof(temp), "-- C");
    label(66, 145, temp, ink, bg);
    canvas.setFont(&fonts::Font2);
    fitted(66, 177, weather.valid ? String(weatherConditionLabel(weather.weatherCode)) :
           String("WEATHER OFFLINE"), W - 75, subdued, bg);
  }
  canvas.drawFastHLine(10, 198, W - 20, subdued);

  miniTank(17, 219, 61, 82, ink, t.tankWater, bg);
  canvas.setFont(&fonts::Font4);
  char pct[16];
  if (tankValid() || loraLastValidPacketNumber > 0) snprintf(pct, sizeof(pct), "%.0f%%", waterLevelPercent);
  else snprintf(pct, sizeof(pct), "--%%");
  fitted(91, 219, pct, W - 102, ink, bg);
  canvas.setFont(&fonts::Font2);
  fitted(91, 253, "LIVE TANK", W - 102, subdued, bg);
  char volume[40];
  if (tankValid() || loraLastValidPacketNumber > 0) snprintf(volume, sizeof(volume), "%.0f/%.0f L",
                           waterVolumeLitres, tankCapacityLitres);
  else snprintf(volume, sizeof(volume), "SENSOR WAIT");
  fitted(91, 273, volume, W - 102, ink, bg);
  fitted(91, 295, pumpRunning() ? "PUMP RUNNING" : "PUMP OFF",
         W - 102, pumpRunning() ? blue : subdued, bg);
}
} // namespace

void drawClockTankScreensaver() {
  if (!displayReady || W <= 0 || H <= 0) return;
  const Theme& theme = themeGet();
  const WeatherSnapshot weather = weatherServiceSnapshot();
  String date = "TIME SYNC";
  if (timeIsValid()) {
    time_t now = time(nullptr);
    struct tm localTime = {};
    localtime_r(&now, &localTime);
    char buf[32];
    strftime(buf, sizeof(buf), "%a %d %b", &localTime);
    date = String(buf);
  }
  if (W > H) drawWide(theme, weather, date);
  else drawTall(theme, weather, date);
  canvas.pushSprite(0, 0);
}
