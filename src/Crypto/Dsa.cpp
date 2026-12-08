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
#include "Crypto/Dsa.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Rsa.hpp"

namespace crypto {

namespace {

using MontP = MontRsa;   // p: up to 4160 bits
using MontQ = MontEc;    // q: up to 544 bits
static_assert(kFfcMaxBytes <= 4 * 130, "p must fit MontRsa");
static_assert(kDsaMaxGroupBytes <= 4 * 17, "q must fit MontEc");

constexpr uint32_t kMaxSeedBytes = 64, kQRounds = 64;

// Zeroes secret bytes in a way the compiler keeps.
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
template <uint32_t N>
void wipe_num(BigNum<N>* n) {
  volatile uint32_t* p = n->w;
  for (uint32_t i = 0; i < N; ++i) p[i] = 0;
}

// a += v modulo 2^(8 * a.size()), big-endian.
void add_small(ByteView a, uint64_t v) {
  for (uint64_t i = a.size(); i > 0 && v; --i) {
    const uint64_t sum = a[i - 1] + (v & 0xff);
    a[i - 1] = static_cast<uint8_t>(sum);
    v = (v >> 8) + (sum >> 8);
  }
}
// a -= b (b no longer than a, aligned at the least significant end); the borrow out.
uint32_t sub_be(ByteView a, ConstByteView b) {
  uint32_t borrow = 0;
  for (uint64_t i = 0; i < a.size(); ++i) {
    const uint64_t ai = a.size() - 1 - i;
    const uint32_t bv = i < b.size() ? b[b.size() - 1 - i] : 0;
    const uint32_t d = static_cast<uint32_t>(a[ai]) - bv - borrow;
    a[ai] = static_cast<uint8_t>(d);
    borrow = (d >> 8) & 1;
  }
  return borrow;
}
// The number of significant bits of a big-endian number.
uint32_t bit_length(ConstByteView a) {
  for (uint64_t i = 0; i < a.size(); ++i)
    if (a[i]) return static_cast<uint32_t>((a.size() - 1 - i) * 8 + (32 - __builtin_clz(a[i])));
  return 0;
}
// a < b for big-endian numbers of the same size (public values only).
bool less_than(ConstByteView a, ConstByteView b) {
  for (uint64_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) return a[i] < b[i];
  return false;
}
bool is_zero(ConstByteView a) {
  uint8_t d = 0;
  for (uint8_t v : a) d |= v;
  return d == 0;
}

// A value uniform in [1, q - 1] (FIPS 186-4 B.1.2: a random c of q's bit length, kept if c <= q - 2, then c + 1), as q.size() bytes.
bool random_below(ConstByteView q, IRandom& random, ByteView out) {
  const uint32_t bits = bit_length(q);
  if (bits < 2 || out.size() != q.size()) [[unlikely]] return false;
  const uint64_t skip = q.size() - (bits + 7) / 8;   // leading zero bytes of q stay zero
  const uint32_t top = bits - ((bits + 7) / 8 - 1) * 8;
  for (uint32_t attempt = 0; attempt < 1000; ++attempt) {
    for (uint64_t i = 0; i < skip; ++i) out[i] = 0;
    if (!random.fill(out.subview(skip))) [[unlikely]] return false;
    out[skip] &= static_cast<uint8_t>((1u << top) - 1);
    add_small(out, 1);
    if (!is_zero(out) && less_than(out, q)) return true;   // c + 1 wrapped to 0 only for c = 2^(8 size) - 1, which is not below q
  }
  return false;
}

// The leftmost min(N, 8 * digest.size()) bits of a digest, as the number z of FIPS 186-4 4.6, reduced modulo q.
void digest_to_z(const MontQ& mq, ConstByteView digest, MontQ::Num* z) {
  const uint32_t n_bits = mq.bits();
  if (digest.size() * 8 <= n_bits) {
    mq.reduce(digest, z);
    return;
  }
  const uint32_t bytes = (n_bits + 7) / 8, shift = bytes * 8 - n_bits;
  uint8_t buffer[kDsaMaxGroupBytes + 1];
  for (uint32_t i = 0; i < bytes; ++i) buffer[i] = digest[i];
  if (shift) {
    for (uint32_t i = bytes; i > 0; --i) {
      const uint32_t below = i >= 2 ? buffer[i - 2] : 0;
      buffer[i - 1] = static_cast<uint8_t>((buffer[i - 1] >> shift) | (below << (8 - shift)));
    }
  }
  mq.reduce(ConstByteView(buffer, bytes), z);
}

uint32_t p_rounds(uint32_t l_bits) { return l_bits <= 1024 ? 40 : l_bits <= 2048 ? 56 : 64; }   // FIPS 186-4 Table C.1

bool domain_sizes_fit(const DsaDomain& d) {
  return d.p.size() >= 64 && d.p.size() <= kFfcMaxBytes && d.q.size() >= 1 && d.q.size() <= kDsaMaxGroupBytes && d.g.size() == d.p.size();
}

}  // namespace

bool dsa_primes_from_seed(DsaStandard standard, ConstByteView seed, IRandom& random, ByteView p, ByteView q, uint32_t* counter) {
  const bool fips186_2 = standard == DsaStandard::Fips186_2;
  const HashKind kind = fips186_2 ? HashKind::Sha1 : HashKind::Sha256;
  const uint32_t outlen = hash_size(kind);
  const uint64_t l_bits = p.size() * 8, n_bits = q.size() * 8;
  if (seed.size() > kMaxSeedBytes || l_bits % 64 != 0 || l_bits > kFfcMaxBits) [[unlikely]] return false;
  if (fips186_2) {
    if (n_bits != 160 || l_bits < 512 || l_bits > 1024 || seed.size() < 20) [[unlikely]] return false;
  } else {
    if ((n_bits != 160 && n_bits != 224 && n_bits != 256) || l_bits < 1024 || seed.size() * 8 < n_bits) [[unlikely]] return false;
  }
  uint8_t s[kMaxSeedBytes], v[32], u[32];
  const ByteView seed_copy(s, seed.size());
  seed_copy.copy_from(seed);
  // q
  hash(kind, seed, u);
  if (fips186_2) {   // U = SHA-1(SEED) xor SHA-1(SEED + 1 mod 2^g)
    add_small(seed_copy, 1);
    hash(kind, seed_copy, v);
    for (uint32_t i = 0; i < 20; ++i) u[i] ^= v[i];
  }
  // q = 2^(N-1) + U mod 2^(N-1), made odd: the top and bottom bits of the last N bits set
  for (uint64_t i = 0; i < q.size(); ++i) q[i] = u[outlen - q.size() + i];
  q[0] |= 0x80;
  q[q.size() - 1] |= 1;
  if (!is_probable_prime(q, kQRounds, random)) return false;
  MontQ mq;
  if (!mq.init(q)) [[unlikely]] return false;
  // p
  const uint64_t out_bits = outlen * 8;
  const uint64_t n = fips186_2 ? (l_bits - 1) / 160 : (l_bits + out_bits - 1) / out_bits - 1;
  uint64_t offset = fips186_2 ? 2 : 1;
  const uint64_t limit = fips186_2 ? 4096 : 4 * l_bits;
  uint8_t r_bytes[kDsaMaxGroupBytes];
  const ByteView r_view(r_bytes, q.size());
  for (uint64_t c = 0; c < limit; ++c, offset += n + 1) {
    // W = V_0 + V_1 2^outlen + ... + (V_n mod 2^b) 2^(n outlen), X = W + 2^(L-1): the V_j laid in from the least significant end
    for (uint64_t i = 0; i < p.size(); ++i) p[i] = 0;
    for (uint64_t j = 0; j <= n; ++j) {
      seed_copy.copy_from(seed);
      add_small(seed_copy, offset + j);
      hash(kind, seed_copy, v);
      for (uint32_t i = 0; i < outlen; ++i) {
        const uint64_t from_end = j * outlen + (outlen - 1 - i);
        if (from_end < p.size()) p[p.size() - 1 - from_end] = v[i];
      }
    }
    p[0] |= 0x80;
    // p = X - (X mod 2q - 1): X - (X mod q) + 1 is 1 mod q, and one q less when that is even
    MontQ::Num r;
    mq.reduce(p, &r);
    if (!mq.store(r, r_view)) [[unlikely]] return false;
    sub_be(p, r_view);
    add_small(p, 1);
    if (!(p[p.size() - 1] & 1)) sub_be(p, q);
    if ((p[0] & 0x80) && is_probable_prime(p, p_rounds(static_cast<uint32_t>(l_bits)), random)) {
      *counter = static_cast<uint32_t>(c);
      return true;
    }
  }
  return false;
}

bool dsa_generator(ConstByteView p, ConstByteView q, ByteView g) {
  if (p.size() > kFfcMaxBytes || q.size() > kDsaMaxGroupBytes || q.size() == 0 || g.size() != p.size()) [[unlikely]] return false;
  // e = (p - 1) / q by long division; q has at most 256 bits, so the remainder fits a few limbs
  constexpr uint32_t kLimbs = kDsaMaxGroupBytes / 4 + 2;
  uint32_t d[kLimbs] = {}, rem[kLimbs] = {};
  for (uint64_t i = 0; i < q.size(); ++i) {
    const uint64_t pos = q.size() - 1 - i;
    d[pos / 4] |= static_cast<uint32_t>(q[i]) << (8 * (pos % 4));
  }
  if (bit_length(q) < 2) [[unlikely]] return false;
  uint8_t pm1[kFfcMaxBytes], e[kFfcMaxBytes];
  const ByteView pm1_view(pm1, p.size()), e_view(e, p.size());
  pm1_view.copy_from(p);
  const uint8_t one = 1;
  if (sub_be(pm1_view, ConstByteView(&one, 1))) [[unlikely]] return false;
  for (uint64_t i = 0; i < p.size(); ++i) {
    e[i] = 0;
    for (int bit = 7; bit >= 0; --bit) {
      uint32_t carry = (pm1[i] >> bit) & 1;
      for (uint32_t k = 0; k < kLimbs; ++k) {
        const uint32_t next = rem[k] >> 31;
        rem[k] = (rem[k] << 1) | carry;
        carry = next;
      }
      bool geq = true;
      for (uint32_t k = kLimbs; k > 0; --k)
        if (rem[k - 1] != d[k - 1]) {
          geq = rem[k - 1] > d[k - 1];
          break;
        }
      if (geq) {
        uint32_t borrow = 0;
        for (uint32_t k = 0; k < kLimbs; ++k) {
          const uint64_t diff = static_cast<uint64_t>(rem[k]) - d[k] - borrow;
          rem[k] = static_cast<uint32_t>(diff);
          borrow = static_cast<uint32_t>(diff >> 63);
        }
        e[i] |= static_cast<uint8_t>(1u << bit);
      }
    }
  }
  for (uint32_t v : rem)
    if (v) [[unlikely]] return false;   // q does not divide p - 1
  MontP mp;
  if (!mp.init(p)) [[unlikely]] return false;
  MontP::Num one_plain;
  one_plain.w[0] = 1;
  for (uint32_t h = 2; h < 1000; ++h) {
    MontP::Num base, result;
    base.w[0] = h;
    mp.to_mont(base, &base);
    mp.pow(base, e_view, &result);
    mp.from_mont(result, &result);
    if (result == one_plain) continue;
    return mp.store(result, g);
  }
  return false;
}

bool dsa_generate_domain(DsaStandard standard, IRandom& random, ByteView p, ByteView q, ByteView g, ByteView seed, uint32_t* counter) {
  for (uint32_t attempt = 0; attempt < 100000; ++attempt) {
    if (!random.fill(seed)) [[unlikely]] return false;
    if (standard == DsaStandard::Fips186_4) seed[0] |= 0x80;   // a seed of seedlen bits
    if (!dsa_primes_from_seed(standard, seed, random, p, q, counter)) continue;
    return dsa_generator(p, q, g);
  }
  return false;
}

bool dsa_generate_key(const DsaDomain& domain, IRandom& random, ByteView x, ByteView y) {
  if (!domain_sizes_fit(domain) || x.size() != domain.q.size() || y.size() != domain.p.size()) [[unlikely]] return false;
  if (!random_below(domain.q, random, x)) [[unlikely]] return false;
  return ffc_pow(domain.p, domain.g, x, true, y);
}

bool dsa_sign(const DsaDomain& domain, ConstByteView x, ConstByteView digest, IRandom& random, ByteView signature) {
  if (!domain_sizes_fit(domain) || x.size() > domain.q.size() || signature.size() != 2 * domain.q.size()) [[unlikely]] return false;
  MontP mp;
  MontQ mq;
  if (!mp.init(domain.p) || !mq.init(domain.q)) [[unlikely]] return false;
  MontQ::Num xn, zn;
  MontP::Num gn;
  if (!mq.load(x, &xn) || !mq.below_modulus(xn) || xn.is_zero()) [[unlikely]] return false;
  if (!mp.load(domain.g, &gn) || !mp.below_modulus(gn)) [[unlikely]] return false;
  mp.to_mont(gn, &gn);
  digest_to_z(mq, digest, &zn);
  uint8_t k[kDsaMaxGroupBytes], gk[kFfcMaxBytes];
  const ByteView k_view(k, domain.q.size()), gk_view(gk, domain.p.size());
  bool done = false;
  for (uint32_t attempt = 0; attempt < 100 && !done; ++attempt) {
    if (!random_below(domain.q, random, k_view)) [[unlikely]] break;
    // r = (g^k mod p) mod q
    MontP::Num power;
    mp.pow_secret(gn, k_view, &power);
    mp.from_mont(power, &power);
    if (!mp.store(power, gk_view)) [[unlikely]] break;
    MontQ::Num r, kn, t, u;
    mq.reduce(gk_view, &r);
    if (r.is_zero()) continue;
    // s = k^-1 (z + x r) mod q
    if (!mq.load(k_view, &kn)) [[unlikely]] break;
    mq.to_mont(kn, &kn);
    mq.invert_prime(kn, &kn);
    mq.to_mont(xn, &t);
    mq.to_mont(r, &u);
    mq.mul(t, u, &t);
    mq.to_mont(zn, &u);
    mq.add(u, t, &t);
    mq.mul(kn, t, &t);
    mq.from_mont(t, &t);
    wipe_num(&kn);
    wipe_num(&power);
    if (t.is_zero()) continue;
    const uint64_t half = domain.q.size();
    done = mq.store(r, signature.first(half)) && mq.store(t, signature.subview(half));
  }
  wipe(k_view);
  wipe(gk_view);
  wipe_num(&xn);
  return done;
}

bool dsa_verify(const DsaDomain& domain, ConstByteView y, ConstByteView digest, ConstByteView signature) {
  if (!domain_sizes_fit(domain) || y.size() > domain.p.size() || signature.size() != 2 * domain.q.size()) return false;
  MontP mp;
  MontQ mq;
  if (!mp.init(domain.p) || !mq.init(domain.q)) return false;
  const uint64_t half = domain.q.size();
  MontQ::Num r, s, z, w, u1, u2;
  if (!mq.load(signature.first(half), &r) || !mq.load(signature.subview(half), &s)) return false;
  if (r.is_zero() || s.is_zero() || !mq.below_modulus(r) || !mq.below_modulus(s)) return false;
  MontP::Num gn, yn, one_plain;
  one_plain.w[0] = 1;
  if (!mp.load(domain.g, &gn) || !mp.below_modulus(gn) || !mp.load(y, &yn) || !mp.below_modulus(yn)) return false;
  if (yn.is_zero() || yn == one_plain) return false;
  digest_to_z(mq, digest, &z);
  // w = s^-1, u1 = z w, u2 = r w (mod q); v = (g^u1 y^u2 mod p) mod q
  mq.to_mont(s, &w);
  mq.invert_prime(w, &w);
  mq.to_mont(z, &u1);
  mq.mul(u1, w, &u1);
  mq.from_mont(u1, &u1);
  mq.to_mont(r, &u2);
  mq.mul(u2, w, &u2);
  mq.from_mont(u2, &u2);
  uint8_t e1[kDsaMaxGroupBytes], e2[kDsaMaxGroupBytes], v_bytes[kFfcMaxBytes];
  const ByteView e1_view(e1, half), e2_view(e2, half), v_view(v_bytes, domain.p.size());
  if (!mq.store(u1, e1_view) || !mq.store(u2, e2_view)) return false;
  MontP::Num a, b;
  mp.to_mont(gn, &gn);
  mp.to_mont(yn, &yn);
  mp.pow(gn, e1_view, &a);
  mp.pow(yn, e2_view, &b);
  mp.mul(a, b, &a);
  mp.from_mont(a, &a);
  if (!mp.store(a, v_view)) return false;
  MontQ::Num v;
  mq.reduce(v_view, &v);
  return v == r;
}

bool ffc_pow(ConstByteView modulus, ConstByteView base, ConstByteView exponent, bool secret, ByteView out) {
  if (out.size() != modulus.size() || modulus.size() > kFfcMaxBytes) [[unlikely]] return false;
  MontP m;
  if (!m.init(modulus)) [[unlikely]] return false;
  MontP::Num b, result;
  m.reduce(base, &b);
  m.to_mont(b, &b);
  if (secret) m.pow_secret(b, exponent, &result);
  else m.pow(b, exponent, &result);
  m.from_mont(result, &result);
  const bool stored = m.store(result, out);
  wipe_num(&result);
  wipe_num(&b);
  return stored;
}

}  // namespace crypto
