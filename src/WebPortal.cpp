#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <math.h>
#include <stdlib.h>

#include "WebPortal.h"
#include "WiFiManager.h"
#include "SmartTankState.h"
#include "PumpController.h"
#include "SecureLoRaProvision.h"
#include "TankSettings.h"
#include "Management.h"
#include "FeatureControl.h"
#include "PortalAuth.h"
#include "PortalHtml.h"
#include "DisplayEngine.h"
#include "DisplayOrientation.h"
#include "Theme.h"
#include "Buzzer.h"
#include "Scheduler.h"
#include "TimeService.h"
#include "WeatherService.h"
#include "Telemetry.h"
#include <esp_system.h>
#include <Preferences.h>
#include <LittleFS.h>

namespace {
WebServer server(80);
DNSServer dnsServer;
const byte DNS_PORT = 53;
bool portalConfigured = false;
bool portalStarted = false;
bool dnsStarted = false;
bool brandFsReady = false;

void sendMessage(int code, const String& message) {
  server.send(code, "text/plain; charset=utf-8", message);
}

// Optional product branding lives in LittleFS, independent of the settings NVS.
// NEVER format the filesystem on mount failure: avoid user-data loss.
void handleBrandAsset(const char* path, const char* mime) {
  if (!brandFsReady || !LittleFS.exists(path)) {
    server.send(404, "text/plain", "Branding asset not installed");
    return;
  }
  File file = LittleFS.open(path, "r");
  if (!file || file.isDirectory()) {
    server.send(404, "text/plain", "Branding asset unavailable");
    if (file) file.close();
    return;
  }
  server.sendHeader("Cache-Control", "public, max-age=3600");
  server.streamFile(file, mime);
  file.close();
}

void handleRoot() {
  server.send_P(200, "text/html; charset=utf-8", SMARTTANK_PORTAL_HTML);
}

String escapeJson(const String& value);
void handleStatus() {
  // Monitoring is public on the local portal; mutating routes remain admin-only.
  String json = "{";
  json += "\"levelValid\":" + String(waterLevelValid ? "true" : "false");
  json += ",\"level\":" + String(waterLevelPercent, 1);
  json += ",\"volume\":" + String(waterVolumeLitres, 1);
  json += ",\"capacity\":" + String(tankCapacityLitres, 1);
  json += ",\"tankCount\":" + String(tankConfiguredCount());
  json += ",\"brandName\":\"" + escapeJson(tankDisplayName()) + "\"";
  json += ",\"brandTagline\":\"" + escapeJson(tankDisplayTagline()) + "\"";
  json += ",\"brandSubtitle\":\"" + escapeJson(tankDisplaySubtitle()) + "\"";
  json += ",\"settingsRevision\":" + String(tankSettingsRevision());
  json += ",\"height\":" + String(tankHeightCm, 1);
  json += ",\"pumpOn\":" + String(manualPumpState ? "true" : "false");
  json += ",\"override\":" + String(manualOverrideActive ? "true" : "false");
  json += ",\"overrideMinutes\":" + String(manualOverrideMinutes);
  json += ",\"manualRemainingSeconds\":" + String(manualOverrideRemainingSeconds());
  json += ",\"manualRetryPending\":" + String(pumpManualRetryPending() ? "true" : "false");
  json += ",\"manualRetryTrial\":" + String(pumpManualRetryTrialActive() ? "true" : "false");
  json += ",\"manualAllowed\":" + String(managementAllowsManual() ? "true" : "false");
  json += ",\"ssrEnabled\":" + String(featureSsrEnabled() ? "true" : "false");
  json += ",\"managementMode\":\"" + String(managementModeName(managementMode())) + "\"";
  json += ",\"autoEnabled\":" + String(managementAllowsAuto() ? "true" : "false");
  json += ",\"autoOn\":" + String(pumpAutoOnLevel, 1);
  json += ",\"autoOff\":" + String(pumpAutoOffLevel, 1);
  json += ",\"sensorConnected\":" + String(remoteConnected ? "true" : "false");
  json += ",\"sensorValid\":" + String(sensorReadingValid ? "true" : "false");
  json += ",\"distance\":" + String(distanceCm, 1);
  json += ",\"wifiConnected\":" + String(wifiManagerIsConnected() ? "true" : "false");
  json += ",\"apActive\":" + String(wifiManagerIsAPActive() ? "true" : "false");
  json += ",\"ip\":\"" + wifiManagerGetIP() + "\"";
  String host = wifiManagerGetHostname();
  if (host.endsWith(".local")) host.remove(host.length() - 6);
  json += ",\"hostname\":\"" + host + "\"";
  json += ",\"retryWarning\":" + String(pumpRetryWarningActive() ? "true" : "false");
  json += ",\"retryFailures\":" + String(pumpFailedAttemptCount());
  json += ",\"retrySeconds\":" + String(pumpRetryRemainingSeconds());
  json += ",\"noRiseSeconds\":" + String(pumpNoRiseRemainingSeconds());
  json += ",\"retryAwaitTime\":" + String(pumpRetryAwaitingUserTime() ? "true" : "false");
  json += ",\"retryManual\":" + String(pumpRetryManualTimeEnabled() ? "true" : "false");
  json += ",\"retryHour\":" + String(pumpRetryManualHour());
  json += ",\"retryMinute\":" + String(pumpRetryManualMinute());
  json += ",\"clock\":\"" + timeFormatFull() + "\"";
  const char* state = "IDLE";
  if (autoPumpState == AUTO_FILLING) state = "FILLING";
  else if (autoPumpState == AUTO_RETRY_WAIT) state = "RETRY WAIT";
  else if (autoPumpState == AUTO_WAIT_SENSOR) state = "WAIT SENSOR";
  json += ",\"autoState\":\"" + String(state) + "\"}";
  server.send(200, "application/json", json);
}

// These controls deliberately require no administrator password, matching
// the portal UX. A custom same-origin request header stops simple cross-site
// HTML form POSTs. Hardware interlocks remain authoritative.
bool localPumpActionAllowed() {
  if (!server.hasHeader("X-SmartTank-Control") ||
      server.header("X-SmartTank-Control") != "1") {
    sendMessage(403, "Use the SmartTank portal to control the pump."); return false;
  }
  return true;
}

void handlePumpStart() {
  if (!localPumpActionAllowed()) return;
  if (manualOverrideActive) {
    sendMessage(200, "Manual pump already running."); return;
  }
  if (pumpManualRetryPending()) {
    sendMessage(409, "Manual dry-run retry is pending. Use Stop to cancel and start a new manual session."); return;
  }
  if (!managementAllowsManual()) {
    sendMessage(409, "Manual mode disabled. On TFT: Management > Operating Mode > Auto + manual or All functions."); return;
  }
  if (!featureSsrEnabled()) {
    sendMessage(409, "SSR output is disabled. Unlock Configuration and enable SSR only after safe wiring checks."); return;
  }
  if (!remoteConnected || !sensorReadingValid || !waterLevelValid) {
    sendMessage(409, "No valid LoRa tank-level data. Manual pump cannot start safely."); return;
  }
  if (waterLevelPercent >= pumpAutoOffLevel) {
    sendMessage(409, "Tank is at the automatic OFF threshold. Manual pump blocked to prevent overflow."); return;
  }
  if (autoPumpState == AUTO_FILLING || manualPumpState) {
    sendMessage(409, "Pump is already controlled by automatic or scheduled filling."); return;
  }
  if (autoPumpState == AUTO_RETRY_WAIT) {
    sendMessage(409, "Water supply retry/wait is active. Manual start blocked by dry-run protection."); return;
  }
  startManualOverride();
  if (manualOverrideActive && manualPumpState)
    sendMessage(200, "Manual override started.");
  else
    sendMessage(409, "Start refused by controller safety checks. Inspect sensor and Management settings.");
}

void handlePumpStop() {
  if (!localPumpActionAllowed()) return;
  if (!manualOverrideActive && !pumpManualRetryPending()) {
    sendMessage(409, "No manual override active. Automatic filling is unaffected."); return;
  }
  stopManualOverride("web dashboard stop");
  sendMessage(200, "Manual run and any pending manual retries cancelled.");
}

void handleAutoMode() {
  if (!localPumpActionAllowed()) return;
  if (!server.hasArg("enabled")) { sendMessage(400, "Missing enabled parameter."); return; }
  bool enabled = server.arg("enabled") == "1";
  if (enabled && !managementModeSupportsAuto()) {
    sendMessage(409, "Automatic operation is not included in the selected Management mode.");
    return;
  }
  if (enabled != autoModeEnabled) {
    autoModeEnabled = enabled;
    stopManualOverride("automatic mode changed from web dashboard");
    drivePumpOutput(false);
    setAutoPendingOn(false);
    autoPumpState = AUTO_IDLE;
    failedAttempts = 0;
    fillingConfirmed = false;
    bootResumePending = false;
    saveTankSettings();
  }
  sendMessage(200, enabled ? "Automatic mode enabled." : "Automatic mode disabled; pump output commanded OFF.");
}

// Everyday portal actions never require the Configuration password.
// The custom request header prevents ordinary cross-origin form submissions;
// device access must still be restricted to a trusted LAN.
bool localPortalActionAllowed() {
  if (!server.hasHeader("X-SmartTank-Action") ||
      server.header("X-SmartTank-Action") != "1") {
    sendMessage(403, "Open the SmartTank portal to change these settings.");
    return false;
  }
  return true;
}

// Branding is sensitive Configuration data and requires ESP32 admin session.
void handleBrandingSave() {
  if (!portalAuthCheck(server)) return;
  if (!server.hasArg("name") || !server.hasArg("tagline") || !server.hasArg("subtitle")) {
    sendMessage(400, "Name, heading and description are required."); return;
  }
  String name=server.arg("name"), tagline=server.arg("tagline"), subtitle=server.arg("subtitle");
  name.trim();tagline.trim();subtitle.trim();
  if (!name.length() || name.length()>32 || tagline.length()>64 ||
      subtitle.length()>80 || name.indexOf('\n')>=0 || name.indexOf('\r')>=0 ||
      tagline.indexOf('\n')>=0 || tagline.indexOf('\r')>=0 ||
      subtitle.indexOf('\n')>=0 || subtitle.indexOf('\r')>=0) {
    sendMessage(400,"Invalid branding fields (name 1-32 characters).");return;
  }
  if (!tankSaveBranding(name,tagline,subtitle)) {
    sendMessage(500,"Unable to store branding in flash.");return;
  }
  sendMessage(200,"Branding saved to portal and TFT.");
}

// The same data shown on the TFT System Info screen, with read-only telemetry.
// Diagnostic data only: the browser owns the transient event timeline.
// No logs are written to ESP32 RAM buffers, NVS or LittleFS.
// The web UI NEVER transmits or reveals the key. USB Serial is required
// for generating and enrolling the per-installation high-entropy key.
void handleAdminLoraSecurity() {
  if(!portalAuthCheck(server)) return;
  String json="{";
  json += "\"paired\":" + String(securePairReady()?"true":"false");
  json += ",\"fingerprint\":\"" + securePairFingerprint() + "\"";
  json += ",\"authFailures\":" + String(loraAuthFailures);
  json += ",\"replayDrops\":" + String(loraReplayDrops);
  json += ",\"encryptedOnly\":true";
  json += "}";
  server.sendHeader("Cache-Control","no-store");
  server.send(200,"application/json",json);
}
void handleAdminRadioDiagnostics() {
  if (!portalAuthCheck(server)) return;
  String json = "{";
  json += "\"connected\":" + String(remoteConnected ? "true" : "false");
  json += ",\"sensorValid\":" + String(sensorReadingValid && waterLevelValid ? "true" : "false");
  json += ",\"packets\":" + String(packetsReceived);
  json += ",\"disconnects\":" + String(loraDisconnectCount);
  json += ",\"reconnects\":" + String(loraReconnectCount);
  json += ",\"sensorErrors\":" + String(sensorErrors);
  json += ",\"invalidPackets\":" + String(invalidPackets);
  json += ",\"authFailures\":" + String(loraAuthFailures);
  json += ",\"replayDrops\":" + String(loraReplayDrops);
  json += ",\"lastKind\":" + String(loraLastPacketKind);
  json += ",\"lastPacketMs\":" + String(lastPacketMillis);
  json += ",\"packetAgeMs\":" + String(lastPacketMillis ? (uint32_t)(millis() - lastPacketMillis) : 0);
  json += ",\"lastValidPacket\":" + String(loraLastValidPacketNumber);
  json += ",\"lastValidDistanceCm\":" + String(loraLastValidDistanceCm, 1);
  json += ",\"lastValidAgeMs\":" + String(loraLastValidMillis ? (uint32_t)(millis() - loraLastValidMillis) : 0);
  json += ",\"rssi\":" + String(lastRSSI);
  json += ",\"snr\":" + String(lastSNR, 1);
  json += ",\"uptimeMs\":" + String(millis());
  json += "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void handleSystemInfo() {
  const uint64_t mac = ESP.getEfuseMac();
  char macStr[18], serialStr[13];
  snprintf(macStr,sizeof(macStr),"%02X:%02X:%02X:%02X:%02X:%02X",
    (uint8_t)(mac>>40),(uint8_t)(mac>>32),(uint8_t)(mac>>24),
    (uint8_t)(mac>>16),(uint8_t)(mac>>8),(uint8_t)mac);
  snprintf(serialStr,sizeof(serialStr),"%012llX",(unsigned long long)(mac&0xFFFFFFFFFFFFULL));
  String json="{";
  json += "\"device\":\"ESP32-S3\"";
  json += ",\"firmware\":\"v1.1.1\"";
  json += ",\"mac\":\""+String(macStr)+"\"";
  json += ",\"serial\":\""+String(serialStr)+"\"";
  json += ",\"ip\":\""+escapeJson(wifiManagerGetIP())+"\"";
  json += ",\"display\":\""+String(W)+" x "+String(H)+"\"";
  json += ",\"cpuMHz\":"+String(ESP.getCpuFreqMHz());
  json += ",\"heapFreeKb\":"+String(ESP.getFreeHeap()/1024);
  json += ",\"heapTotalKb\":"+String(ESP.getHeapSize()/1024);
  json += ",\"uptimeSeconds\":"+String(telemetryUptimeSeconds());
  json += ",\"packetsReceived\":"+String(packetsReceived);
  json += ",\"sensorErrors\":"+String(sensorErrors);
  json += ",\"invalidPackets\":"+String(invalidPackets);
  json += ",\"loraRSSI\":"+String(lastRSSI);
  json += ",\"loraSNR\":"+String(lastSNR,1);
  json += ",\"retryFailures\":"+String(pumpFailedAttemptCount());
  json += ",\"managementModeId\":"+String((int)managementMode());
  json += ",\"retryEnabled\":"+String(pumpRetryManualTimeEnabled()?"true":"false");
  json += ",\"retryHour\":"+String(pumpRetryManualHour());
  json += ",\"retryMinute\":"+String(pumpRetryManualMinute());
  json += ",\"retrySeconds\":"+String(pumpRetryRemainingSeconds());
  json += ",\"timeValid\":"+String(timeIsValid()?"true":"false");
  json += "}";
  server.send(200,"application/json",json);
}

// Daily schedule shares the exact TimeWindow / NVS implementation with
// TFT Alarm > Daily Scheduler. Day bit 0=Sunday ... bit 6=Saturday.
void handleSchedulerGet() {
  const TimeWindow& w=schedulerWindow();
  uint8_t days=0;
  for(int i=0;i<7;++i)if(w.days[i])days|=(1U<<i);
  String json="{";
  json += "\"enabled\":"+String(w.enabled?"true":"false");
  json += ",\"hour\":"+String(w.onHour);
  json += ",\"minute\":"+String(w.onMinute);
  json += ",\"days\":"+String(days);
  json += ",\"modeAllowsSchedule\":"+String(managementAllowsAlarm()?"true":"false");
  json += ",\"clockReady\":"+String(timeIsValid()?"true":"false");
  json += "}";
  server.send(200,"application/json",json);
}
void handleSchedulerSave() {
  if(!localPortalActionAllowed())return;
  if(!server.hasArg("enabled")||!server.hasArg("hour")||
     !server.hasArg("minute")||!server.hasArg("days")){
    sendMessage(400,"Schedule time, days and enabled state are required.");return;
  }
  const String enabled=server.arg("enabled");
  if(enabled!="0"&&enabled!="1"){sendMessage(400,"Invalid schedule state.");return;}
  auto parseUnsigned=[](const String& source,long min,long max,long& out)->bool{
    if(source.isEmpty())return false;
    char* end=nullptr;
    const long v=strtol(source.c_str(),&end,10);
    if(end==source.c_str()||*end!='\0'||v<min||v>max)return false;
    out=v;return true;
  };
  long h,m,mask;
  if(!parseUnsigned(server.arg("hour"),0,23,h)||
     !parseUnsigned(server.arg("minute"),0,59,m)||
     !parseUnsigned(server.arg("days"),0,127,mask)){
    sendMessage(400,"Invalid schedule time or selected days.");return;
  }
  if(enabled=="1"&&mask==0){sendMessage(400,"Select at least one day before enabling.");return;}
  TimeWindow& w=schedulerWindow();
  w.onHour=(uint8_t)h;
  w.onMinute=(uint8_t)m;
  w.enabled=enabled=="1";
  for(int i=0;i<7;++i)w.days[i]=(mask & (1<<i))!=0;
  prefsSaveScheduler();
  sendMessage(200, w.enabled ?
    "Daily schedule saved. Pump will start on selected days when clock and mode allow." :
    "Daily schedule saved as disabled.");
}

void handleManagementModeSave() {
  if (!localPortalActionAllowed()) return;
  if (!server.hasArg("mode")) { sendMessage(400,"Operating mode is required.");return; }
  const String value=server.arg("mode");
  if (value.length()!=1 || value[0]<'0' || value[0]>'3') {
    sendMessage(400,"Select a valid Management operating mode.");return;
  }
  const ControlMode selected=static_cast<ControlMode>(value[0]-'0');
  if (managementMode()!=selected) {
    // Match physical TFT Management > Operating Mode behavior.
    // Immediately stop any manual override not permitted by the new mode.
    if (manualOverrideActive && selected!=CONTROL_AUTO_MANUAL && selected!=CONTROL_ALL)
      stopManualOverride("operating mode changed from portal");
    managementSetMode(selected);
  }
  sendMessage(200,"Operating mode saved to ESP32.");
}

void handleRetrySchedule() {
  if (!localPortalActionAllowed()) return;
  if (!server.hasArg("action")) { sendMessage(400,"Retry action required.");return; }
  const String action=server.arg("action");
  if (action=="clear") {
    pumpRetryClearManualTime();
    sendMessage(200,"Manual retry schedule cleared; automatic retry timing resumed.");
    return;
  }
  if (action!="set" || !server.hasArg("hour") || !server.hasArg("minute")) {
    sendMessage(400,"Hour and minute required.");return;
  }
  const String hh=server.arg("hour"), mm=server.arg("minute");
  char* end=nullptr;
  const long hour=strtol(hh.c_str(),&end,10);
  if (!hh.length()||end==hh.c_str()||*end!='\0'||hour<0||hour>23) {
    sendMessage(400,"Invalid hour.");return;
  }
  const long minute=strtol(mm.c_str(),&end,10);
  if (!mm.length()||end==mm.c_str()||*end!='\0'||minute<0||minute>59) {
    sendMessage(400,"Invalid minute.");return;
  }
  if (!timeIsValid()) { sendMessage(409,"Sync the NTP clock before scheduling a retry.");return; }
  pumpRetrySetManualTime((uint8_t)hour,(uint8_t)minute);
  sendMessage(200,"Retry time saved to ESP32.");
}

void handleSystemAction() {
  if (!localPortalActionAllowed()) return;
  if (!server.hasArg("action") || !server.hasArg("confirm") ||
      server.arg("confirm")!="YES") {
    sendMessage(400,"Action and explicit confirmation required.");return;
  }
  const String action=server.arg("action");
  if (action=="clear-diagnostics") {
    packetsReceived=0;
    sensorErrors=0;
    invalidPackets=0;
    loraAuthFailures=0;
    loraReplayDrops=0;
    loraDisconnectCount=0;
    loraReconnectCount=0;
    loraLastValidPacketNumber=0;
    loraLastValidDistanceCm=0;
    loraLastPacketKind=0;
    loraLastValidMillis=0;
    lastPacketMillis=0;
    lastRSSI=0;
    lastSNR=0;
    sendMessage(200,"Diagnostic packet and error counters cleared. Saved settings retained.");
    return;
  }
  if (action=="reboot") {
    // Send response before rebooting so the browser can show progress.
    sendMessage(200,"Restart requested. Reconnect to SmartTank shortly.");
    server.client().flush();
    delay(150);
    ESP.restart();
    return;
  }
  sendMessage(400,"Unsupported maintenance action.");
}

// Destructive factory reset is only offered inside password-protected
// Configuration. It follows the TFT's reset list and includes tank-brand.
void handleFactoryReset() {
  if (!portalAuthCheck(server)) return;
  if (!server.hasArg("confirm") ||
      server.arg("confirm")!="ERASE ALL SETTINGS") {
    sendMessage(400,"Type ERASE ALL SETTINGS to confirm.");return;
  }
  const char* namespaces[] = {
    "tank-config","tank-brand","alarm-config","ui","display-config",
    "wifi-config","control-config","feature-config","retry-config","pump-safety","lora-pair",
    "portal-auth","weather-loc"
  };
  for (const char* ns : namespaces) {
    Preferences p;
    if (p.begin(ns,false)) { p.clear();p.end(); }
  }
  sendMessage(200,"Factory reset complete. Rebooting to Wi-Fi setup.");
  server.client().flush();
  delay(150);
  ESP.restart();
}

// Installation/calibration remains protected by the administrator password.
void handleSettings() {
  if (!portalAuthCheck(server)) return;
  if (!server.hasArg("height") || !server.hasArg("capacity") ||
      !server.hasArg("tankCount")) {
    sendMessage(400, "Tank count, height and capacity are required."); return;
  }
  const String tankCountText = server.arg("tankCount");
  const long requestedCount = tankCountText.toInt();
  if (requestedCount < 1 || requestedCount > 8 ||
      tankCountText != String(requestedCount)) {
    sendMessage(400, "Tank count must be a whole number from 1 to 8."); return;
  }
  const float height = server.arg("height").toFloat();
  const float capacity = server.arg("capacity").toFloat();
  if (!isfinite(height) || height < MIN_TANK_HEIGHT_CM || height > MAX_TANK_HEIGHT_CM ||
      !isfinite(capacity) || capacity < 1 || capacity > 100000) {
    sendMessage(400, "Tank height or capacity is outside the allowed range."); return;
  }
  tankHeightCm = height;
  tankCapacityLitres = capacity;
  tankSetConfiguredCount((uint8_t)requestedCount);
  saveTankSettings();
  if (sensorReadingValid && remoteConnected) calculateWaterLevel(distanceCm);
  sendMessage(200, "Tank installation settings saved.");
}

// Everyday Settings tab: intentionally separate from administrator calibration.
// Restricted to ON/OFF percentages and manual override duration only.
void handleOperatingSettings() {
  // This narrowly scoped local Settings route intentionally does not need
  // the admin password. A custom header blocks ordinary cross-site HTML
  // form submissions and cross-origin fetch without a successful preflight.
  if (!server.hasHeader("X-SmartTank-Settings") ||
      server.header("X-SmartTank-Settings") != "1") {
    sendMessage(403, "Open SmartTank Settings to change operating limits.");
    return;
  }
  if (!server.hasArg("revision")) {
    sendMessage(428, "Settings revision required. Reload the Settings tab."); return;
  }
  const String expectedText = server.arg("revision");
  char* revisionEnd = nullptr;
  const unsigned long expectedRevision = strtoul(expectedText.c_str(), &revisionEnd, 10);
  if (expectedText.length() == 0 || revisionEnd == expectedText.c_str() ||
      *revisionEnd != '\0' || expectedRevision != tankSettingsRevision()) {
    sendMessage(409, "Settings changed on the TFT or another browser. Reload before saving."); return;
  }
  if (!server.hasArg("on") || !server.hasArg("off") || !server.hasArg("minutes")) {
    sendMessage(400, "Auto thresholds and override minutes are required."); return;
  }
  const String onText = server.arg("on");
  const String offText = server.arg("off");
  const String minText = server.arg("minutes");
  char *end = nullptr;
  const float onLevel = strtof(onText.c_str(), &end);
  if (end == onText.c_str() || *end != '\0') {
    sendMessage(400, "Invalid Auto ON percentage."); return;
  }
  const float offLevel = strtof(offText.c_str(), &end);
  if (end == offText.c_str() || *end != '\0') {
    sendMessage(400, "Invalid Auto OFF percentage."); return;
  }
  const long minutes = strtol(minText.c_str(), &end, 10);
  if (end == minText.c_str() || *end != '\0' ||
      minutes < (long)MIN_OVERRIDE_MINUTES || minutes > (long)MAX_OVERRIDE_MINUTES) {
    sendMessage(400, "Manual override duration must be 1-120 whole minutes."); return;
  }
  if (!isfinite(onLevel) || !isfinite(offLevel) ||
      onLevel < 0.0f || onLevel > 99.0f ||
      offLevel < 1.0f || offLevel > 100.0f ||
      offLevel - onLevel < 1.0f) {
    sendMessage(400, "OFF must be at least 1% above ON (0-99 / 1-100)."); return;
  }
  pumpAutoOnLevel = onLevel;
  pumpAutoOffLevel = offLevel;
  manualOverrideMinutes = (uint32_t)minutes;
  draftAutoOnLevel = pumpAutoOnLevel;
  draftAutoOffLevel = pumpAutoOffLevel;
  draftOverrideMinutes = manualOverrideMinutes;
  saveTankSettings();
  sendMessage(200, "Operating settings saved to SmartTank.");
}

void handleNetworkConfigGet() {
  // Read-only network configuration: never includes Wi-Fi credentials.
  String json = "{";

  json += "\"dhcp\":";
  json += wifiManagerUsesDHCP() ? "true" : "false";

  json += ",\"ip\":\"" + wifiManagerGetStaticIP() + "\"";
  json += ",\"gateway\":\"" + wifiManagerGetGateway() + "\"";
  json += ",\"subnet\":\"" + wifiManagerGetSubnet() + "\"";
  json += ",\"dns\":\"" + wifiManagerGetDNS() + "\"";
  String networkHost = wifiManagerGetHostname();
  if (networkHost.endsWith(".local")) networkHost.remove(networkHost.length() - 6);
  json += ",\"hostname\":\"" + networkHost + "\"";
  json += ",\"apip\":\"" + wifiManagerGetAPIP() + "\"";
  json += ",\"apsubnet\":\"" + wifiManagerGetAPSubnet() + "\"";

  json += "}";

  server.send(200, "application/json", json);
}

void handleNetworkConfigSave() {
  if (!localPortalActionAllowed()) return;
  const char* required[] = {
    "dhcp", "ip", "gateway", "subnet",
    "dns", "hostname", "apip", "apsubnet"
  };

  for (const char* key : required) {
    if (!server.hasArg(key)) {
      sendMessage(400, String("Missing field: ") + key);
      return;
    }
  }

  const bool useDhcp = server.arg("dhcp") == "1";

  String error;

  const bool saved = wifiManagerSaveNetworkConfig(
      useDhcp,
      server.arg("ip"),
      server.arg("gateway"),
      server.arg("subnet"),
      server.arg("dns"),
      server.arg("hostname"),
      server.arg("apip"),
      server.arg("apsubnet"),
      error
  );

  sendMessage(saved ? 200 : 400, error);
}


String escapeJson(const String& value) {
  String out; out.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); ++i) {
    unsigned char c = value[i];
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 32) {
      char temp[7];
      snprintf(temp, sizeof(temp), "\\u%04x", c);
      out += temp;
    } else out += (char)c;
  }
  return out;
}
void handleAdminStatus() {
  const bool ok = portalAuthIsAuthenticated(server);
  String json = "{\"authenticated\":";
  json += ok ? "true" : "false";
  json += ",\"mustChange\":";
  json += (ok && portalAuthMustChange()) ? "true" : "false";
  json += "}";
  server.send(200, "application/json", json);
}
void handleAdminLogin() {
  if (!server.hasArg("password")) {
    sendMessage(400, "Password required"); return;
  }
  String token;
  if (!portalAuthLogin(server.arg("password"), token)) {
    sendMessage(401, "Invalid password or temporary login lockout"); return;
  }
  server.sendHeader("Set-Cookie",
      "stsession=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=1800");
  String response = "{\"mustChange\":";
  response += portalAuthMustChange() ? "true" : "false";
  response += "}";
  server.send(200, "application/json", response);
}
void handleAdminChange() {
  if (!portalAuthSessionValid(server)) return;
  if (!server.hasArg("old") || !server.hasArg("next")) {
    sendMessage(400, "Current and new passwords required"); return;
  }
  if (!portalAuthChange(server.arg("old"), server.arg("next"))) {
    sendMessage(400, "Incorrect current password, or new password invalid (10-64 characters)"); return;
  }
  sendMessage(200, "Administrator password updated");
}
void handleAdminLogout() {
  if (!portalAuthSessionValid(server)) return;
  portalAuthLogout();
  server.sendHeader("Set-Cookie", "stsession=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
  sendMessage(200, "Logged out");
}
// Restricted testing control: never expose this as a public Settings action.
void handleAdminPumpPolicyGet() {
  if (!portalAuthCheck(server)) return;
  String json = "{";
  json += "\"noRise\":" + String(pumpNoRiseMinutes());
  json += ",\"first\":" + String(pumpRetryDelayMinutes(0));
  json += ",\"second\":" + String(pumpRetryDelayMinutes(1));
  json += ",\"third\":" + String(pumpRetryDelayMinutes(2));
  json += ",\"later\":" + String(pumpRetryDelayMinutes(3));
  json += "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}
void handleAdminPumpPolicySave() {
  if (!portalAuthCheck(server)) return;
  if (!server.hasHeader("X-SmartTank-Action") ||
      server.header("X-SmartTank-Action") != "1") {
    sendMessage(403, "Missing local action header"); return;
  }
  const char* names[] = {"noRise", "first", "second", "third", "later"};
  uint16_t values[5];
  for (int i=0; i<5; ++i) {
    if (!server.hasArg(names[i])) { sendMessage(400, "Missing policy field"); return; }
    const String field=server.arg(names[i]);
    if (field.isEmpty() || field.length()>4) {
      sendMessage(400, "Invalid safety minutes"); return;
    }
    for (unsigned j=0; j<field.length(); ++j) {
      if (field[j]<'0' || field[j]>'9') {
        sendMessage(400, "Minutes must be whole numbers"); return;
      }
    }
    const unsigned long v = strtoul(field.c_str(), nullptr, 10);
    const unsigned long maximum = i==0 ? 60UL : 1440UL;
    if (v<1 || v>maximum) { sendMessage(400, "Minutes outside allowed range"); return; }
    values[i] = (uint16_t)v;
  }
  if (!pumpSaveSafetyPolicy(values[0],values[1],values[2],values[3],values[4])) {
    sendMessage(500, "Unable to save safety policy to flash"); return;
  }
  sendMessage(200, "Safety policy saved. Active fill/retry deadlines remain unchanged.");
}
void handleDryRunTestGet() {
  if (!portalAuthCheck(server)) return;
  const bool active = dryRunTestActive();
  String json = "{\"active\":";
  json += active ? "true" : "false";
  json += ",\"remainingSeconds\":" + String(dryRunTestRemainingSeconds());
  json += ",\"limitSeconds\":3600}";
  server.send(200, "application/json", json);
}
void handleDryRunTestPost() {
  if (!portalAuthCheck(server)) return;
  if (!server.hasHeader("X-SmartTank-Action") ||
      server.header("X-SmartTank-Action") != "1") {
    sendMessage(403, "Missing local action header"); return;
  }
  if (!server.hasArg("enabled") ||
      (server.arg("enabled") != "1" && server.arg("enabled") != "0")) {
    sendMessage(400, "enabled must be 0 or 1"); return;
  }
  const bool enabled = server.arg("enabled") == "1";
  if (enabled && dryRunTestActive()) {
    sendMessage(409, "Test already active; cannot extend the current test window."); return;
  }
  dryRunTestSetEnabled(enabled);
  sendMessage(200, enabled
      ? "Dry-run rise detection bypassed for up to 60 minutes. Other interlocks remain active."
      : "Dry-run water-rise detection restored.");
}
void handleWifiScanStart() {
  if (!localPortalActionAllowed()) return;
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) {
    sendMessage(202, "Wi-Fi scan already running"); return;
  }
  WiFi.scanDelete();
  int scan = WiFi.scanNetworks(true, true, false, 120);
  if (scan == WIFI_SCAN_FAILED) {
    sendMessage(503, "Unable to start Wi-Fi scan"); return;
  }
  sendMessage(202, "Scanning");
}
void handleWifiScanResult() {
  int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) {
    server.send(200, "application/json", "{\"state\":\"scanning\",\"networks\":[]}"); return;
  }
  if (count == WIFI_SCAN_FAILED) {
    server.send(200, "application/json", "{\"state\":\"idle\",\"networks\":[]}"); return;
  }
  String json = "{\"state\":\"done\",\"networks\":[";
  const int limit = count < 25 ? count : 25;
  for (int i = 0; i < limit; ++i) {
    if (i) json += ",";
    json += "{\"ssid\":\"" + escapeJson(WiFi.SSID(i)) + "\"";
    json += ",\"rssi\":" + String(WiFi.RSSI(i));
    json += ",\"secured\":";
    json += WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true";
    json += "}";
  }
  json += "]}";
  server.send(200, "application/json", json);
  WiFi.scanDelete();
}
bool parseClock(const String& value, uint8_t& h, uint8_t& m) {
  if (value.length() != 5 || value[2] != ':' ||
      !isDigit(value[0]) || !isDigit(value[1]) ||
      !isDigit(value[3]) || !isDigit(value[4])) return false;
  int hh = (value[0] - '0') * 10 + value[1] - '0';
  int mm = (value[3] - '0') * 10 + value[4] - '0';
  if (hh > 23 || mm > 59) return false;
  h = hh; m = mm; return true;
}
void handleDisplayGet() {
  // Read-only settings are visible without admin login.
  const SleepWindow& sw = sleepWindow();
  char start[6], end[6];
  snprintf(start, sizeof(start), "%02u:%02u", sw.startHour, sw.startMinute);
  snprintf(end, sizeof(end), "%02u:%02u", sw.endHour, sw.endMinute);
  String j = "{\"rotation\":" + String(displayRotation());
  j += ",\"theme\":" + String(themeIndex());
  j += ",\"timeout\":" + String(displayGetTimeoutSeconds());
  j += ",\"dim\":" + String(displayGetDimStep());
  j += ",\"brightness\":" + String(displayBrightnessPercent());
  j += ",\"buzzer\":" + String(buzzerVolume());
  j += ",\"sleepEnabled\":" + String(sw.enabled ? "true" : "false");
  j += ",\"sleepStart\":\"" + String(start) + "\"";
  j += ",\"sleepEnd\":\"" + String(end) + "\"}";
  server.send(200, "application/json", j);
}
void handleDisplaySave() {
  if (!localPortalActionAllowed()) return;
  const char* required[] = {
      "rotation","theme","timeout","dim","brightness","buzzer",
      "sleepStart","sleepEnd","sleepEnabled"};
  for (const char* key : required)
    if (!server.hasArg(key)) { sendMessage(400, String("Missing ") + key); return; }
  int rotation = server.arg("rotation").toInt();
  int theme = server.arg("theme").toInt();
  int timeout = server.arg("timeout").toInt();
  int dim = server.arg("dim").toInt();
  int brightness = server.arg("brightness").toInt();
  int buzz = server.arg("buzzer").toInt();
  uint8_t sh, sm, eh, em;
  if (rotation < 0 || rotation > 3 || theme < 0 || theme >= themeCount()
      || timeout < 0 || timeout > 600 || (dim != 10 && dim != 15 && dim != 20)
      || brightness < 40 || brightness > 100 || brightness % 10 != 0
      || buzz < 0 || buzz > 3
      || !parseClock(server.arg("sleepStart"), sh, sm)
      || !parseClock(server.arg("sleepEnd"), eh, em)) {
    sendMessage(400, "Invalid display settings"); return;
  }
  if (!displaySetRotation(rotation)) {
    sendMessage(500, "Unable to resize display sprite; no settings changed"); return;
  }
  themeSet(theme);
  displaySetTimeoutSeconds(timeout);
  displaySetDimStep(dim);
  // Do not force the backlight ON during a configured sleep window.
  if (!inSleepWindow()) {
    int delta = ((int)brightness - (int)displayBrightnessPercent()) / 10;
    for (int i = 0; i < abs(delta); ++i)
      displayAdjustBrightness(delta > 0 ? 1 : -1);
  }
  buzzerSetVolume(buzz);
  SleepWindow& sw = sleepWindow();
  sw.startHour = sh; sw.startMinute = sm;
  sw.endHour = eh; sw.endMinute = em;
  sw.enabled = server.arg("sleepEnabled") == "1";
  prefsSaveSleep();
  sendMessage(200, "Display settings saved");
}
void handleLocationGet() {
  // Read-only settings are visible without admin login.
  Preferences p;
  if (!p.begin("weather-loc", true)) { sendMessage(500, "Preferences unavailable"); return; }
  String city = p.getString("city", "");
  String country = p.getString("country", "");
  float lat = p.getFloat("lat", 0);
  float lon = p.getFloat("lon", 0);
  String tz = p.getString("tz", "");
  p.end();
  String j = "{\"city\":\"" + escapeJson(city) + "\"";
  j += ",\"country\":\"" + escapeJson(country) + "\"";
  j += ",\"lat\":" + String(lat, 5);
  j += ",\"lon\":" + String(lon, 5);
  j += ",\"tz\":\"" + escapeJson(tz) + "\"";
  j += ",\"offset\":" + String(timeGetTimezoneMinutes());
  j += ",\"ntp\":\"" + escapeJson(timeGetNtpServer()) + "\"}";
  server.send(200, "application/json", j);
}
void handleWeatherStatus() {
  const WeatherSnapshot w = weatherServiceSnapshot();
  String j = "{";
  j += "\"valid\":" + String(w.valid ? "true" : "false");
  j += ",\"temperatureC\":" + String(w.temperatureC, 1);
  j += ",\"weatherCode\":" + String(w.weatherCode);
  j += ",\"city\":\"" + escapeJson(String(w.city)) + "\"";
  j += ",\"status\":\"" + escapeJson(String(w.status)) + "\"";
  j += ",\"ageSeconds\":" + String(w.valid ? (millis() - w.updatedAtMs) / 1000UL : 0);
  j += "}";
  server.send(200, "application/json", j);
}
void handleWeatherPortalSync() {
  // Informational weather only, validated against the stored city coordinates.
  // Never changes sensor values, NTP, pump state or other control settings.
  if (!server.hasArg("lat") || !server.hasArg("lon") ||
      !server.hasArg("temperature") || !server.hasArg("code")) {
    sendMessage(400, "Weather fields missing"); return;
  }
  const float lat = server.arg("lat").toFloat();
  const float lon = server.arg("lon").toFloat();
  const float temperature = server.arg("temperature").toFloat();
  const int code = server.arg("code").toInt();
  if (!weatherServiceAcceptPortal(lat, lon, temperature, code)) {
    sendMessage(400, "Weather/location mismatch"); return;
  }
  sendMessage(200, "Weather synced to TFT");
}

void handleLocationSave() {
  if (!localPortalActionAllowed()) return;
  const char* required[] = {"city","country","lat","lon","tz","offset","ntp"};
  for (const char* key : required)
    if (!server.hasArg(key)) { sendMessage(400, String("Missing ") + key); return; }
  String city = server.arg("city"), country = server.arg("country");
  String tz = server.arg("tz"), ntp = server.arg("ntp");
  float lat = server.arg("lat").toFloat(), lon = server.arg("lon").toFloat();
  int offset = server.arg("offset").toInt();
  if (city.length() == 0 || city.length() > 64 ||
      country.length() == 0 || country.length() > 64 ||
      tz.length() == 0 || tz.length() > 64 ||
      ntp.length() == 0 || ntp.length() > 100 ||
      !isfinite(lat) || !isfinite(lon) || lat < -90 || lat > 90 ||
      lon < -180 || lon > 180 || offset < -720 || offset > 840) {
    sendMessage(400, "Invalid city or time settings"); return;
  }
  Preferences p;
  if (!p.begin("weather-loc", false)) { sendMessage(500, "Preferences unavailable"); return; }
  p.putString("city", city);
  p.putString("country", country);
  p.putFloat("lat", lat);
  p.putFloat("lon", lon);
  p.putString("tz", tz);
  p.end();
  timeSetTimezoneMinutes(offset);
  timeSetNtpServer(ntp);
  sendMessage(200, "Location and NTP settings saved");
}

void handleSaveWiFi() {
  if (!localPortalActionAllowed()) return;
  if (!server.hasArg("ssid")) { sendMessage(400, "Wi-Fi SSID is required."); return; }
  String ssid = server.arg("ssid");
  String password = server.arg("password");
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32 || password.length() > 63) {
    sendMessage(400, "Invalid Wi-Fi credentials."); return;
  }
  sendMessage(200, "Credentials saved. SmartTank is connecting; this page may move to your router network.");
  wifiManagerSaveCredentials(ssid, password);
}
}

void webPortalConfigure() {
  if (portalConfigured) return;
  portalAuthBegin();
  // No format-on-failure: keep existing NVS and flash data intact.
  brandFsReady = LittleFS.begin(false);
  if (!brandFsReady) Serial.println("[Portal] LittleFS unavailable; logo falls back to ST.");
  const char* headers[] = {"Cookie", "X-SmartTank-Settings", "X-SmartTank-Control", "X-SmartTank-Action"};
  server.collectHeaders(headers, 4);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/logo.png", HTTP_GET, [](){ handleBrandAsset("/logo.png", "image/png"); });
  server.on("/favicon.png", HTTP_GET, [](){ handleBrandAsset("/favicon.png", "image/png"); });
  server.on("/api/admin/status", HTTP_GET, handleAdminStatus);
  server.on("/api/admin/login", HTTP_POST, handleAdminLogin);
  server.on("/api/admin/change", HTTP_POST, handleAdminChange);
  server.on("/api/admin/logout", HTTP_POST, handleAdminLogout);
  server.on("/api/admin/dry-run-test", HTTP_GET, handleDryRunTestGet);
  server.on("/api/admin/pump-policy", HTTP_GET, handleAdminPumpPolicyGet);
  server.on("/api/admin/pump-policy", HTTP_POST, handleAdminPumpPolicySave);
  server.on("/api/admin/radio-diagnostics", HTTP_GET, handleAdminRadioDiagnostics);
  server.on("/api/admin/lora-security", HTTP_GET, handleAdminLoraSecurity);
  server.on("/api/admin/dry-run-test", HTTP_POST, handleDryRunTestPost);
  server.on("/api/wifi/scan", HTTP_POST, handleWifiScanStart);
  server.on("/api/wifi/scan", HTTP_GET, handleWifiScanResult);
  server.on("/api/display", HTTP_GET, handleDisplayGet);
  server.on("/api/display", HTTP_POST, handleDisplaySave);
  server.on("/api/location", HTTP_GET, handleLocationGet);
  server.on("/api/weather", HTTP_GET, handleWeatherStatus);
  server.on("/api/weather/sync", HTTP_POST, handleWeatherPortalSync);
  server.on("/api/location", HTTP_POST, handleLocationSave);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/system/info", HTTP_GET, handleSystemInfo);
  server.on("/api/system/retry", HTTP_POST, handleRetrySchedule);
  server.on("/api/system/mode", HTTP_POST, handleManagementModeSave);
  server.on("/api/scheduler", HTTP_GET, handleSchedulerGet);
  server.on("/api/scheduler", HTTP_POST, handleSchedulerSave);
  server.on("/api/system/action", HTTP_POST, handleSystemAction);
  server.on("/api/system/factory-reset", HTTP_POST, handleFactoryReset);
  server.on("/api/pump/start", HTTP_POST, handlePumpStart);
  server.on("/api/pump/stop", HTTP_POST, handlePumpStop);
  server.on("/api/auto", HTTP_POST, handleAutoMode);
  server.on("/api/settings", HTTP_POST, handleSettings);
  server.on("/api/branding", HTTP_POST, handleBrandingSave);
  server.on("/api/operating-settings", HTTP_POST, handleOperatingSettings);
  server.on(
    "/api/network-config",
    HTTP_GET,
    handleNetworkConfigGet
);

server.on(
    "/api/network-config",
    HTTP_POST,
    handleNetworkConfigSave
);
  server.on("/save", HTTP_POST, handleSaveWiFi);
  server.on("/generate_204", HTTP_GET, handleRoot);
  server.on("/gen_204", HTTP_GET, handleRoot);
  server.on("/hotspot-detect.html", HTTP_GET, handleRoot);
  server.on("/connecttest.txt", HTTP_GET, handleRoot);
  server.on("/ncsi.txt", HTTP_GET, handleRoot);
  server.onNotFound([]() {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  });
  portalConfigured = true;
}

void webPortalStart(const IPAddress& apAddress) {
  if (!portalStarted) {
    server.begin();
    portalStarted = true;
  }
  if (!dnsStarted) {
    dnsServer.start(DNS_PORT, "*", apAddress);
    dnsStarted = true;
  }
  Serial.println("SmartTank web dashboard ready");
}

void webPortalStop() {
  // Only stop captive DNS. Do NOT stop HTTP: the dashboard remains
  // reachable through the home-router IP after the setup AP is closed.
  if (dnsStarted) {
    dnsServer.stop();
    dnsStarted = false;
  }
}

void webPortalHandleClient() {
  if (!portalStarted) return;
  if (dnsStarted) dnsServer.processNextRequest();
  server.handleClient();
}
