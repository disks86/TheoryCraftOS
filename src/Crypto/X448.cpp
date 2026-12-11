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

#include "Crypto/X448.hpp"

namespace crypto {

namespace {

// Field arithmetic modulo p = 2^448 - 2^224 - 1 in eight 56-bit limbs (least significant first) held in uint64_t. 2^448 = 2^224 + 1 (mod p),
// so whatever lies above bit 448 folds back into limbs 0 and 4. Values are kept "weakly reduced": every limb below 2^56 + 2^8, the number
// itself possibly a little above p; to_bytes() makes the one canonical value. Products are formed in unsigned __int128. No branch and no
// memory access depends on the values.
constexpr uint64_t kMask = (uint64_t{1} << 56) - 1;
struct Fe {
  uint64_t l[8];
};

// Moves each limb's bits above 56 into the next, and those of the top limb back into limbs 0 and 4. Limbs below 2^63 in; out, limbs 1-3
// and 5-7 are below 2^56 and limbs 0 and 4 below 2^56 + 2^7.
void carry(Fe& f) {
  for (int i = 0; i < 7; ++i) {
    f.l[i + 1] += f.l[i] >> 56;
    f.l[i] &= kMask;
  }
  const uint64_t top = f.l[7] >> 56;
  f.l[7] &= kMask;
  f.l[0] += top;
  f.l[4] += top;
}

void add(Fe& o, const Fe& a, const Fe& b) {
  for (int i = 0; i < 8; ++i) o.l[i] = a.l[i] + b.l[i];
  carry(o);
}

// a - b + 2p, limb by limb: 2p's limbs (2^57 - 2, and 2^57 - 4 for limb 4) are larger than any weakly reduced limb of b, so none goes negative.
void sub(Fe& o, const Fe& a, const Fe& b) {
  for (int i = 0; i < 8; ++i) o.l[i] = a.l[i] + (2 * kMask - (i == 4 ? 2 : 0)) - b.l[i];
  carry(o);
}

void mul(Fe& o, const Fe& a, const Fe& b) {
  using u128 = unsigned __int128;
  u128 t[15] = {};
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 8; ++j) t[i + j] += static_cast<u128>(a.l[i]) * b.l[j];
  // limb k >= 8 has weight 2^448 * 2^(56(k-8)) = (2^224 + 1) * 2^(56(k-8)): into limbs k-8 and k-4 (from the top down, so that what lands on
  // limbs 8..10 is folded again). With limbs below 2^57 every sum stays below 2^120.
  for (int k = 14; k >= 8; --k) {
    t[k - 8] += t[k];
    t[k - 4] += t[k];
  }
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < 7; ++i) {
      t[i + 1] += t[i] >> 56;
      t[i] &= kMask;
    }
    const u128 top = t[7] >> 56;
    t[7] &= kMask;
    t[0] += top;
    t[4] += top;
  }
  for (int i = 0; i < 8; ++i) o.l[i] = static_cast<uint64_t>(t[i]);
}

void sqr(Fe& o, const Fe& a) { mul(o, a, a); }

// Swaps a and b when `swap` is 1, leaves them when it is 0, with the same operations either way.
void cswap(Fe& a, Fe& b, uint64_t swap) {
  const uint64_t mask = 0 - swap;
  for (int i = 0; i < 8; ++i) {
    const uint64_t t = mask & (a.l[i] ^ b.l[i]);
    a.l[i] ^= t;
    b.l[i] ^= t;
  }
}

// a^(p-2) = a^-1 (0 for 0). p - 2 = 2^448 - 2^224 - 3: every bit set but bits 224 and 1. The exponent is public, so the branch on its
// bits gives nothing away.
void invert(Fe& o, const Fe& a) {
  Fe r = a;   // (bit 447)
  for (int i = 446; i >= 0; --i) {
    sqr(r, r);
    if (i != 224 && i != 1) mul(r, r, a);
  }
  o = r;
}

void from_bytes(Fe& f, const uint8_t* b) {
  for (int i = 0; i < 8; ++i) {
    uint64_t v = 0;
    for (int j = 0; j < 7; ++j) v |= static_cast<uint64_t>(b[7 * i + j]) << (8 * j);
    f.l[i] = v;
  }
}

// The canonical value (0 <= v < p) as 56 little-endian bytes.
void to_bytes(uint8_t* out, const Fe& in) {
  Fe f = in;
  carry(f);
  carry(f);
  // Exact limbs below 2^56: a carry chain that does not wrap, its carry out (0 or 1, of weight 2^448 = 2^224 + 1) put into limbs 0 and 4, twice
  // (a carry out of the first round leaves limbs 5-7 zero, so the second round has none).
  for (int round = 0; round < 2; ++round) {
    for (int i = 0; i < 7; ++i) {
      f.l[i + 1] += f.l[i] >> 56;
      f.l[i] &= kMask;
    }
    const uint64_t top = f.l[7] >> 56;
    f.l[7] &= kMask;
    f.l[0] += top;
    f.l[4] += top;
  }
  for (int i = 0; i < 7; ++i) {   // (limbs 0 and 4 may have reached 2^56 exactly)
    f.l[i + 1] += f.l[i] >> 56;
    f.l[i] &= kMask;
  }
  // Now v < 2^448 < 2p: subtract p once if v >= p (no borrow out), chosen by mask.
  Fe d;
  uint64_t borrow = 0;
  for (int i = 0; i < 8; ++i) {
    const uint64_t pl = i == 4 ? kMask - 1 : kMask;
    const uint64_t x = f.l[i] - pl - borrow;   // (wraps when negative: bit 63 is then set, as both operands are below 2^57)
    borrow = x >> 63;
    d.l[i] = x & kMask;
  }
  const uint64_t keep_d = borrow - 1;   // all ones when there was no borrow
  for (int i = 0; i < 8; ++i) f.l[i] = (d.l[i] & keep_d) | (f.l[i] & ~keep_d);
  for (int i = 0; i < 56; ++i) out[i] = static_cast<uint8_t>(f.l[i / 7] >> (8 * (i % 7)));
}

void wipe(Fe& f) {
  for (uint64_t& limb : f.l) *static_cast<volatile uint64_t*>(&limb) = 0;
}

}  // namespace

void x448(const uint8_t scalar[kX448Bytes], const uint8_t u[kX448Bytes], uint8_t out[kX448Bytes]) {
  // decodeScalar448: the two low bits cleared, the top bit set
  uint8_t k[kX448Bytes];
  for (uint32_t i = 0; i < kX448Bytes; ++i) k[i] = scalar[i];
  k[0] &= 252;
  k[55] |= 128;
  static constexpr Fe kA24 = {{39081, 0, 0, 0, 0, 0, 0, 0}};   // (156326 - 2) / 4
  Fe x1, x2 = {{1, 0, 0, 0, 0, 0, 0, 0}}, z2 = {}, x3, z3 = {{1, 0, 0, 0, 0, 0, 0, 0}};
  from_bytes(x1, u);
  x3 = x1;
  Fe a, aa, b, bb, e, c, d, da, cb, t;
  uint64_t swap = 0;
  for (int i = 447; i >= 0; --i) {
    const uint64_t bit = (k[i >> 3] >> (i & 7)) & 1;
    swap ^= bit;
    cswap(x2, x3, swap);
    cswap(z2, z3, swap);
    swap = bit;
    add(a, x2, z2);
    sqr(aa, a);
    sub(b, x2, z2);
    sqr(bb, b);
    sub(e, aa, bb);
    add(c, x3, z3);
    sub(d, x3, z3);
    mul(da, d, a);
    mul(cb, c, b);
    add(t, da, cb);
    sqr(x3, t);
    sub(t, da, cb);
    sqr(t, t);
    mul(z3, x1, t);
    mul(x2, aa, bb);
    mul(t, kA24, e);
    add(t, aa, t);
    mul(z2, e, t);
  }
  cswap(x2, x3, swap);
  cswap(z2, z3, swap);
  invert(z2, z2);
  mul(x2, x2, z2);
  to_bytes(out, x2);
  for (uint8_t& byte : k) *static_cast<volatile uint8_t*>(&byte) = 0;
  Fe* const secrets[] = {&x2, &z2, &x3, &z3, &a, &aa, &b, &bb, &e, &c, &d, &da, &cb, &t};
  for (Fe* f : secrets) wipe(*f);
}

void x448_public_key(const uint8_t private_key[kX448Bytes], uint8_t public_key[kX448Bytes]) {
  uint8_t base[kX448Bytes] = {5};
  x448(private_key, base, public_key);
}

bool x448_shared_secret(const uint8_t private_key[kX448Bytes], const uint8_t peer_public[kX448Bytes], uint8_t secret[kX448Bytes]) {
  x448(private_key, peer_public, secret);
  uint8_t any = 0;
  for (uint32_t i = 0; i < kX448Bytes; ++i) any |= secret[i];
  return any != 0;
}

}  // namespace crypto
