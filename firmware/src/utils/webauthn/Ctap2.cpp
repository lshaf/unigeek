#include "utils/webauthn/Ctap2.h"

#include <Arduino.h>

#ifdef DEVICE_HAS_WEBAUTHN

#include "utils/webauthn/Cbor.h"
#include "utils/webauthn/WebAuthnConfig.h"
#include "utils/webauthn/WebAuthnCrypto.h"
#include "utils/webauthn/CredentialStore.h"
#include "utils/webauthn/U2f.h"
#include "utils/webauthn/WebAuthnLog.h"

#include <string.h>

namespace webauthn {

namespace {

Ctap2::UserPresenceFn g_upFn   = nullptr;
void*                 g_upUser = nullptr;

// ── pinUvAuthToken state (proto v1 = 16 bytes) ────────────────────────
uint8_t  paut_token[16];
bool     paut_token_set = false;
uint8_t  paut_permissions = 0;
uint8_t  paut_rp_id_hash[32];
bool     paut_has_rp_id = false;
uint8_t  paut_boot_fails = 0;       // resets on power cycle / Reset
bool     paut_locked_until_pc = false;
uint32_t paut_last_use_ms = 0;      // millis() of last successful token use

// Idle timeout per CTAP 2.1 §6.5.5.7 (matches pico-fido's policy). After
// 10 min with no token-authenticated command, the token is invalidated and
// the host has to re-acquire it via getPinUvAuthTokenUsingPinWithPermissions.
constexpr uint32_t kPautIdleTimeoutMs = 10UL * 60UL * 1000UL;

// CTAP2 ClientPIN permission bits.
constexpr uint8_t PERM_MC   = 0x01;
constexpr uint8_t PERM_GA   = 0x02;
constexpr uint8_t PERM_CM   = 0x04;
constexpr uint8_t PERM_BE   = 0x08;
constexpr uint8_t PERM_LBW  = 0x10;
constexpr uint8_t PERM_ACFG = 0x20;

// authData flag bits
constexpr uint8_t FLAG_UP = 0x01;
constexpr uint8_t FLAG_UV = 0x04;
constexpr uint8_t FLAG_AT = 0x40;
constexpr uint8_t FLAG_ED = 0x80;  // extension data present

// ── GetNextAssertion pending state ─────────────────────────────────────
// Populated by GetAssertion when numberOfCredentials > 1; consumed by
// successive GetNextAssertion calls. Cleared at the top of dispatch for
// any non-GNA command, after the last cred, or after 30 s idle.
//
// The cred list is also used as the working buffer for the *first* GA
// resident-cred enumeration, so it's populated even when only one cred
// matches (in which case `active` stays false and credIdx never moves).
struct GnaState {
  bool      active;
  uint32_t  lastMs;
  uint8_t   clientDataHash[32];
  uint8_t   rpIdHash[32];
  uint8_t   flags;                  // FLAG_UP | FLAG_UV (FLAG_ED added per-cred)
  CredentialStore::ResidentCredRecord creds[8];
  int       credCount;
  int       credIdx;
  // hmac-secret session state (saved by GA, re-used per cred in GNA).
  bool      hmacEnabled;
  uint8_t   hmacShared[32];
  uint8_t   hmacSaltDec[64];
  size_t    hmacSaltLen;            // 32 or 64
  bool      largeBlobKey;           // host asked for 0x07 in each assertion
};
static GnaState s_gna;

// ── CredentialManagement enumeration state ─────────────────────────────
// Persists across Begin → GetNext sequences; reset at each new Begin call.
struct CmRpEntry {
  uint8_t rpIdHash[32];
  char    rpId[128];
};
static CmRpEntry s_cm_rp_list[16];
static int       s_cm_rp_count = 0;
static int       s_cm_rp_idx   = 0;
static CredentialStore::ResidentCredRecord s_cm_cred_list[16];
static int       s_cm_cred_count = 0;
static int       s_cm_cred_idx   = 0;

// Single-byte CTAP2 status response
inline uint16_t statusOnly(uint8_t* out, uint8_t status)
{
  out[0] = status;
  return 1;
}

// Convenience: copy a CBOR text string at the reader position into a heap-
// safe stack buffer; returns false on error or if cap is exceeded. Sets
// `*outLen` to the trimmed length. The buffer is NUL-terminated when
// possible (for use as a regular C string).
bool readTextInto(CborReader& r, char* dst, size_t cap, size_t* outLen)
{
  const char* s; size_t n;
  if (!r.readText(&s, &n)) return false;
  if (n + 1 > cap) return false;
  memcpy(dst, s, n);
  dst[n] = '\0';
  if (outLen) *outLen = n;
  return true;
}

// Build the COSE EC2 public key CBOR for the given uncompressed pubkey
// (0x04 || X(32) || Y(32)). Writes into `dst` and returns bytes written
// or 0 on error.
size_t writeCoseKey(const uint8_t pub65[65], uint8_t* dst, size_t cap)
{
  CborWriter w(dst, cap);
  w.beginMap(5);
  w.putUint(1);         w.putUint(2);     // kty: EC2
  w.putUint(3);         w.putInt(-7);     // alg: ES256
  w.putInt(-1);         w.putUint(1);     // crv: P-256
  w.putInt(-2);         w.putBytes(pub65 + 1, 32);   // x
  w.putInt(-3);         w.putBytes(pub65 + 33, 32);  // y
  return w.ok() ? w.size() : 0;
}

// Same shape as writeCoseKey but advertised with alg -25 (ECDH-ES + HKDF-256)
// — the COSE alg identifier the platform expects for the ClientPIN /
// hmac-secret key-agreement key, NOT the signing key.
size_t writeCoseEcdhKey(const uint8_t pub65[65], uint8_t* dst, size_t cap)
{
  CborWriter w(dst, cap);
  w.beginMap(5);
  w.putUint(1);         w.putUint(2);                       // kty: EC2
  w.putUint(3);         w.putInt(COSE_ECDH_HKDF_256);       // alg: -25
  w.putInt(-1);         w.putUint(1);                       // crv: P-256
  w.putInt(-2);         w.putBytes(pub65 + 1, 32);          // x
  w.putInt(-3);         w.putBytes(pub65 + 33, 32);         // y
  return w.ok() ? w.size() : 0;
}

// Parse a COSE_Key map (peer's ECDH P-256 public key) from a CBOR reader
// already positioned at the map header. Writes uncompressed `0x04 || X || Y`
// into pub65[65]. Returns false on any structural / type error.
bool readCoseEcdhKey(CborReader& r, uint8_t pub65[65])
{
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return false;
  pub65[0] = 0x04;
  bool gotX = false, gotY = false;
  for (size_t i = 0; i < mapCount; i++) {
    int64_t k;
    if (!r.readInt(&k)) return false;
    if (k == -2) {
      const uint8_t* p; size_t n;
      if (!r.readBytes(&p, &n) || n != 32) return false;
      memcpy(pub65 + 1, p, 32);
      gotX = true;
    } else if (k == -3) {
      const uint8_t* p; size_t n;
      if (!r.readBytes(&p, &n) || n != 32) return false;
      memcpy(pub65 + 33, p, 32);
      gotY = true;
    } else {
      r.skip();  // ignore kty / alg / crv — caller only needs the point
    }
  }
  return gotX && gotY;
}

// Compose authData into `out` and return its length.
//   authData = rpIdHash(32) | flags(1) | counter(4 BE) | [attCredData] | [ext]
size_t writeAuthData(uint8_t* out, size_t cap,
                     const uint8_t rpIdHash[32], uint8_t flags, uint32_t counter,
                     const uint8_t* attCred, size_t attCredLen,
                     const uint8_t* ext = nullptr, size_t extLen = 0)
{
  size_t need = 32 + 1 + 4 + attCredLen + extLen;
  if (need > cap) return 0;
  size_t off = 0;
  memcpy(out + off, rpIdHash, 32);            off += 32;
  out[off++] = flags;
  out[off++] = (uint8_t)((counter >> 24) & 0xFF);
  out[off++] = (uint8_t)((counter >> 16) & 0xFF);
  out[off++] = (uint8_t)((counter >>  8) & 0xFF);
  out[off++] = (uint8_t)( counter        & 0xFF);
  if (attCred && attCredLen) {
    memcpy(out + off, attCred, attCredLen);
    off += attCredLen;
  }
  if (ext && extLen) {
    memcpy(out + off, ext, extLen);
    off += extLen;
  }
  return off;
}

// Compose attestedCredentialData
//   aaguid(16) | credIdLen(2 BE) | credId(L) | credPubKeyCBOR
size_t writeAttCredData(uint8_t* out, size_t cap,
                        const uint8_t* credId, size_t credIdLen,
                        const uint8_t* coseKey, size_t coseKeyLen)
{
  size_t need = 16 + 2 + credIdLen + coseKeyLen;
  if (need > cap) return 0;
  size_t off = 0;
  memcpy(out + off, kAAGUID, 16);             off += 16;
  out[off++] = (uint8_t)((credIdLen >> 8) & 0xFF);
  out[off++] = (uint8_t)( credIdLen        & 0xFF);
  memcpy(out + off, credId, credIdLen);       off += credIdLen;
  memcpy(out + off, coseKey, coseKeyLen);     off += coseKeyLen;
  return off;
}

bool requestUserPresence(const char* rpId)
{
  if (!g_upFn) return true;  // auto-confirm if no UI hook installed
  return g_upFn(rpId, g_upUser);
}

}  // namespace

void Ctap2::setUserPresenceFn(UserPresenceFn fn, void* user)
{
  g_upFn   = fn;
  g_upUser = user;
}

void Ctap2::initPinAuthToken()
{
  WebAuthnCrypto::random(paut_token, sizeof(paut_token));
  paut_token_set       = true;
  paut_permissions     = 0;
  paut_has_rp_id       = false;
  paut_boot_fails      = 0;
  paut_locked_until_pc = false;
  paut_last_use_ms     = (uint32_t)millis();
}

namespace {

// Verify pinUvAuthParam = HMAC(token, data)[0..16] (proto v1). Returns true
// if the auth tag matches our 16-byte session token AND the token hasn't
// idled out. Successful verification refreshes the idle timer.
bool verifyPinUvAuthParam(uint64_t protocol,
                          const uint8_t* data, size_t dataLen,
                          const uint8_t* tag,  size_t tagLen)
{
  if (!paut_token_set) return false;
  // Idle-timeout sweep — invalidate the token entirely so the host re-acquires.
  uint32_t now = (uint32_t)millis();
  if ((uint32_t)(now - paut_last_use_ms) > kPautIdleTimeoutMs) {
    WA_LOG("paut: idle timeout (%lu ms) — invalidating token",
           (unsigned long)(now - paut_last_use_ms));
    paut_token_set   = false;
    paut_permissions = 0;
    paut_has_rp_id   = false;
    return false;
  }
  if (protocol != 1)   return false;          // only v1 supported
  if (tagLen != 16)    return false;
  uint8_t mac[32];
  WebAuthnCrypto::hmacSha256(paut_token, sizeof(paut_token), data, dataLen, mac);
  uint8_t diff = 0;
  for (size_t i = 0; i < 16; i++) diff |= (uint8_t)(mac[i] ^ tag[i]);
  if (diff != 0) return false;

  // Refresh idle timer on successful use.
  paut_last_use_ms = now;
  return true;
}

// Check the active token has `requiredPerm` and (if rpId-locked) matches
// the current rpIdHash. Returns true on pass.
bool checkPinPermissions(uint8_t requiredPerm, const uint8_t rpIdHash[32])
{
  if ((paut_permissions & requiredPerm) == 0) return false;
  if (paut_has_rp_id && memcmp(paut_rp_id_hash, rpIdHash, 32) != 0) return false;
  return true;
}

}  // namespace

// ── GetInfo ────────────────────────────────────────────────────────────

uint16_t Ctap2::_handleGetInfo(const uint8_t*, uint16_t,
                               uint8_t* out, uint16_t outMax)
{
  // Status byte at out[0]; CBOR map starts at out[1].
  out[0] = CTAP2_OK;
  CborWriter w(out + 1, outMax - 1);

  // Map keys must be in canonical (ascending) order:
  //   1 versions, 2 extensions, 3 aaguid, 4 options, 5 maxMsgSize,
  //   6 pinUvAuthProtocols, 9 transports, 10 algorithms,
  //   11 maxSerializedLargeBlobArray, 13 minPINLength
  w.beginMap(10);

  // 0x01 versions — advertise CTAP 2.1 since we emit 2.1-only keys
  // (transports 0x09, algorithms 0x0A). U2F_V2 is for CTAP1/AUTHENTICATE
  // backward compat.
  w.putUint(0x01);
  w.beginArray(3);
    w.putText("FIDO_2_0");
    w.putText("FIDO_2_1");
    w.putText("U2F_V2");

  // 0x02 extensions
  w.putUint(0x02);
  w.beginArray(2);
    w.putText("hmac-secret");
    w.putText("largeBlobKey");

  // 0x03 aaguid
  w.putUint(0x03);
  w.putBytes(kAAGUID, sizeof(kAAGUID));

  // 0x04 options. Per CTAP2 spec text-key canonical order (length, then byte):
  //   "rk"(2) < "up"(2,'r'<'u') < "alwaysUv"(8,a<c) < "credMgmt"(8)
  //     < "authnrCfg"(9,a<c) < "clientPin"(9) < "largeBlobs"(10)
  //     < "pinUvAuthToken"(14) < "setMinPINLength"(15)
  //   clientPin: present-and-true if a PIN is currently set; present-and-false
  //              if the authenticator supports PIN but none configured.
  bool pinIsSet  = CredentialStore::isPinSet();
  bool alwaysUv  = CredentialStore::getAlwaysUv();
  w.putUint(0x04);
  w.beginMap(9);
    w.putText("rk");               w.putBool(true);
    w.putText("up");               w.putBool(true);
    w.putText("alwaysUv");         w.putBool(alwaysUv);
    w.putText("credMgmt");         w.putBool(true);
    w.putText("authnrCfg");        w.putBool(true);
    w.putText("clientPin");        w.putBool(pinIsSet);
    w.putText("largeBlobs");       w.putBool(true);
    w.putText("pinUvAuthToken");   w.putBool(true);
    w.putText("setMinPINLength");  w.putBool(true);

  // 0x05 maxMsgSize
  w.putUint(0x05);
  w.putUint(kCtapMaxMsgSize);

  // 0x06 pinUvAuthProtocols — advertise v1 because hmac-secret negotiation
  // shares the same getKeyAgreement subcommand used by ClientPIN. Setting
  // a PIN is not supported (clientPin option not advertised).
  w.putUint(0x06);
  w.beginArray(1);
    w.putUint(1);

  // 0x09 transports
  w.putUint(0x09);
  w.beginArray(1);
    w.putText("usb");

  // 0x0A algorithms — CTAP 2.1 wants this even for ES256-only authenticators.
  // Each entry: { "alg": -7, "type": "public-key" }. Map keys ("alg" before
  // "type") are in canonical text-string order: same length (3 < 4), so lex.
  w.putUint(0x0A);
  w.beginArray(1);
    w.beginMap(2);
      w.putText("alg");  w.putInt(COSE_ES256);
      w.putText("type"); w.putText("public-key");

  // 0x0B maxSerializedLargeBlobArray — capacity reported to the host so it
  // knows how big a write transaction may be (CTAP 2.1 §6.10).
  w.putUint(0x0B);
  w.putUint((uint64_t)CredentialStore::kMaxLargeBlobLen);

  // 0x0D minPINLength — current configured minimum PIN length.
  w.putUint(0x0D);
  w.putUint(CredentialStore::getMinPinLen());

  if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
  return (uint16_t)(1 + w.size());
}

// ── MakeCredential ─────────────────────────────────────────────────────

uint16_t Ctap2::_handleMakeCredential(const uint8_t* req, uint16_t reqLen,
                                       uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  uint8_t  clientDataHash[32];
  bool     gotCdh = false;
  char     rpId[128]; size_t rpIdLen = 0;
  uint8_t  userId[64]; size_t userIdLen = 0;
  char     mcUserName[65]; memset(mcUserName, 0, sizeof(mcUserName));
  bool     hasEs256 = false;
  bool     reqHmacSecret  = false;
  bool     reqLargeBlobKey = false;
  bool     reqRk = false;
  const uint8_t* pinUvAuthParam = nullptr;  size_t pupLen = 0;
  uint64_t pinUvAuthProtocol = 0;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01: {  // clientDataHash
        const uint8_t* p; size_t n;
        if (!r.readBytes(&p, &n) || n != 32) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        memcpy(clientDataHash, p, 32);
        gotCdh = true;
        break;
      }
      case 0x02: {  // rp = { id: text, name?: text }
        size_t rpMap; if (!r.readMapHeader(&rpMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < rpMap; j++) {
          const char* key; size_t klen;
          if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (klen == 2 && memcmp(key, "id", 2) == 0) {
            if (!readTextInto(r, rpId, sizeof(rpId), &rpIdLen))
              return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          } else {
            r.skip();
          }
        }
        break;
      }
      case 0x03: {  // user = { id: bytes, name?: text, displayName?: text }
        size_t uMap; if (!r.readMapHeader(&uMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < uMap; j++) {
          const char* key; size_t klen;
          if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (klen == 2 && memcmp(key, "id", 2) == 0) {
            const uint8_t* p; size_t n;
            if (!r.readBytes(&p, &n) || n > sizeof(userId))
              return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            memcpy(userId, p, n);
            userIdLen = n;
          } else if (klen == 4 && memcmp(key, "name", 4) == 0) {
            readTextInto(r, mcUserName, sizeof(mcUserName), nullptr);
          } else {
            r.skip();
          }
        }
        break;
      }
      case 0x04: {  // pubKeyCredParams = [{ alg, type } ...]
        size_t arr; if (!r.readArrayHeader(&arr)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < arr; j++) {
          size_t pMap; if (!r.readMapHeader(&pMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          int64_t alg = 0;
          bool    isPubKey = false;
          for (size_t k2 = 0; k2 < pMap; k2++) {
            const char* key; size_t klen;
            if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            if (klen == 3 && memcmp(key, "alg", 3) == 0) {
              if (!r.readInt(&alg)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            } else if (klen == 4 && memcmp(key, "type", 4) == 0) {
              const char* t; size_t tlen;
              if (!r.readText(&t, &tlen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              if (tlen == 10 && memcmp(t, "public-key", 10) == 0) isPubKey = true;
            } else {
              r.skip();
            }
          }
          if (isPubKey && alg == COSE_ES256) hasEs256 = true;
        }
        break;
      }
      case 0x06: {  // extensions — text-keyed map
        size_t extMap;
        if (!r.readMapHeader(&extMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < extMap; j++) {
          const char* key; size_t klen;
          if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (klen == 11 && memcmp(key, "hmac-secret", 11) == 0) {
            bool b;
            if (!r.readBool(&b)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            if (b) reqHmacSecret = true;
          } else if (klen == 12 && memcmp(key, "largeBlobKey", 12) == 0) {
            bool b;
            if (!r.readBool(&b)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            if (b) reqLargeBlobKey = true;
          } else {
            r.skip();
          }
        }
        break;
      }
      case 0x07: {  // options = { rk?: bool, uv?: bool, up?: bool }
        size_t optMap;
        if (!r.readMapHeader(&optMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < optMap; j++) {
          const char* key; size_t klen;
          if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (klen == 2 && memcmp(key, "rk", 2) == 0) {
            bool b;
            if (!r.readBool(&b)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            reqRk = b;
          } else {
            r.skip();
          }
        }
        break;
      }
      case 0x08:  // pinUvAuthParam
        if (!r.readBytes(&pinUvAuthParam, &pupLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x09:  // pinUvAuthProtocol
        if (!r.readUint(&pinUvAuthProtocol))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      default:
        r.skip();  // ignore unknown / not-yet-supported parameters
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  if (!gotCdh || rpIdLen == 0) {
    WA_LOG("MC fail: missing cdh/rpId (gotCdh=%d rpIdLen=%u)", (int)gotCdh, (unsigned)rpIdLen);
    return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
  }
  if (!hasEs256) {
    WA_LOG("MC fail: no ES256 in pubKeyCredParams");
    return statusOnly(out, CTAP2_ERR_UNSUPPORTED_ALGORITHM);
  }

  // ── PIN/UV auth verification (CTAP 2.1 §6.1) ────────────────────────
  // Compute rpIdHash early so we can use it for both the PIN-token RP-lock
  // check and the attCredData below (the same SHA-256 either way; reusing
  // saves a hash and keeps the variable name consistent with later code).
  uint8_t rpIdHash[32];
  WebAuthnCrypto::sha256((const uint8_t*)rpId, rpIdLen, rpIdHash);

  bool mcUv = false;
  if (pinUvAuthParam) {
    if (!verifyPinUvAuthParam(pinUvAuthProtocol, clientDataHash, 32,
                              pinUvAuthParam, pupLen)) {
      WA_LOG("MC fail: pinUvAuthParam mismatch");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    if (!checkPinPermissions(PERM_MC, rpIdHash)) {
      WA_LOG("MC fail: token lacks MC perm or RP-locked elsewhere");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    mcUv = true;
  } else if (CredentialStore::isPinSet()) {
    // PIN is set but the request didn't carry pinUvAuthParam — must reject.
    WA_LOG("MC fail: PIN set but no pinUvAuthParam");
    return statusOnly(out, CTAP2_ERR_PIN_REQUIRED);
  } else if (CredentialStore::getAlwaysUv()) {
    // alwaysUv is on but no PIN exists yet — host must setPIN first.
    WA_LOG("MC fail: alwaysUv set, no PIN configured");
    return statusOnly(out, CTAP2_ERR_PIN_REQUIRED);
  }

  // ── User presence ───────────────────────────────────────────────────
  WA_LOG("MC: requesting UP for rp=%s", rpId);
  if (!requestUserPresence(rpId)) {
    WA_LOG("MC fail: UP denied/timeout");
    return statusOnly(out, CTAP2_ERR_OPERATION_DENIED);
  }
  WA_LOG("MC: UP granted, generating keypair");

  // ── Generate credential keypair ────────────────────────────────────
  uint8_t priv[32], pub[65];
  if (!WebAuthnCrypto::ecdsaP256Keygen(priv, pub)) {
    WA_LOG("MC fail: ecdsaP256Keygen");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // rpIdHash already computed above (for the PIN-token RP-lock check).

  // Wrap private key into a credentialId (96 bytes).
  uint8_t credId[CredentialStore::kCredIdSize];
  if (!CredentialStore::encodeCredentialId(priv, rpIdHash, credId)) {
    WA_LOG("MC fail: encodeCredentialId");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // Persist as a discoverable credential when rk=true was requested.
  if (reqRk) {
    static CredentialStore::ResidentCredRecord s_res;
    memset(&s_res, 0, sizeof(s_res));
    memcpy(s_res.credId, credId, sizeof(credId));
    memcpy(s_res.rpIdHash, rpIdHash, sizeof(rpIdHash));
    s_res.userIdLen = (uint8_t)(userIdLen <= 64 ? userIdLen : 64);
    memcpy(s_res.userId, userId, s_res.userIdLen);
    size_t rpCopy = rpIdLen < sizeof(s_res.rpId) - 1 ? rpIdLen : sizeof(s_res.rpId) - 1;
    memcpy(s_res.rpId, rpId, rpCopy);
    size_t unLen  = strlen(mcUserName);
    size_t unCopy = unLen < sizeof(s_res.userName) - 1 ? unLen : sizeof(s_res.userName) - 1;
    memcpy(s_res.userName, mcUserName, unCopy);
    if (!CredentialStore::writeResidentCred(s_res)) {
      WA_LOG("MC fail: writeResidentCred");
      memset(&s_res, 0, sizeof(s_res));
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    WA_LOG("MC: resident cred written for rpId=%s", rpId);
  }

  // ── Build authData ─────────────────────────────────────────────────
  // Big working buffers held as function-scope statics: dispatch is
  // single-threaded (driven by the WebAuthn screen's onUpdate), and these
  // would otherwise eat ~900 B of stack on top of mbedTLS ECDSA's internal
  // big-integer scratch — observed to crash the loop task on cardputer_adv.
  static uint8_t cose[128];
  size_t  coseLen = writeCoseKey(pub, cose, sizeof(cose));
  if (!coseLen) {
    WA_LOG("MC fail: writeCoseKey");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  static uint8_t attCred[16 + 2 + CredentialStore::kCredIdSize + 128];
  size_t  attCredLen = writeAttCredData(attCred, sizeof(attCred),
                                        credId, sizeof(credId),
                                        cose, coseLen);
  if (!attCredLen) {
    WA_LOG("MC fail: writeAttCredData (coseLen=%u)", (unsigned)coseLen);
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  uint32_t counter = CredentialStore::bumpCounter();

  // Build the extensions CBOR map if any extensions were requested. For
  // hmac-secret on MakeCredential the response is just the boolean flag.
  static uint8_t extBuf[64];
  size_t  extLen = 0;
  uint8_t mcFlags = FLAG_UP | FLAG_AT;
  if (mcUv) mcFlags |= FLAG_UV;
  if (reqHmacSecret) {
    CborWriter we(extBuf, sizeof(extBuf));
    we.beginMap(1);
      we.putText("hmac-secret"); we.putBool(true);
    if (!we.ok()) {
      WA_LOG("MC fail: extensions CBOR overflow");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    extLen = we.size();
    mcFlags |= FLAG_ED;
  }

  static uint8_t authData[512];
  size_t   authLen = writeAuthData(authData, sizeof(authData), rpIdHash,
                                   mcFlags, counter,
                                   attCred, attCredLen,
                                   extLen ? extBuf : nullptr, extLen);
  if (!authLen) {
    WA_LOG("MC fail: writeAuthData (attCredLen=%u extLen=%u counter=%lu)",
           (unsigned)attCredLen, (unsigned)extLen, (unsigned long)counter);
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // ── Self-attestation signature ─────────────────────────────────────
  // sig = ECDSA(privKey, SHA-256(authData || clientDataHash))
  static uint8_t sigInput[512 + 32];
  size_t  sigInputLen = authLen + 32;
  if (sigInputLen > sizeof(sigInput)) {
    WA_LOG("MC fail: sigInput overflow (%u > %u)",
           (unsigned)sigInputLen, (unsigned)sizeof(sigInput));
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  memcpy(sigInput, authData, authLen);
  memcpy(sigInput + authLen, clientDataHash, 32);

  uint8_t sigHash[32];
  WebAuthnCrypto::sha256(sigInput, sigInputLen, sigHash);
  uint8_t sigDer[72]; size_t sigLen = 0;
  if (!WebAuthnCrypto::ecdsaP256SignDer(priv, sigHash, sigDer, &sigLen)) {
    WA_LOG("MC fail: ecdsaP256SignDer");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  WA_LOG("MC: signed, encoding response (authLen=%u sigLen=%u)",
         (unsigned)authLen, (unsigned)sigLen);

  // ── Encode response ────────────────────────────────────────────────
  // Optional 0x05 largeBlobKey — derive per-cred 32-byte key when the host
  // asked for it via the largeBlobKey extension. Top-level field, NOT in
  // authData extensions (per CTAP 2.1 §6.10.4).
  uint8_t lbKey[32];
  bool    lbKeyReady = false;
  if (reqLargeBlobKey) {
    if (WebAuthnCrypto::deriveLargeBlobKey(credId, sizeof(credId), lbKey)) {
      lbKeyReady = true;
    } else {
      WA_LOG("MC: largeBlobKey derive failed (no master?) - omitting");
    }
  }

  out[0] = CTAP2_OK;
  CborWriter w(out + 1, outMax - 1);
  int nKeys = 3 + (lbKeyReady ? 1 : 0);
  w.beginMap(nKeys);
    w.putUint(0x01);    w.putText("packed");
    w.putUint(0x02);    w.putBytes(authData, authLen);
    w.putUint(0x03);
      w.beginMap(2);
        w.putText("alg"); w.putInt(COSE_ES256);
        w.putText("sig"); w.putBytes(sigDer, sigLen);
    if (lbKeyReady) {
      w.putUint(0x05);  w.putBytes(lbKey, sizeof(lbKey));
    }

  if (lbKeyReady) memset(lbKey, 0, sizeof(lbKey));
  if (!w.ok()) {
    WA_LOG("MC fail: response CBOR encoder overflow (outMax=%u)", (unsigned)outMax);
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  WA_LOG("MC ok: respLen=%u%s", (unsigned)(1 + w.size()),
         lbKeyReady ? " +largeBlobKey" : "");
  return (uint16_t)(1 + w.size());
}

// ── GetAssertion ───────────────────────────────────────────────────────

uint16_t Ctap2::_handleGetAssertion(const uint8_t* req, uint16_t reqLen,
                                    uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  char    rpId[128]; size_t rpIdLen = 0;
  uint8_t clientDataHash[32]; bool gotCdh = false;

  // We try each entry in allowList in order; first one that decodes wins.
  uint8_t winnerCredId[CredentialStore::kCredIdSize];
  size_t  winnerCredIdLen = 0;
  uint8_t winnerPriv[32];
  bool    found = false;
  bool    allowListPresent = false;

  // hmac-secret extension input (parsed from request key 0x04). All four
  // fields are populated together when the host requests hmac-secret.
  bool     reqHmacSecret    = false;
  bool     reqLargeBlobKey  = false;
  uint8_t  hmacPeerPub[65];                  // host's ECDH P-256 pubkey
  uint8_t  hmacSaltEnc[64 + 16] = {0};       // up to 2 × 32 B salts AES-CBC encrypted
  size_t   hmacSaltEncLen = 0;
  uint8_t  hmacSaltAuth[32] = {0};
  size_t   hmacSaltAuthLen = 0;
  uint64_t hmacProto = 1;

  // PIN/UV auth (proto v1) — keys 0x06 + 0x07 in GetAssertion requests.
  const uint8_t* gaPinUvAuthParam = nullptr;  size_t gaPupLen = 0;
  uint64_t gaPinUvAuthProtocol = 0;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01:  // rpId
        if (!readTextInto(r, rpId, sizeof(rpId), &rpIdLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x02: {  // clientDataHash
        const uint8_t* p; size_t n;
        if (!r.readBytes(&p, &n) || n != 32) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        memcpy(clientDataHash, p, 32);
        gotCdh = true;
        break;
      }
      case 0x03: {  // allowList
        allowListPresent = true;
        size_t arr; if (!r.readArrayHeader(&arr)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        // We need rpId before we can decode credential IDs. If rpId hasn't
        // been seen yet (allowList came before key 0x01 — possible but
        // canonical CBOR puts integer keys in ascending order so 0x01
        // already came first). Defensive fallback: re-scan the map.
        uint8_t rpIdHashCalc[32];
        if (rpIdLen == 0) return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
        WebAuthnCrypto::sha256((const uint8_t*)rpId, rpIdLen, rpIdHashCalc);

        for (size_t j = 0; j < arr; j++) {
          size_t cMap;
          if (!r.readMapHeader(&cMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          const uint8_t* candId = nullptr;
          size_t         candLen = 0;
          for (size_t kk = 0; kk < cMap; kk++) {
            const char* key; size_t klen;
            if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            if (klen == 2 && memcmp(key, "id", 2) == 0) {
              if (!r.readBytes(&candId, &candLen))
                return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            } else {
              r.skip();
            }
          }
          if (!found && candId && candLen == CredentialStore::kCredIdSize) {
            uint8_t priv[32];
            if (CredentialStore::decodeCredentialId(candId, candLen,
                                                    rpIdHashCalc, priv)) {
              memcpy(winnerCredId, candId, candLen);
              winnerCredIdLen = candLen;
              memcpy(winnerPriv, priv, 32);
              found = true;
            }
          }
        }
        break;
      }
      case 0x06:  // pinUvAuthParam
        if (!r.readBytes(&gaPinUvAuthParam, &gaPupLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x07:  // pinUvAuthProtocol
        if (!r.readUint(&gaPinUvAuthProtocol))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x04: {  // extensions — text-keyed map
        size_t extMap;
        if (!r.readMapHeader(&extMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < extMap; j++) {
          const char* key; size_t klen;
          if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (klen == 11 && memcmp(key, "hmac-secret", 11) == 0) {
            // Inner map: 1=keyAgreement, 2=saltEnc, 3=saltAuth, 4=protocol
            size_t hsMap;
            if (!r.readMapHeader(&hsMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            for (size_t kk = 0; kk < hsMap; kk++) {
              uint64_t hk;
              if (!r.readUint(&hk)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              if (hk == 0x01) {
                if (!readCoseEcdhKey(r, hmacPeerPub))
                  return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              } else if (hk == 0x02) {
                const uint8_t* p; size_t n;
                if (!r.readBytes(&p, &n) || n > sizeof(hmacSaltEnc))
                  return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
                memcpy(hmacSaltEnc, p, n);
                hmacSaltEncLen = n;
              } else if (hk == 0x03) {
                const uint8_t* p; size_t n;
                if (!r.readBytes(&p, &n) || n > sizeof(hmacSaltAuth))
                  return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
                memcpy(hmacSaltAuth, p, n);
                hmacSaltAuthLen = n;
              } else if (hk == 0x04) {
                if (!r.readUint(&hmacProto)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              } else {
                r.skip();
              }
            }
            reqHmacSecret = true;
          } else if (klen == 12 && memcmp(key, "largeBlobKey", 12) == 0) {
            bool b;
            if (!r.readBool(&b)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            if (b) reqLargeBlobKey = true;
          } else {
            r.skip();
          }
        }
        break;
      }
      default:
        r.skip();
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  if (!gotCdh || rpIdLen == 0) {
    WA_LOG("GA fail: missing cdh/rpId (gotCdh=%d rpIdLen=%u)",
           (int)gotCdh, (unsigned)rpIdLen);
    return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
  }

  // Compute rpIdHash once — reused for resident cred lookup, PIN check, authData.
  uint8_t rpIdHash[32];
  WebAuthnCrypto::sha256((const uint8_t*)rpId, rpIdLen, rpIdHash);

  // Resident cred state (populated below if no allowList match)
  bool    isResident    = false;
  uint8_t resUserId[64] = {0};
  uint8_t resUserIdLen  = 0;
  char    resUserName[65] = {0};
  int     numCreds      = 1;

  if (!found) {
    if (allowListPresent) {
      WA_LOG("GA fail: no matching cred in allowList (rpId=%s)", rpId);
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    }
    // Discoverable credential path — enumerate ALL matching resident creds
    // into s_gna.creds[] so we can serve them via GetNextAssertion if more
    // than one matches. The first one is used for this GA response.
    s_gna.credCount = 0;
    CredentialStore::enumResidentCreds(rpIdHash,
      [](const CredentialStore::ResidentCredRecord& rec, void*) {
        constexpr int kCap = (int)(sizeof(s_gna.creds) / sizeof(s_gna.creds[0]));
        if (s_gna.credCount >= kCap) return;
        s_gna.creds[s_gna.credCount++] = rec;
      }, nullptr);

    if (s_gna.credCount == 0) {
      WA_LOG("GA fail: no resident creds for rpId=%s", rpId);
      s_gna.active = false;
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    }
    const CredentialStore::ResidentCredRecord& c0 = s_gna.creds[0];
    if (!CredentialStore::decodeCredentialId(c0.credId,
                                             CredentialStore::kCredIdSize,
                                             rpIdHash, winnerPriv)) {
      WA_LOG("GA fail: decodeCredentialId failed for resident cred");
      s_gna.active = false;
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    }
    memcpy(winnerCredId, c0.credId, CredentialStore::kCredIdSize);
    winnerCredIdLen = CredentialStore::kCredIdSize;
    isResident   = true;
    resUserIdLen = c0.userIdLen;
    memcpy(resUserId, c0.userId, resUserIdLen);
    memcpy(resUserName, c0.userName, sizeof(resUserName));
    numCreds = s_gna.credCount;
    found    = true;
    WA_LOG("GA: resident cred found (numCreds=%d)", numCreds);
  }

  // ── PIN/UV auth verification (CTAP 2.1 §6.1) ────────────────────────
  bool gaUv = false;
  if (gaPinUvAuthParam) {
    if (!verifyPinUvAuthParam(gaPinUvAuthProtocol, clientDataHash, 32,
                              gaPinUvAuthParam, gaPupLen)) {
      WA_LOG("GA fail: pinUvAuthParam mismatch");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    if (!checkPinPermissions(PERM_GA, rpIdHash)) {
      WA_LOG("GA fail: token lacks GA perm or RP-locked elsewhere");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    gaUv = true;
  } else if (CredentialStore::isPinSet()) {
    WA_LOG("GA fail: PIN set but no pinUvAuthParam");
    return statusOnly(out, CTAP2_ERR_PIN_REQUIRED);
  } else if (CredentialStore::getAlwaysUv()) {
    WA_LOG("GA fail: alwaysUv set, no PIN configured");
    return statusOnly(out, CTAP2_ERR_PIN_REQUIRED);
  }

  WA_LOG("GA: cred matched, requesting UP for rp=%s", rpId);

  // ── User presence ───────────────────────────────────────────────────
  if (!requestUserPresence(rpId)) {
    WA_LOG("GA fail: UP denied/timeout");
    return statusOnly(out, CTAP2_ERR_OPERATION_DENIED);
  }
  WA_LOG("GA: UP granted, signing");

  // ── hmac-secret extension processing ─────────────────────────────────
  // Per CTAP2 §12.5: only single-salt (32 B) or double-salt (64 B) is
  // valid, with the encrypted form being one AES-CBC block longer.
  static uint8_t hmacResp[64];
  size_t   hmacRespLen = 0;
  if (reqHmacSecret) {
    if (hmacProto != 1) {
      WA_LOG("GA fail: hmac-secret unsupported proto=%llu", (unsigned long long)hmacProto);
      return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    }
    if (hmacSaltEncLen != 32 && hmacSaltEncLen != 64) {
      WA_LOG("GA fail: hmac-secret saltEnc len=%u (want 32 or 64)",
             (unsigned)hmacSaltEncLen);
      return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    }

    // Proto v1 sharedSecret = SHA-256(ECDH(devPriv, hostPub).X). Stash the
    // result in s_gna.hmacShared so GetNextAssertion can re-encrypt per-cred
    // outputs with the same shared secret.
    uint8_t sharedX[32];
    if (!WebAuthnCrypto::ecdhComputeSharedX(hmacPeerPub, sharedX)) {
      WA_LOG("GA fail: hmac-secret ECDH compute");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    WebAuthnCrypto::sha256(sharedX, 32, s_gna.hmacShared);

    // Verify saltAuth = HMAC(shared, saltEnc) truncated to 16 B (proto v1)
    uint8_t calcAuth[32];
    WebAuthnCrypto::hmacSha256(s_gna.hmacShared, 32, hmacSaltEnc, hmacSaltEncLen, calcAuth);
    if (hmacSaltAuthLen != 16 || memcmp(calcAuth, hmacSaltAuth, 16) != 0) {
      WA_LOG("GA fail: hmac-secret saltAuth mismatch");
      return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    }

    // Decrypt saltEnc with zero IV → s_gna.hmacSaltDec (also re-used in GNA).
    static const uint8_t zeroIv[16] = {0};
    memset(s_gna.hmacSaltDec, 0, sizeof(s_gna.hmacSaltDec));
    if (!WebAuthnCrypto::aes256CbcDecrypt(s_gna.hmacShared, zeroIv,
                                          hmacSaltEnc, hmacSaltEncLen, s_gna.hmacSaltDec)) {
      WA_LOG("GA fail: hmac-secret saltEnc decrypt");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    s_gna.hmacSaltLen = hmacSaltEncLen;

    // Per-cred secret (64 B; we use the no-UV half since no PIN/UV state)
    uint8_t cred_random[64];
    if (!WebAuthnCrypto::deriveHmacSecret(winnerCredId, winnerCredIdLen, cred_random)) {
      WA_LOG("GA fail: hmac-secret deriveHmacSecret");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    const uint8_t* variant = cred_random;  // FLAG_UV not set → no-UV half

    // out_plain[i] = HMAC(variant, salt_dec[i*32..(i+1)*32])
    uint8_t out_plain[64];
    WebAuthnCrypto::hmacSha256(variant, 32, s_gna.hmacSaltDec, 32, out_plain);
    if (hmacSaltEncLen == 64) {
      WebAuthnCrypto::hmacSha256(variant, 32, s_gna.hmacSaltDec + 32, 32, out_plain + 32);
    }

    // Encrypt back with the shared key, zero IV
    if (!WebAuthnCrypto::aes256CbcEncrypt(s_gna.hmacShared, zeroIv, out_plain,
                                          hmacSaltEncLen, hmacResp)) {
      WA_LOG("GA fail: hmac-secret response encrypt");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    hmacRespLen = hmacSaltEncLen;
    memset(cred_random, 0, sizeof(cred_random));
  }

  // ── Build authData (no attestedCredentialData this time) ────────────
  uint32_t counter = CredentialStore::bumpCounter();

  // Build the response extensions CBOR if hmac-secret was processed.
  static uint8_t gaExt[128];
  size_t  gaExtLen = 0;
  uint8_t gaFlags = FLAG_UP;
  if (gaUv) gaFlags |= FLAG_UV;
  if (hmacRespLen) {
    CborWriter we(gaExt, sizeof(gaExt));
    we.beginMap(1);
      we.putText("hmac-secret"); we.putBytes(hmacResp, hmacRespLen);
    if (!we.ok()) {
      WA_LOG("GA fail: extensions CBOR overflow");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    gaExtLen = we.size();
    gaFlags |= FLAG_ED;
  }

  static uint8_t authData[256];
  size_t   authLen = writeAuthData(authData, sizeof(authData), rpIdHash,
                                   gaFlags, counter, nullptr, 0,
                                   gaExtLen ? gaExt : nullptr, gaExtLen);
  if (!authLen) {
    WA_LOG("GA fail: writeAuthData (counter=%lu extLen=%u)",
           (unsigned long)counter, (unsigned)gaExtLen);
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // sig = ECDSA(privKey, SHA-256(authData || clientDataHash))
  static uint8_t sigInput[256 + 32];
  size_t  sigInputLen = authLen + 32;
  if (sigInputLen > sizeof(sigInput)) {
    WA_LOG("GA fail: sigInput overflow (%u > %u)",
           (unsigned)sigInputLen, (unsigned)sizeof(sigInput));
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  memcpy(sigInput, authData, authLen);
  memcpy(sigInput + authLen, clientDataHash, 32);
  uint8_t sigHash[32];
  WebAuthnCrypto::sha256(sigInput, sigInputLen, sigHash);
  uint8_t sigDer[72]; size_t sigLen = 0;
  if (!WebAuthnCrypto::ecdsaP256SignDer(winnerPriv, sigHash, sigDer, &sigLen)) {
    WA_LOG("GA fail: ecdsaP256SignDer");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  WA_LOG("GA: signed (authLen=%u sigLen=%u credIdLen=%u)",
         (unsigned)authLen, (unsigned)sigLen, (unsigned)winnerCredIdLen);

  // Optional largeBlobKey extension output (top-level field 0x07).
  uint8_t lbKey[32];
  bool    lbKeyReady = false;
  if (reqLargeBlobKey) {
    if (WebAuthnCrypto::deriveLargeBlobKey(winnerCredId, winnerCredIdLen, lbKey)) {
      lbKeyReady = true;
    } else {
      WA_LOG("GA: largeBlobKey derive failed - omitting");
    }
  }

  // ── Encode response ────────────────────────────────────────────────
  out[0] = CTAP2_OK;
  CborWriter w(out + 1, outMax - 1);
  // Canonical CBOR: shorter text key first → "id" (2) before "type" (4).
  // For resident creds: include 0x04 user (always) and 0x05 numberOfCredentials
  // (only when > 1, per CTAP2 §6.2) so the browser knows which account signed.
  bool hasUserName = isResident && resUserName[0] != '\0';
  int  respKeys    = 3
                   + (isResident ? 1 : 0)                  // 0x04 user
                   + (isResident && numCreds > 1 ? 1 : 0)  // 0x05 numberOfCredentials
                   + (lbKeyReady ? 1 : 0);                 // 0x07 largeBlobKey
  w.beginMap(respKeys);
    w.putUint(0x01);
      w.beginMap(2);
        w.putText("id");   w.putBytes(winnerCredId, winnerCredIdLen);
        w.putText("type"); w.putText("public-key");
    w.putUint(0x02);  w.putBytes(authData, authLen);
    w.putUint(0x03);  w.putBytes(sigDer, sigLen);
    if (isResident) {
      w.putUint(0x04);
      w.beginMap(hasUserName ? 2 : 1);
        w.putText("id");   w.putBytes(resUserId, resUserIdLen);
        if (hasUserName) { w.putText("name"); w.putText(resUserName); }
      if (numCreds > 1) {
        w.putUint(0x05);  w.putUint((uint64_t)numCreds);
      }
    }
    if (lbKeyReady) {
      w.putUint(0x07);  w.putBytes(lbKey, sizeof(lbKey));
    }
  if (lbKeyReady) memset(lbKey, 0, sizeof(lbKey));

  if (!w.ok()) {
    WA_LOG("GA fail: response CBOR encoder overflow (outMax=%u)", (unsigned)outMax);
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // Arm GetNextAssertion if more creds match. The cred list, hmacShared and
  // hmacSaltDec were already populated above; the rest is bookkeeping.
  if (isResident && numCreds > 1) {
    s_gna.active      = true;
    s_gna.lastMs      = (uint32_t)millis();
    s_gna.credIdx     = 1;        // index 0 was returned in this GA
    s_gna.flags       = gaFlags & ~FLAG_ED;  // FLAG_ED added per-cred
    s_gna.hmacEnabled  = (hmacRespLen > 0);
    s_gna.largeBlobKey = reqLargeBlobKey;
    memcpy(s_gna.clientDataHash, clientDataHash, 32);
    memcpy(s_gna.rpIdHash, rpIdHash, 32);
    WA_LOG("GA: GNA armed credIdx=1/%d hmac=%d", numCreds, (int)s_gna.hmacEnabled);
  } else {
    s_gna.active = false;
  }

  WA_LOG("GA ok: respLen=%u resident=%d numCreds=%d",
         (unsigned)(1 + w.size()), (int)isResident, numCreds);
  return (uint16_t)(1 + w.size());
}

// ── GetNextAssertion ──────────────────────────────────────────────────
// CTAP 2.1 §6.3. No request body — uses cached state from the prior
// authenticatorGetAssertion. Returns one signed assertion per call until
// all matching resident creds are exhausted (or 30 s idle / canceled).

uint16_t Ctap2::_handleGetNextAssertion(uint8_t* out, uint16_t outMax)
{
  if (!s_gna.active) {
    WA_LOG("GNA fail: no pending session");
    return statusOnly(out, CTAP2_ERR_NOT_ALLOWED);
  }
  uint32_t now = (uint32_t)millis();
  if (now - s_gna.lastMs > 30000) {
    WA_LOG("GNA fail: 30 s timeout");
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_NOT_ALLOWED);
  }
  if (s_gna.credIdx >= s_gna.credCount) {
    WA_LOG("GNA fail: no more creds (idx=%d count=%d)",
           s_gna.credIdx, s_gna.credCount);
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_NOT_ALLOWED);
  }

  const CredentialStore::ResidentCredRecord& c = s_gna.creds[s_gna.credIdx];

  uint8_t priv[32];
  if (!CredentialStore::decodeCredentialId(c.credId, CredentialStore::kCredIdSize,
                                           s_gna.rpIdHash, priv)) {
    WA_LOG("GNA fail: decodeCredentialId");
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // hmac-secret per-cred: derive cred_random from this cred's credId, then
  // re-encrypt with the GA-cached shared secret + zero IV.
  static uint8_t gnaHmacResp[64];
  size_t  gnaHmacRespLen = 0;
  if (s_gna.hmacEnabled) {
    uint8_t cred_random[64];
    if (!WebAuthnCrypto::deriveHmacSecret(c.credId, CredentialStore::kCredIdSize,
                                          cred_random)) {
      memset(priv, 0, sizeof(priv));
      s_gna.active = false;
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    const uint8_t* variant = cred_random;  // no-UV half (matches GA)
    uint8_t out_plain[64];
    WebAuthnCrypto::hmacSha256(variant, 32, s_gna.hmacSaltDec, 32, out_plain);
    if (s_gna.hmacSaltLen == 64) {
      WebAuthnCrypto::hmacSha256(variant, 32, s_gna.hmacSaltDec + 32, 32, out_plain + 32);
    }
    static const uint8_t zeroIv[16] = {0};
    bool encOk = WebAuthnCrypto::aes256CbcEncrypt(s_gna.hmacShared, zeroIv,
                                                  out_plain, s_gna.hmacSaltLen,
                                                  gnaHmacResp);
    memset(cred_random, 0, sizeof(cred_random));
    if (!encOk) {
      memset(priv, 0, sizeof(priv));
      s_gna.active = false;
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    gnaHmacRespLen = s_gna.hmacSaltLen;
  }

  // Build extensions CBOR (only if hmac-secret active).
  static uint8_t gnaExt[128];
  size_t  gnaExtLen = 0;
  uint8_t flags = s_gna.flags;
  if (gnaHmacRespLen) {
    CborWriter we(gnaExt, sizeof(gnaExt));
    we.beginMap(1);
      we.putText("hmac-secret"); we.putBytes(gnaHmacResp, gnaHmacRespLen);
    if (!we.ok()) {
      memset(priv, 0, sizeof(priv));
      s_gna.active = false;
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    gnaExtLen = we.size();
    flags |= FLAG_ED;
  }

  uint32_t counter = CredentialStore::bumpCounter();
  static uint8_t authData[256];
  size_t authLen = writeAuthData(authData, sizeof(authData), s_gna.rpIdHash,
                                 flags, counter, nullptr, 0,
                                 gnaExtLen ? gnaExt : nullptr, gnaExtLen);
  if (!authLen) {
    memset(priv, 0, sizeof(priv));
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  static uint8_t sigInput[256 + 32];
  size_t sigInputLen = authLen + 32;
  if (sigInputLen > sizeof(sigInput)) {
    memset(priv, 0, sizeof(priv));
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  memcpy(sigInput, authData, authLen);
  memcpy(sigInput + authLen, s_gna.clientDataHash, 32);
  uint8_t sigHash[32];
  WebAuthnCrypto::sha256(sigInput, sigInputLen, sigHash);
  uint8_t sigDer[72]; size_t sigLen = 0;
  bool signedOk = WebAuthnCrypto::ecdsaP256SignDer(priv, sigHash, sigDer, &sigLen);
  memset(priv, 0, sizeof(priv));
  if (!signedOk) {
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  // Optional largeBlobKey for THIS cred (each GNA response carries its own).
  uint8_t lbKey[32];
  bool    lbKeyReady = false;
  if (s_gna.largeBlobKey
      && WebAuthnCrypto::deriveLargeBlobKey(c.credId, CredentialStore::kCredIdSize, lbKey)) {
    lbKeyReady = true;
  }

  bool hasUserName = c.userName[0] != '\0';
  out[0] = CTAP2_OK;
  CborWriter w(out + 1, outMax - 1);
  // Same shape as GA but no 0x05 numberOfCredentials (host already knows).
  int respKeys = 4 + (lbKeyReady ? 1 : 0);
  w.beginMap(respKeys);
    w.putUint(0x01);
      w.beginMap(2);
        w.putText("id");   w.putBytes(c.credId, CredentialStore::kCredIdSize);
        w.putText("type"); w.putText("public-key");
    w.putUint(0x02); w.putBytes(authData, authLen);
    w.putUint(0x03); w.putBytes(sigDer, sigLen);
    w.putUint(0x04);
      w.beginMap(hasUserName ? 2 : 1);
        w.putText("id");   w.putBytes(c.userId, c.userIdLen);
        if (hasUserName) { w.putText("name"); w.putText(c.userName); }
    if (lbKeyReady) {
      w.putUint(0x07); w.putBytes(lbKey, sizeof(lbKey));
    }
  if (lbKeyReady) memset(lbKey, 0, sizeof(lbKey));

  if (!w.ok()) {
    s_gna.active = false;
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }

  s_gna.credIdx++;
  s_gna.lastMs = now;
  if (s_gna.credIdx >= s_gna.credCount) s_gna.active = false;

  WA_LOG("GNA ok: idx=%d/%d respLen=%u",
         s_gna.credIdx, s_gna.credCount, (unsigned)(1 + w.size()));
  return (uint16_t)(1 + w.size());
}

// ── ClientPIN ─────────────────────────────────────────────────────────
// Proto v1 only. Subcommands implemented:
//   0x01 getPINRetries
//   0x02 getKeyAgreement
//   0x03 setPIN
//   0x04 changePIN
//   0x05 getPinToken                                   (legacy)
//   0x07 getUVRetries  → CTAP2_ERR_INVALID_OPTION      (no biometrics)
//   0x09 getPinUvAuthTokenUsingPinWithPermissions      (CTAP 2.1)

namespace {

// Static floor; runtime min is `CredentialStore::getMinPinLen()` which the
// host can raise via AuthenticatorConfig.setMinPINLength.
constexpr uint8_t kPinMinLength = 4;

// Compute the proto v1 sharedSecret = SHA-256(ECDH(devPriv, peerPub).X).
bool deriveSharedSecretV1(const uint8_t peerPub[65], uint8_t shared[32])
{
  uint8_t sharedX[32];
  if (!WebAuthnCrypto::ecdhComputeSharedX(peerPub, sharedX)) return false;
  WebAuthnCrypto::sha256(sharedX, 32, shared);
  return true;
}

// Encrypt the 16-byte pinUvAuthToken back to the host with shared key + zero
// IV (proto v1). Output is 16 bytes of ciphertext.
bool encryptToken(const uint8_t shared[32], uint8_t out[16])
{
  static const uint8_t zeroIv[16] = {0};
  return WebAuthnCrypto::aes256CbcEncrypt(shared, zeroIv, paut_token, 16, out);
}

}  // namespace

uint16_t Ctap2::_handleClientPin(const uint8_t* req, uint16_t reqLen,
                                 uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  uint64_t protocol = 0;
  uint64_t subcmd   = 0;
  uint8_t  peerPub[65];                bool gotPeerPub  = false;
  const uint8_t* pinUvAuthParam = nullptr;  size_t pupLen = 0;
  const uint8_t* newPinEnc      = nullptr;  size_t newPinEncLen = 0;
  const uint8_t* pinHashEnc     = nullptr;  size_t pinHashEncLen = 0;
  uint64_t permissions = 0;
  // rpId text from key 0x0A is hashed inline; keep a 32-byte slot.
  uint8_t  rpIdHash[32];               bool gotRpId = false;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01:  // pinUvAuthProtocol
        if (!r.readUint(&protocol)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x02:  // subCommand
        if (!r.readUint(&subcmd)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x03:  // keyAgreement (peer COSE_Key)
        if (!readCoseEcdhKey(r, peerPub)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        gotPeerPub = true;
        break;
      case 0x04:  // pinUvAuthParam
        if (!r.readBytes(&pinUvAuthParam, &pupLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x05:  // newPinEnc
        if (!r.readBytes(&newPinEnc, &newPinEncLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x06:  // pinHashEnc
        if (!r.readBytes(&pinHashEnc, &pinHashEncLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x09:  // permissions
        if (!r.readUint(&permissions)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x0A: {  // rpId
        const char* s; size_t n;
        if (!r.readText(&s, &n)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        WebAuthnCrypto::sha256((const uint8_t*)s, n, rpIdHash);
        gotRpId = true;
        break;
      }
      default:
        r.skip();
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  if (protocol != 0 && protocol != 1) {
    WA_LOG("CP fail: unsupported pinUvAuthProtocol=%llu", (unsigned long long)protocol);
    return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
  }

  // ── 0x01 getPINRetries ───────────────────────────────────────────────
  if (subcmd == 0x01) {
    uint8_t retries = kPinMaxRetries;
    if (CredentialStore::isPinSet()) {
      uint8_t hash[16], len;
      CredentialStore::getPinHash(hash, &len, &retries);
    }
    WA_LOG("CP getPINRetries -> %u", retries);
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(1);
      w.putUint(0x03);  w.putUint(retries);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    return (uint16_t)(1 + w.size());
  }

  // ── 0x02 getKeyAgreement ─────────────────────────────────────────────
  if (subcmd == 0x02) {
    uint8_t pub[65];
    if (!WebAuthnCrypto::getEphemeralPublicKey(pub))
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(1);
      w.putUint(0x01);
      w.beginMap(5);
        w.putUint(1);         w.putUint(2);
        w.putUint(3);         w.putInt(COSE_ECDH_HKDF_256);
        w.putInt(-1);         w.putUint(1);
        w.putInt(-2);         w.putBytes(pub + 1, 32);
        w.putInt(-3);         w.putBytes(pub + 33, 32);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("CP getKeyAgreement ok");
    return (uint16_t)(1 + w.size());
  }

  // ── 0x07 getUVRetries — biometrics not supported ─────────────────────
  if (subcmd == 0x07) {
    return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
  }

  // The remaining subcommands all need ECDH negotiation.
  if (subcmd != 0x03 && subcmd != 0x04 && subcmd != 0x05 && subcmd != 0x09) {
    WA_LOG("CP fail: unsupported subcommand=%llu", (unsigned long long)subcmd);
    return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
  }
  if (!gotPeerPub) {
    WA_LOG("CP fail: missing keyAgreement for subcmd=%llu", (unsigned long long)subcmd);
    return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
  }
  uint8_t shared[32];
  if (!deriveSharedSecretV1(peerPub, shared)) {
    WA_LOG("CP fail: ECDH compute");
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  }
  static const uint8_t zeroIv[16] = {0};

  // Boot-fail soft block (per CTAP2 §6.5.5.6).
  if (paut_locked_until_pc) {
    WA_LOG("CP fail: locked until power cycle");
    return statusOnly(out, CTAP2_ERR_PIN_AUTH_BLOCKED);
  }

  // ── 0x03 setPIN ──────────────────────────────────────────────────────
  if (subcmd == 0x03) {
    if (CredentialStore::isPinSet()) {
      WA_LOG("CP setPIN fail: already set");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    if (!pinUvAuthParam || !newPinEnc || newPinEncLen != 64) {
      WA_LOG("CP setPIN fail: missing/bad params (newPinEncLen=%u)",
             (unsigned)newPinEncLen);
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    }
    // pinUvAuthParam = HMAC(sharedSecret, newPinEnc) trunc 16 (proto v1).
    // NOTE: the auth tag is keyed with the per-call shared secret, NOT the
    // pinUvAuthToken — that token is only used by MC/GA after a getPinToken.
    if (pupLen != 16) {
      WA_LOG("CP setPIN fail: pupLen=%u (want 16)", (unsigned)pupLen);
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    {
      uint8_t calc[32];
      WebAuthnCrypto::hmacSha256(shared, 32, newPinEnc, newPinEncLen, calc);
      uint8_t d = 0;
      for (size_t i = 0; i < 16; i++) d |= (uint8_t)(calc[i] ^ pinUvAuthParam[i]);
      if (d != 0) {
        WA_LOG("CP setPIN fail: pinUvAuthParam mismatch");
        return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
      }
    }

    uint8_t paddedPin[64];
    if (!WebAuthnCrypto::aes256CbcDecrypt(shared, zeroIv,
                                          newPinEnc, newPinEncLen, paddedPin))
      return statusOnly(out, CTAP2_ERR_PROCESSING);

    // Find the actual PIN length (UTF-8 NUL-terminated within the 64-byte pad).
    uint8_t pinLen = 0;
    while (pinLen < 64 && paddedPin[pinLen] != 0) pinLen++;
    uint8_t minLen = CredentialStore::getMinPinLen();
    if (pinLen < minLen) {
      WA_LOG("CP setPIN fail: pin too short (%u < %u)",
             (unsigned)pinLen, (unsigned)minLen);
      memset(paddedPin, 0, sizeof(paddedPin));
      return statusOnly(out, CTAP2_ERR_PIN_POLICY_VIOLATION);
    }

    uint8_t pinHash[32];
    WebAuthnCrypto::sha256(paddedPin, pinLen, pinHash);
    memset(paddedPin, 0, sizeof(paddedPin));

    if (!CredentialStore::setPinHash(pinHash, pinLen)) {
      WA_LOG("CP setPIN fail: storage write");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    Ctap2::initPinAuthToken();  // fresh token
    WA_LOG("CP setPIN ok (pinLen=%u)", (unsigned)pinLen);
    return statusOnly(out, CTAP2_OK);
  }

  // The remaining subcommands all verify against an existing stored PIN.
  if (!CredentialStore::isPinSet()) {
    WA_LOG("CP fail: PIN not set (subcmd=%llu)", (unsigned long long)subcmd);
    return statusOnly(out, CTAP2_ERR_PIN_NOT_SET);
  }
  uint8_t storedHash[16], storedLen, retries;
  CredentialStore::getPinHash(storedHash, &storedLen, &retries);
  if (retries == 0) {
    WA_LOG("CP fail: PIN blocked (retries=0)");
    return statusOnly(out, CTAP2_ERR_PIN_BLOCKED);
  }
  if (!pinHashEnc || pinHashEncLen != 16) {
    WA_LOG("CP fail: missing pinHashEnc");
    return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
  }

  // Decrypt + compare the host-supplied PIN hash.
  uint8_t hostPinHash[16];
  if (!WebAuthnCrypto::aes256CbcDecrypt(shared, zeroIv,
                                        pinHashEnc, 16, hostPinHash))
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  uint8_t diff = 0;
  for (size_t i = 0; i < 16; i++) diff |= (uint8_t)(storedHash[i] ^ hostPinHash[i]);
  if (diff != 0) {
    // Bad PIN: decrement persistent retries, bump per-boot fail counter.
    CredentialStore::decrementPinRetries();
    paut_boot_fails++;
    if (paut_boot_fails >= 3) paut_locked_until_pc = true;
    if (retries - 1 == 0) {
      WA_LOG("CP fail: PIN blocked after this attempt");
      return statusOnly(out, CTAP2_ERR_PIN_BLOCKED);
    }
    if (paut_locked_until_pc) {
      WA_LOG("CP fail: PIN auth blocked until power cycle");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_BLOCKED);
    }
    WA_LOG("CP fail: PIN invalid (remaining=%u)", (unsigned)(retries - 1));
    return statusOnly(out, CTAP2_ERR_PIN_INVALID);
  }

  // PIN verified. Reset both retry counters + boot fail counter.
  CredentialStore::resetPinRetries();
  paut_boot_fails = 0;

  // ── 0x04 changePIN ──────────────────────────────────────────────────
  if (subcmd == 0x04) {
    if (!pinUvAuthParam || !newPinEnc || newPinEncLen != 64) {
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    }
    // pinUvAuthParam = HMAC(shared, newPinEnc || pinHashEnc) trunc 16 (proto v1)
    uint8_t macInput[64 + 16];
    memcpy(macInput, newPinEnc, 64);
    memcpy(macInput + 64, pinHashEnc, 16);
    uint8_t calc[32];
    WebAuthnCrypto::hmacSha256(shared, 32, macInput, sizeof(macInput), calc);
    if (pupLen != 16) return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    diff = 0;
    for (size_t i = 0; i < 16; i++) diff |= (uint8_t)(calc[i] ^ pinUvAuthParam[i]);
    if (diff != 0) {
      WA_LOG("CP changePIN fail: pinUvAuthParam mismatch");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }

    uint8_t paddedPin[64];
    if (!WebAuthnCrypto::aes256CbcDecrypt(shared, zeroIv,
                                          newPinEnc, 64, paddedPin))
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    uint8_t pinLen = 0;
    while (pinLen < 64 && paddedPin[pinLen] != 0) pinLen++;
    if (pinLen < CredentialStore::getMinPinLen()) {
      memset(paddedPin, 0, sizeof(paddedPin));
      return statusOnly(out, CTAP2_ERR_PIN_POLICY_VIOLATION);
    }
    uint8_t newHash[32];
    WebAuthnCrypto::sha256(paddedPin, pinLen, newHash);
    memset(paddedPin, 0, sizeof(paddedPin));

    if (!CredentialStore::setPinHash(newHash, pinLen))
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    Ctap2::initPinAuthToken();
    WA_LOG("CP changePIN ok (pinLen=%u)", (unsigned)pinLen);
    return statusOnly(out, CTAP2_OK);
  }

  // ── 0x05 getPinToken (legacy) ─────────────────────────────────────────
  // ── 0x09 getPinUvAuthTokenUsingPinWithPermissions ─────────────────────
  if (subcmd == 0x05 || subcmd == 0x09) {
    if (subcmd == 0x09) {
      paut_permissions = (uint8_t)permissions;
      paut_has_rp_id   = gotRpId;
      if (gotRpId) memcpy(paut_rp_id_hash, rpIdHash, 32);
    } else {
      // Legacy 0x05: implicit MC | GA, no rpId binding.
      paut_permissions = PERM_MC | PERM_GA;
      paut_has_rp_id   = false;
    }
    paut_last_use_ms = (uint32_t)millis();   // fresh issue → reset idle timer

    uint8_t encrypted[16];
    if (!encryptToken(shared, encrypted))
      return statusOnly(out, CTAP2_ERR_PROCESSING);

    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(1);
      w.putUint(0x02);   w.putBytes(encrypted, 16);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("CP %s ok perms=0x%02x rpLock=%d",
           subcmd == 0x05 ? "getPinToken" : "getPinUvAuthTokenUsingPin",
           (unsigned)paut_permissions, (int)paut_has_rp_id);
    return (uint16_t)(1 + w.size());
  }

  return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
}

// ── CredentialManagement ──────────────────────────────────────────────
// CTAP 2.1 §6.8. All subcommands except 0x03/0x05 (continuation) require
// pinUvAuthParam = LEFT(HMAC-SHA-256(paut_token, subCmd || subCmdParamsCBOR), 16)
// and PERM_CM in the active token.

uint16_t Ctap2::_handleCredentialManagement(const uint8_t* req, uint16_t reqLen,
                                             uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  uint64_t       subCmd           = 0;
  uint64_t       protocol         = 0;
  const uint8_t* pinUvAuthParam   = nullptr; size_t pupLen = 0;
  const uint8_t* subCmdParamsPtr  = nullptr; size_t subCmdParamsLen = 0;
  uint8_t        scpRpIdHash[32];            bool   gotScpRpIdHash = false;
  uint8_t        scpCredId[CredentialStore::kCredIdSize]; size_t scpCredIdLen = 0;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01:
        if (!r.readUint(&subCmd)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x02: {  // subCommandParams — capture raw CBOR bytes for pinUvAuthParam mac
        size_t paramStart = r.pos();
        size_t pmapCount;
        if (!r.readMapHeader(&pmapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < pmapCount; j++) {
          uint64_t pk;
          if (!r.readUint(&pk)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (pk == 0x01) {
            if (r.peekMajor() == CBOR_BYTES) {
              // rpIdHash (32 bytes) for enumerateCredentialsBegin
              const uint8_t* p; size_t n;
              if (!r.readBytes(&p, &n)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              if (n == 32) { memcpy(scpRpIdHash, p, 32); gotScpRpIdHash = true; }
            } else if (r.peekMajor() == CBOR_MAP) {
              // credentialDescriptor { "id": credId, "type": "public-key" }
              size_t cdMap;
              if (!r.readMapHeader(&cdMap)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
              for (size_t kk = 0; kk < cdMap; kk++) {
                const char* key; size_t klen;
                if (!r.readText(&key, &klen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
                if (klen == 2 && memcmp(key, "id", 2) == 0) {
                  const uint8_t* p; size_t n;
                  if (!r.readBytes(&p, &n) || n > CredentialStore::kCredIdSize)
                    return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
                  memcpy(scpCredId, p, n); scpCredIdLen = n;
                } else { r.skip(); }
              }
            } else { r.skip(); }
          } else { r.skip(); }
        }
        subCmdParamsPtr = req + paramStart;
        subCmdParamsLen = r.pos() - paramStart;
        break;
      }
      case 0x03:
        if (!r.readUint(&protocol)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x04:
        if (!r.readBytes(&pinUvAuthParam, &pupLen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      default:
        r.skip();
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  // Subcommands 0x03 and 0x05 are continuation — no pinUvAuthParam required.
  bool needPinAuth = (subCmd == 0x01 || subCmd == 0x02 || subCmd == 0x04 || subCmd == 0x06);
  if (needPinAuth) {
    if (!pinUvAuthParam || pupLen != 16)
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    // data = subCmd(1B) || subCmdParamsCBOR
    static uint8_t cmAuthData[256];
    cmAuthData[0] = (uint8_t)subCmd;
    size_t cmAuthLen = 1;
    if (subCmdParamsPtr && subCmdParamsLen) {
      if (1 + subCmdParamsLen > sizeof(cmAuthData))
        return statusOnly(out, CTAP2_ERR_REQUEST_TOO_LARGE);
      memcpy(cmAuthData + 1, subCmdParamsPtr, subCmdParamsLen);
      cmAuthLen += subCmdParamsLen;
    }
    if (!verifyPinUvAuthParam(protocol, cmAuthData, cmAuthLen, pinUvAuthParam, pupLen)) {
      WA_LOG("CM fail: pinUvAuthParam mismatch (subCmd=0x%02lx)", (unsigned long)subCmd);
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    if ((paut_permissions & PERM_CM) == 0) {
      WA_LOG("CM fail: token lacks CM perm (perms=0x%02x)", (unsigned)paut_permissions);
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
  }

  // ── 0x01 getCredsMetadata ────────────────────────────────────────────
  if (subCmd == 0x01) {
    int total = 0;
    CredentialStore::enumAllResidentCreds(
      [](const CredentialStore::ResidentCredRecord&, void* p) { (*(int*)p)++; }, &total);
    int remaining = (int)kMaxResidentCreds - total;
    if (remaining < 0) remaining = 0;
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(2);
      w.putUint(0x01); w.putUint((uint64_t)total);
      w.putUint(0x02); w.putUint((uint64_t)remaining);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("CM getCredsMetadata: existing=%d remaining=%d", total, remaining);
    return (uint16_t)(1 + w.size());
  }

  // ── 0x02 enumerateRPsBegin ───────────────────────────────────────────
  if (subCmd == 0x02) {
    s_cm_rp_count = 0;
    s_cm_rp_idx   = 0;
    CredentialStore::enumAllResidentCreds(
      [](const CredentialStore::ResidentCredRecord& rec, void*) {
        for (int i = 0; i < s_cm_rp_count; i++) {
          if (memcmp(s_cm_rp_list[i].rpIdHash, rec.rpIdHash, 32) == 0) return;
        }
        if (s_cm_rp_count >= 16) return;
        memcpy(s_cm_rp_list[s_cm_rp_count].rpIdHash, rec.rpIdHash, 32);
        strncpy(s_cm_rp_list[s_cm_rp_count].rpId, rec.rpId, 127);
        s_cm_rp_list[s_cm_rp_count].rpId[127] = '\0';
        s_cm_rp_count++;
      }, nullptr);
    if (s_cm_rp_count == 0) {
      WA_LOG("CM enumerateRPsBegin: no credentials stored");
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    }
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    // CTAP 2.1 §6.8.3: 0x03 = rp{id}, 0x04 = rpIDHash, 0x05 = totalRPs.
    w.beginMap(3);
      w.putUint(0x03); w.beginMap(1); w.putText("id"); w.putText(s_cm_rp_list[0].rpId);
      w.putUint(0x04); w.putBytes(s_cm_rp_list[0].rpIdHash, 32);
      w.putUint(0x05); w.putUint((uint64_t)s_cm_rp_count);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    s_cm_rp_idx = 1;
    WA_LOG("CM enumerateRPsBegin: totalRPs=%d first=%s", s_cm_rp_count, s_cm_rp_list[0].rpId);
    return (uint16_t)(1 + w.size());
  }

  // ── 0x03 enumerateRPsGetNextRP ──────────────────────────────────────
  if (subCmd == 0x03) {
    if (s_cm_rp_idx >= s_cm_rp_count)
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    // CTAP 2.1 §6.8.3: 0x03 = rp{id}, 0x04 = rpIDHash.
    w.beginMap(2);
      w.putUint(0x03); w.beginMap(1); w.putText("id"); w.putText(s_cm_rp_list[s_cm_rp_idx].rpId);
      w.putUint(0x04); w.putBytes(s_cm_rp_list[s_cm_rp_idx].rpIdHash, 32);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("CM enumerateRPsGetNextRP: idx=%d rpId=%s",
           s_cm_rp_idx, s_cm_rp_list[s_cm_rp_idx].rpId);
    s_cm_rp_idx++;
    return (uint16_t)(1 + w.size());
  }

  // ── 0x04 enumerateCredentialsBegin ──────────────────────────────────
  if (subCmd == 0x04) {
    if (!gotScpRpIdHash) {
      WA_LOG("CM enumerateCredentialsBegin: missing rpIdHash");
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    }
    s_cm_cred_count = 0;
    s_cm_cred_idx   = 0;
    CredentialStore::enumResidentCreds(scpRpIdHash,
      [](const CredentialStore::ResidentCredRecord& rec, void*) {
        if (s_cm_cred_count >= 16) return;
        s_cm_cred_list[s_cm_cred_count++] = rec;
      }, nullptr);
    if (s_cm_cred_count == 0)
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);

    const CredentialStore::ResidentCredRecord& c0 = s_cm_cred_list[0];
    uint8_t priv[32], pub[65];
    if (!CredentialStore::decodeCredentialId(c0.credId, CredentialStore::kCredIdSize,
                                             scpRpIdHash, priv))
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    bool derivedOk = WebAuthnCrypto::ecdsaP256DerivePub(priv, pub);
    memset(priv, 0, sizeof(priv));
    if (!derivedOk) return statusOnly(out, CTAP2_ERR_PROCESSING);

    bool hasName = c0.userName[0] != '\0';
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(4);
      w.putUint(0x06);
        w.beginMap(hasName ? 2 : 1);
          w.putText("id"); w.putBytes(c0.userId, c0.userIdLen);
          if (hasName) { w.putText("name"); w.putText(c0.userName); }
      w.putUint(0x07);
        w.beginMap(2);
          w.putText("id");   w.putBytes(c0.credId, CredentialStore::kCredIdSize);
          w.putText("type"); w.putText("public-key");
      w.putUint(0x08);
        w.beginMap(5);
          w.putUint(1); w.putUint(2);
          w.putUint(3); w.putInt(-7);
          w.putInt(-1); w.putUint(1);
          w.putInt(-2); w.putBytes(pub + 1, 32);
          w.putInt(-3); w.putBytes(pub + 33, 32);
      w.putUint(0x09); w.putUint((uint64_t)s_cm_cred_count);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    s_cm_cred_idx = 1;
    WA_LOG("CM enumerateCredentialsBegin: totalCreds=%d", s_cm_cred_count);
    return (uint16_t)(1 + w.size());
  }

  // ── 0x05 enumerateCredentialsGetNextCredential ───────────────────────
  if (subCmd == 0x05) {
    if (s_cm_cred_idx >= s_cm_cred_count)
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    const CredentialStore::ResidentCredRecord& cn = s_cm_cred_list[s_cm_cred_idx];
    uint8_t priv[32], pub[65];
    if (!CredentialStore::decodeCredentialId(cn.credId, CredentialStore::kCredIdSize,
                                             cn.rpIdHash, priv))
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    bool derivedOk = WebAuthnCrypto::ecdsaP256DerivePub(priv, pub);
    memset(priv, 0, sizeof(priv));
    if (!derivedOk) return statusOnly(out, CTAP2_ERR_PROCESSING);

    bool hasName = cn.userName[0] != '\0';
    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(3);
      w.putUint(0x06);
        w.beginMap(hasName ? 2 : 1);
          w.putText("id"); w.putBytes(cn.userId, cn.userIdLen);
          if (hasName) { w.putText("name"); w.putText(cn.userName); }
      w.putUint(0x07);
        w.beginMap(2);
          w.putText("id");   w.putBytes(cn.credId, CredentialStore::kCredIdSize);
          w.putText("type"); w.putText("public-key");
      w.putUint(0x08);
        w.beginMap(5);
          w.putUint(1); w.putUint(2);
          w.putUint(3); w.putInt(-7);
          w.putInt(-1); w.putUint(1);
          w.putInt(-2); w.putBytes(pub + 1, 32);
          w.putInt(-3); w.putBytes(pub + 33, 32);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("CM enumerateCredentialsGetNextCredential: idx=%d", s_cm_cred_idx);
    s_cm_cred_idx++;
    return (uint16_t)(1 + w.size());
  }

  // ── 0x06 deleteCredential ────────────────────────────────────────────
  if (subCmd == 0x06) {
    if (scpCredIdLen != CredentialStore::kCredIdSize) {
      WA_LOG("CM deleteCredential: bad credId len=%u", (unsigned)scpCredIdLen);
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    }
    if (!CredentialStore::deleteResidentCredById(scpCredId)) {
      WA_LOG("CM deleteCredential: not found");
      return statusOnly(out, CTAP2_ERR_NO_CREDENTIALS);
    }
    WA_LOG("CM deleteCredential ok");
    return statusOnly(out, CTAP2_OK);
  }

  WA_LOG("CM fail: unsupported subCmd=0x%02lx", (unsigned long)subCmd);
  return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
}

// ── LargeBlobs ────────────────────────────────────────────────────────
// CTAP 2.1 §6.10. A single global byte blob keyed by per-cred largeBlobKey
// that the host derives from the MakeCredential extension. Get is always
// allowed; Set requires PERM_LBW (0x10) when a PIN is set.
//
// Set transactions can span multiple commands — host sends offset=0 with
// `length` to begin and chunks of bytes thereafter. We hold the partial
// buffer in BSS until either (a) all bytes received → atomic write, or
// (b) any non-LargeBlobs CBOR command lands → discard.

namespace {
struct LbWriteState {
  bool     active;
  uint32_t expectedLen;   // total size declared in the start chunk
  uint32_t writtenLen;    // bytes accumulated so far
  uint8_t  buf[CredentialStore::kMaxLargeBlobLen];
};
static LbWriteState s_lb;
}  // namespace

uint16_t Ctap2::_handleLargeBlobs(const uint8_t* req, uint16_t reqLen,
                                   uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  // Request map keys (CTAP 2.1 §6.10.2):
  //   0x01 get        — uint, length to read
  //   0x02 set        — bytes, chunk to write
  //   0x03 offset     — uint
  //   0x04 length     — uint, total expected size (only on first set chunk)
  //   0x05 pinUvAuthParam (set only)
  //   0x06 pinUvAuthProtocol
  bool          haveGet = false;
  bool          haveSet = false;
  uint64_t      getLen  = 0;
  const uint8_t* setBuf = nullptr; size_t setLen = 0;
  uint64_t      offset  = 0;       bool gotOffset = false;
  uint64_t      totalLen = 0;      bool gotTotalLen = false;
  const uint8_t* pinUvAuthParam = nullptr; size_t pupLen = 0;
  uint64_t      protocol = 0;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01:
        if (!r.readUint(&getLen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        haveGet = true;
        break;
      case 0x02:
        if (!r.readBytes(&setBuf, &setLen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        haveSet = true;
        break;
      case 0x03:
        if (!r.readUint(&offset)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        gotOffset = true;
        break;
      case 0x04:
        if (!r.readUint(&totalLen)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        gotTotalLen = true;
        break;
      case 0x05:
        if (!r.readBytes(&pinUvAuthParam, &pupLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x06:
        if (!r.readUint(&protocol)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      default:
        r.skip();
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  // Exactly one of get/set per request.
  if ((haveGet && haveSet) || (!haveGet && !haveSet))
    return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
  if (!gotOffset) return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);

  // ── 0x01 get ─────────────────────────────────────────────────────────
  if (haveGet) {
    // Transient scratch: allocate on demand rather than keep a permanently
    // resident .bss buffer, so the kMaxLargeBlobLen staging area only costs
    // internal SRAM while a largeBlob read is actually in flight.
    uint8_t* blob = (uint8_t*)malloc(CredentialStore::kMaxLargeBlobLen);
    if (!blob) return statusOnly(out, CTAP2_ERR_PROCESSING);
    size_t blobLen = 0;
    if (!CredentialStore::getLargeBlob(blob, CredentialStore::kMaxLargeBlobLen, &blobLen)) {
      WA_LOG("LB get: storage read failed");
      free(blob);
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    if (offset > blobLen) {
      free(blob);
      return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    }
    size_t available = blobLen - (size_t)offset;
    size_t want      = (getLen < available) ? (size_t)getLen : available;

    out[0] = CTAP2_OK;
    CborWriter w(out + 1, outMax - 1);
    w.beginMap(1);
      w.putUint(0x01);
      w.putBytes(blob + offset, want);
    free(blob);
    if (!w.ok()) return statusOnly(out, CTAP2_ERR_PROCESSING);
    WA_LOG("LB get: offset=%lu len=%u (of %u total)",
           (unsigned long)offset, (unsigned)want, (unsigned)blobLen);
    return (uint16_t)(1 + w.size());
  }

  // ── 0x02 set ─────────────────────────────────────────────────────────
  // Auth gate: when a PIN is set, the token must carry PERM_LBW.
  if (CredentialStore::isPinSet()) {
    if (!pinUvAuthParam || pupLen != 16)
      return statusOnly(out, CTAP2_ERR_PIN_REQUIRED);
    // pinUvAuthParam = LEFT(HMAC(token, 0xFF×32 || 0x0C || 0x02 ||
    //                              uint32(offset) || sha256(setBuf)), 16)
    // …but historical hosts (libfido2) compute it over a simpler structure.
    // Match what we already do for CM/ACfg: hash 0xFF×32 || cmd || offset(LE) || data.
    const size_t kMacInLen = 32 + 1 + 4 + CredentialStore::kMaxLargeBlobLen + 16;
    uint8_t* macIn = (uint8_t*)malloc(kMacInLen);
    if (!macIn) return statusOnly(out, CTAP2_ERR_PROCESSING);
    size_t off = 0;
    memset(macIn + off, 0xFF, 32); off += 32;
    macIn[off++] = (uint8_t)CTAP2_LARGE_BLOBS;
    macIn[off++] = 0x02;
    macIn[off++] = (uint8_t)( offset        & 0xFF);
    macIn[off++] = (uint8_t)((offset >>  8) & 0xFF);
    macIn[off++] = (uint8_t)((offset >> 16) & 0xFF);
    macIn[off++] = (uint8_t)((offset >> 24) & 0xFF);
    if (off + setLen > kMacInLen) {
      free(macIn);
      return statusOnly(out, CTAP2_ERR_REQUEST_TOO_LARGE);
    }
    memcpy(macIn + off, setBuf, setLen); off += setLen;
    bool lbMacOk = verifyPinUvAuthParam(protocol, macIn, off, pinUvAuthParam, pupLen);
    free(macIn);
    if (!lbMacOk) {
      WA_LOG("LB set: pinUvAuthParam mismatch");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
    if ((paut_permissions & PERM_LBW) == 0) {
      WA_LOG("LB set: token lacks LBW perm");
      return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
    }
  }

  // First chunk: offset must be 0, length declared, transaction begins.
  if (offset == 0) {
    if (!gotTotalLen)                        return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    if (totalLen > CredentialStore::kMaxLargeBlobLen)
                                             return statusOnly(out, CTAP2_ERR_LARGE_BLOB_STORAGE_FULL);
    if (totalLen < 17)                       return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    if (setLen > totalLen)                   return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    s_lb.active      = true;
    s_lb.expectedLen = (uint32_t)totalLen;
    s_lb.writtenLen  = 0;
    memcpy(s_lb.buf, setBuf, setLen);
    s_lb.writtenLen  = (uint32_t)setLen;
  } else {
    // Continuation chunk: must match an active transaction at the right offset.
    if (!s_lb.active)                       return statusOnly(out, CTAP2_ERR_NOT_ALLOWED);
    if (gotTotalLen)                        return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    if (offset != s_lb.writtenLen)          return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    if (offset + setLen > s_lb.expectedLen) return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
    memcpy(s_lb.buf + offset, setBuf, setLen);
    s_lb.writtenLen += (uint32_t)setLen;
  }

  // Last chunk reached → verify trailing hash and commit.
  if (s_lb.writtenLen == s_lb.expectedLen) {
    // CTAP 2.1: payload[0..n-16] is the array bytes; payload[n-16..n] is
    // LEFT(SHA-256(payload[0..n-16]), 16). Verify before persisting.
    size_t bodyLen = s_lb.expectedLen - 16;
    uint8_t hash[32];
    WebAuthnCrypto::sha256(s_lb.buf, bodyLen, hash);
    if (memcmp(hash, s_lb.buf + bodyLen, 16) != 0) {
      WA_LOG("LB set: trailing hash mismatch");
      s_lb.active = false;
      return statusOnly(out, CTAP2_ERR_INTEGRITY_FAILURE);
    }
    if (!CredentialStore::setLargeBlob(s_lb.buf, s_lb.expectedLen)) {
      WA_LOG("LB set: storage write failed");
      s_lb.active = false;
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    WA_LOG("LB set: committed %u bytes", (unsigned)s_lb.expectedLen);
    s_lb.active = false;
  }
  return statusOnly(out, CTAP2_OK);
}

// ── AuthenticatorConfig ───────────────────────────────────────────────
// CTAP 2.1 §6.11. Subcommands implemented:
//   0x02 toggleAlwaysUv     — flip the alwaysUv flag (no params)
//   0x03 setMinPINLength    — raise the minimum PIN length (params map)
// Subcommands not implemented:
//   0x01 enableEnterpriseAttestation, 0x04 vendorPrototype → INVALID_OPTION
//
// pinUvAuthParam = LEFT(HMAC-SHA-256(paut_token,
//                       0xFF×32 || 0x0D || subCmd || subCmdParamsCBOR), 16)
// The 0xFF×32 prefix is the AuthenticatorConfig context tag per spec, used
// to prevent cross-protocol replay against ClientPIN / CM.

uint16_t Ctap2::_handleAuthenticatorConfig(const uint8_t* req, uint16_t reqLen,
                                            uint8_t* out, uint16_t outMax)
{
  CborReader r(req, reqLen);
  size_t mapCount = 0;
  if (!r.readMapHeader(&mapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);

  uint64_t       subCmd          = 0;
  uint64_t       protocol        = 0;
  const uint8_t* pinUvAuthParam  = nullptr; size_t pupLen = 0;
  const uint8_t* subCmdParamsPtr = nullptr; size_t subCmdParamsLen = 0;
  uint64_t       newMinPinLen    = 0;
  bool           gotNewMinPinLen = false;

  for (size_t i = 0; i < mapCount; i++) {
    uint64_t k;
    if (!r.readUint(&k)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
    switch (k) {
      case 0x01:
        if (!r.readUint(&subCmd)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x02: {  // subCommandParams — capture raw CBOR for pinUvAuthParam mac
        size_t paramStart = r.pos();
        size_t pmapCount;
        if (!r.readMapHeader(&pmapCount)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        for (size_t j = 0; j < pmapCount; j++) {
          uint64_t pk;
          if (!r.readUint(&pk)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
          if (pk == 0x01) {  // setMinPINLength.newMinPINLength
            if (!r.readUint(&newMinPinLen))
              return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
            gotNewMinPinLen = true;
          } else {
            r.skip();  // forceChangePin (0x02), minPinLengthRPIDs (0x03) — ignore
          }
        }
        subCmdParamsPtr = req + paramStart;
        subCmdParamsLen = r.pos() - paramStart;
        break;
      }
      case 0x03:
        if (!r.readUint(&protocol)) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      case 0x04:
        if (!r.readBytes(&pinUvAuthParam, &pupLen))
          return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
        break;
      default:
        r.skip();
        break;
    }
    if (!r.ok()) return statusOnly(out, CTAP2_ERR_INVALID_CBOR);
  }

  // All ACfg subcommands require pinUvAuthParam with PERM_ACFG.
  if (!pinUvAuthParam || pupLen != 16) {
    WA_LOG("ACfg fail: missing pinUvAuthParam");
    return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
  }
  // data = 0xFF×32 || 0x0D || subCmd || subCmdParamsCBOR
  static uint8_t cfgAuthData[32 + 1 + 1 + 256];
  memset(cfgAuthData, 0xFF, 32);
  cfgAuthData[32] = (uint8_t)CTAP2_AUTHENTICATOR_CONFIG;
  cfgAuthData[33] = (uint8_t)subCmd;
  size_t cfgAuthLen = 34;
  if (subCmdParamsPtr && subCmdParamsLen) {
    if (cfgAuthLen + subCmdParamsLen > sizeof(cfgAuthData))
      return statusOnly(out, CTAP2_ERR_REQUEST_TOO_LARGE);
    memcpy(cfgAuthData + cfgAuthLen, subCmdParamsPtr, subCmdParamsLen);
    cfgAuthLen += subCmdParamsLen;
  }
  if (!verifyPinUvAuthParam(protocol, cfgAuthData, cfgAuthLen,
                            pinUvAuthParam, pupLen)) {
    WA_LOG("ACfg fail: pinUvAuthParam mismatch (subCmd=0x%02lx)", (unsigned long)subCmd);
    return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
  }
  if ((paut_permissions & PERM_ACFG) == 0) {
    WA_LOG("ACfg fail: token lacks ACFG perm (perms=0x%02x)", (unsigned)paut_permissions);
    return statusOnly(out, CTAP2_ERR_PIN_AUTH_INVALID);
  }

  // ── 0x02 toggleAlwaysUv ─────────────────────────────────────────────
  if (subCmd == 0x02) {
    bool newVal = !CredentialStore::getAlwaysUv();
    if (!CredentialStore::setAlwaysUv(newVal)) {
      WA_LOG("ACfg toggleAlwaysUv: storage write fail");
      return statusOnly(out, CTAP2_ERR_PROCESSING);
    }
    WA_LOG("ACfg toggleAlwaysUv -> %d", (int)newVal);
    return statusOnly(out, CTAP2_OK);
  }

  // ── 0x03 setMinPINLength ────────────────────────────────────────────
  if (subCmd == 0x03) {
    if (!gotNewMinPinLen) {
      WA_LOG("ACfg setMinPINLength: missing newMinPINLength");
      return statusOnly(out, CTAP2_ERR_MISSING_PARAMETER);
    }
    if (newMinPinLen > 63) {
      WA_LOG("ACfg setMinPINLength: too large (%llu)", (unsigned long long)newMinPinLen);
      return statusOnly(out, CTAP2_ERR_PIN_POLICY_VIOLATION);
    }
    if (!CredentialStore::setMinPinLen((uint8_t)newMinPinLen)) {
      // setMinPinLen rejects shrinks (CTAP forbids lowering minimum).
      WA_LOG("ACfg setMinPINLength: rejected (cannot shrink, current=%u, requested=%llu)",
             (unsigned)CredentialStore::getMinPinLen(), (unsigned long long)newMinPinLen);
      return statusOnly(out, CTAP2_ERR_PIN_POLICY_VIOLATION);
    }
    WA_LOG("ACfg setMinPINLength -> %u", (unsigned)newMinPinLen);
    return statusOnly(out, CTAP2_OK);
  }

  WA_LOG("ACfg fail: unsupported subCmd=0x%02lx", (unsigned long)subCmd);
  return statusOnly(out, CTAP2_ERR_INVALID_OPTION);
}

// ── Reset ──────────────────────────────────────────────────────────────

uint16_t Ctap2::_handleReset(uint8_t* out, uint16_t)
{
  // Spec: must be confirmed by user gesture and within 10 s of power-on or
  // last gesture. Phase 8 will install a confirm screen here. For now: if
  // a user-presence callback is installed, ask it; otherwise fail closed.
  if (g_upFn) {
    if (!g_upFn("(reset)", g_upUser))
      return statusOnly(out, CTAP2_ERR_OPERATION_DENIED);
  } else {
    return statusOnly(out, CTAP2_ERR_OPERATION_DENIED);
  }
  if (!CredentialStore::wipe())
    return statusOnly(out, CTAP2_ERR_PROCESSING);
  Ctap2::initPinAuthToken();   // fresh per-power-cycle token after Reset
  return statusOnly(out, CTAP2_OK);
}

// ── Dispatch ──────────────────────────────────────────────────────────

uint16_t Ctap2::dispatch(uint8_t cmd,
                         const uint8_t* req, uint16_t reqLen,
                         uint8_t* resp, uint16_t respMax,
                         uint8_t* /*respCmd*/, void*)
{
  // CTAPHID_MSG carries a U2F APDU — different protocol and response
  // format. The response is raw APDU data with a status word, so we
  // signal that to the caller by leaving the response untouched as bytes.
  if (cmd == CTAPHID_MSG) {
    WA_LOG("CTAP2 dispatch MSG (U2F) reqLen=%u", reqLen);
    waLogHex("U2F req", req, reqLen, 16);
    uint16_t r = U2f::handleApdu(req, reqLen, resp, respMax);
    waLogHex("U2F resp", resp, r, 16);
    return r;
  }
  if (cmd != CTAPHID_CBOR) {
    WA_LOG("CTAP2 dispatch unknown ctaphid cmd=0x%02x", cmd);
    return statusOnly(resp, CTAP2_ERR_INVALID_OPTION);
  }
  if (reqLen < 1) return statusOnly(resp, CTAP2_ERR_INVALID_CBOR);

  uint8_t  ctapCmd = req[0];
  const uint8_t* p = req + 1;
  uint16_t pLen    = (uint16_t)(reqLen - 1);
  WA_LOG("CTAP2 cmd=0x%02x payloadLen=%u", ctapCmd, pLen);

  // Per CTAP 2.1 §6.3, any CTAP2 command other than GetNextAssertion
  // cancels a pending multi-cred discoverable signin session.
  if (ctapCmd != CTAP2_GET_NEXT_ASSERTION) {
    s_gna.active = false;
  }
  // Same idea for the LargeBlobs multi-chunk write transaction (§6.10.2):
  // any non-LargeBlobs CBOR command discards the partial buffer.
  if (ctapCmd != CTAP2_LARGE_BLOBS) {
    s_lb.active = false;
  }

  uint16_t r;
  switch (ctapCmd) {
    case CTAP2_GET_INFO:                r = _handleGetInfo(p, pLen, resp, respMax);                break;
    case CTAP2_MAKE_CREDENTIAL:         r = _handleMakeCredential(p, pLen, resp, respMax);         break;
    case CTAP2_GET_ASSERTION:           r = _handleGetAssertion(p, pLen, resp, respMax);           break;
    case CTAP2_RESET:                   r = _handleReset(resp, respMax);                           break;
    case CTAP2_CLIENT_PIN:              r = _handleClientPin(p, pLen, resp, respMax);              break;
    case CTAP2_CREDENTIAL_MANAGEMENT:   r = _handleCredentialManagement(p, pLen, resp, respMax);   break;
    case CTAP2_LARGE_BLOBS:             r = _handleLargeBlobs(p, pLen, resp, respMax);             break;
    case CTAP2_AUTHENTICATOR_CONFIG:    r = _handleAuthenticatorConfig(p, pLen, resp, respMax);    break;
    case CTAP2_GET_NEXT_ASSERTION:      r = _handleGetNextAssertion(resp, respMax);                break;
    case CTAP2_SELECTION:
      // CTAP 2.1 §6.9: pure user-presence gate so the host can pick which
      // connected authenticator the user means. No body, no payload — just
      // wait for the press, return OK or USER_ACTION_TIMEOUT.
      WA_LOG("CTAP2 selection: requesting UP");
      r = requestUserPresence("(select)")
            ? statusOnly(resp, CTAP2_OK)
            : statusOnly(resp, CTAP2_ERR_USER_ACTION_TIMEOUT);
      break;
    default:                       r = statusOnly(resp, CTAP2_ERR_INVALID_OPTION);      break;
  }
  WA_LOG("CTAP2 cmd=0x%02x status=0x%02x respLen=%u", ctapCmd, resp[0], r);
  if (r > 1) waLogHex("CTAP2 resp body", resp + 1, r - 1, 32);
  return r;
}

}  // namespace webauthn

#endif  // DEVICE_HAS_WEBAUTHN
