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

namespace crypto {

// X448 (RFC 7748 section 5): Diffie-Hellman on Curve448, the Montgomery curve v^2 = u^3 + 156326 u^2 + u over GF(2^448 - 2^224 - 1).
// Private keys, public keys and shared secrets are 56 bytes, little-endian. The scalar multiplication is a Montgomery ladder over all 448
// bits of the clamped scalar with conditional swaps by mask, and the field arithmetic has no branch or memory access that depends on a
// secret, so the time taken does not depend on the private key. TLS (RFC 8446 7.4.2, group x448), IKEv2 (RFC 8031, group 32) and
// OpenVPN's tls-groups use it.
constexpr uint32_t kX448Bytes = 56;

// The function X448(k, u) of RFC 7748 section 5 as it is: the scalar is clamped, the u-coordinate is taken modulo p (all 448 bits count).
void x448(const uint8_t scalar[kX448Bytes], const uint8_t u[kX448Bytes], uint8_t out[kX448Bytes]);
// X448(private, 5): the public key.
void x448_public_key(const uint8_t private_key[kX448Bytes], uint8_t public_key[kX448Bytes]);
// X448(private, peer). False if the result is all zero (the peer sent a point of small order, RFC 7748 section 6.2); `secret` is zero then.
[[nodiscard]] bool x448_shared_secret(const uint8_t private_key[kX448Bytes], const uint8_t peer_public[kX448Bytes], uint8_t secret[kX448Bytes]);

}  // namespace crypto
