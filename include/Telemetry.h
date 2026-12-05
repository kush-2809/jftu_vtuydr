#pragma once
#include <Arduino.h>

void telemetryInit();
void telemetryTick();

int8_t   telemetryCpuPercent();
uint32_t telemetryHeapFreeKb();
uint32_t telemetryHeapUsedKb();
uint32_t telemetryPsramFreeKb();
uint32_t telemetryPsramTotalKb();
float    telemetryChipTempC();
uint32_t telemetryUptimeSeconds();
uint32_t telemetryCpuFrequencyMHz();

