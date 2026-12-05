#pragma once
// SmartTank LoRa secure protocol v1. Both boards MUST use this exact file.
// Provision a distinct 32-byte random secret per installation via USB Serial.
// No keys are sent over LoRa, HTTP, or included in the firmware image.
#include <Arduino.h>
#include <mbedtls/md.h>
#include <mbedtls/gcm.h>
#include <esp_system.h>
#include <string.h>

namespace SecureLoRa {
static constexpr size_t KEY_SIZE = 32;
static constexpr size_t CHALLENGE_SIZE = 16;
static constexpr size_t CHALLENGE_FRAME_SIZE = 36; // "STC1" + 16 challenge + 16 MAC
static constexpr size_t DATA_FRAME_SIZE = 37;      // "STD1" + boot ID 8 + seq 4 + 5 ciphertext + 16 tag
static constexpr uint8_t VERSION = 1;

inline void randomBytes(uint8_t* out, size_t len) { esp_fill_random(out, len); }
inline void hexEncode(const uint8_t* bytes, size_t len, char* output) {
  static const char HEX[] = "0123456789ABCDEF";
  for (size_t i=0; i<len; ++i) {
    output[i*2] = HEX[bytes[i] >> 4];
    output[i*2+1] = HEX[bytes[i] & 0x0f];
  }
  output[len*2] = 0;
}
inline int hexDigit(char c) {
  if(c>='0' && c<='9') return c-'0';
  if(c>='A' && c<='F') return c-'A'+10;
  if(c>='a' && c<='f') return c-'a'+10;
  return -1;
}
inline bool parseKey(const String& hex, uint8_t key[KEY_SIZE]) {
  if(hex.length()!=KEY_SIZE*2) return false;
  for(size_t i=0;i<KEY_SIZE;++i) {
    int hi=hexDigit(hex[i*2]), lo=hexDigit(hex[i*2+1]);
    if(hi<0||lo<0) return false;
    key[i]=(uint8_t)((hi<<4)|lo);
  }
  return true;
}
inline bool hmac(const uint8_t key[KEY_SIZE], const uint8_t* data,
                 size_t len, uint8_t out[32]) {
  const mbedtls_md_info_t* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  return md && mbedtls_md_hmac(md,key,KEY_SIZE,data,len,out)==0;
}
inline String fingerprint(const uint8_t key[KEY_SIZE]) {
  static const char label[]="SmartTank-pair-fingerprint-v1";
  uint8_t digest[32];
  if(!hmac(key,(const uint8_t*)label,sizeof(label)-1,digest)) return "ERROR";
  char hex[17]; hexEncode(digest,8,hex);
  return String(hex);
}
inline bool makeChallenge(const uint8_t key[KEY_SIZE],
                          const uint8_t challenge[CHALLENGE_SIZE],
                          uint8_t frame[CHALLENGE_FRAME_SIZE]) {
  memcpy(frame,"STC1",4);
  memcpy(frame+4,challenge,CHALLENGE_SIZE);
  uint8_t macInput[4+CHALLENGE_SIZE];
  memcpy(macInput,"SCTL",4);
  memcpy(macInput+4,challenge,CHALLENGE_SIZE);
  uint8_t mac[32];
  if(!hmac(key,macInput,sizeof(macInput),mac)) return false;
  memcpy(frame+20,mac,16);
  return true;
}
inline bool verifyChallenge(const uint8_t key[KEY_SIZE],
                            const uint8_t frame[CHALLENGE_FRAME_SIZE],
                            uint8_t challenge[CHALLENGE_SIZE]) {
  if(memcmp(frame,"STC1",4)!=0) return false;
  uint8_t expected[CHALLENGE_FRAME_SIZE];
  if(!makeChallenge(key,frame+4,expected)) return false;
  uint8_t diff=0;
  for(size_t i=20;i<CHALLENGE_FRAME_SIZE;++i) diff|=(expected[i]^frame[i]);
  if(diff) return false;
  memcpy(challenge,frame+4,CHALLENGE_SIZE);
  return true;
}
inline bool sessionKey(const uint8_t key[KEY_SIZE],
                       const uint8_t challenge[CHALLENGE_SIZE],
                       const uint8_t bootId[8], uint8_t out[KEY_SIZE]) {
  uint8_t context[4+CHALLENGE_SIZE+8];
  memcpy(context,"SDAT",4);
  memcpy(context+4,challenge,CHALLENGE_SIZE);
  memcpy(context+20,bootId,8);
  return hmac(key,context,sizeof(context),out);
}
inline void putSeq(uint8_t* out, uint32_t seq) {
  out[0]=(uint8_t)(seq>>24);out[1]=(uint8_t)(seq>>16);
  out[2]=(uint8_t)(seq>>8);out[3]=(uint8_t)seq;
}
inline uint32_t getSeq(const uint8_t* p) {
  return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|
         ((uint32_t)p[2]<<8)|p[3];
}
inline void makeNonce(uint32_t seq, uint8_t nonce[12]) {
  memcpy(nonce,"STND",4); // Unique within the session derived key.
  memset(nonce+4,0,4);
  putSeq(nonce+8,seq);
}
inline bool encrypt(const uint8_t key[KEY_SIZE],
                    const uint8_t challenge[CHALLENGE_SIZE],
                    const uint8_t bootId[8], uint32_t seq,
                    bool valid, int32_t tenthsCm,
                    uint8_t frame[DATA_FRAME_SIZE]) {
  uint8_t sk[KEY_SIZE],nonce[12];
  if(!sessionKey(key,challenge,bootId,sk)) return false;
  memcpy(frame,"STD1",4);
  memcpy(frame+4,bootId,8);
  putSeq(frame+12,seq);
  makeNonce(seq,nonce);
  uint8_t plain[5]={valid?uint8_t(1):uint8_t(0),
                    (uint8_t)((uint32_t)tenthsCm>>24),
                    (uint8_t)((uint32_t)tenthsCm>>16),
                    (uint8_t)((uint32_t)tenthsCm>>8),
                    (uint8_t)(uint32_t)tenthsCm};
  mbedtls_gcm_context ctx;mbedtls_gcm_init(&ctx);
  int status=mbedtls_gcm_setkey(&ctx,MBEDTLS_CIPHER_ID_AES,sk,256);
  if(status==0) status=mbedtls_gcm_crypt_and_tag(
      &ctx,MBEDTLS_GCM_ENCRYPT,sizeof(plain),nonce,sizeof(nonce),
      frame,16,plain,frame+16,16,frame+21);
  mbedtls_gcm_free(&ctx);
  memset(sk,0,sizeof(sk));
  return status==0;
}
inline bool decrypt(const uint8_t key[KEY_SIZE],
                    const uint8_t challenge[CHALLENGE_SIZE],
                    const uint8_t frame[DATA_FRAME_SIZE],
                    uint32_t& seq, bool& valid, int32_t& tenthsCm) {
  if(memcmp(frame,"STD1",4)!=0) return false;
  uint8_t sk[KEY_SIZE],nonce[12],plain[5];
  if(!sessionKey(key,challenge,frame+4,sk)) return false;
  const uint32_t incomingSeq=getSeq(frame+12);
  makeNonce(incomingSeq,nonce);
  mbedtls_gcm_context ctx;mbedtls_gcm_init(&ctx);
  int status=mbedtls_gcm_setkey(&ctx,MBEDTLS_CIPHER_ID_AES,sk,256);
  if(status==0) status=mbedtls_gcm_auth_decrypt(
       &ctx,sizeof(plain),nonce,sizeof(nonce),frame,16,
       frame+21,16,frame+16,plain);
  mbedtls_gcm_free(&ctx);
  memset(sk,0,sizeof(sk));
  if(status!=0 || (plain[0]!=0 && plain[0]!=1)) return false;
  seq=incomingSeq;
  valid=plain[0]==1;
  tenthsCm=(int32_t)getSeq(plain+1);
  return true;
}
} // namespace SecureLoRa
