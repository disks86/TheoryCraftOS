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

// ML-KEM (FIPS 203). The section and algorithm numbers in the comments are FIPS 203's. Coefficients are kept reduced, in [0, q), so that
// every result is the canonical one the encodings need; reduction is Barrett's with multiplications only (no division, whose time can
// depend on its operands).
#include "Crypto/MlKem.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Sha3.hpp"

namespace crypto {

namespace {

constexpr uint32_t kQ = 3329;
constexpr uint32_t kN = 256;
constexpr uint32_t kMaxRank = 4;
// floor(2^32 / q), for Barrett reduction: for x < 2^32, x - q floor(x m / 2^32) is in [0, 2q) (2^32 - m q = 1353 < q).
constexpr uint64_t kBarrett = (uint64_t{1} << 32) / kQ;
static_assert(kBarrett == 1290167 && (uint64_t{1} << 32) - kBarrett * kQ < kQ);

// The parameters of a set (table 2): rank, the two noise widths, and the compression of u and v.
struct Parameters {
  uint32_t k, eta1, eta2, du, dv;
};
constexpr Parameters parameters_of(MlKemParameterSet set) {
  return set == MlKemParameterSet::MlKem512   ? Parameters{2, 3, 2, 10, 4}
         : set == MlKemParameterSet::MlKem768 ? Parameters{3, 2, 2, 10, 4}
                                              : Parameters{4, 2, 2, 11, 5};
}
constexpr bool known_set(MlKemParameterSet set) {
  return set == MlKemParameterSet::MlKem512 || set == MlKemParameterSet::MlKem768 || set == MlKemParameterSet::MlKem1024;
}

// ---------------------------------------------------------------------------------------------------------------- arithmetic mod q

// x - q if x >= q, for x < 2q; no branch (a wrapped difference has its top bit set).
constexpr uint32_t subtract_q_if_needed(uint32_t x) {
  const uint32_t d = x - kQ;
  return d + (kQ & (0 - (d >> 31)));
}
// x mod q for any 32-bit x.
constexpr uint32_t reduce(uint32_t x) {
  const uint32_t t = static_cast<uint32_t>((uint64_t{x} * kBarrett) >> 32);
  return subtract_q_if_needed(x - t * kQ);
}
// floor(x / q) for x < 2^32, without a division instruction.
constexpr uint32_t divide_by_q(uint32_t x) {
  const uint32_t t = static_cast<uint32_t>((uint64_t{x} * kBarrett) >> 32);
  const uint32_t r = x - t * kQ;  // in [0, 2q)
  return t + ((kQ - 1 - r) >> 31);
}
constexpr uint32_t add_q(uint32_t a, uint32_t b) { return subtract_q_if_needed(a + b); }
constexpr uint32_t sub_q(uint32_t a, uint32_t b) { return subtract_q_if_needed(a + kQ - b); }
constexpr uint32_t mul_q(uint32_t a, uint32_t b) { return reduce(a * b); }

static_assert(reduce(0xFFFFFFFFu) == 0xFFFFFFFFu % kQ && reduce(kQ) == 0 && reduce(kQ - 1) == kQ - 1);
static_assert(divide_by_q(0xFFFFFFFFu) == 0xFFFFFFFFu / kQ && divide_by_q(kQ - 1) == 0 && divide_by_q(kQ) == 1);

// The powers of zeta = 17 (a primitive 256th root of unity mod q) that the NTT and the base-case products use (appendix A):
// zeta^BitRev7(i), and gamma_i = zeta^(2 BitRev7(i) + 1).
constexpr uint32_t bit_reverse7(uint32_t i) {
  uint32_t r = 0;
  for (uint32_t b = 0; b < 7; ++b) r |= ((i >> b) & 1) << (6 - b);
  return r;
}
constexpr uint32_t power_mod_q(uint32_t base, uint32_t exponent) {
  uint32_t result = 1;
  for (uint32_t i = 0; i < exponent; ++i) result = result * base % kQ;
  return result;
}
struct NttTables {
  uint16_t zetas[128] = {};
  uint16_t gammas[128] = {};
  constexpr NttTables() {
    for (uint32_t i = 0; i < 128; ++i) {
      zetas[i] = static_cast<uint16_t>(power_mod_q(17, bit_reverse7(i)));
      gammas[i] = static_cast<uint16_t>(power_mod_q(17, 2 * bit_reverse7(i) + 1));
    }
  }
};
constexpr NttTables kNtt;
// (the first entries of appendix A's two tables)
static_assert(kNtt.zetas[0] == 1 && kNtt.zetas[1] == 1729 && kNtt.zetas[2] == 2580 && kNtt.zetas[3] == 3289 && kNtt.zetas[127] == 2154);
static_assert(kNtt.gammas[0] == 17 && kNtt.gammas[1] == kQ - 17 && kNtt.gammas[2] == 2761 && kNtt.gammas[3] == kQ - 2761);
// 128^-1 mod q, the scale of the inverse NTT.
constexpr uint32_t kInverse128 = 3303;
static_assert(128 * kInverse128 % kQ == 1);

// A polynomial of R_q or T_q: 256 coefficients in [0, q).
struct Poly {
  uint16_t c[kN];
};
static_assert(sizeof(Poly) == 512);

// NTT (algorithm 9), in place.
void ntt(Poly& f) {
  uint32_t i = 1;
  for (uint32_t len = 128; len >= 2; len /= 2) {
    for (uint32_t start = 0; start < kN; start += 2 * len) {
      const uint32_t zeta = kNtt.zetas[i++];
      for (uint32_t j = start; j < start + len; ++j) {
        const uint32_t t = mul_q(zeta, f.c[j + len]);
        f.c[j + len] = static_cast<uint16_t>(sub_q(f.c[j], t));
        f.c[j] = static_cast<uint16_t>(add_q(f.c[j], t));
      }
    }
  }
}

// NTT^-1 (algorithm 10), in place.
void inverse_ntt(Poly& f) {
  uint32_t i = 127;
  for (uint32_t len = 2; len <= 128; len *= 2) {
    for (uint32_t start = 0; start < kN; start += 2 * len) {
      const uint32_t zeta = kNtt.zetas[i--];
      for (uint32_t j = start; j < start + len; ++j) {
        const uint32_t t = f.c[j];
        f.c[j] = static_cast<uint16_t>(add_q(t, f.c[j + len]));
        f.c[j + len] = static_cast<uint16_t>(mul_q(zeta, sub_q(f.c[j + len], t)));
      }
    }
  }
  for (uint16_t& c : f.c) c = static_cast<uint16_t>(mul_q(c, kInverse128));
}

// acc += f * g in T_q (MultiplyNTTs, algorithm 11, with BaseCaseMultiply, algorithm 12, for each pair).
void multiply_accumulate(Poly& acc, const Poly& f, const Poly& g) {
  for (uint32_t i = 0; i < 128; ++i) {
    const uint32_t a0 = f.c[2 * i], a1 = f.c[2 * i + 1], b0 = g.c[2 * i], b1 = g.c[2 * i + 1];
    const uint32_t c0 = reduce(a0 * b0 + mul_q(a1, b1) * kNtt.gammas[i]);
    const uint32_t c1 = reduce(a0 * b1 + a1 * b0);
    acc.c[2 * i] = static_cast<uint16_t>(add_q(acc.c[2 * i], c0));
    acc.c[2 * i + 1] = static_cast<uint16_t>(add_q(acc.c[2 * i + 1], c1));
  }
}

void add_to(Poly& acc, const Poly& f) {
  for (uint32_t i = 0; i < kN; ++i) acc.c[i] = static_cast<uint16_t>(add_q(acc.c[i], f.c[i]));
}

void clear(Poly& f) {
  for (uint16_t& c : f.c) c = 0;
}

// ---------------------------------------------------------------------------------------------------------------- encodings

// ByteEncode_d (algorithm 5): the low d bits of every coefficient, little-endian bit order, into 32 d bytes.
void byte_encode(const Poly& f, uint32_t d, ByteView out) {
  const uint32_t mask = (1u << d) - 1;
  uint64_t bits = 0;
  uint32_t held = 0, at = 0;
  for (const uint16_t c : f.c) {
    bits |= uint64_t{c & mask} << held;
    held += d;
    while (held >= 8) {
      out[at++] = static_cast<uint8_t>(bits);
      bits >>= 8;
      held -= 8;
    }
  }
}

// ByteDecode_d (algorithm 6): 256 d-bit integers from 32 d bytes. For d = 12 they are taken mod q, as the algorithm says (a value of
// 12 bits is below 2q).
void byte_decode(ConstByteView in, uint32_t d, Poly& f) {
  const uint32_t mask = (1u << d) - 1;
  uint64_t bits = 0;
  uint32_t held = 0, at = 0;
  for (uint16_t& c : f.c) {
    while (held < d) {
      bits |= uint64_t{in[at++]} << held;
      held += 8;
    }
    const uint32_t value = static_cast<uint32_t>(bits) & mask;
    c = static_cast<uint16_t>(d == 12 ? subtract_q_if_needed(value) : value);
    bits >>= d;
    held -= d;
  }
}

// Compress_d (4.7): round(2^d x / q) mod 2^d, with the division done by multiplication (the values may be secret).
void compress(Poly& f, uint32_t d) {
  const uint32_t mask = (1u << d) - 1;
  for (uint16_t& c : f.c) c = static_cast<uint16_t>(divide_by_q((uint32_t{c} << d) + kQ / 2) & mask);
}

// Decompress_d (4.8): round(q y / 2^d).
void decompress(Poly& f, uint32_t d) {
  for (uint16_t& c : f.c) c = static_cast<uint16_t>((uint32_t{c} * kQ + (1u << (d - 1))) >> d);
}

// Decompress_1(ByteDecode_1(m)): each bit of the 32-byte message becomes 0 or round(q / 2) = 1665, without a branch.
void message_to_poly(ConstByteView m, Poly& f) {
  for (uint32_t i = 0; i < kN; ++i) {
    const uint32_t bit = (m[i / 8] >> (i % 8)) & 1;
    f.c[i] = static_cast<uint16_t>((0 - bit) & ((kQ + 1) / 2));
  }
}

// ByteEncode_1(Compress_1(w)) into 32 bytes.
void poly_to_message(const Poly& w, ByteView m) {
  m.fill(0);
  for (uint32_t i = 0; i < kN; ++i) {
    const uint32_t bit = divide_by_q((uint32_t{w.c[i]} << 1) + kQ / 2) & 1;
    m[i / 8] = static_cast<uint8_t>(m[i / 8] | (bit << (i % 8)));
  }
}

// ---------------------------------------------------------------------------------------------------------------- sampling and hashing

// Overwrites secrets so that they do not outlive their use (volatile: the stores are not optimized away).
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
void wipe(Poly& f) { wipe(bytes_of(f)); }

// SampleNTT (algorithm 7): the entry of A-hat that XOF(rho || first || second) gives, by rejection sampling of 12-bit values. Only the
// public seed rho goes in, so the branches on the samples leak nothing.
void sample_ntt(ConstByteView rho, uint8_t first, uint8_t second, Poly& a) {
  Shake128 xof;
  const uint8_t indices[2] = {first, second};
  (void)xof.absorb(rho);  // (a fresh sponge always absorbs)
  (void)xof.absorb(ConstByteView(indices));
  uint8_t block[kShake128Rate];  // a multiple of 3: 56 candidates in pairs
  uint32_t j = 0;
  while (j < kN) {
    xof.squeeze(ByteView(block));
    for (uint32_t at = 0; at + 3 <= kShake128Rate && j < kN; at += 3) {
      const uint32_t d1 = block[at] | (uint32_t{block[at + 1]} & 0x0F) << 8;
      const uint32_t d2 = (block[at + 1] >> 4) | uint32_t{block[at + 2]} << 4;
      if (d1 < kQ) a.c[j++] = static_cast<uint16_t>(d1);
      if (d2 < kQ && j < kN) a.c[j++] = static_cast<uint16_t>(d2);
    }
  }
}

// SamplePolyCBD_eta(PRF_eta(seed, n)) (algorithms 8, 4.3): a noise polynomial with coefficients in [-eta, eta], from 64 eta bytes of
// SHAKE256(seed || n). Branch-free: the bytes are secret.
void sample_noise(ConstByteView seed, uint8_t n, uint32_t eta, Poly& f) {
  uint8_t bytes[64 * 3];
  const ByteView b = ByteView(bytes).first(64 * eta);
  Shake256 prf;
  const uint8_t index[1] = {n};
  (void)prf.absorb(seed);
  (void)prf.absorb(ConstByteView(index));
  prf.squeeze(b);
  uint32_t bit = 0;
  const auto next_bit = [&] {
    const uint32_t value = (b[bit / 8] >> (bit % 8)) & 1;
    ++bit;
    return value;
  };
  for (uint16_t& c : f.c) {
    uint32_t x = 0, y = 0;
    for (uint32_t j = 0; j < eta; ++j) x += next_bit();
    for (uint32_t j = 0; j < eta; ++j) y += next_bit();
    c = static_cast<uint16_t>(sub_q(x, y));
  }
  wipe(ByteView(bytes));
}

// G (4.4): SHA3-512 of a || b, the two 32-byte halves of the digest into `first` and `second`.
void hash_g(ConstByteView a, ConstByteView b, ByteView first, ByteView second) {
  uint8_t digest[kSha3_512Size];
  Sha3_512 g;
  g.update(a);
  g.update(b);
  g.finish(ByteView(digest));
  first.copy_from(ConstByteView(digest).first(32));
  second.copy_from(ConstByteView(digest).subview(32, 32));
  wipe(ByteView(digest));
}

// A constant-time choice: 0 or all ones (the empty assembly statement hides the value from the optimizer, so that it cannot turn the
// select back into a branch).
uint8_t value_barrier(uint8_t mask) {
  __asm__("" : "+r"(mask));
  return mask;
}

// ---------------------------------------------------------------------------------------------------------------- K-PKE

// The working memory of one operation: y-hat (or s-hat) and three polynomials. 3.5 KiB for ML-KEM-1024.
struct Scratch {
  Poly vector[kMaxRank];
  Poly acc, a, b;
  ~Scratch() {
    for (Poly& p : vector) wipe(p);
    wipe(acc);
    wipe(a);
    wipe(b);
  }
};

// K-PKE.Encrypt (algorithm 14) of the 32-byte message `m` with the randomness `r` under `ek` (384 k + 32 bytes), into `c`. Each row of
// A-hat^T is sampled when it is needed and each part of the ciphertext is written as soon as it is known.
void pke_encrypt(const Parameters& p, ConstByteView ek, ConstByteView m, ConstByteView r, ByteView c, Scratch& s) {
  const ConstByteView rho = ek.subview(384 * p.k, 32);
  uint8_t n = 0;
  for (uint32_t i = 0; i < p.k; ++i) {
    sample_noise(r, n++, p.eta1, s.vector[i]);
    ntt(s.vector[i]);
  }
  // u = NTT^-1(A-hat^T o y-hat) + e1; A-hat^T[i, j] = A-hat[j, i] = SampleNTT(rho || i || j).
  for (uint32_t i = 0; i < p.k; ++i) {
    clear(s.acc);
    for (uint32_t j = 0; j < p.k; ++j) {
      sample_ntt(rho, static_cast<uint8_t>(i), static_cast<uint8_t>(j), s.a);
      multiply_accumulate(s.acc, s.a, s.vector[j]);
    }
    inverse_ntt(s.acc);
    sample_noise(r, static_cast<uint8_t>(p.k + i), p.eta2, s.b);
    add_to(s.acc, s.b);
    compress(s.acc, p.du);
    byte_encode(s.acc, p.du, c.subview(32 * p.du * i, 32 * p.du));
  }
  // v = NTT^-1(t-hat^T o y-hat) + e2 + mu
  clear(s.acc);
  for (uint32_t j = 0; j < p.k; ++j) {
    byte_decode(ek.subview(384 * j, 384), 12, s.a);
    multiply_accumulate(s.acc, s.a, s.vector[j]);
  }
  inverse_ntt(s.acc);
  sample_noise(r, static_cast<uint8_t>(2 * p.k), p.eta2, s.b);
  add_to(s.acc, s.b);
  message_to_poly(m, s.b);
  add_to(s.acc, s.b);
  compress(s.acc, p.dv);
  byte_encode(s.acc, p.dv, c.subview(32 * p.du * p.k, 32 * p.dv));
}

// K-PKE.Decrypt (algorithm 15): the 32-byte message of `c` under the secret key `dk_pke` (384 k bytes), into `m`.
void pke_decrypt(const Parameters& p, ConstByteView dk_pke, ConstByteView c, ByteView m, Scratch& s) {
  // w = v' - NTT^-1(s-hat^T o NTT(u'))
  clear(s.acc);
  for (uint32_t j = 0; j < p.k; ++j) {
    byte_decode(c.subview(32 * p.du * j, 32 * p.du), p.du, s.a);
    decompress(s.a, p.du);
    ntt(s.a);
    byte_decode(dk_pke.subview(384 * j, 384), 12, s.b);
    multiply_accumulate(s.acc, s.a, s.b);
  }
  inverse_ntt(s.acc);
  byte_decode(c.subview(32 * p.du * p.k, 32 * p.dv), p.dv, s.b);
  decompress(s.b, p.dv);
  for (uint32_t i = 0; i < kN; ++i) s.b.c[i] = static_cast<uint16_t>(sub_q(s.b.c[i], s.acc.c[i]));
  poly_to_message(s.b, m);
}

// The modulus check of 7.2 on the 384 k bytes of t-hat: every 12-bit value below q (ByteEncode_12(ByteDecode_12(ek)) == ek). The key is
// public, so this may stop at the first bad value.
bool coefficients_below_q(ConstByteView encoded) {
  for (uint64_t at = 0; at + 3 <= encoded.size(); at += 3) {
    const uint32_t d1 = encoded[at] | (uint32_t{encoded[at + 1]} & 0x0F) << 8;
    const uint32_t d2 = (encoded[at + 1] >> 4) | uint32_t{encoded[at + 2]} << 4;
    if (d1 >= kQ || d2 >= kQ) [[unlikely]] return false;
  }
  return true;
}

void zero_if_sized(ByteView out, uint32_t size) {
  if (out.size() == size) wipe(out);
}

}  // namespace

bool mlkem_check_encapsulation_key(MlKemParameterSet set, ConstByteView ek) {
  if (!known_set(set) || ek.size() != mlkem_encapsulation_key_size(set)) [[unlikely]] return false;
  return coefficients_below_q(ek.first(384 * mlkem_rank(set)));
}

bool mlkem_check_decapsulation_key(MlKemParameterSet set, ConstByteView dk) {
  if (!known_set(set) || dk.size() != mlkem_decapsulation_key_size(set)) [[unlikely]] return false;
  const uint32_t k = mlkem_rank(set);
  uint8_t h[kSha3_256Size];
  sha3_256(dk.subview(384 * k, 384 * k + 32), ByteView(h));
  return equal_constant_time(h, dk.subview(768 * k + 32, 32).data(), kSha3_256Size);
}

bool mlkem_keygen_internal(MlKemParameterSet set, ConstByteView d, ConstByteView z, ByteView ek, ByteView dk) {
  if (!known_set(set) || d.size() != kMlKemSeedSize || z.size() != kMlKemSeedSize || ek.size() != mlkem_encapsulation_key_size(set) ||
      dk.size() != mlkem_decapsulation_key_size(set)) [[unlikely]] {
    return false;
  }
  const Parameters p = parameters_of(set);
  // K-PKE.KeyGen (algorithm 13): (rho, sigma) = G(d || k).
  uint8_t rho[32], sigma[32];
  const uint8_t rank[1] = {static_cast<uint8_t>(p.k)};
  hash_g(d, ConstByteView(rank), ByteView(rho), ByteView(sigma));
  Scratch s;
  for (uint32_t i = 0; i < p.k; ++i) {
    sample_noise(ConstByteView(sigma), static_cast<uint8_t>(i), p.eta1, s.vector[i]);
    ntt(s.vector[i]);
  }
  // t-hat = A-hat o s-hat + NTT(e), row by row; A-hat[i, j] = SampleNTT(rho || j || i).
  for (uint32_t i = 0; i < p.k; ++i) {
    clear(s.acc);
    for (uint32_t j = 0; j < p.k; ++j) {
      sample_ntt(ConstByteView(rho), static_cast<uint8_t>(j), static_cast<uint8_t>(i), s.a);
      multiply_accumulate(s.acc, s.a, s.vector[j]);
    }
    sample_noise(ConstByteView(sigma), static_cast<uint8_t>(p.k + i), p.eta1, s.b);
    ntt(s.b);
    add_to(s.acc, s.b);
    byte_encode(s.acc, 12, ek.subview(384 * i, 384));
  }
  ek.subview(384 * p.k, 32).copy_from(ConstByteView(rho));
  // dk = dk_PKE || ek || H(ek) || z (algorithm 16)
  for (uint32_t i = 0; i < p.k; ++i) byte_encode(s.vector[i], 12, dk.subview(384 * i, 384));
  dk.subview(384 * p.k, ek.size()).copy_from(ConstByteView(ek));
  sha3_256(ConstByteView(ek), dk.subview(768 * p.k + 32, 32));
  dk.subview(768 * p.k + 64, 32).copy_from(z);
  wipe(ByteView(sigma));
  return true;
}

bool mlkem_keygen(MlKemParameterSet set, IRandom& random, ByteView ek, ByteView dk) {
  if (!known_set(set) || ek.size() != mlkem_encapsulation_key_size(set) || dk.size() != mlkem_decapsulation_key_size(set)) [[unlikely]] {
    return false;
  }
  uint8_t d[kMlKemSeedSize], z[kMlKemSeedSize];
  bool ok = random.fill(ByteView(d)) && random.fill(ByteView(z));
  if (ok) ok = mlkem_keygen_internal(set, ConstByteView(d), ConstByteView(z), ek, dk);
  wipe(ByteView(d));
  wipe(ByteView(z));
  if (!ok) [[unlikely]] {
    wipe(dk);
    return false;
  }
  return true;
}

bool mlkem_encaps_internal(MlKemParameterSet set, ConstByteView ek, ConstByteView m, ByteView shared_secret, ByteView c) {
  if (!known_set(set) || m.size() != kMlKemSeedSize || shared_secret.size() != kMlKemSharedSecretSize || c.size() != mlkem_ciphertext_size(set))
      [[unlikely]] {
    zero_if_sized(shared_secret, kMlKemSharedSecretSize);
    return false;
  }
  if (!mlkem_check_encapsulation_key(set, ek)) [[unlikely]] {
    wipe(shared_secret);
    return false;
  }
  const Parameters p = parameters_of(set);
  // (K, r) = G(m || H(ek))
  uint8_t h[kSha3_256Size], r[32];
  sha3_256(ek, ByteView(h));
  hash_g(m, ConstByteView(h), shared_secret, ByteView(r));
  Scratch s;
  pke_encrypt(p, ek, m, ConstByteView(r), c, s);
  wipe(ByteView(r));
  return true;
}

bool mlkem_encaps(MlKemParameterSet set, IRandom& random, ConstByteView ek, ByteView shared_secret, ByteView c) {
  uint8_t m[kMlKemSeedSize];
  if (!random.fill(ByteView(m))) [[unlikely]] {
    wipe(ByteView(m));
    zero_if_sized(shared_secret, kMlKemSharedSecretSize);
    return false;
  }
  const bool ok = mlkem_encaps_internal(set, ek, ConstByteView(m), shared_secret, c);
  wipe(ByteView(m));
  return ok;
}

bool mlkem_decaps(MlKemParameterSet set, ConstByteView dk, ConstByteView c, ByteView shared_secret) {
  if (!known_set(set) || shared_secret.size() != kMlKemSharedSecretSize || c.size() != mlkem_ciphertext_size(set)) [[unlikely]] {
    zero_if_sized(shared_secret, kMlKemSharedSecretSize);
    return false;
  }
  if (!mlkem_check_decapsulation_key(set, dk)) [[unlikely]] {
    wipe(shared_secret);
    return false;
  }
  const Parameters p = parameters_of(set);
  const ConstByteView dk_pke = dk.first(384 * p.k);
  const ConstByteView ek_pke = dk.subview(384 * p.k, 384 * p.k + 32);
  const ConstByteView h = dk.subview(768 * p.k + 32, 32);
  const ConstByteView z = dk.subview(768 * p.k + 64, 32);
  Scratch s;
  // m' = K-PKE.Decrypt(dk_PKE, c); (K', r') = G(m' || h); K-bar = J(z || c) (algorithm 18)
  uint8_t m[32], key[32], r[32], rejection[32];
  pke_decrypt(p, dk_pke, c, ByteView(m), s);
  hash_g(ConstByteView(m), h, ByteView(key), ByteView(r));
  Shake256 j;
  (void)j.absorb(z);
  (void)j.absorb(c);
  j.squeeze(ByteView(rejection));
  // c' = K-PKE.Encrypt(ek_PKE, m', r'); K' if c' = c, else K-bar, chosen without a branch.
  uint8_t again[kMlKemMaxCiphertextSize];
  const ByteView c_again = ByteView(again).first(c.size());
  pke_encrypt(p, ek_pke, ConstByteView(m), ConstByteView(r), c_again, s);
  const uint8_t keep = value_barrier(static_cast<uint8_t>(0 - uint8_t{equal_constant_time(c.data(), c_again.data(), static_cast<uint32_t>(c.size()))}));
  for (uint32_t i = 0; i < kMlKemSharedSecretSize; ++i) shared_secret[i] = static_cast<uint8_t>((key[i] & keep) | (rejection[i] & ~keep));
  wipe(ByteView(m));
  wipe(ByteView(key));
  wipe(ByteView(r));
  wipe(ByteView(rejection));
  wipe(c_again);
  return true;
}

}  // namespace crypto
