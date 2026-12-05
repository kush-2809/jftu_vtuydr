#include <Arduino.h>
#include <SPI.h>
#include <LoRa.h>
#include <Preferences.h>
#include <math.h>
#include "SecureLoRaCrypto.h"

// ESP32 DevKit V1 / AJ-SR04M MODE 1 - original pins preserved.
#define LORA_SCK 18
#define LORA_MISO 19
#define LORA_MOSI 23
#define LORA_CS 5
#define LORA_RST 14
#define LORA_DIO0 2
#define LORA_FREQUENCY 433E6
#define TRIG_PIN 27
#define ECHO_PIN 26
#define US_LED_PIN 4

static constexpr int NUM_SAMPLES=5;
static constexpr uint32_t SENSOR_CYCLE_INTERVAL=2000UL;
static uint8_t pairKey[SecureLoRa::KEY_SIZE]={};
static bool paired=false,radioReady=false,sessionReady=false;
static uint8_t sessionChallenge[SecureLoRa::CHALLENGE_SIZE]={};
static uint8_t bootIdentity[8]={};
// Reserve 4096 unique per-session IDs in NVS, then consume them in RAM.
// A power cut skips unused IDs but can never repeat one; no per-packet writes.
static uint64_t nextSessionId=0, reservedEnd=0;
static bool rotateSessionId() {
  if(nextSessionId>=reservedEnd) {
    Preferences p;
    if(!p.begin("lora-session",false)) return false;
    const uint64_t start=p.getULong64("next",1);
    if(start==0 || start>UINT64_MAX-4096ULL) {p.end();return false;}
    const uint64_t end=start+4096ULL;
    const size_t bytes=p.putULong64("next",end);
    const bool verified=bytes==sizeof(uint64_t) && p.getULong64("next",0)==end;
    p.end();
    if(!verified) return false;
    nextSessionId=start;
    reservedEnd=end;
  }
  const uint64_t sid=nextSessionId++;
  for(uint8_t i=0;i<8;++i)
    bootIdentity[i]=(uint8_t)(sid >> (56-8*i));
  return true;
}
static uint32_t sequence=0,lastCycle=0;
static uint32_t packetsSent=0,sensorFailures=0,challengeAuthFailures=0;
static String serialCommand;

static void status() {
  Serial.println(paired ?
    "[PAIR] Remote paired: "+SecureLoRa::fingerprint(pairKey) :
    "[PAIR] Remote UNPAIRED, all telemetry transmission disabled");
  Serial.printf("[RADIO] session=%s sent=%lu sensorErrors=%lu challengeRejects=%lu\n",
    sessionReady?"ACTIVE":"WAITING",
    (unsigned long)packetsSent,(unsigned long)sensorFailures,
    (unsigned long)challengeAuthFailures);
}
static void provision(const String& command) {
  if(command=="PAIR HELP") {
    Serial.println("PAIR SET <64HEX> | PAIR STATUS | PAIR ERASE YES");
    Serial.println("Get the 64-character key from the CONTROLLER USB: PAIR NEW");
  }else if(command=="PAIR STATUS") {
    status();
  }else if(command=="PAIR ERASE YES") {
    Preferences p;
    if(p.begin("lora-pair",false)) {
      p.remove("key");p.end();
      memset(pairKey,0,sizeof(pairKey));
      paired=false;sessionReady=false;
      Serial.println("[PAIR] Remote key erased; radio sends NO data");
    }
  }else if(command.startsWith("PAIR SET ")) {
    uint8_t proposed[SecureLoRa::KEY_SIZE]={};
    const String hex=command.substring(9);
    if(!SecureLoRa::parseKey(hex,proposed)) {
      Serial.println("[PAIR] Must supply EXACTLY 64 hex characters");
      return;
    }
    Preferences p;
    if(!p.begin("lora-pair",false)) {
      Serial.println("[PAIR] Cannot open NVS");return;
    }
    const size_t saved=p.putBytes("key",proposed,sizeof(proposed));
    p.end();
    if(saved!=sizeof(proposed)) {
      Serial.println("[PAIR] Key write failed");return;
    }
    memcpy(pairKey,proposed,sizeof(proposed));
    memset(proposed,0,sizeof(proposed));
    paired=true;sessionReady=false;sequence=0;
    SecureLoRa::randomBytes(bootIdentity,sizeof(bootIdentity));
    Serial.println("[PAIR] Remote paired. Fingerprint: "+SecureLoRa::fingerprint(pairKey));
    Serial.println("[PAIR] Waiting for authenticated challenge from controller");
  }else if(command.startsWith("PAIR")) {
    Serial.println("[PAIR] Unknown command. PAIR HELP");
  }
}
static void pollUsb() {
  uint8_t maxBytes=64;
  while(Serial.available()&&maxBytes--) {
    char ch=(char)Serial.read();
    if(ch=='\n'||ch=='\r') {
      serialCommand.trim();
      if(serialCommand.length())provision(serialCommand);
      serialCommand="";
    }else if(ch>=32&&ch<=126&&serialCommand.length()<100)
      serialCommand+=ch;
  }
}
static void pollChallenge() {
  if(!radioReady) return;
  const int size=LoRa.parsePacket();
  if(size<=0) return;
  uint8_t frame[SecureLoRa::CHALLENGE_FRAME_SIZE];
  if(size!=(int)sizeof(frame)) {
    while(LoRa.available())LoRa.read();
    return; // Ignore data packets and unrelated LoRa traffic.
  }
  if(LoRa.readBytes((char*)frame,sizeof(frame))!=sizeof(frame)) return;
  if(!paired) return;
  uint8_t next[SecureLoRa::CHALLENGE_SIZE];
  if(!SecureLoRa::verifyChallenge(pairKey,frame,next)) {
    ++challengeAuthFailures;return;
  }
  if(!sessionReady || memcmp(next,sessionChallenge,sizeof(next))!=0) {
    memcpy(sessionChallenge,next,sizeof(next));
    // Every accepted NEW challenge receives a new random remote identity.
    // This prevents AES-GCM nonce/key reuse even if a previously seen
    // controller challenge is replayed against this remote.
    if(!rotateSessionId()) {
      sessionReady=false;
      Serial.println("[LoRa SEC] NVS session reservation failed: radio TX blocked");
      return;
    }
    sequence=0;
    sessionReady=true;
    Serial.println("[LoRa SEC] Authenticated new controller session");
  }
}
static void sortValues(float* values,int count) {
  for(int i=0;i<count-1;i++)
    for(int j=0;j<count-i-1;j++)
      if(values[j]>values[j+1]) {
        float t=values[j];values[j]=values[j+1];values[j+1]=t;
      }
}
static bool readSensorFrame(float& cm) {
  digitalWrite(TRIG_PIN,LOW);delayMicroseconds(2);
  digitalWrite(TRIG_PIN,HIGH);delayMicroseconds(10);
  digitalWrite(TRIG_PIN,LOW);
  const long echo=pulseIn(ECHO_PIN,HIGH,30000);
  if(echo==0) return false;
  cm=(echo*0.034f)/2.0f;
  return isfinite(cm) && cm>0.0f && cm<=10000.0f;
}
static void measureAndTransmit() {
  float values[NUM_SAMPLES];
  int count=0;
  for(int i=0;i<NUM_SAMPLES;i++) {
    float cm=0.0f;
    if(readSensorFrame(cm)) values[count++]=cm;
    delay(60);
  }
  const bool valid=count>0;
  float median=0;
  if(valid) {
    sortValues(values,count);
    median=values[count/2];
  }else{
    ++sensorFailures;
  }
  if(!radioReady || !paired || !sessionReady) return;
  // The AES-256-GCM key is derived from the USB secret + controller
  // challenge + this boot's independent random ID; counter is per session.
  if(sequence==UINT32_MAX) {
    sessionReady=false;
    Serial.println("[LoRa SEC] Sequence exhausted; awaiting new challenge");
    return;
  }
  uint8_t packet[SecureLoRa::DATA_FRAME_SIZE];
  const int32_t deciCm=valid?(int32_t)lroundf(median*10.0f):0;
  if(!SecureLoRa::encrypt(pairKey,sessionChallenge,bootIdentity,
                         ++sequence,valid,deciCm,packet)) {
    Serial.println("[LoRa SEC] Encryption failed; packet dropped");
    return;
  }
  digitalWrite(US_LED_PIN,HIGH);
  if(LoRa.beginPacket()==1) {
    LoRa.write(packet,sizeof(packet));
    if(LoRa.endPacket()==1) {
      ++packetsSent;
      if(valid)Serial.printf("[LoRa SEC] Encrypted distance %.1f cm seq=%lu\n",
                            median,(unsigned long)sequence);
      else Serial.println("[LoRa SEC] Encrypted DIST:ERR");
    }
  }
  digitalWrite(US_LED_PIN,LOW);
}
void setup() {
  Serial.begin(115200);delay(500);
  Serial.println("SMARTTANK REMOTE - ENCRYPTED TELEMETRY V1");
  pinMode(US_LED_PIN,OUTPUT);digitalWrite(US_LED_PIN,LOW);
  pinMode(TRIG_PIN,OUTPUT);pinMode(ECHO_PIN,INPUT);
  digitalWrite(TRIG_PIN,LOW);
  Preferences p;
  if(p.begin("lora-pair",true)) {
    if(p.getBytesLength("key")==sizeof(pairKey))
      paired=p.getBytes("key",pairKey,sizeof(pairKey))==sizeof(pairKey);
    p.end();
  }
  SPI.begin(LORA_SCK,LORA_MISO,LORA_MOSI,LORA_CS);
  LoRa.setPins(LORA_CS,LORA_RST,LORA_DIO0);
  radioReady=LoRa.begin(LORA_FREQUENCY);
  if(radioReady) {
    LoRa.setSpreadingFactor(7);
    LoRa.setSignalBandwidth(125E3);
    LoRa.setCodingRate4(5);
    LoRa.setSyncWord(0x12);
    LoRa.enableCrc();
  } else Serial.println("[RADIO] LoRa initialization FAILED");
  status();
  Serial.println("[PAIR] First setup: PAIR SET <key from controller USB>");
}
void loop() {
  pollUsb();
  pollChallenge();
  if((uint32_t)(millis()-lastCycle)>=SENSOR_CYCLE_INTERVAL) {
    lastCycle=millis();
    measureAndTransmit();
  }
}
