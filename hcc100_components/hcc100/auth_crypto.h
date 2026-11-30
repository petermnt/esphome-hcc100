// Adapted from mtshare/ha-hcc100-ble v0.1.3. Copyright (c) 2026 mtshare.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <mbedtls/aes.h>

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
  mbedtls_aes_context aes_;
  std::array<uint8_t, 32> fingerprint_{};
  std::array<uint8_t, 16> counter_{};
  std::array<uint8_t, 16> stream_{};
  size_t offset_{0};
  bool active_{false};
  const char *error_{nullptr};
};

}  // namespace esphome::hcc100
