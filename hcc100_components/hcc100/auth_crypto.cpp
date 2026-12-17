// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#include "auth_crypto.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include <tuple>

// Some Mbed TLS releases omit the C++ linkage guard in constant_time.h.
extern "C" {
#include <mbedtls/constant_time.h>
}
#if MBEDTLS_VERSION_MAJOR < 4
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#endif
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>

namespace esphome::hcc100 {
namespace {

// The certificate parser and entropy contexts can be large. Allocate them on
// the heap only during the handshake, outside the ESP32 Bluetooth task stack.
struct Exchange {
  mbedtls_x509_crt cert;
#if MBEDTLS_VERSION_MAJOR >= 4
  std::array<uint8_t, 65> device_point{};
#else
  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context random;
  mbedtls_ecp_group group;
  mbedtls_ecp_point device_point, client_point;
  mbedtls_mpi private_key, shared;
#endif
  std::array<uint8_t, 32> shared_bytes{}, digest{};

  Exchange() {
    mbedtls_x509_crt_init(&cert);
#if MBEDTLS_VERSION_MAJOR < 4
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&random);
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&device_point);
    mbedtls_ecp_point_init(&client_point);
    mbedtls_mpi_init(&private_key);
    mbedtls_mpi_init(&shared);
#endif
  }
  ~Exchange() {
    mbedtls_x509_crt_free(&cert);
#if MBEDTLS_VERSION_MAJOR < 4
    mbedtls_ctr_drbg_free(&random);
    mbedtls_entropy_free(&entropy);
    mbedtls_ecp_group_free(&group);
    mbedtls_ecp_point_free(&device_point);
    mbedtls_ecp_point_free(&client_point);
    mbedtls_mpi_free(&private_key);
    mbedtls_mpi_free(&shared);
#endif
    mbedtls_platform_zeroize(shared_bytes.data(), shared_bytes.size());
    mbedtls_platform_zeroize(digest.data(), digest.size());
  }
};

bool has_device_name(const mbedtls_x509_crt &cert, const uint8_t *serial) {
  char expected[] = "HCC100-000000000000";
  constexpr char HEX[] = "0123456789ABCDEF";
  for (size_t i = 0; i < 6; ++i) {
    expected[7 + 2 * i] = HEX[serial[i] >> 4];
    expected[8 + 2 * i] = HEX[serial[i] & 15];
  }
  bool found = false;
  for (const mbedtls_x509_name *name = &cert.subject; name != nullptr; name = name->next) {
    if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) != 0)
      continue;
    // Mbed TLS exposes the original ASN.1 bytes. Each ASCII character is
    // zero-padded on the left in BMPString (UTF-16BE) and UniversalString.
    size_t width = 1;
    switch (name->val.tag) {
      case MBEDTLS_ASN1_BMP_STRING: width = 2; break;
      case MBEDTLS_ASN1_UNIVERSAL_STRING: width = 4; break;
      case MBEDTLS_ASN1_PRINTABLE_STRING:
      case MBEDTLS_ASN1_UTF8_STRING:
      case MBEDTLS_ASN1_T61_STRING:
      case MBEDTLS_ASN1_IA5_STRING: break;
      default: return false;
    }
    constexpr size_t NAME_SIZE = sizeof(expected) - 1;
    if (found || name->val.len != width * NAME_SIZE)
      return false;
    std::array<uint8_t, 4 * NAME_SIZE> encoded{};
    for (size_t i = 0; i < NAME_SIZE; ++i)
      encoded[(i + 1) * width - 1] = static_cast<uint8_t>(expected[i]);
    if (std::memcmp(name->val.p, encoded.data(), name->val.len) != 0)
      return false;
    found = true;
  }
  return found;
}

auto timestamp(const mbedtls_x509_time &t) { return std::make_tuple(t.year, t.mon, t.day, t.hour, t.min, t.sec); }

bool valid_at(const mbedtls_x509_crt &cert, int64_t now_epoch) {
  const time_t now = static_cast<time_t>(now_epoch);
  std::tm utc{};
  if (now_epoch <= 0 || static_cast<int64_t>(now) != now_epoch || gmtime_r(&now, &utc) == nullptr)
    return false;
  auto current = std::make_tuple(utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
  return timestamp(cert.valid_from) <= current && current <= timestamp(cert.valid_to);
}

#if MBEDTLS_VERSION_MAJOR >= 4
bool copy_public_key(Exchange &exchange) {
  // Import enforces both the curve family and the size of the certificate key.
  psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attrs, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
  psa_set_key_bits(&attrs, 256);
  mbedtls_svc_key_id_t peer = MBEDTLS_SVC_KEY_ID_INIT;
  size_t written = 0;
  auto &point = exchange.device_point;
  const bool ok = mbedtls_pk_import_into_psa(&exchange.cert.pk, &attrs, &peer) == 0 &&
                  psa_export_public_key(peer, point.data(), point.size(), &written) == PSA_SUCCESS &&
                  written == point.size() && point[0] == 4;
  psa_destroy_key(peer);
  psa_reset_key_attributes(&attrs);
  return ok;
}

bool exchange_keys(Exchange &ex, std::array<uint8_t, 65> &point, uint8_t *client_nonce) {
  psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attrs, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
  psa_set_key_bits(&attrs, 256);
  psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_DERIVE);
  psa_set_key_algorithm(&attrs, PSA_ALG_ECDH);
  mbedtls_svc_key_id_t secret = MBEDTLS_SVC_KEY_ID_INIT;
  size_t written = 0;
  const bool ok = psa_generate_key(&attrs, &secret) == PSA_SUCCESS &&
                  psa_raw_key_agreement(PSA_ALG_ECDH, secret, ex.device_point.data(), ex.device_point.size(),
                                        ex.shared_bytes.data(), ex.shared_bytes.size(), &written) == PSA_SUCCESS &&
                  written == ex.shared_bytes.size() &&
                  psa_export_public_key(secret, point.data(), point.size(), &written) == PSA_SUCCESS &&
                  written == point.size() && point[0] == 4 && psa_generate_random(client_nonce, 16) == PSA_SUCCESS;
  psa_destroy_key(secret);
  psa_reset_key_attributes(&attrs);
  return ok;
}

bool sha256(const uint8_t *data, size_t size, uint8_t *digest) {
  size_t written = 0;
  return psa_hash_compute(PSA_ALG_SHA_256, data, size, digest, 32, &written) == PSA_SUCCESS && written == 32;
}
#else
bool copy_public_key(Exchange &exchange) {
  if (!mbedtls_pk_can_do(&exchange.cert.pk, MBEDTLS_PK_ECKEY))
    return false;
  const auto *ec = mbedtls_pk_ec(exchange.cert.pk);
  if (ec == nullptr)
    return false;
#if MBEDTLS_VERSION_MAJOR >= 3
  return mbedtls_ecp_keypair_get_group_id(ec) == MBEDTLS_ECP_DP_SECP256R1 &&
         mbedtls_ecp_export(ec, &exchange.group, nullptr, &exchange.device_point) == 0;
#else
  return ec->grp.id == MBEDTLS_ECP_DP_SECP256R1 && mbedtls_ecp_group_copy(&exchange.group, &ec->grp) == 0 &&
         mbedtls_ecp_copy(&exchange.device_point, &ec->Q) == 0;
#endif
}

bool exchange_keys(Exchange &ex, std::array<uint8_t, 65> &point, uint8_t *client_nonce) {
  const unsigned char personalization[] = "esphome-hcc100";
  if (mbedtls_ctr_drbg_seed(&ex.random, mbedtls_entropy_func, &ex.entropy, personalization,
                            sizeof(personalization) - 1) != 0 ||
      mbedtls_ecdh_gen_public(&ex.group, &ex.private_key, &ex.client_point, mbedtls_ctr_drbg_random, &ex.random) != 0 ||
      mbedtls_ecdh_compute_shared(&ex.group, &ex.shared, &ex.device_point, &ex.private_key,
                                  mbedtls_ctr_drbg_random, &ex.random) != 0 ||
      mbedtls_mpi_write_binary(&ex.shared, ex.shared_bytes.data(), ex.shared_bytes.size()) != 0)
    return false;

  size_t written = 0;
  return mbedtls_ecp_point_write_binary(&ex.group, &ex.client_point, MBEDTLS_ECP_PF_UNCOMPRESSED, &written,
                                        point.data(), point.size()) == 0 &&
         written == point.size() && point[0] == 4 && mbedtls_ctr_drbg_random(&ex.random, client_nonce, 16) == 0;
}

bool sha256(const uint8_t *data, size_t size, uint8_t *digest) {
  return mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), data, size, digest) == 0;
}
#endif

bool derive(Exchange &ex, const char *label, const uint8_t *client_nonce, const uint8_t *device_nonce) {
  // SHA-256(shared || label || client_nonce || device_nonce).
  std::array<uint8_t, 32 + 7 + 16 + 16> input;
  const size_t nonce_offset = ex.shared_bytes.size() + std::strlen(label);
  std::memcpy(input.data(), ex.shared_bytes.data(), ex.shared_bytes.size());
  std::memcpy(input.data() + ex.shared_bytes.size(), label, std::strlen(label));
  std::memcpy(input.data() + nonce_offset, client_nonce, 16);
  std::memcpy(input.data() + nonce_offset + 16, device_nonce, 16);
  const bool ok = sha256(input.data(), nonce_offset + 32, ex.digest.data());
  mbedtls_platform_zeroize(input.data(), input.size());
  return ok;
}

}  // namespace

#if MBEDTLS_VERSION_MAJOR >= 4
AuthCrypto::AuthCrypto() = default;

bool AuthCrypto::set_key(const uint8_t *key) {
  psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attrs, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attrs, 128);
  psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_ENCRYPT);
  psa_set_key_algorithm(&attrs, PSA_ALG_CTR);
  const bool ok = psa_import_key(&attrs, key, 16, &key_) == PSA_SUCCESS &&
                  psa_cipher_encrypt_setup(&aes_, key_, PSA_ALG_CTR) == PSA_SUCCESS;
  psa_reset_key_attributes(&attrs);
  return ok;
}
#else
AuthCrypto::AuthCrypto() { mbedtls_aes_init(&aes_); }

bool AuthCrypto::set_key(const uint8_t *key) { return mbedtls_aes_setkey_enc(&aes_, key, 128) == 0; }
#endif

AuthCrypto::~AuthCrypto() { reset(); }

void AuthCrypto::reset() {
  active_ = false;
#if MBEDTLS_VERSION_MAJOR >= 4
  if (!mbedtls_svc_key_id_is_null(key_)) {
    psa_cipher_abort(&aes_);
    psa_destroy_key(key_);
    key_ = MBEDTLS_SVC_KEY_ID_INIT;
  }
#else
  offset_ = 0;
  mbedtls_aes_free(&aes_);
  mbedtls_aes_init(&aes_);
  mbedtls_platform_zeroize(stream_.data(), stream_.size());
  mbedtls_platform_zeroize(counter_.data(), counter_.size());
#endif
  fingerprint_.fill(0);
  error_ = nullptr;
}

bool AuthCrypto::fail(const char *reason) {
  reset();
  error_ = reason;
  return false;
}

bool AuthCrypto::start(const uint8_t *hello, size_t size, const uint8_t *expected_pin, int64_t now_epoch,
                       std::array<uint8_t, 80> &reply) {
  reset();
  reply.fill(0);
  constexpr size_t CERT_OFFSET = 31;
  if (hello == nullptr || size <= CERT_OFFSET || hello[0] != 2)
    return fail("Invalid controller hello");
  const uint32_t der_size = (uint32_t(hello[27]) << 24) | (uint32_t(hello[28]) << 16) |
                            (uint32_t(hello[29]) << 8) | hello[30];
  if (der_size != size - CERT_OFFSET)
    return fail("Invalid certificate length");
#if MBEDTLS_VERSION_MAJOR >= 4
  if (psa_crypto_init() != PSA_SUCCESS)
    return fail("PSA Crypto initialization failed");
#endif
  const uint8_t *der = hello + CERT_OFFSET;
  std::unique_ptr<Exchange> ex(new (std::nothrow) Exchange);
  if (ex == nullptr)
    return fail("Insufficient memory for handshake");
  if (mbedtls_x509_crt_parse_der_nocopy(&ex->cert, der, der_size) != 0 || ex->cert.raw.len != der_size ||
      !sha256(der, der_size, fingerprint_.data()))
    return fail("Invalid controller certificate");
  if (expected_pin != nullptr && mbedtls_ct_memcmp(expected_pin, fingerprint_.data(), fingerprint_.size()) != 0)
    return fail("Controller certificate fingerprint changed");
  if (!has_device_name(ex->cert, hello + 5))
    return fail("Certificate identity does not match controller");
  if (!valid_at(ex->cert, now_epoch))
    return fail("Certificate outside validity period or clock unavailable");
  if (!copy_public_key(*ex))
    return fail("Certificate does not contain a P-256 public key");

  std::array<uint8_t, 65> point{};
  uint8_t *client_nonce = reply.data() + 64;
  if (!exchange_keys(*ex, point, client_nonce))
    return fail("Ephemeral key agreement failed");
  std::memcpy(reply.data(), point.data() + 1, 64);
  if (!derive(*ex, "AES-KEY", client_nonce, hello + 11) || !set_key(ex->digest.data()) ||
      !derive(*ex, "AES-IV", client_nonce, hello + 11))
    return fail("Session key setup failed");
#if MBEDTLS_VERSION_MAJOR >= 4
  if (psa_cipher_set_iv(&aes_, ex->digest.data(), 16) != PSA_SUCCESS)
    return fail("Session IV setup failed");
#else
  std::memcpy(counter_.data(), ex->digest.data(), counter_.size());
#endif
  active_ = true;
  return true;
}

bool AuthCrypto::transform(uint8_t *data, size_t size) {
  if (!active_ || (size != 0 && data == nullptr))
    return fail("No active cipher stream");
#if MBEDTLS_VERSION_MAJOR >= 4
  // PSA drivers can reject in-place updates at partial AES block boundaries.
  // Keep the same CTR operation across chunks and across message directions.
  std::array<uint8_t, 64> output;
  while (size != 0) {
    const size_t chunk = std::min(size, output.size());
    size_t written = 0;
    if (psa_cipher_update(&aes_, data, chunk, output.data(), chunk, &written) != PSA_SUCCESS || written != chunk)
      return fail("Cipher stream failed");
    std::memcpy(data, output.data(), chunk);
    data += chunk;
    size -= chunk;
  }
#else
  if (size != 0 && mbedtls_aes_crypt_ctr(&aes_, size, &offset_, counter_.data(), stream_.data(), data, data) != 0)
    return fail("Cipher stream failed");
#endif
  return true;
}

}  // namespace esphome::hcc100
