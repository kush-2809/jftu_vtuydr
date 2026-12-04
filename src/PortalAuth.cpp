#include "PortalAuth.h"
#include <Arduino.h>
#include <Preferences.h>
#include <WebServer.h>
#include <esp_system.h>
#include <mbedtls/md.h>

namespace {
constexpr uint32_t SESSION_TTL_MS = 30UL * 60UL * 1000UL;
constexpr unsigned int KDF_ROUNDS = 25000;
uint8_t salt[16] = {};
uint8_t verifier[32] = {};
bool configured = false;
String sessionToken;
unsigned long lastSessionAt = 0;
uint8_t badLogins = 0;
unsigned long blockedUntil = 0;

void randomBytes(uint8_t* out, size_t count) {
  for (size_t i = 0; i < count; ++i) out[i] = (uint8_t)esp_random();
}
String hexEncode(const uint8_t* input, size_t n) {
  const char* digits = "0123456789abcdef";
  String out; out.reserve(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out += digits[input[i] >> 4];
    out += digits[input[i] & 15];
  }
  return out;
}
// PBKDF2-HMAC-SHA256 (RFC 8018). This produces identical verifier bytes
// to the former mbedtls_pkcs5_pbkdf2_hmac call, preserving existing NVS PINs.
// The Arduino PlatformIO toolchain does not provide mbedtls/pkcs5.h.
// The selected PlatformIO mbedTLS build exports SHA256 digest primitives but
// disables the high-level HMAC helpers. Implement RFC 2104 HMAC-SHA256 from
// those supported primitives, preserving existing RFC 8018 PBKDF2 verifiers.
bool sha256Digest(const mbedtls_md_info_t* md,
                  const uint8_t* a,size_t aLen,
                  const uint8_t* b,size_t bLen,
                  uint8_t out[32]) {
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  int rc=mbedtls_md_setup(&ctx,md,0);
  if(rc==0)rc=mbedtls_md_starts(&ctx);
  if(rc==0)rc=mbedtls_md_update(&ctx,a,aLen);
  if(rc==0&&b&&bLen)rc=mbedtls_md_update(&ctx,b,bLen);
  if(rc==0)rc=mbedtls_md_finish(&ctx,out);
  mbedtls_md_free(&ctx);
  return rc==0;
}
bool hmacSha256(const mbedtls_md_info_t* md,
                const unsigned char* key,size_t keyLen,
                const unsigned char* data,size_t dataLen,
                uint8_t out[32]) {
  uint8_t keyBlock[64]={};
  if(keyLen>sizeof(keyBlock)){
    if(!sha256Digest(md,key,keyLen,nullptr,0,keyBlock))return false;
  }else if(keyLen)memcpy(keyBlock,key,keyLen);
  uint8_t innerPad[64],outerPad[64],inner[32]={};
  for(size_t i=0;i<64;i++){
    innerPad[i]=keyBlock[i]^0x36;
    outerPad[i]=keyBlock[i]^0x5c;
  }
  const bool first=sha256Digest(md,innerPad,sizeof(innerPad),data,dataLen,inner);
  const bool ok=first&&sha256Digest(md,outerPad,sizeof(outerPad),inner,sizeof(inner),out);
  memset(keyBlock,0,sizeof(keyBlock));
  memset(innerPad,0,sizeof(innerPad));
  memset(outerPad,0,sizeof(outerPad));
  memset(inner,0,sizeof(inner));
  return ok;
}
bool kdf(const String& password, uint8_t out[32]) {
  const mbedtls_md_info_t* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if(!md)return false;
  uint8_t saltBlock[sizeof(salt)+4];
  memcpy(saltBlock,salt,sizeof(salt));
  saltBlock[sizeof(salt)]=0;
  saltBlock[sizeof(salt)+1]=0;
  saltBlock[sizeof(salt)+2]=0;
  saltBlock[sizeof(salt)+3]=1;
  uint8_t u[32]={},next[32]={},derived[32]={};
  const unsigned char* key=(const unsigned char*)password.c_str();
  const size_t keyLen=password.length();
  if(!hmacSha256(md,key,keyLen,saltBlock,sizeof(saltBlock),u))return false;
  memcpy(derived,u,32);
  for(unsigned int round=1;round<KDF_ROUNDS;round++){
    if(!hmacSha256(md,key,keyLen,u,sizeof(u),next)){
      memset(u,0,sizeof(u));memset(next,0,sizeof(next));
      memset(derived,0,sizeof(derived));return false;
    }
    for(size_t i=0;i<32;i++)derived[i]^=next[i];
    memcpy(u,next,32);
  }
  memcpy(out,derived,32);
  memset(u,0,sizeof(u));memset(next,0,sizeof(next));
  memset(derived,0,sizeof(derived));return true;
}
bool matches(const String& supplied) {
  uint8_t actual[32] = {};
  if (!kdf(supplied, actual)) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < sizeof(actual); ++i) diff |= actual[i] ^ verifier[i];
  return diff == 0;
}
bool storeVerifier(const String& password) {
  uint8_t nextSalt[16];
  uint8_t nextHash[32];
  // Derive into temporary buffers. Never replace the working credentials
  // unless the new verifier was stored successfully.
  randomBytes(nextSalt, sizeof(nextSalt));
  uint8_t previousSalt[16];
  memcpy(previousSalt, salt, sizeof(salt));
  memcpy(salt, nextSalt, sizeof(salt));
  const bool derived = kdf(password, nextHash);
  memcpy(salt, previousSalt, sizeof(salt));
  if (!derived) return false;

  Preferences prefs;
  if (!prefs.begin("portal-auth", false)) return false;
  bool saved =
      prefs.putBytes("salt", nextSalt, sizeof(nextSalt)) == sizeof(nextSalt) &&
      prefs.putBytes("hash", nextHash, sizeof(nextHash)) == sizeof(nextHash);
  if (saved) saved = prefs.putBool("set", true) == sizeof(bool);
  prefs.end();

  if (saved) {
    memcpy(salt, nextSalt, sizeof(salt));
    memcpy(verifier, nextHash, sizeof(verifier));
    configured = true;
  }
  return saved;
}
bool sessionMatches(WebServer& server) {
  if (!sessionToken.length()) return false;
  if ((unsigned long)(millis() - lastSessionAt) >= SESSION_TTL_MS) {
    sessionToken = ""; return false;
  }
  if (!server.hasHeader("Cookie")) return false;
  String cookie = server.header("Cookie");
  int at = cookie.indexOf("stsession=");
  if (at < 0) return false;
  int begin = at + 10;
  int end = cookie.indexOf(';', begin);
  String supplied = cookie.substring(begin, end < 0 ? cookie.length() : end);
  if (supplied.length() != sessionToken.length()) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < sessionToken.length(); ++i)
    diff |= (uint8_t)(supplied[i] ^ sessionToken[i]);
  if (diff) return false;
  return true;
}
} // namespace

void portalAuthBegin() {
  Preferences prefs;
  if (prefs.begin("portal-auth", true)) {
    configured = prefs.getBool("set", false)
        && prefs.getBytesLength("salt") == sizeof(salt)
        && prefs.getBytesLength("hash") == sizeof(verifier);
    if (configured) {
      prefs.getBytes("salt", salt, sizeof(salt));
      prefs.getBytes("hash", verifier, sizeof(verifier));
    }
    prefs.end();
  }
  if (!configured) {
    // Factory-bootstrap credential exists in firmware, never in HTML/JS.
    // First successful login must replace it.
    storeVerifier("Admin123@");
    Preferences p;
    if (p.begin("portal-auth", false)) { p.putBool("changed", false); p.end(); }
  }
}
bool portalAuthReady() { return configured; }
bool portalAuthMustChange() {
  Preferences p;
  if (!p.begin("portal-auth", true)) return true;
  bool must = !p.getBool("changed", false);
  p.end();
  return must;
}
bool portalAuthLogin(const String& password, String& session) {
  if (!configured) return false;
  if ((long)(millis() - blockedUntil) < 0) return false;
  if (!matches(password)) {
    if (++badLogins >= 5) {
      blockedUntil = millis() + 60000UL;
      badLogins = 0;
    }
    return false;
  }
  badLogins = 0;
  uint8_t token[24]; randomBytes(token, sizeof(token));
  sessionToken = hexEncode(token, sizeof(token));
  lastSessionAt = millis();
  session = sessionToken;
  return true;
}
bool portalAuthChange(const String& previous, const String& next) {
  if (next.length() < 10 || next.length() > 64 || next == "Admin123@" ||
      !matches(previous)) return false;
  if (!storeVerifier(next)) return false;
  Preferences p;
  if (p.begin("portal-auth", false)) { p.putBool("changed", true); p.end(); }
  return true;
}
bool portalAuthLocalAdminOpen() {
  if (!configured || portalAuthMustChange() || !sessionToken.length()) return false;
  if ((unsigned long)(millis() - lastSessionAt) >= SESSION_TTL_MS) {
    sessionToken = "";
    return false;
  }
  return true;
}
bool portalAuthIsAuthenticated(WebServer& server) { return sessionMatches(server); }
bool portalAuthSessionValid(WebServer& server) {
  if (sessionMatches(server)) return true;
  server.send(401, "text/plain", "Admin login required");
  return false;
}
bool portalAuthCheck(WebServer& server) {
  if (!sessionMatches(server)) {
    server.send(401, "text/plain", "Admin login required");
    return false;
  }
  if (portalAuthMustChange()) {
    server.send(403, "text/plain", "Change default admin password first");
    return false;
  }
  return true;
}
void portalAuthLogout() { sessionToken = ""; }
