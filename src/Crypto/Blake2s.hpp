/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// BLAKE2s (RFC 7693), the 32-bit member of the BLAKE2 family, and what WireGuard builds on it: HMAC-BLAKE2s (RFC 2104 with BLAKE2s-256
// as the hash, 64-byte blocks) and HKDF over that HMAC (RFC 5869). Constant time; the state is wiped when an object goes.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace crypto {

constexpr uint32_t kBlake2sMaxDigest = 32, kBlake2sMaxKey = 32, kBlake2sBlock = 64;

class Blake2s {
 public:
  // A digest of `digest_size` bytes (1 to 32), keyed with `key` (0 to 32 bytes; none: plain hashing). Sizes out of range are clamped into it.
  explicit Blake2s(uint32_t digest_size = kBlake2sMaxDigest, ConstByteView key = ConstByteView());
  ~Blake2s();
  Blake2s(const Blake2s&) = delete;
  Blake2s& operator=(const Blake2s&) = delete;

  void update(ConstByteView data);
  // Writes the digest to the first digest_size() bytes of `out` (which must have room). The object is spent afterwards.
  void finish(ByteView out);
  uint32_t digest_size() const { return digest_size_; }

 private:
  void compress(bool last);
  uint32_t h_[8];
  uint32_t total_low_ = 0, total_high_ = 0;
  uint8_t buffer_[kBlake2sBlock];
  uint32_t buffered_ = 0, digest_size_;
};

// One call: the digest of `data` (keyed when `key` is not empty) into the first `digest_size` bytes of `out`.
void blake2s(uint32_t digest_size, ConstByteView key, ConstByteView data, ByteView out);

// HMAC-BLAKE2s (RFC 2104, B = 64, L = 32): 32 bytes into `out`. A key longer than 64 bytes is hashed first, as RFC 2104 says.
void hmac_blake2s(ConstByteView key, ConstByteView data, ByteView out);

// HKDF (RFC 5869) with HMAC-BLAKE2s: extract with `salt`, then expand with `info` to fill `out` (at most 255 * 32 bytes; false for more).
// WireGuard's KDF_n(key, input) is hkdf_blake2s(key, input, "", 32 * n bytes).
[[nodiscard]] bool hkdf_blake2s(ConstByteView salt, ConstByteView ikm, ConstByteView info, ByteView out);

}  // namespace crypto
