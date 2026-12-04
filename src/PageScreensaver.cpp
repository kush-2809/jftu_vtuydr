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
void miniTank(int x, int y, int w, int h, uint16_t ink,
              uint16_t water, uint16_t background) {
  const int top = y + 6;
  const int innerX = x + 5, innerY = top + 5;
  const int innerW = w - 10, innerH = h - 16;
  canvas.fillRoundRect(x + w / 2 - 12, y, 24, 7, 2, ink);
  canvas.drawRoundRect(x, top, w, h - 7, 7, ink);
  if (tankValid()) {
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

void linkIndicators(const Theme& t) {
  // A shared, compact top-right status group in BOTH orientations:
  // LoRa signal bars and Wi-Fi arcs, without L/W characters.
  const int loraX = W - 65;
  const int wifiX = W - 20;
  if (loraInitialized && remoteConnected) {
    const int level = getSignalLevel(lastRSSI);
    drawSignalBars(loraX, 5, level, getSignalColor(level));
  } else {
    canvas.drawRoundRect(loraX + 2, 6, 18, 15, 3, t.muted);
    canvas.drawLine(loraX + 3, 7, loraX + 18, 19, t.err);
    canvas.drawLine(loraX + 18, 7, loraX + 3, 19, t.err);
  }
  if (wifiManagerIsConnected()) {
    drawWifiIcon(wifiX, 13, getSignalLevel(wifiManagerGetRSSI()));
  } else {
    // Outline radio icon with an X when disconnected; no status letters.
    drawWifiArc(wifiX, 13, 9, t.muted);
    canvas.drawLine(wifiX - 6, 9, wifiX + 5, 19, t.err);
  }
}

void topLine(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  String city = weather.city[0] ? String(weather.city) : String("SET CITY");
  fitted(9, 7, city, W > H ? 104 : 82, t.muted, t.bg);
  // Date is centred in the remaining space, never under signal indicators.
  const int dateX = W > H ? 116 : 91;
  fitted(dateX, 7, date, W - 78 - dateX, t.muted, t.bg);
  linkIndicators(t);
}

String formattedTemp(const WeatherSnapshot& weather) {
  if (!weather.valid) return "--";
  char temp[18];
  snprintf(temp, sizeof(temp), "%.0f", weather.temperatureC);
  return String(temp);
}

void weatherBlock(const Theme& t, const WeatherSnapshot& weather,
                  int x, int y, int w, int h) {
  canvas.fillRoundRect(x, y, w, h, 9, t.panel);
  // Small section heading, substantial condition icon, bold temperature.
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  label(x + 10, y + 8, "WEATHER", t.muted, t.panel);
  const int iconY = y + (h > 100 ? 51 : 40);
  weatherSymbol(x + 34, iconY, weather.valid ? weather.weatherCode : -1,
                t.fg, t.accent);
  canvas.setFont(&fonts::Font4);
  canvas.setTextSize(1);
  const int tempX = x + 66;
  fitted(tempX, iconY - 18, formattedTemp(weather), w - 92, t.fg, t.panel);
  // Smaller degrees/C text saves space and avoids a giant low-res glyph.
  canvas.setFont(&fonts::Font2);
  label(x + w - 27, iconY - 8, "C", t.muted, t.panel);
  fitted(x + 10, y + h - 24,
         weather.valid ? String(weatherConditionLabel(weather.weatherCode)) :
         String("NO WEATHER DATA"), w - 20, t.muted, t.panel);
}

void tankBlock(const Theme& t, int x, int y, int w, int h) {
  canvas.fillRoundRect(x, y, w, h, 9, t.panel);
  canvas.setFont(&fonts::Font2);
  canvas.setTextSize(1);
  label(x + 10, y + 8, "LIVE TANK", t.muted, t.panel);
  const int tankH = h - 40;
  const int tankW = w >= 145 ? 46 : 36;
  miniTank(x + 11, y + 25, tankW, tankH, t.fg, t.tankWater, t.panel);
  const int infoX = x + tankW + 18;
  char pct[16];
  if (tankValid()) snprintf(pct, sizeof(pct), "%.0f%%", waterLevelPercent);
  else snprintf(pct, sizeof(pct), "--%%");
  canvas.setFont(&fonts::Font4);
  canvas.setTextSize(1);
  fitted(infoX, y + 34, pct, w - tankW - 24, t.fg, t.panel);
  canvas.setFont(&fonts::Font2);
  char volume[32];
  if (tankValid()) snprintf(volume, sizeof(volume), "%.0f L", waterVolumeLitres);
  else snprintf(volume, sizeof(volume), "NO DATA");
  fitted(infoX, y + 66, volume, w - tankW - 24, t.muted, t.panel);
  fitted(x + 10, y + h - 22,
         !remoteConnected ? "LORA OFFLINE" :
         pumpRunning() ? "PUMP RUNNING" : "PUMP OFF",
         w - 20, !remoteConnected ? t.err :
         pumpRunning() ? t.ok : t.muted, t.panel);
}

void drawWide(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  canvas.fillSprite(t.bg);
  topLine(t, weather, date);
  clockText(29, 121, t.fg, t.bg);
  canvas.drawFastHLine(9, 123, W - 18, t.accent);
  const int gap = 8;
  const int x = 9, y = 133, h = H - 142;
  const int leftW = (W - 3 * 9 - gap) / 2;
  weatherBlock(t, weather, x, y, leftW, h);
  tankBlock(t, x + leftW + gap, y, W - 9 - (x + leftW + gap), h);
}

void drawTall(const Theme& t, const WeatherSnapshot& weather, const String& date) {
  canvas.fillSprite(t.bg);
  topLine(t, weather, date);
  clockText(33, 115, t.fg, t.bg);
  canvas.drawFastHLine(9, 119, W - 18, t.accent);
  weatherBlock(t, weather, 9, 129, W - 18, 83);
  tankBlock(t, 9, 220, W - 18, H - 229);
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
