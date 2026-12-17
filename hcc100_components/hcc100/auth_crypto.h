// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <mbedtls/version.h>
#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/aes.h>
#endif

namespace esphome::hcc100 {

// One AES-CTR cursor serves both message directions for the entire connection.
class AuthCrypto {
 public:
  AuthCrypto();
  ~AuthCrypto();
  AuthCrypto(const AuthCrypto &) = delete;
  AuthCrypto &operator=(const AuthCrypto &) = delete;

  bool start(const uint8_t *hello, size_t size, const uint8_t *expected_pin, int64_t now_epoch,
             std::array<uint8_t, 80> &reply);
  bool transform(uint8_t *data, size_t size);
  const uint8_t *fingerprint() const { return fingerprint_.data(); }
  const char *error() const { return error_; }
  void reset();

 private:
  bool fail(const char *reason);
  bool set_key(const uint8_t *key);
#if MBEDTLS_VERSION_MAJOR >= 4
  psa_cipher_operation_t aes_ = PSA_CIPHER_OPERATION_INIT;
  mbedtls_svc_key_id_t key_ = MBEDTLS_SVC_KEY_ID_INIT;
#else
  mbedtls_aes_context aes_;
  std::array<uint8_t, 16> counter_{};
  std::array<uint8_t, 16> stream_{};
  size_t offset_{0};
#endif
  std::array<uint8_t, 32> fingerprint_{};
  bool active_{false};
  const char *error_{nullptr};
};

}  // namespace esphome::hcc100
