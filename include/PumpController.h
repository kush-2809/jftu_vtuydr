#pragma once
#include <Arduino.h>


void drivePumpOutput(bool on);
void setAutoPendingOn(bool on);
void setOverridePendingOn(bool on);
void initializeManualPump();
void startManualOverride();
// Controller-authoritative remaining manual runtime (0 when not active).
uint32_t manualOverrideRemainingSeconds();
void stopManualOverride(const char* reason);
void handleManualPumpTouch();

unsigned long getRetryInterval();
void startAutomaticFilling(const char* reason);
bool startAlarmFill(const char* reason);
bool alarmFillSessionActive();
bool pumpRetryWarningActive();
bool pumpRetryAwaitingUserTime();
uint8_t pumpFailedAttemptCount();
uint32_t pumpRetryRemainingSeconds();
void pumpRetrySetManualTime(uint8_t hour, uint8_t minute);
void pumpRetryClearManualTime();
bool pumpRetryManualTimeEnabled();
uint8_t pumpRetryManualHour();
uint8_t pumpRetryManualMinute();
void stopAutomaticFilling(const char* reason, bool scheduleRetry);
void processBootResume();
void updateAutomaticPumpController();

// Temporary admin-only bench test; resets on reboot and expires automatically.
void dryRunTestSetEnabled(bool enabled);
bool dryRunTestActive();
uint32_t dryRunTestRemainingSeconds();

// Admin-configured persistent water-rise and retry policy (minutes).
uint16_t pumpNoRiseMinutes();
uint16_t pumpRetryDelayMinutes(uint8_t slot);
bool pumpSaveSafetyPolicy(uint16_t noRise, uint16_t first, uint16_t second,
                          uint16_t third, uint16_t later);
uint32_t pumpNoRiseRemainingSeconds();

// Paused manual session awaiting water-supply retry, or testing for flow.
bool pumpManualRetryPending();
bool pumpManualRetryTrialActive();
void cancelManualRetry(const char* reason);
