#pragma once
#include <Arduino.h>

// Observed estimates, not hard-coded tank flow rates. No pump action depends
// on them. Missing estimates are represented by valid=false, never by zero.
struct WaterEstimate {
  bool valid;
  float litresPerHour;
  uint32_t secondsRemaining;
  uint32_t observationSeconds;
  uint16_t observations;
};

void waterAnalyticsInit();
void waterAnalyticsTick();
WaterEstimate waterFillingEstimate();
WaterEstimate waterDischargeEstimate(); // time until automatic ON threshold
WaterEstimate waterEmptyEstimate(); // time until approximately empty
