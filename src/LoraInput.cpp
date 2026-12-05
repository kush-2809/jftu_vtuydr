#include <Arduino.h>
#include <SPI.h>
#include <LoRa.h>
#include <math.h>
#include "SmartTankState.h"
#include "TankSettings.h"
#include "FeatureControl.h"
#include "SecureLoRaCrypto.h"
#include "SecureLoRaProvision.h"

// ESP32-S3 LoRa pinout is unchanged.
#define LORA_SCK 14
#define LORA_MISO 13
#define LORA_MOSI 15
#define LORA_CS 16
#define LORA_RST 17
#define LORA_DIO0 18
#define LORA_FREQUENCY 433E6

static SPIClass loraSPI(FSPI);
uint32_t loraDisconnectCount=0;
uint32_t loraReconnectCount=0;
uint32_t loraLastValidPacketNumber=0;
float loraLastValidDistanceCm=0.0f;
uint8_t loraLastPacketKind=0;
uint32_t loraLastValidMillis=0;
uint32_t loraAuthFailures=0;
uint32_t loraReplayDrops=0;
static bool linkWasOnline=false;
static bool linkHasEverBeenOnline=false;
static uint8_t challenge[SecureLoRa::CHALLENGE_SIZE]={};
static uint8_t acceptedBootId[8]={};
static bool sessionEstablished=false;
static uint32_t lastSequence=0;
static uint32_t challengeLastSent=0;
static uint32_t keyRevisionSeen=0;

static void resetSecureSession() {
  SecureLoRa::randomBytes(challenge,sizeof(challenge));
  memset(acceptedBootId,0,sizeof(acceptedBootId));
  lastSequence=0;
  sessionEstablished=false;
  challengeLastSent=0;
  lastPacketMillis=0;
  remoteConnected=false;
  sensorReadingValid=false;
  waterLevelValid=false;
}
static void challengeRemote() {
  if(!loraInitialized || !featureLoraEnabled() || !securePairReady() ||
      sessionEstablished) return;
  const uint32_t now=millis();
  if(challengeLastSent && (uint32_t)(now-challengeLastSent)<3000UL) return;
  challengeLastSent=now?now:1;
  uint8_t frame[SecureLoRa::CHALLENGE_FRAME_SIZE];
  if(!SecureLoRa::makeChallenge(securePairKey(),challenge,frame)) return;
  if(LoRa.beginPacket()!=1) return;
  LoRa.write(frame,sizeof(frame));
  if(LoRa.endPacket()!=1)
    Serial.println("[LoRa SEC] Session challenge transmission failed");
}
void initializeLoRa() {
  if(!featureLoraEnabled()) {
    loraInitialized=false;resetSecureSession();return;
  }
  loraSPI.begin(LORA_SCK,LORA_MISO,LORA_MOSI,LORA_CS);
  LoRa.setSPI(loraSPI);
  LoRa.setPins(LORA_CS,LORA_RST,LORA_DIO0);
  if(!LoRa.begin(LORA_FREQUENCY)) {
    Serial.println("ERROR: LoRa initialization failed");
    loraInitialized=false;resetSecureSession();return;
  }
  LoRa.setSpreadingFactor(7);
  LoRa.setSignalBandwidth(125E3);
  LoRa.setCodingRate4(5);
  LoRa.setSyncWord(0x12);
  LoRa.enableCrc();
  loraInitialized=true;
  keyRevisionSeen=securePairRevision();
  resetSecureSession();
  Serial.println("[LoRa SEC] Encrypted-only receiver ready; plaintext DIST packets rejected");
}
void receiveSensorData() {
  if(!featureLoraEnabled()||!loraInitialized) return;
  if(keyRevisionSeen!=securePairRevision()) {
    keyRevisionSeen=securePairRevision();
    resetSecureSession();
    linkWasOnline=false;
  }
  challengeRemote();
  const int packetSize=LoRa.parsePacket();
  if(packetSize<=0) return;
  uint8_t frame[SecureLoRa::DATA_FRAME_SIZE];
  if(packetSize!=(int)sizeof(frame)) {
    while(LoRa.available()) LoRa.read();
    ++loraAuthFailures;
    return; // Never count plaintext/untrusted packets as connected.
  }
  if(LoRa.readBytes((char*)frame,sizeof(frame))!=sizeof(frame)) {
    ++loraAuthFailures;return;
  }
  if(!securePairReady()) {++loraAuthFailures;return;}
  uint32_t seq=0;bool valid=false;int32_t tenthsCm=0;
  if(!SecureLoRa::decrypt(securePairKey(),challenge,frame,seq,valid,tenthsCm)) {
    ++loraAuthFailures;
    return;
  }
  // Lock the authenticated remote boot identity for this challenge.
  // A different sender/reboot requires a fresh controller challenge,
  // rather than letting an attacker replay an older boot's data.
  if(sessionEstablished) {
    if(memcmp(acceptedBootId,frame+4,sizeof(acceptedBootId))!=0 ||
       seq<=lastSequence) {
      ++loraReplayDrops;return;
    }
  } else {
    memcpy(acceptedBootId,frame+4,sizeof(acceptedBootId));
    sessionEstablished=true;
  }
  lastSequence=seq;
  // This is the ONLY path allowed to change link freshness.
  lastRSSI=LoRa.packetRssi();
  lastSNR=LoRa.packetSnr();
  lastPacketMillis=millis();
  if(!linkWasOnline) {
    if(linkHasEverBeenOnline) ++loraReconnectCount;
    linkHasEverBeenOnline=true;linkWasOnline=true;
  }
  remoteConnected=true;
  ++packetsReceived;
  if(!valid) {
    loraLastPacketKind=2;
    sensorReadingValid=false;waterLevelValid=false;
    ++sensorErrors;
    return;
  }
  if(tenthsCm<=0 || tenthsCm>100000) {
    ++invalidPackets;
    loraLastPacketKind=3;
    sensorReadingValid=false;waterLevelValid=false;
    return;
  }
  distanceCm=(float)tenthsCm/10.0f;
  sensorReadingValid=true;
  calculateWaterLevel(distanceCm);
  if(!waterLevelValid) {
    ++sensorErrors;loraLastPacketKind=2;
    sensorReadingValid=false;return;
  }
  loraLastPacketKind=1;
  loraLastValidDistanceCm=distanceCm;
  loraLastValidMillis=lastPacketMillis;
  loraLastValidPacketNumber=packetsReceived;
}
void updateConnectionStatus() {
  remoteConnected=featureLoraEnabled()&&securePairReady()&&
      lastPacketMillis!=0 &&
      (uint32_t)(millis()-lastPacketMillis)<REMOTE_TIMEOUT;
  if(!remoteConnected) {
    if(linkWasOnline) {
      ++loraDisconnectCount;
      linkWasOnline=false;
      Serial.printf("[LoRa SEC] Authenticated link timed out (%lu)\n",
                    (unsigned long)loraDisconnectCount);
      // A fresh random challenge makes previously captured packets unusable.
      resetSecureSession();
    }
    sensorReadingValid=false;waterLevelValid=false;
  }
}
void setLoraReceiverEnabled(bool enabled) {
  featureSetLoraEnabled(enabled);
  if(!enabled) {
    if(loraInitialized) LoRa.sleep();
    loraInitialized=false;
    lastPacketMillis=0;linkWasOnline=false;
    linkHasEverBeenOnline=false;
    resetSecureSession();
    Serial.println("LoRa receiver disabled from admin configuration");
  }else initializeLoRa();
}
