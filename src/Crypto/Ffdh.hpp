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
#include "Crypto/BigInt.hpp"
#include "Crypto/Random.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace crypto {

// Finite-field Diffie-Hellman over the fixed safe-prime groups, all with generator 2: the Oakley / IKE MODP groups (RFC 2409 section 6.2
// for 1024 bits, RFC 3526 for 1536 to 4096 bits) and the TLS FFDHE groups (RFC 7919 appendix A, 2048 to 8192 bits). IPsec and TLS share
// it. The exponentiation with a private exponent is a Montgomery ladder over every exponent bit (BigInt.hpp's pow_secret), so its time does
// not depend on the exponent.
enum class FfdhGroup : uint8_t { Modp1024, Modp1536, Modp2048, Modp3072, Modp4096, Ffdhe2048, Ffdhe3072, Ffdhe4096, Ffdhe6144, Ffdhe8192 };
constexpr uint32_t kFfdhGroupCount = 10;
// The largest prime (ffdhe8192) and private exponent, in bytes.
constexpr uint32_t kMaxFfdhBytes = 1024, kMaxFfdhExponentBytes = 64;

// The prime, big-endian, exactly ffdh_size() bytes.
ConstByteView ffdh_prime(FfdhGroup group);
// The bytes of the prime, and so of public values and of the shared secret in its fixed-length form.
uint32_t ffdh_size(FfdhGroup group);
// The bytes of the private exponent made for a group: twice the group's estimated strength or more. MODP: 256 bits up to 2048-bit
// primes, 384 above (RFC 3526 section 8). FFDHE: 256, 320, 384, 448 and 512 bits, each above the short exponents RFC 7919 section 5.2
// asks for (225, 275, 325, 375 and 400 bits).
uint32_t ffdh_exponent_bytes(FfdhGroup group);
// "MODP-2048", "ffdhe3072".
const char* ffdh_name(FfdhGroup group);
// The FFDHE group whose prime this is (big-endian, leading zero bytes allowed), for a TLS 1.2 ServerKeyExchange that names one of them by
// value (RFC 7919 section 3). Empty for any other prime.
Optional<FfdhGroup> ffdhe_group_of_prime(ConstByteView prime_be);

// The peer's public value check of RFC 7919 section 5.1 and RFC 6989 section 2.1: 1 < y < p - 1. `y` is big-endian with leading zero bytes
// allowed, at most ffdh_size() bytes. (Public values: the comparison may take time that depends on them.)
[[nodiscard]] bool ffdh_public_valid(FfdhGroup group, ConstByteView y);

// The Montgomery arithmetic of one exponentiation modulo a prime of up to 8192 bits: about seven kilobytes, which callers may want to keep
// off a small stack.
struct FfdhWork {
  MontRsaPrime mont;
  MontRsaPrime::Num value, value_mont, power, plain;
  ~FfdhWork();
};

// base^exponent mod p into `out` (ffdh_size() bytes, big-endian, left padded with zeros). `base` must be below p. The exponent is treated as
// secret. False if `base` does not fit or `out` is not the prime's size.
[[nodiscard]] bool ffdh_power(FfdhWork& work, FfdhGroup group, ConstByteView base, ConstByteView exponent, ByteView out);

// One end of an exchange in a fixed group: a private exponent and the public value 2^x mod p. The private exponent is wiped when the key is
// destroyed or made again.
class FfdhKey {
 public:
  FfdhKey() = default;
  ~FfdhKey() { wipe(); }
  FfdhKey(const FfdhKey&) = delete;
  FfdhKey& operator=(const FfdhKey&) = delete;

  // A fresh private exponent (ffdh_exponent_bytes, its top bit set so that it is never short) and the public value. False if the random
  // source fails.
  [[nodiscard]] bool generate(FfdhGroup group, IRandom& random, FfdhWork& work);
  bool ready() const { return ready_; }
  FfdhGroup group() const { return group_; }
  // The public value: ffdh_size() bytes, big-endian, left padded.
  ConstByteView public_value() const { return ConstByteView(public_, ready_ ? ffdh_size(group_) : 0); }
  // peer^x mod p, as ffdh_size() bytes left padded with zeros (the form TLS 1.3 uses, RFC 8446 7.4.1, and IKE, RFC 7296 2.14). False if the
  // key is not ready, the peer's value fails ffdh_public_valid(), `out` is not ffdh_size() bytes, or the result is 1 or p - 1 (which a valid
  // peer value in a safe-prime group cannot give); `out` is zeroed then.
  [[nodiscard]] bool shared_secret(FfdhWork& work, ConstByteView peer, ByteView out) const;
  void wipe();

 private:
  FfdhGroup group_ = FfdhGroup::Modp2048;
  bool ready_ = false;
  uint8_t private_[kMaxFfdhExponentBytes] = {};
  uint32_t private_bytes_ = 0;
  uint8_t public_[kMaxFfdhBytes] = {};
};

// A big-endian number without its leading zero bytes: the shared secret in the form TLS 1.2 takes it as the pre-master secret (RFC 5246
// 8.1.2, which RFC 7919 keeps for the FFDHE groups).
ConstByteView ffdh_strip_leading_zeros(ConstByteView value);

}  // namespace crypto
