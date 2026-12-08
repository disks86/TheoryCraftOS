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

#pragma once
#include <stdint.h>
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"

namespace crypto {

// RSA, PKCS #1 v2.2 (RFC 8017): signature verification on public keys (moduli of up to 16384 bits, public exponents of up to 64 bits),
// and private keys - generation, signing, decryption - held in the layout of Windows' BCRYPT_RSAKEY_BLOB (what bcrypt.dll keeps).
// Verification and public-key encryption work on public values and are not constant time; the private-key operations are (Montgomery
// ladder, bit-serial reduction, branch-free padding checks), and every private result is checked with the public key before it leaves.
enum class RsaPadding : uint8_t { Pkcs1V15, Pss };
enum class RsaEncryption : uint8_t { None, Pkcs1V15, Oaep };
// The DigestInfo of a PKCS #1 v1.5 signature: no prefix (the "digest" is signed as given), or the hash's.
enum class RsaDigest : uint8_t { None, Md2, Md4, Md5, Sha1, Sha224, Sha256, Sha384, Sha512 };

constexpr uint32_t kRsaMinBits = 512, kRsaMaxBits = 16384, kRsaMaxBytes = kRsaMaxBits / 8;
constexpr uint32_t kRsaBlobHeader = 24;    // Magic, BitLength, cbPublicExp, cbModulus, cbPrime1, cbPrime2 (little-endian 32-bit)
constexpr uint32_t kRsaPublicMagic = 0x31415352, kRsaPrivateMagic = 0x32415352, kRsaFullPrivateMagic = 0x33415352;   // RSA1 RSA2 RSA3

// Verifies `signature` over the already computed `digest` (of the message, with `hash`). `modulus` and `exponent` are big-endian.
// For PSS the salt length is the hash length (what TLS 1.3 and X.509 use) and MGF1 uses the same hash.
bool rsa_verify(RsaPadding padding, HashKind hash, ConstByteView modulus, ConstByteView exponent, const uint8_t* digest, ConstByteView signature);
// The same with a PSS salt of `salt_length` bytes, and PKCS #1 v1.5 with any DigestInfo (`digest` is `digest_length` bytes).
bool rsa_verify_ex(RsaPadding padding, RsaDigest pkcs1_digest, HashKind pss_hash, uint32_t salt_length, ConstByteView modulus, ConstByteView exponent,
                   ConstByteView digest, ConstByteView signature);

// Bits in a big-endian modulus, ignoring leading zeros.
uint32_t rsa_modulus_bits(ConstByteView modulus);

// Miller-Rabin with `rounds` random bases after trial division by the primes below 1000, for a big-endian number of up to kRsaMaxBits bits.
// False for composites, and for numbers that are too large or when `random` fails.
bool is_probable_prime(ConstByteView n_be, uint32_t rounds, IRandom& random);

// The parts of a key blob, big-endian, as views into it. A public blob has only exponent and modulus, a private one also the primes,
// a full private one everything.
struct RsaKeyParts {
  uint32_t magic = 0, bit_length = 0;
  ConstByteView exponent, modulus, prime1, prime2, exponent1, exponent2, coefficient, private_exponent;
};
// Splits a BCRYPT_RSAKEY_BLOB; false unless its sizes add up to exactly `blob.size()` and none is 0 (the primes of a private blob).
bool rsa_parse_blob(ConstByteView blob, RsaKeyParts* out);
// Size of the full private blob with these part sizes.
uint64_t rsa_full_blob_size(uint32_t exponent_bytes, uint32_t modulus_bytes, uint32_t prime1_bytes, uint32_t prime2_bytes);
// Size of the full private blob rsa_generate() writes.
uint64_t rsa_generated_blob_size(uint32_t bits, uint32_t exponent);

// A new key of `bits` (kRsaMinBits..kRsaMaxBits) with the odd public exponent `exponent` (>= 3): two primes of half the size with their top
// two bits set (Miller-Rabin, FIPS 186-5 rounds), differing in their top 100 bits, each with gcd(e, p - 1) = 1. Writes the full private blob
// (exactly rsa_generated_blob_size() bytes) into `out`.
bool rsa_generate(uint32_t bits, uint32_t exponent, IRandom& random, ByteView out);
// From a private or full private blob (e, n, p, q), the full private blob with dp, dq, qinv and d computed (d = e^-1 mod (p-1)(q-1)),
// the part sizes kept. False if n != p q, a prime is even or 1, e is above 32 bits, or e is not invertible. `out` holds exactly
// rsa_full_blob_size() bytes of the blob's sizes.
bool rsa_complete(ConstByteView private_blob, ByteView out);

// Signs `digest` with a full private key into `signature` (exactly the modulus' bytes). PKCS #1 v1.5 puts `pkcs1_digest`'s DigestInfo
// before the digest (which must have that hash's length; RsaDigest::None signs any short enough data as it is); PSS uses `pss_hash` for
// the digest (that length) and MGF1, with a random salt of `salt_length` bytes.
bool rsa_sign(RsaPadding padding, RsaDigest pkcs1_digest, HashKind pss_hash, uint32_t salt_length, const RsaKeyParts& key, ConstByteView digest,
              IRandom& random, ByteView signature);
// Encrypts with the public key into `out` (the modulus' bytes). None: `message` is the modulus' length and below it. PKCS #1 v1.5: at most
// k - 11 bytes. OAEP: at most k - 2 hLen - 2 bytes, with `label`.
bool rsa_encrypt(RsaEncryption padding, HashKind oaep_hash, ConstByteView label, ConstByteView modulus, ConstByteView exponent, ConstByteView message,
                 IRandom& random, ByteView out);
// Decrypts with a full private key into `out` (at least the modulus' bytes); the plaintext's length, or -1 if the ciphertext or its
// padding is wrong (one answer for every way it can be wrong).
int64_t rsa_decrypt(RsaEncryption padding, HashKind oaep_hash, ConstByteView label, const RsaKeyParts& key, ConstByteView ciphertext, ByteView out);

}  // namespace crypto
