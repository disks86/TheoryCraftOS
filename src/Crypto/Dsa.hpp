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

// Finite-field cryptography: DSA (FIPS 186-2 and FIPS 186-4, which keeps 186-3's methods) and the modular exponentiation that
// Diffie-Hellman is made of. All numbers are big-endian byte strings. p has up to kFfcMaxBits bits and q up to kDsaMaxGroupBytes bytes.
// Operations with a private value (signing, key generation, ffc_pow with `secret`) run in constant time over that value (Montgomery
// ladder, bit-serial reduction); verification and parameter generation work on public values.
constexpr uint32_t kFfcMaxBits = 4096, kFfcMaxBytes = kFfcMaxBits / 8, kDsaMaxGroupBytes = 32;

// How p and q are made from a seed: FIPS 186-2 Appendix 2.2 (SHA-1, a 160-bit q, p of 512 to 1024 bits), or FIPS 186-4 A.1.1.2
// (SHA-256, a q of 160, 224 or 256 bits, p of any multiple of 64 bits from 1024 bits up).
enum class DsaStandard : uint8_t { Fips186_2, Fips186_4 };

struct DsaDomain {
  ConstByteView p, q, g;
};

// p (p.size() * 8 bits) and q (q.size() * 8 bits) from `seed` by the standard's method, and the counter that found p. False if the seed
// gives no prime q, or no p before the counter runs out (the caller then takes another seed), or if the sizes do not fit the standard.
// `random` gives the Miller-Rabin bases.
bool dsa_primes_from_seed(DsaStandard standard, ConstByteView seed, IRandom& random, ByteView p, ByteView q, uint32_t* counter);

// g = h^((p - 1) / q) mod p for the first h from 2 up that does not give 1 (FIPS 186-4 A.2.1). False if q does not divide p - 1.
bool dsa_generator(ConstByteView p, ConstByteView q, ByteView g);

// New domain parameters: a random seed of seed.size() bytes (20 for FIPS 186-2; at least q's size for 186-4), p and q from it, and g.
bool dsa_generate_domain(DsaStandard standard, IRandom& random, ByteView p, ByteView q, ByteView g, ByteView seed, uint32_t* counter);

// A key pair in the domain: x uniform in [1, q - 1] (FIPS 186-4 B.1.2) and y = g^x mod p. x has q's size and y p's.
bool dsa_generate_key(const DsaDomain& domain, IRandom& random, ByteView x, ByteView y);

// r || s (each q's size) for a digest: z is the leftmost min(N, 8 * digest.size()) bits of the digest. False if x is not in [1, q - 1]
// or the sizes do not fit.
bool dsa_sign(const DsaDomain& domain, ConstByteView x, ConstByteView digest, IRandom& random, ByteView signature);

// Whether r || s is a valid signature of the digest by y.
bool dsa_verify(const DsaDomain& domain, ConstByteView y, ConstByteView digest, ConstByteView signature);

// out = base^exponent mod modulus, with out.size() == modulus.size(). The modulus must be odd and above 2 (a prime of a DH group or of
// DSA); the base may be any size. `secret` selects the constant-time ladder over every bit of `exponent`.
bool ffc_pow(ConstByteView modulus, ConstByteView base, ConstByteView exponent, bool secret, ByteView out);

}  // namespace crypto
