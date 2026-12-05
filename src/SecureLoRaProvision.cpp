#include "SecureLoRaProvision.h"
#include "SecureLoRaCrypto.h"
#include <Preferences.h>
#include <string.h>

namespace {
uint8_t key[SecureLoRa::KEY_SIZE]={};
bool paired=false;
uint32_t revision=1;
String command;
void replaceKey(const uint8_t newKey[SecureLoRa::KEY_SIZE]) {
  // Key replacement deliberately requires local physical USB access.
  Preferences p;
  if(!p.begin("lora-pair",false)) {
    Serial.println("[PAIR] NVS unavailable; key NOT changed");return;
  }
  const size_t count=p.putBytes("key",newKey,SecureLoRa::KEY_SIZE);
  p.end();
  if(count!=SecureLoRa::KEY_SIZE) {
    Serial.println("[PAIR] Flash write failed; key NOT activated");return;
  }
  memcpy(key,newKey,sizeof(key));
  paired=true; ++revision;
  Serial.println("[PAIR] Controller key stored. Fingerprint: "+SecureLoRa::fingerprint(key));
}
void execute(const String& line) {
  if(line=="PAIR HELP") {
    Serial.println("[PAIR] PAIR NEW | PAIR STATUS | PAIR ERASE YES | PAIR HELP");
    Serial.println("[PAIR] NEW prints a one-time key to this USB console only.");
    Serial.println("[PAIR] Copy that key into the matching remote using PAIR SET <64HEX>.");
  }else if(line=="PAIR STATUS") {
    Serial.println(paired ?
       "[PAIR] Controller paired: "+SecureLoRa::fingerprint(key) :
       "[PAIR] Controller UNPAIRED: LoRa telemetry refused");
  }else if(line=="PAIR NEW") {
    uint8_t created[SecureLoRa::KEY_SIZE];
    SecureLoRa::randomBytes(created,sizeof(created));
    replaceKey(created);
    if(paired && memcmp(key,created,sizeof(key))==0) {
      char hex[SecureLoRa::KEY_SIZE*2+1];
      SecureLoRa::hexEncode(created,sizeof(created),hex);
      Serial.println("[PAIR] ONE-TIME USB KEY (DO NOT SHARE):");
      Serial.println(hex);
      Serial.println("[PAIR] Set it on ONE remote: PAIR SET <64HEX>");
    }
    memset(created,0,sizeof(created));
  }else if(line=="PAIR ERASE YES") {
    Preferences p;
    if(p.begin("lora-pair",false)) {
      p.remove("key");p.end();
      memset(key,0,sizeof(key));paired=false;++revision;
      Serial.println("[PAIR] Key erased; telemetry disabled");
    }
  }else if(line.startsWith("PAIR")) {
    Serial.println("[PAIR] Unknown command; type PAIR HELP");
  }
}
}
void securePairInit() {
  Preferences p;
  if(p.begin("lora-pair",true)) {
    if(p.getBytesLength("key")==SecureLoRa::KEY_SIZE) {
      paired=p.getBytes("key",key,sizeof(key))==sizeof(key);
    }
    p.end();
  }
  if(paired)
    Serial.println("[PAIR] Encrypted LoRa enabled: "+SecureLoRa::fingerprint(key));
  else
    Serial.println("[PAIR] No key. Connect USB and send PAIR NEW. All LoRa data rejected.");
}
void securePairTick() {
  // Avoid a single long or malformed console line exhausting heap.
  uint8_t limit=64;
  while(Serial.available() && limit--) {
    const char c=(char)Serial.read();
    if(c=='\n'||c=='\r') {
      command.trim();
      if(command.length())execute(command);
      command="";
    }else if(c>=32 && c<=126 && command.length()<100) command+=c;
  }
}
bool securePairReady() {return paired;}
const uint8_t* securePairKey() {return paired?key:nullptr;}
String securePairFingerprint() {return paired?SecureLoRa::fingerprint(key):String("UNPAIRED");}
uint32_t securePairRevision(){return revision;}
