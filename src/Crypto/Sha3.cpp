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

#include "Crypto/Sha3.hpp"

namespace crypto {

namespace {

// The round constants of iota (FIPS 202 3.2.5), one per round.
constexpr uint64_t kRoundConstants[24] = {
    0x0000000000000001, 0x0000000000008082, 0x800000000000808A, 0x8000000080008000, 0x000000000000808B, 0x0000000080000001,
    0x8000000080008081, 0x8000000000008009, 0x000000000000008A, 0x0000000000000088, 0x0000000080008009, 0x000000008000000A,
    0x000000008000808B, 0x800000000000008B, 0x8000000000008089, 0x8000000000008003, 0x8000000000008002, 0x8000000000000080,
    0x000000000000800A, 0x800000008000000A, 0x8000000080008081, 0x8000000000008080, 0x0000000080000001, 0x8000000080008008};
// rho and pi together (FIPS 202 3.2.2, 3.2.3): following the lanes from A[1, 0] along pi's cycle, the lane each step moves to and the
// rotation rho gives the lane that arrives there.
constexpr uint8_t kPiLane[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};
constexpr uint8_t kRhoOffset[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};

constexpr uint64_t rotl64(uint64_t v, uint32_t n) { return (v << n) | (v >> ((64 - n) & 63)); }

uint64_t load_le64(ConstByteView p) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v |= uint64_t{p[i]} << (8 * i);
  return v;
}

// Overwrites state so that it does not outlive its use (volatile: the stores are not optimized away).
void wipe_lanes(ArrayView<uint64_t> lanes) {
  volatile uint64_t* p = lanes.data();
  for (uint64_t i = 0; i < lanes.size(); ++i) p[i] = 0;
}

}  // namespace

void keccak_f1600(uint64_t (&a)[25]) {
  uint64_t c[5];
  for (const uint64_t round_constant : kRoundConstants) {
    // theta: every lane takes the parity of the two columns beside it.
    for (uint32_t x = 0; x < 5; ++x) c[x] = a[x] ^ a[x + 5] ^ a[x + 10] ^ a[x + 15] ^ a[x + 20];
    for (uint32_t x = 0; x < 5; ++x) {
      const uint64_t d = c[(x + 4) % 5] ^ rotl64(c[(x + 1) % 5], 1);
      for (uint32_t y = 0; y < 25; y += 5) a[y + x] ^= d;
    }
    // rho and pi
    uint64_t moving = a[1];
    for (uint32_t t = 0; t < 24; ++t) {
      const uint32_t to = kPiLane[t];
      const uint64_t displaced = a[to];
      a[to] = rotl64(moving, kRhoOffset[t]);
      moving = displaced;
    }
    // chi, row by row
    for (uint32_t y = 0; y < 25; y += 5) {
      for (uint32_t x = 0; x < 5; ++x) c[x] = a[y + x];
      for (uint32_t x = 0; x < 5; ++x) a[y + x] = c[x] ^ (~c[(x + 1) % 5] & c[(x + 2) % 5]);
    }
    // iota
    a[0] ^= round_constant;
  }
  wipe_lanes(ArrayView<uint64_t>(c));
}

KeccakSponge::KeccakSponge(uint32_t rate_bytes, uint8_t suffix) : rate_(rate_bytes), suffix_(suffix) {
  // A rate that is not a multiple of 8 below the 200-byte state is a programming error (the header's constants are the valid ones), and
  // would make the lane arithmetic run off the state: stop rather than hash with some other rate.
  if (rate_ == 0 || rate_ > 192 || rate_ % 8 != 0) [[unlikely]] bounds_violation("KeccakSponge rate", rate_bytes, 192);
  ArrayView<uint64_t>(state_).fill(0);
}

KeccakSponge::~KeccakSponge() { wipe_lanes(ArrayView<uint64_t>(state_)); }

void KeccakSponge::reset() {
  wipe_lanes(ArrayView<uint64_t>(state_));
  position_ = 0;
  squeezing_ = false;
}

bool KeccakSponge::absorb(ConstByteView data) {
  if (squeezing_) [[unlikely]] return false;
  uint64_t at = 0;
  while (at < data.size()) {
    if (position_ == 0 && data.size() - at >= rate_) {
      // A whole block at a time, lane by lane.
      for (uint32_t lane = 0; lane < rate_ / 8; ++lane) state_[lane] ^= load_le64(data.subview(at + 8 * lane, 8));
      keccak_f1600(state_);
      at += rate_;
      continue;
    }
    state_[position_ / 8] ^= uint64_t{data[at]} << (8 * (position_ % 8));
    ++at;
    if (++position_ == rate_) {
      keccak_f1600(state_);
      position_ = 0;
    }
  }
  return true;
}

void KeccakSponge::finish_absorbing() {
  // pad10*1 after the suffix (FIPS 202 5.1, B.2): the suffix's bits and the first 1 bit are one byte, the last 1 bit ends the block.
  state_[position_ / 8] ^= uint64_t{suffix_} << (8 * (position_ % 8));
  state_[(rate_ - 1) / 8] ^= uint64_t{0x80} << (8 * ((rate_ - 1) % 8));
  keccak_f1600(state_);
  position_ = 0;
  squeezing_ = true;
}

void KeccakSponge::squeeze(ByteView out) {
  if (!squeezing_) finish_absorbing();
  for (uint8_t& byte : out) {
    if (position_ == rate_) {
      keccak_f1600(state_);
      position_ = 0;
    }
    byte = static_cast<uint8_t>(state_[position_ / 8] >> (8 * (position_ % 8)));
    ++position_;
  }
}

void Sha3_256::finish(ByteView out) {
  sponge_.squeeze(out.first(kSha3_256Size));
  sponge_.reset();
}

void Sha3_512::finish(ByteView out) {
  sponge_.squeeze(out.first(kSha3_512Size));
  sponge_.reset();
}

void sha3_256(ConstByteView data, ByteView out) {
  Sha3_256 h;
  h.update(data);
  h.finish(out);
}

void sha3_512(ConstByteView data, ByteView out) {
  Sha3_512 h;
  h.update(data);
  h.finish(out);
}

void shake128(ConstByteView data, ByteView out) {
  Shake128 x;
  (void)x.absorb(data);  // (a fresh sponge always absorbs)
  x.squeeze(out);
}

void shake256(ConstByteView data, ByteView out) {
  Shake256 x;
  (void)x.absorb(data);
  x.squeeze(out);
}

}  // namespace crypto
