#pragma once
#include <Arduino.h>
// Physical USB Serial is the trusted provisioning channel.
// Key material is never served through web endpoints or LoRa.
void securePairInit();
void securePairTick();
bool securePairReady();
const uint8_t* securePairKey();
String securePairFingerprint();
uint32_t securePairRevision();
