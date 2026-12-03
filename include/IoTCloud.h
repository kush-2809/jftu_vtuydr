#pragma once
#include <Arduino.h>

// Remote requests do not directly actuate GPIO. Cloud task queues a verified
// request; main loop applies the existing manual override safety conditions.
void iotCloudInit();
void iotCloudTick();
bool iotCloudConfigured();
bool iotCloudEnabled();
bool iotCloudRemoteArmed();
bool iotCloudCertificateReady();
String iotCloudDeviceId();
String iotCloudEndpoint();
bool iotCloudConfigure(const String& projectUrl, const String& deviceId,
                       const String& token, bool enabled, bool remoteArmed);
