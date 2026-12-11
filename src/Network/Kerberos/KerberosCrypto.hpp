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

// Kerberos 5 encryption and checksum types (RFC 3961):
//   aes128-cts-hmac-sha1-96 (17) and aes256-cts-hmac-sha1-96 (18), RFC 3962: PBKDF2-HMAC-SHA1 string-to-key, the simplified profile's
//     derived keys (n-fold, DK), AES in CBC mode with ciphertext stealing, HMAC-SHA1 truncated to 96 bits;
//   aes128-cts-hmac-sha256-128 (19) and aes256-cts-hmac-sha384-192 (20), RFC 8009: the same cipher, keys from the SP 800-108 KDF with
//     HMAC-SHA256/384, and the HMAC over the IV and the ciphertext;
//   rc4-hmac (23), RFC 4757: the NT hash as the key, RC4 under a key from HMAC-MD5 and the checksum.
// With their checksums (15, 16, 19, 20 and HMAC-MD5, -138). The single-DES and triple-DES types are not offered: Windows has not used them
// since Windows 7 and RFC 6649 / RFC 8429 deprecate them.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace network::kerberos {

namespace etype {
constexpr int32_t kAes128Sha1 = 17, kAes256Sha1 = 18, kAes128Sha256 = 19, kAes256Sha384 = 20, kRc4Hmac = 23;
}
namespace cksumtype {
constexpr int32_t kHmacSha1Aes128 = 15, kHmacSha1Aes256 = 16, kHmacSha256Aes128 = 19, kHmacSha384Aes256 = 20, kHmacMd5 = -138;
constexpr int32_t kGss = 0x8003;   // the GSS-API authenticator checksum (RFC 4121 4.1.1), not a cryptographic one
}

// The encryption types this end supports, in the order it prefers them.
constexpr int32_t kSupportedEtypes[] = {etype::kAes256Sha1, etype::kAes128Sha1, etype::kAes256Sha384, etype::kAes128Sha256, etype::kRc4Hmac};

bool etype_supported(int32_t etype);
// The key's length in bytes (0: not supported).
uint32_t key_size(int32_t etype);
// The checksum type that goes with an encryption type (its "required checksum mechanism"), 0 if none.
int32_t checksum_type_for(int32_t etype);
// A checksum's length in bytes (0: not supported).
uint32_t checksum_size(int32_t cksumtype);
// The bytes encrypt() adds to a message (confounder and integrity), 0 if not supported.
uint32_t encryption_overhead(int32_t etype);

struct Key {
  int32_t etype = 0;
  uint8_t bytes[32] = {};
  uint32_t size = 0;
  Key() = default;
  ~Key() { wipe(); }
  Key(const Key& other) { *this = other; }
  Key& operator=(const Key& other);
  ConstByteView view() const { return ConstByteView(bytes, size); }
  bool valid() const { return size != 0; }
  // False if the type is not supported or the length is not its key length.
  [[nodiscard]] bool set(int32_t type, ConstByteView value);
  void wipe();
};

// The key of a password (RFC 3961 string-to-key): `salt` as the KDC gave it (ETYPE-INFO2) or the default (the realm and the name's
// components), `params` the s2kparams (empty: the default iteration count). False for an unsupported type or bad params.
[[nodiscard]] bool string_to_key(allocators::IAllocator& allocator, int32_t etype, StringView password, StringView salt, ConstByteView params, Key* out);
// A fresh random key of the type (a subkey).
[[nodiscard]] bool random_key(int32_t etype, crypto::IRandom& random, Key* out);

// encrypt(key, usage, plaintext) appended to `out`; decrypt takes it back (false if it is too short or its integrity check fails).
[[nodiscard]] bool encrypt(allocators::IAllocator& allocator, const Key& key, uint32_t usage, ConstByteView plain, crypto::IRandom& random, ByteBuffer* out);
[[nodiscard]] bool decrypt(allocators::IAllocator& allocator, const Key& key, uint32_t usage, ConstByteView cipher, ByteBuffer* out);
// The keyed checksum `type` of `data` under `key` with `usage`: checksum_size(type) bytes into `out` (room for 24). False if the type is
// not supported or does not go with the key's type.
[[nodiscard]] bool make_checksum(allocators::IAllocator& allocator, const Key& key, int32_t type, uint32_t usage, ConstByteView data, uint8_t out[24]);
// Checks a checksum in constant time.
[[nodiscard]] bool verify_checksum(allocators::IAllocator& allocator, const Key& key, int32_t type, uint32_t usage, ConstByteView data, ConstByteView checksum);

// The RFC 3961 pseudo-random function of a key: prf_size(etype) bytes of `input` into `out` (room for 48). aes-sha1: AES of the first block of
// SHA-1(input) under DK(key, "prf") (RFC 3962 6); aes-sha2: KDF-HMAC-SHA2(key, "prf", input) (RFC 8009 5); rc4-hmac: HMAC-SHA1(key, input),
// as MIT and Windows compute it (RFC 4757 defines none).
uint32_t prf_size(int32_t etype);
[[nodiscard]] bool prf(const Key& key, ConstByteView input, uint8_t out[48]);
// PRF+ (RFC 6113 5.1): prf(key, 1 | input) | prf(key, 2 | input) | ... cut to out.size() bytes (at most 255 rounds).
[[nodiscard]] bool prf_plus(const Key& key, ConstByteView input, ByteView out);
// KRB-FX-CF2 (RFC 6113 5.1): random-to-key(PRF+(k1, pepper1) ^ PRF+(k2, pepper2)), a key of k1's type. FAST makes its armor key, the challenge
// keys of encrypted challenge and the strengthened reply key with it.
[[nodiscard]] bool fx_cf2(const Key& k1, const Key& k2, StringView pepper1, StringView pepper2, Key* out);

// --- Pieces, public for the tests
// n-fold (RFC 3961 5.1) of `in` to out.size() bytes.
void nfold(ConstByteView in, ByteView out);
// AES-CBC with ciphertext stealing (RFC 3962: the last two blocks swapped), in place, IV zero; data at least 16 bytes.
[[nodiscard]] bool cts_encrypt(ConstByteView key, ByteView data);
[[nodiscard]] bool cts_decrypt(ConstByteView key, ByteView data);
// DK(base, constant) of RFC 3961 for the AES types (17, 18), and KDF-HMAC-SHA2(key, label, bits) of RFC 8009 for 19, 20.
[[nodiscard]] bool derive_key(const Key& base, ConstByteView constant, Key* out);
[[nodiscard]] bool kdf_hmac_sha2(crypto::HashKind hash, ConstByteView key, ConstByteView label, uint32_t bits, ByteView out);

}  // namespace network::kerberos
