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

// Key derivation from passwords, for the private key files of OpenSSH, OpenSSL and PuTTY (src/Network/Ssh/SshKey.cpp): PBKDF1 and PBKDF2
// (RFC 8018), OpenSSL's EVP_BytesToKey, the PKCS #12 derivation (RFC 7292 appendix B), scrypt (RFC 7914) and Argon2 (RFC 9106) with the
// BLAKE2b hash it is built on (RFC 7693). All of them are constant time over the password as far as their hashes are (see Crypto.hpp);
// Argon2d and Argon2id read memory at addresses that depend on the password, by design.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Crypto/Crypto.hpp"

namespace crypto {

// PBKDF2 (RFC 8018 section 5.2) with HMAC over `kind` as the PRF: out.size() bytes (any length). False for no iterations or no output.
[[nodiscard]] bool pbkdf2(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t iterations, ByteView out);

// PBKDF1 (RFC 8018 section 5.1): Hash^iterations(password || salt), its first out.size() bytes. False for no iterations, no output or
// more output than the hash is long.
[[nodiscard]] bool pbkdf1(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t iterations, ByteView out);

// OpenSSL's EVP_BytesToKey: D1 = Hash^count(password || salt), Di = Hash^count(D(i-1) || password || salt), out = D1 || D2 || ... (what
// "Proc-Type: 4,ENCRYPTED" PEM files derive their key with: MD5, one round, the first eight bytes of the IV as the salt). False for a
// count of 0 or no output.
[[nodiscard]] bool evp_bytes_to_key(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t count, ByteView out);

// The PKCS #12 key derivation (RFC 7292 appendix B.2). `id` is 1 for an encryption key, 2 for an IV and 3 for a MAC key; `password` is the
// BMPString (UTF-16, big endian) with its two zero bytes at the end, as the caller made it. False for no iterations, no output, or no memory.
[[nodiscard]] bool pkcs12_kdf(HashKind kind, uint8_t id, ConstByteView password, ConstByteView salt, uint32_t iterations, allocators::IAllocator& allocator,
                              ByteView out);

// scrypt (RFC 7914): `n` is the cost (a power of two above 1), `r` the block size factor, `p` the parallelisation. It needs
// 128 * r * (n + p + 2) bytes from the allocator. False for parameters outside the RFC's ranges (or beyond kScryptMaxMemory), no output,
// or no memory.
constexpr uint64_t kScryptMaxMemory = uint64_t{1} << 31;
[[nodiscard]] bool scrypt(ConstByteView password, ConstByteView salt, uint64_t n, uint32_t r, uint32_t p, allocators::IAllocator& allocator, ByteView out);

// BLAKE2b (RFC 7693): a digest of 1 to 64 bytes, optionally keyed (a key of up to 64 bytes).
class Blake2b {
 public:
  // digest_size 1..64, key up to 64 bytes: anything else is clamped into range.
  explicit Blake2b(uint32_t digest_size, ConstByteView key = ConstByteView());
  void update(ConstByteView data);
  // Writes digest_size bytes. The object is spent afterwards.
  void finish(uint8_t* out);

 private:
  void compress(const uint8_t* block, bool last);
  uint64_t h_[8];
  uint64_t total_low_ = 0, total_high_ = 0;
  uint8_t buffer_[128];
  uint32_t buffered_ = 0, digest_size_;
};
void blake2b(uint32_t digest_size, ConstByteView key, ConstByteView data, uint8_t* out);

// Argon2 version 1.3 (RFC 9106).
enum class Argon2Kind : uint8_t { D = 0, I = 1, Id = 2 };
struct Argon2Parameters {
  Argon2Kind kind = Argon2Kind::Id;
  uint32_t memory_kib = 0;   // m: at least 8 * lanes
  uint32_t passes = 0;       // t: at least 1
  uint32_t lanes = 0;        // p: 1 to 2^24 - 1 (the lanes are filled one after the other: the result is the same)
  ConstByteView password, salt, secret, associated_data;
};
// out.size() bytes (at least 4) of tag. It needs memory_kib KiB (rounded down to a multiple of 4 * lanes) from the allocator. False for
// parameters outside the RFC's ranges, or no memory.
[[nodiscard]] bool argon2(const Argon2Parameters& parameters, allocators::IAllocator& allocator, ByteView out);

}  // namespace crypto
