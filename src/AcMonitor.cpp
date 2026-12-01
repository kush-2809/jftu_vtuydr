#include "AcMonitor.h"
#include <math.h>

// SmartTank ESP32-S3 board currently has no two verified spare ADC channels:
// ADC1 GPIO1..10 are committed to TTP223, SSR, rotary encoder and TFT,
// except GPIO3 (strapping pin). ADC2 GPIO11..20 are used by TFT / LoRa.
// Prefer a suitable *external* simultaneous-sampling ADC/power-measurement
// interface after verifying sensor output levels and isolation.
// DO NOT invent voltage/current readings from unconnected GPIOs.
static AcMonitorStatus s_voltageStatus = AcMonitorStatus::NotConnected;
static AcMonitorStatus s_currentStatus = AcMonitorStatus::NotConnected;

void acMonitorInit() {
  s_voltageStatus = AcMonitorStatus::NotConnected;
  s_currentStatus = AcMonitorStatus::NotConnected;
  Serial.println("[AC monitor] ZMPT101B & ACS712 provisioned, readings disabled until wiring and calibration.");
}

void acMonitorTick() {
  // Intentionally no analogRead(), no channel assignments and no GPIO changes.
  // This is safe to call with the AC supplies and both sensor modules disconnected.
}

AcMonitorStatus acMonitorVoltageStatus() { return s_voltageStatus; }
AcMonitorStatus acMonitorCurrentStatus() { return s_currentStatus; }
float acMonitorVoltageRms() { return NAN; }
float acMonitorCurrentRms() { return NAN; }

const char* acMonitorStatusText(AcMonitorStatus status) {
  switch (status) {
    case AcMonitorStatus::NotConnected: return "Not connected";
    case AcMonitorStatus::CalibrationRequired: return "Calibration required";
    case AcMonitorStatus::Ready: return "Ready";
    case AcMonitorStatus::Fault: return "Sensor fault";
  }
  return "Unknown";
}
