#include "utils/webauthn/WebAuthnCrypto.h"

#include <Arduino.h>

#ifdef DEVICE_HAS_WEBAUTHN

#include <string.h>
#include <esp_system.h>

#include "utils/webauthn/CredentialStore.h"

#include <mbedtls/sha256.h>
#include <mbedtls/md.h>
#include <mbedtls/aes.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/x509.h>

namespace webauthn {

namespace {
mbedtls_entropy_context  g_entropy;
mbedtls_ctr_drbg_context g_drbg;
bool                     g_inited = false;

// Ephemeral ECDH P-256 platform key — regenerated per power cycle (and Reset)
// by initEphemeralEcdh(). Used for ClientPIN negotiation + hmac-secret.
mbedtls_ecp_keypair      g_ephemeral;
bool                     g_ephemeralInited = false;

// Entropy callback that pulls from esp_random() — much faster than the
// default mbedTLS entropy collector and already cryptographically strong on
// ESP32 hardware (SAR-ADC + RC noise + WiFi/BT activity).
int esp_entropy_callback(void* /*ctx*/, unsigned char* out, size_t len, size_t* olen)
{
  size_t want = len;
  while (want) {
    uint32_t r = esp_random();
    size_t   n = want < 4 ? want : 4;
    memcpy(out, &r, n);
    out += n; want -= n;
  }
  *olen = len;
  return 0;
}
}  // namespace

bool WebAuthnCrypto::init()
{
  if (g_inited) return true;
  mbedtls_entropy_init(&g_entropy);
  mbedtls_ctr_drbg_init(&g_drbg);
  // Replace the default entropy source with esp_random — strong + fast.
  mbedtls_entropy_add_source(&g_entropy, esp_entropy_callback,
                             nullptr, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
  static const char* kPers = "unigeek-webauthn";
  if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy,
                            (const unsigned char*)kPers, strlen(kPers)) != 0) {
    return false;
  }
  g_inited = true;
  return true;
}

void WebAuthnCrypto::random(uint8_t* out, size_t len)
{
  if (!g_inited) { memset(out, 0, len); return; }
  mbedtls_ctr_drbg_random(&g_drbg, out, len);
}

bool WebAuthnCrypto::reseed()
{
  if (!g_inited) return false;
  // mbedtls_ctr_drbg_reseed pulls a fresh entropy chunk from our registered
  // source (esp_entropy_callback → esp_random). The "additional input" arg
  // is optional context to mix in — leave null since esp_random's own state
  // is what we care about refreshing.
  return mbedtls_ctr_drbg_reseed(&g_drbg, nullptr, 0) == 0;
}

void WebAuthnCrypto::sha256(const uint8_t* in, size_t len, uint8_t out[32])
{
  mbedtls_sha256(in, len, out, 0);
}

void WebAuthnCrypto::hmacSha256(const uint8_t* key, size_t keyLen,
                                const uint8_t* msg, size_t msgLen,
                                uint8_t out[32])
{
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                  key, keyLen, msg, msgLen, out);
}

bool WebAuthnCrypto::hkdfSha256(const uint8_t* ikm,  size_t ikmLen,
                                const uint8_t* salt, size_t saltLen,
                                const uint8_t* info, size_t infoLen,
                                uint8_t* okm, size_t okmLen)
{
  return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                      salt, saltLen, ikm, ikmLen, info, infoLen,
                      okm, okmLen) == 0;
}

bool WebAuthnCrypto::aes256CbcEncrypt(const uint8_t key[32], const uint8_t iv[16],
                                      const uint8_t* in, size_t len, uint8_t* out)
{
  if (len % 16) return false;
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  bool ok = mbedtls_aes_setkey_enc(&aes, key, 256) == 0;
  uint8_t ivCopy[16];
  memcpy(ivCopy, iv, 16);  // mbedTLS mutates the IV during CBC
  if (ok) {
    ok = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, len,
                               ivCopy, in, out) == 0;
  }
  mbedtls_aes_free(&aes);
  return ok;
}

bool WebAuthnCrypto::aes256CbcDecrypt(const uint8_t key[32], const uint8_t iv[16],
                                      const uint8_t* in, size_t len, uint8_t* out)
{
  if (len % 16) return false;
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  bool ok = mbedtls_aes_setkey_dec(&aes, key, 256) == 0;
  uint8_t ivCopy[16];
  memcpy(ivCopy, iv, 16);
  if (ok) {
    ok = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, len,
                               ivCopy, in, out) == 0;
  }
  mbedtls_aes_free(&aes);
  return ok;
}

bool WebAuthnCrypto::ecdsaP256Keygen(uint8_t priv[32], uint8_t pub[65])
{
  mbedtls_ecdsa_context ctx;
  mbedtls_ecdsa_init(&ctx);
  bool ok = mbedtls_ecdsa_genkey(&ctx, MBEDTLS_ECP_DP_SECP256R1,
                                 mbedtls_ctr_drbg_random, &g_drbg) == 0;
  if (ok) {
    ok = mbedtls_mpi_write_binary(&ctx.d, priv, 32) == 0;
  }
  if (ok) {
    size_t plen = 0;
    ok = mbedtls_ecp_point_write_binary(&ctx.grp, &ctx.Q,
                                        MBEDTLS_ECP_PF_UNCOMPRESSED,
                                        &plen, pub, 65) == 0
         && plen == 65;
  }
  mbedtls_ecdsa_free(&ctx);
  return ok;
}

bool WebAuthnCrypto::ecdsaP256DerivePub(const uint8_t priv[32], uint8_t pub[65])
{
  mbedtls_ecp_group grp;
  mbedtls_ecp_point Q;
  mbedtls_mpi       d;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&Q);
  mbedtls_mpi_init(&d);

  bool ok = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0
         && mbedtls_mpi_read_binary(&d, priv, 32) == 0
         && mbedtls_ecp_mul(&grp, &Q, &d, &grp.G,
                            mbedtls_ctr_drbg_random, &g_drbg) == 0;
  if (ok) {
    size_t plen = 0;
    ok = mbedtls_ecp_point_write_binary(&grp, &Q,
                                        MBEDTLS_ECP_PF_UNCOMPRESSED,
                                        &plen, pub, 65) == 0
         && plen == 65;
  }
  mbedtls_mpi_free(&d);
  mbedtls_ecp_point_free(&Q);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

bool WebAuthnCrypto::ecdsaP256SignDer(const uint8_t priv[32], const uint8_t hash[32],
                                      uint8_t* outDer, size_t* outLen)
{
  mbedtls_ecdsa_context ctx;
  mbedtls_ecdsa_init(&ctx);
  bool ok = mbedtls_ecp_group_load(&ctx.grp, MBEDTLS_ECP_DP_SECP256R1) == 0
         && mbedtls_mpi_read_binary(&ctx.d, priv, 32) == 0;
  if (ok) {
    *outLen = 0;
    ok = mbedtls_ecdsa_write_signature(&ctx, MBEDTLS_MD_SHA256,
                                       hash, 32, outDer, outLen,
                                       mbedtls_ctr_drbg_random, &g_drbg) == 0;
  }
  mbedtls_ecdsa_free(&ctx);
  return ok;
}

bool WebAuthnCrypto::initEphemeralEcdh()
{
  if (!g_inited) return false;
  if (g_ephemeralInited) {
    mbedtls_ecp_keypair_free(&g_ephemeral);
    g_ephemeralInited = false;
  }
  mbedtls_ecp_keypair_init(&g_ephemeral);
  bool ok = mbedtls_ecp_group_load(&g_ephemeral.grp, MBEDTLS_ECP_DP_SECP256R1) == 0
         && mbedtls_ecp_gen_keypair(&g_ephemeral.grp,
                                    &g_ephemeral.d, &g_ephemeral.Q,
                                    mbedtls_ctr_drbg_random, &g_drbg) == 0;
  if (!ok) {
    mbedtls_ecp_keypair_free(&g_ephemeral);
    return false;
  }
  g_ephemeralInited = true;
  return true;
}

bool WebAuthnCrypto::getEphemeralPublicKey(uint8_t pub[65])
{
  if (!g_ephemeralInited) return false;
  size_t plen = 0;
  bool ok = mbedtls_ecp_point_write_binary(&g_ephemeral.grp, &g_ephemeral.Q,
                                           MBEDTLS_ECP_PF_UNCOMPRESSED,
                                           &plen, pub, 65) == 0
         && plen == 65;
  return ok;
}

bool WebAuthnCrypto::ecdhComputeSharedX(const uint8_t peer_pub[65], uint8_t sharedX[32])
{
  if (!g_ephemeralInited) return false;
  if (peer_pub[0] != 0x04) return false;  // require uncompressed

  mbedtls_ecp_point Qp;
  mbedtls_mpi       z;
  mbedtls_ecp_point_init(&Qp);
  mbedtls_mpi_init(&z);

  bool ok = mbedtls_ecp_point_read_binary(&g_ephemeral.grp, &Qp,
                                          peer_pub, 65) == 0
         && mbedtls_ecp_check_pubkey(&g_ephemeral.grp, &Qp) == 0
         && mbedtls_ecdh_compute_shared(&g_ephemeral.grp, &z, &Qp, &g_ephemeral.d,
                                        mbedtls_ctr_drbg_random, &g_drbg) == 0
         && mbedtls_mpi_write_binary(&z, sharedX, 32) == 0;

  mbedtls_mpi_free(&z);
  mbedtls_ecp_point_free(&Qp);
  return ok;
}

bool WebAuthnCrypto::buildSelfSignedX509(const uint8_t priv[32],
                                         uint8_t* out, size_t outCap, size_t* outLen)
{
  if (!g_inited) return false;

  mbedtls_x509write_cert ctx;
  mbedtls_pk_context     pk;
  mbedtls_ecp_keypair    ecp;
  mbedtls_mpi            serial;

  mbedtls_x509write_crt_init(&ctx);
  mbedtls_pk_init(&pk);
  mbedtls_ecp_keypair_init(&ecp);
  mbedtls_mpi_init(&serial);

  bool ok = mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0;

  // Wire our raw priv key into the PK wrapper.
  if (ok) {
    mbedtls_ecp_keypair* kp = mbedtls_pk_ec(pk);
    ok = mbedtls_ecp_group_load(&kp->grp, MBEDTLS_ECP_DP_SECP256R1) == 0
      && mbedtls_mpi_read_binary(&kp->d, priv, 32) == 0
      && mbedtls_ecp_mul(&kp->grp, &kp->Q, &kp->d, &kp->grp.G,
                         mbedtls_ctr_drbg_random, &g_drbg) == 0;
  }

  // 16 random serial bytes; force MSB clear so it stays positive.
  uint8_t serialBytes[16];
  if (ok) {
    mbedtls_ctr_drbg_random(&g_drbg, serialBytes, sizeof(serialBytes));
    serialBytes[0] &= 0x7F;
    serialBytes[0] |= 0x40;  // ensure non-zero leading byte
    ok = mbedtls_mpi_read_binary(&serial, serialBytes, sizeof(serialBytes)) == 0;
  }

  if (ok) {
    mbedtls_x509write_crt_set_version(&ctx, MBEDTLS_X509_CRT_VERSION_3);
    ok = mbedtls_x509write_crt_set_serial(&ctx, &serial) == 0
      && mbedtls_x509write_crt_set_validity(&ctx,
                                            "20260101000000",
                                            "20760101000000") == 0
      && mbedtls_x509write_crt_set_issuer_name(&ctx,
                                               "C=US,O=UniGeek,CN=UniGeek FIDO") == 0
      && mbedtls_x509write_crt_set_subject_name(&ctx,
                                                "C=US,O=UniGeek,CN=UniGeek FIDO") == 0;
  }
  if (ok) {
    mbedtls_x509write_crt_set_subject_key(&ctx, &pk);
    mbedtls_x509write_crt_set_issuer_key(&ctx, &pk);
    mbedtls_x509write_crt_set_md_alg(&ctx, MBEDTLS_MD_SHA256);
    ok = mbedtls_x509write_crt_set_basic_constraints(&ctx, 0, 0) == 0
      && mbedtls_x509write_crt_set_subject_key_identifier(&ctx) == 0
      && mbedtls_x509write_crt_set_authority_key_identifier(&ctx) == 0
      && mbedtls_x509write_crt_set_key_usage(&ctx,
                                             MBEDTLS_X509_KU_DIGITAL_SIGNATURE
                                           | MBEDTLS_X509_KU_KEY_CERT_SIGN) == 0;
  }

  // mbedtls_x509write_crt_der writes from the END of `out` and returns the
  // byte count. Move the bytes to the start so callers see a normal layout.
  if (ok) {
    int n = mbedtls_x509write_crt_der(&ctx, out, outCap,
                                      mbedtls_ctr_drbg_random, &g_drbg);
    if (n > 0 && (size_t)n <= outCap) {
      memmove(out, out + outCap - n, (size_t)n);
      *outLen = (size_t)n;
    } else {
      ok = false;
    }
  }

  mbedtls_mpi_free(&serial);
  mbedtls_ecp_keypair_free(&ecp);
  // pk owns the inner keypair from mbedtls_pk_setup; freeing it is enough.
  mbedtls_pk_free(&pk);
  mbedtls_x509write_crt_free(&ctx);
  return ok;
}

bool WebAuthnCrypto::deriveHmacSecret(const uint8_t* cred_id, size_t cred_id_len,
                                      uint8_t out[64])
{
  uint8_t master[CredentialStore::kMasterKeySize];
  if (!CredentialStore::getMasterKey(master)) return false;

  // No-UV variant: HMAC(master, "SLIP-0022") → HMAC(_, "hmac-secret") → HMAC(_, cred_id)
  uint8_t buf[32];
  hmacSha256(master, sizeof(master),
             (const uint8_t*)"SLIP-0022", 9, buf);
  hmacSha256(buf, 32, (const uint8_t*)"hmac-secret", 11, buf);
  hmacSha256(buf, 32, cred_id, cred_id_len, out);

  // UV variant: chain off the no-UV result with "hmac-secret-uv" then cred_id.
  // (No PIN/UV state in UniGeek yet, but emit both halves for forward compat.)
  hmacSha256(out, 32, (const uint8_t*)"hmac-secret-uv", 14, buf);
  hmacSha256(buf, 32, cred_id, cred_id_len, out + 32);

  // Wipe the master copy on the way out.
  memset(master, 0, sizeof(master));
  return true;
}

bool WebAuthnCrypto::deriveLargeBlobKey(const uint8_t* cred_id, size_t cred_id_len,
                                        uint8_t out[32])
{
  uint8_t master[CredentialStore::kMasterKeySize];
  if (!CredentialStore::getMasterKey(master)) return false;

  // tag = HMAC(master, "largeBlobKey")
  uint8_t tag[32];
  hmacSha256(master, sizeof(master),
             (const uint8_t*)"largeBlobKey", 12, tag);
  // out = HMAC(tag, cred_id) — distinct per cred, deterministic per master
  hmacSha256(tag, 32, cred_id, cred_id_len, out);

  memset(master, 0, sizeof(master));
  memset(tag,    0, sizeof(tag));
  return true;
}

}  // namespace webauthn

#endif  // DEVICE_HAS_WEBAUTHN
