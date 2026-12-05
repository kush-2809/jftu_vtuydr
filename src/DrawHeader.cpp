#include "SmartTankState.h"
#include "Theme.h"
#include <WiFi.h>
#include <math.h>
#include "WiFiManager.h"
// #include "ClockHeader.h"
#include "PumpController.h"
#include "TankSettings.h"

int getSignalLevel(int rssi) {
  if (rssi >= -70) return 4;
  if (rssi >= -85) return 3;
  if (rssi >= -100) return 2;
  if (rssi >= -115) return 1;
  return 0;
}

uint16_t getSignalColor(int level) {
  const Theme& t = themeGet();
  if (level >= 3) return t.ok;
  if (level == 2) return t.warn;
  return t.err;
}

void drawSignalBars(int x, int y, int level, uint16_t activeColor) {
  const Theme& t = themeGet();
  const int barWidth = 3, gap = 2;
  const int heights[] = {5, 8, 11, 14};
  for (int i = 0; i < 4; ++i) {
    const int h = heights[i];
    const uint16_t color = i < level ? activeColor : t.muted;
    canvas.fillRect(x + i * (barWidth + gap), y + 15 - h, barWidth, h, color);
  }
}

void drawWifiArc(int cx, int cy, int radius, uint16_t color) {
  float px = cx + radius * cosf(225.0f * PI / 180.0f);
  float py = cy + radius * sinf(225.0f * PI / 180.0f);
  for (int angle = 230; angle <= 315; angle += 5) {
    const float rad = angle * PI / 180.0f;
    const float x = cx + radius * cosf(rad);
    const float y = cy + radius * sinf(rad);
    canvas.drawLine((int)px, (int)py, (int)x, (int)y, color);
    px = x;
    py = y;
  }
}

void drawWifiIcon(int cx, int cy, int level) {
  const Theme& t = themeGet();
  const uint16_t active = level >= 3 ? t.ok : level >= 2 ? t.warn : t.err;
  drawWifiArc(cx, cy, 11, active);
  drawWifiArc(cx, cy, 7, active);
  drawWifiArc(cx, cy, 3, active);
  canvas.fillCircle(cx, cy + 1, 2, active);
}

static uint16_t headerStateColor() {
  const Theme& t = themeGet();
  if (pumpRetryWarningActive()) return t.err;
  if (!sensorReadingValid || !waterLevelValid) return t.warn;
  if (manualOverrideActive) return t.warn;
  if (autoPumpState == AUTO_FILLING || manualPumpState) return t.ok;
  if (autoModeEnabled) return t.accent;
  return t.muted;
}

void drawDisconnected(int cx, int cy) {
  const Theme& t = themeGet();
  canvas.drawCircle(cx, cy, 9, t.err);
  canvas.drawLine(cx - 5, cy - 5, cx + 5, cy + 5, t.err);
  canvas.drawLine(cx + 5, cy - 5, cx - 5, cy + 5, t.err);
}

// Reserved 40px status bar. No dashboard card may draw above y=45.
void drawHeader() {
  const Theme& t = themeGet();
  canvas.fillRect(0, 0, W, 40, t.headerBg);
  canvas.setTextSize(2);
  canvas.setTextColor(t.fg, t.headerBg);
  canvas.setCursor(8, 11);
  // Avoid colliding with reserved LoRa/Wi-Fi indicators on compact TFT.
  const String& name=tankDisplayName();
  const int maxChars=W>H?17:11;
  if(name.length() > (unsigned)maxChars) {
    canvas.setTextSize(1);
    canvas.setCursor(8, 15);
    canvas.print(name.substring(0, W>H?26:20));
  } else {
    canvas.print(name);
  }

  // A disconnected LoRa receiver is explicitly crossed out, never bars.
  canvas.setTextSize(1);
  canvas.setTextColor(t.muted, t.headerBg);
  canvas.setCursor(W - 96, 13);
  canvas.print("L");
  if (loraInitialized && remoteConnected) {
    const int level = getSignalLevel(lastRSSI);
    drawSignalBars(W - 83, 11, level, getSignalColor(level));
  } else {
    drawDisconnected(W - 74, 19);
  }

  canvas.setCursor(W - 44, 13);
  canvas.print("W");
  if (wifiManagerIsConnected()) {
    drawWifiIcon(W - 20, 19, getSignalLevel(wifiManagerGetRSSI()));
  } else if (wifiManagerIsAPActive()) {
    canvas.setTextColor(t.warn, t.headerBg);
    canvas.setCursor(W - 30, 17);
    canvas.print("AP");
  } else {
    drawDisconnected(W - 20, 19);
  }
  canvas.drawFastHLine(0, 39, W, headerStateColor());
}

void drawTankGraphic() {
  const Theme& t = themeGet();
  const bool landscape = W > H;

  const int tankX = 12;
  const int tankY = landscape ? 65 : 62;
  const int tankW = landscape ? 72 : 70;
  const int tankH = landscape ? 110 : 112;

  const int innerX = tankX + 8;
  const int innerY = tankY + 8;
  const int innerW = tankW - 16;
  const int innerH = tankH - 16;

  canvas.fillRoundRect(innerX, innerY, innerW, innerH, 6, t.tankEmpty);

  if (sensorReadingValid && waterLevelValid) {
    const float pct = constrain(waterLevelPercent, 0.0f, 100.0f);
    const int fillHeight = (int)(innerH * pct / 100.0f);

    if (fillHeight > 0) {
      const int waterY = innerY + innerH - fillHeight;

      if (fillHeight >= 3) {
        canvas.fillRect(
            innerX + 2,
            waterY + 3,
            innerW - 4,
            fillHeight - 2,
            t.tankWater
        );
      }

      const bool filling =
          manualPumpState ||
          manualOverrideActive ||
          autoPumpState == AUTO_FILLING;

      if (fillHeight >= 8 && filling) {
        const float phase = millis() / 420.0f;

        for (int px = innerX + 3; px < innerX + innerW - 3; px += 2) {
          const int waveY =
              waterY + 2 + (int)(2.0f * sinf(phase + px * 0.16f));

          canvas.drawPixel(px, waveY, t.fg);
        }
      } else {
        canvas.drawFastHLine(
            innerX + 3,
            waterY + (fillHeight >= 3 ? 2 : 0),
            innerW - 6,
            t.fg
        );
      }
    }
  }

  canvas.drawRoundRect(tankX, tankY, tankW, tankH, 10, t.fg);

  canvas.drawRoundRect(
      tankX + 20, tankY - 5,
      tankW - 40, 9, 3, t.fg
  );

  canvas.setTextSize(1);
  canvas.setTextColor(t.muted, t.bg);
  canvas.setCursor(tankX + 23, tankY + tankH + 8);
  canvas.print("TANK");
}
