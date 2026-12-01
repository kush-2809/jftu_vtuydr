#pragma once
#include <Arduino.h>

// AC sensor hardware integration is deliberately disabled until both modules
// are safely wired through an ADC interface with verified 0..3.3V levels.
// Never treat an absent or uncalibrated module as a zero reading.
enum class AcMonitorStatus : uint8_t {
  NotConnected,
  CalibrationRequired,
  Ready,
  Fault
};

void acMonitorInit();
void acMonitorTick();
AcMonitorStatus acMonitorVoltageStatus();
AcMonitorStatus acMonitorCurrentStatus();
float acMonitorVoltageRms();
float acMonitorCurrentRms();
const char* acMonitorStatusText(AcMonitorStatus status);
