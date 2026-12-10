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

// SHA-3 (FIPS 202): the Keccak-p[1600, 24] permutation in a sponge, the fixed-length hashes SHA3-256 and SHA3-512, and the extendable-output
// functions SHAKE128 and SHAKE256 (absorb any number of times, then squeeze any number of times). ML-KEM (FIPS 203) is built on them.
// Constant time (no lookups or branches on the data). The state is wiped when an object goes.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace crypto {

constexpr uint32_t kSha3_256Size = 32, kSha3_512Size = 64;
// The rates (bytes absorbed or squeezed per permutation): 1600 bits less twice the security strength.
constexpr uint32_t kSha3_256Rate = 136, kSha3_512Rate = 72, kShake128Rate = 168, kShake256Rate = 136;

// A Keccak[c] sponge over Keccak-p[1600, 24] with the rate `rate_bytes` (a multiple of 8, at most 192) and the domain-separation suffix
// `suffix` (FIPS 202 6.1, 6.2: the bits appended to the message, with the first pad10*1 bit above them: 0x06 for SHA-3, 0x1F for SHAKE).
// Any other rate stops the OS (bounds_violation): it is a programming error.
class KeccakSponge {
 public:
  KeccakSponge(uint32_t rate_bytes, uint8_t suffix);
  ~KeccakSponge();
  KeccakSponge(const KeccakSponge&) = delete;
  KeccakSponge& operator=(const KeccakSponge&) = delete;

  // Absorbs `data`. False (and nothing is absorbed) once squeezing has begun: the input is fixed by then.
  [[nodiscard]] bool absorb(ConstByteView data);
  // Squeezes the next out.size() bytes of output (the first call pads the input and ends absorbing). Any number of calls, any lengths:
  // the bytes are the same as one call for their total.
  void squeeze(ByteView out);
  // Back to the empty state, ready to absorb a new input.
  void reset();
  uint32_t rate() const { return rate_; }

 private:
  void finish_absorbing();
  uint64_t state_[25];
  uint32_t rate_;
  uint32_t position_ = 0;  // the byte of the current block that the next absorb or squeeze touches
  uint8_t suffix_;
  bool squeezing_ = false;
};

// SHAKE128 and SHAKE256 (FIPS 202 6.2): absorb(), then squeeze() for as many bytes as needed.
class Shake128 : public KeccakSponge {
 public:
  Shake128() : KeccakSponge(kShake128Rate, 0x1F) {}
};
class Shake256 : public KeccakSponge {
 public:
  Shake256() : KeccakSponge(kShake256Rate, 0x1F) {}
};

// SHA3-256 and SHA3-512 (FIPS 202 6.1) fed in pieces: update() any number of times, then finish() writes the digest (32 or 64 bytes to the
// start of `out`, which must have room) and resets the object for another message.
class Sha3_256 {
 public:
  Sha3_256() : sponge_(kSha3_256Rate, 0x06) {}
  void update(ConstByteView data) { (void)sponge_.absorb(data); }  // (never squeezing before finish(): it cannot fail)
  void finish(ByteView out);

 private:
  KeccakSponge sponge_;
};
class Sha3_512 {
 public:
  Sha3_512() : sponge_(kSha3_512Rate, 0x06) {}
  void update(ConstByteView data) { (void)sponge_.absorb(data); }
  void finish(ByteView out);

 private:
  KeccakSponge sponge_;
};

// One call: the digest of `data` into the first 32 (SHA3-256) or 64 (SHA3-512) bytes of `out`, which must have room.
void sha3_256(ConstByteView data, ByteView out);
void sha3_512(ConstByteView data, ByteView out);
// One call: out.size() bytes of SHAKE128 or SHAKE256 output for `data`.
void shake128(ConstByteView data, ByteView out);
void shake256(ConstByteView data, ByteView out);

// The Keccak-p[1600, 24] permutation (FIPS 202 3.3, Keccak-f[1600]) on 25 lanes; lane x + 5y is A[x, y], little-endian.
void keccak_f1600(uint64_t (&state)[25]);

}  // namespace crypto
