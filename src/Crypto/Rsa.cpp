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

#include "Crypto/Rsa.hpp"
#include "Crypto/BigInt.hpp"

namespace crypto {

namespace {

// DigestInfo prefixes (RFC 8017 9.2 note 1)
const uint8_t kMd2Prefix[] = {0x30, 0x20, 0x30, 0x0c, 0x06, 0x08, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x02, 0x05, 0x00, 0x04, 0x10};
const uint8_t kMd4Prefix[] = {0x30, 0x20, 0x30, 0x0c, 0x06, 0x08, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x04, 0x05, 0x00, 0x04, 0x10};
const uint8_t kMd5Prefix[] = {0x30, 0x20, 0x30, 0x0c, 0x06, 0x08, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x05, 0x05, 0x00, 0x04, 0x10};
const uint8_t kSha1Prefix[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
const uint8_t kSha224Prefix[] = {0x30, 0x2d, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x04, 0x05, 0x00, 0x04, 0x1c};
const uint8_t kSha256Prefix[] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20};
const uint8_t kSha384Prefix[] = {0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30};
const uint8_t kSha512Prefix[] = {0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40};

// The prefix and digest length of a DigestInfo; false for RsaDigest::None.
bool digest_info(RsaDigest digest, ConstByteView* prefix, uint32_t* digest_length) {
  switch (digest) {
    case RsaDigest::Md2: *prefix = ConstByteView(kMd2Prefix, sizeof kMd2Prefix); *digest_length = 16; return true;
    case RsaDigest::Md4: *prefix = ConstByteView(kMd4Prefix, sizeof kMd4Prefix); *digest_length = 16; return true;
    case RsaDigest::Md5: *prefix = ConstByteView(kMd5Prefix, sizeof kMd5Prefix); *digest_length = 16; return true;
    case RsaDigest::Sha1: *prefix = ConstByteView(kSha1Prefix, sizeof kSha1Prefix); *digest_length = 20; return true;
    case RsaDigest::Sha224: *prefix = ConstByteView(kSha224Prefix, sizeof kSha224Prefix); *digest_length = 28; return true;
    case RsaDigest::Sha256: *prefix = ConstByteView(kSha256Prefix, sizeof kSha256Prefix); *digest_length = 32; return true;
    case RsaDigest::Sha384: *prefix = ConstByteView(kSha384Prefix, sizeof kSha384Prefix); *digest_length = 48; return true;
    case RsaDigest::Sha512: *prefix = ConstByteView(kSha512Prefix, sizeof kSha512Prefix); *digest_length = 64; return true;
    default: return false;
  }
}

RsaDigest digest_of(HashKind hash) {
  switch (hash) {
    case HashKind::Md5: return RsaDigest::Md5;
    case HashKind::Sha1: return RsaDigest::Sha1;
    case HashKind::Sha224: return RsaDigest::Sha224;
    case HashKind::Sha256: return RsaDigest::Sha256;
    case HashKind::Sha384: return RsaDigest::Sha384;
    default: return RsaDigest::Sha512;
  }
}

// MGF1 (RFC 8017 B.2.1): XORs the mask for `seed` into `out`.
void mgf1_xor(HashKind hash, ConstByteView seed, ByteView out) {
  const uint32_t size = hash_size(hash);
  for (uint32_t counter = 0; static_cast<uint64_t>(counter) * size < out.size(); ++counter) {
    Hasher h(hash);
    h.update(seed);
    const uint8_t c[4] = {static_cast<uint8_t>(counter >> 24), static_cast<uint8_t>(counter >> 16), static_cast<uint8_t>(counter >> 8), static_cast<uint8_t>(counter)};
    h.update(ConstByteView(c, 4));
    uint8_t block[kMaxHashSize];
    h.finish(block);
    for (uint32_t i = 0; i < size && static_cast<uint64_t>(counter) * size + i < out.size(); ++i) out[static_cast<uint64_t>(counter) * size + i] ^= block[i];
  }
}

// Fixed-size plain (not Montgomery) numbers for key generation: 32-bit limbs, least significant first.
using Big = MontRsaKey::Num;
constexpr uint32_t kBigLimbs = sizeof(Big::w) / 4;

uint32_t big_limbs(const Big& a) {
  uint32_t n = kBigLimbs;
  while (n && a.w[n - 1] == 0) --n;
  return n;
}
uint32_t big_bits(const Big& a) {
  const uint32_t n = big_limbs(a);
  return n ? (n - 1) * 32 + (32 - static_cast<uint32_t>(__builtin_clz(a.w[n - 1]))) : 0;
}
uint32_t big_bytes(const Big& a) { return (big_bits(a) + 7) / 8; }
bool big_load(ConstByteView be, Big* out) {
  *out = Big();
  uint64_t skip = 0;
  while (skip < be.size() && be[skip] == 0) ++skip;
  if (be.size() - skip > 4ull * kBigLimbs) return false;
  for (uint64_t i = skip; i < be.size(); ++i) {
    const uint64_t pos = be.size() - 1 - i;
    out->w[pos / 4] |= static_cast<uint32_t>(be[i]) << (8 * (pos % 4));
  }
  return true;
}
// Exactly `out.size()` bytes, left padded; false if the number does not fit.
bool big_store(const Big& a, ByteView out) {
  if (big_bytes(a) > out.size()) return false;
  for (uint64_t i = 0; i < out.size(); ++i) {
    const uint64_t pos = out.size() - 1 - i;
    out[i] = pos / 4 < kBigLimbs ? static_cast<uint8_t>(a.w[pos / 4] >> (8 * (pos % 4))) : 0;
  }
  return true;
}
int big_compare(const Big& a, const Big& b) {
  for (uint32_t i = kBigLimbs; i > 0; --i)
    if (a.w[i - 1] != b.w[i - 1]) return a.w[i - 1] < b.w[i - 1] ? -1 : 1;
  return 0;
}
// a - b for a >= b
void big_sub(const Big& a, const Big& b, Big* out) {
  uint32_t borrow = 0;
  for (uint32_t i = 0; i < kBigLimbs; ++i) {
    const uint64_t d = static_cast<uint64_t>(a.w[i]) - b.w[i] - borrow;
    out->w[i] = static_cast<uint32_t>(d);
    borrow = static_cast<uint32_t>(d >> 63);
  }
}
void big_sub_word(Big* a, uint32_t v) {
  for (uint32_t i = 0; i < kBigLimbs && v; ++i) {
    const uint64_t d = static_cast<uint64_t>(a->w[i]) - v;
    a->w[i] = static_cast<uint32_t>(d);
    v = static_cast<uint32_t>(d >> 63);
  }
}
// false on overflow
bool big_add(const Big& a, const Big& b, Big* out) {
  uint64_t carry = 0;
  for (uint32_t i = 0; i < kBigLimbs; ++i) {
    const uint64_t s = static_cast<uint64_t>(a.w[i]) + b.w[i] + carry;
    out->w[i] = static_cast<uint32_t>(s);
    carry = s >> 32;
  }
  return carry == 0;
}
bool big_mul(const Big& a, const Big& b, Big* out) {
  const uint32_t la = big_limbs(a), lb = big_limbs(b);
  if (la + lb > kBigLimbs) return false;
  Big r;
  for (uint32_t i = 0; i < la; ++i) {
    uint64_t carry = 0;
    for (uint32_t j = 0; j < lb; ++j) {
      const uint64_t s = static_cast<uint64_t>(r.w[i + j]) + static_cast<uint64_t>(a.w[i]) * b.w[j] + carry;
      r.w[i + j] = static_cast<uint32_t>(s);
      carry = s >> 32;
    }
    r.w[i + lb] = static_cast<uint32_t>(carry);
  }
  *out = r;
  return true;
}
uint32_t big_mod_word(const Big& a, uint32_t d) {
  uint64_t r = 0;
  for (uint32_t i = big_limbs(a); i > 0; --i) r = ((r << 32) | a.w[i - 1]) % d;
  return static_cast<uint32_t>(r);
}
void big_shift_right(Big* a, uint32_t bits) {
  const uint32_t limbs = bits / 32, shift = bits % 32;
  for (uint32_t i = 0; i < kBigLimbs; ++i) {
    const uint32_t lo = i + limbs < kBigLimbs ? a->w[i + limbs] : 0;
    const uint32_t hi = i + limbs + 1 < kBigLimbs ? a->w[i + limbs + 1] : 0;
    a->w[i] = shift ? (lo >> shift) | (hi << (32 - shift)) : lo;
  }
}
uint64_t gcd64(uint64_t a, uint64_t b) {
  while (b) { const uint64_t t = a % b; a = b; b = t; }
  return a;
}

// The 64-bit word helpers of the public exponent (up to 64 bits, as Windows' key blobs allow): a mod d, a /= d (remainder returned), a * v.
// Every intermediate is below d * 2^32 < 2^96, so it fits the 128-bit type of the 64-bit targets the kernel is built for.
uint64_t big_mod_u64(const Big& a, uint64_t d) {
  unsigned __int128 r = 0;
  for (uint32_t i = big_limbs(a); i > 0; --i) r = ((r << 32) | a.w[i - 1]) % d;
  return static_cast<uint64_t>(r);
}
uint64_t big_divide_u64(Big* a, uint64_t d) {
  unsigned __int128 r = 0;
  for (uint32_t i = big_limbs(*a); i > 0; --i) {
    const unsigned __int128 cur = (r << 32) | a->w[i - 1];
    a->w[i - 1] = static_cast<uint32_t>(cur / d);   // (below 2^32, since r < d)
    r = cur % d;
  }
  return static_cast<uint64_t>(r);
}
bool big_mul_u64(const Big& a, uint64_t v, Big* out) {
  unsigned __int128 carry = 0;
  for (uint32_t i = 0; i < kBigLimbs; ++i) {
    const unsigned __int128 s = static_cast<unsigned __int128>(a.w[i]) * v + carry;
    out->w[i] = static_cast<uint32_t>(s);
    carry = s >> 32;
  }
  return carry == 0;
}

// e^-1 mod m for an e of up to 64 bits and any m (even ones too) with gcd(e, m) = 1: x = (1 + m t) / e where t = -m^-1 mod e.
bool invert_small(const Big& m, uint64_t e, Big* out) {
  const uint64_t r = big_mod_u64(m, e);
  // r^-1 mod e by the extended Euclidean algorithm (the coefficients stay within +-e, so 128 bits hold them)
  __int128 t0 = 0, t1 = 1;
  uint64_t a = e, b = r;
  while (b) {
    const uint64_t q = a / b;
    const uint64_t rem = a - q * b;
    a = b;
    b = rem;
    const __int128 t = t0 - static_cast<__int128>(q) * t1;
    t0 = t1;
    t1 = t;
  }
  if (a != 1) [[unlikely]] return false;
  const __int128 se = static_cast<__int128>(e);
  const uint64_t inverse = static_cast<uint64_t>(((t0 % se) + se) % se);
  const uint64_t t = inverse == 0 ? 0 : e - inverse;
  Big x;
  if (!big_mul_u64(m, t, &x)) [[unlikely]] return false;
  Big one;
  one.w[0] = 1;
  if (!big_add(x, one, &x)) [[unlikely]] return false;
  if (big_divide_u64(&x, e) != 0) [[unlikely]] return false;
  *out = x;
  return true;
}

uint32_t miller_rabin_rounds(uint32_t bits) { return bits >= 1536 ? 4 : bits >= 1024 ? 5 : bits >= 512 ? 7 : 40; }

// Miller-Rabin with random bases.
bool probably_prime(const Big& n, uint32_t rounds, IRandom& random) {
  const uint32_t bytes = big_bytes(n);
  uint8_t buffer[kRsaMaxBytes];
  const ByteView n_be(buffer, bytes);
  if (!big_store(n, n_be)) [[unlikely]] return false;
  MontRsaPrime mont;
  if (!mont.init(n_be)) return false;
  Big d = n;
  big_sub_word(&d, 1);
  uint32_t s = 0;
  while (!d.bit(s)) ++s;
  big_shift_right(&d, s);
  uint8_t exponent[kRsaMaxBytes];
  if (!big_store(d, ByteView(exponent, bytes))) [[unlikely]] return false;
  MontRsaPrime::Num zero, minus_one, x, a, one_plain;
  mont.sub(zero, mont.one(), &minus_one);
  one_plain.w[0] = 1;
  const uint32_t bits = big_bits(n);
  for (uint32_t round = 0; round < rounds;) {
    uint8_t base[kRsaMaxBytes];
    if (!random.fill(ByteView(base, bytes))) [[unlikely]] return false;
    const uint32_t top_bits = bits - 1 - (bytes - 1) * 8;   // bits in the first byte that keep a below 2^(bits - 1) < n
    base[0] &= static_cast<uint8_t>((1u << top_bits) - 1);
    if (!mont.load(ConstByteView(base, bytes), &a)) [[unlikely]] return false;
    if (a.is_zero() || a == one_plain) continue;   // bases 0 and 1 prove nothing
    ++round;
    mont.to_mont(a, &a);
    mont.pow_secret(a, ConstByteView(exponent, bytes), &x);
    if (x == mont.one() || x == minus_one) continue;
    bool witness = true;
    for (uint32_t i = 1; i < s && witness; ++i) {
      mont.sqr(x, &x);
      if (x == minus_one) witness = false;
      else if (x == mont.one()) break;
    }
    if (witness) return false;
  }
  return true;
}

constexpr uint16_t kSmallPrimes[] = {3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73, 79, 83, 89, 97, 101, 103, 107, 109, 113,
      127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191, 193, 197, 199, 211, 223, 227, 229, 233, 239, 241, 251, 257, 263, 269, 271, 277, 281, 283, 293,
      307, 311, 313, 317, 331, 337, 347, 349, 353, 359, 367, 373, 379, 383, 389, 397, 401, 409, 419, 421, 431, 433, 439, 443, 449, 457, 461, 463, 467, 479, 487, 491,
      499, 503, 509, 521, 523, 541, 547, 557, 563, 569, 571, 577, 587, 593, 599, 601, 607, 613, 617, 619, 631, 641, 643, 647, 653, 659, 661, 673, 677, 683, 691, 701,
      709, 719, 727, 733, 739, 743, 751, 757, 761, 769, 773, 787, 797, 809, 811, 821, 823, 827, 829, 839, 853, 857, 859, 863, 877, 881, 883, 887, 907, 911, 919, 929,
      937, 941, 947, 953, 967, 971, 977, 983, 991, 997};

// A random prime of exactly `bits` bits with its top two bits set and gcd(e, p - 1) = 1.
bool random_prime(uint32_t bits, uint32_t e, IRandom& random, Big* out) {
  const uint32_t bytes = (bits + 7) / 8;
  const uint32_t top = bits - (bytes - 1) * 8;   // bits used in the first byte, 1..8
  uint8_t buffer[kRsaMaxBytes / 2 + 1];
  if (bytes > sizeof buffer || bits < 16) [[unlikely]] return false;
  for (uint32_t attempt = 0; attempt < 1000000; ++attempt) {
    if (!random.fill(ByteView(buffer, bytes))) [[unlikely]] return false;
    buffer[0] &= static_cast<uint8_t>((1u << top) - 1);
    buffer[0] |= static_cast<uint8_t>(1u << (top - 1));       // the top bit
    if (top >= 2) buffer[0] |= static_cast<uint8_t>(1u << (top - 2));
    else buffer[1] |= 0x80;                                    // the second bit is the next byte's first
    buffer[bytes - 1] |= 1;
    Big candidate;
    if (!big_load(ConstByteView(buffer, bytes), &candidate)) [[unlikely]] return false;
    bool composite = false;
    for (uint16_t p : kSmallPrimes) {
      if (big_mod_word(candidate, p) == 0) { composite = true; break; }
    }
    if (composite) continue;
    if (gcd64(e, (static_cast<uint64_t>(big_mod_word(candidate, e)) + e - 1) % e) != 1) continue;   // gcd(e, p - 1); (p - 1) mod e = 0 gives e
    if (!probably_prime(candidate, miller_rabin_rounds(bits), random)) continue;
    *out = candidate;
    return true;
  }
  return false;
}

}  // namespace

bool is_probable_prime(ConstByteView n_be, uint32_t rounds, IRandom& random) {
  Big n;
  if (!big_load(n_be, &n)) [[unlikely]] return false;
  const uint32_t bits = big_bits(n);
  if (bits <= 10) {   // small numbers by trial division
    const uint32_t v = n.w[0];
    if (v < 2) return false;
    for (uint32_t d = 2; d * d <= v; ++d)
      if (v % d == 0) return false;
    return true;
  }
  if (!(n.w[0] & 1)) return false;
  for (uint16_t p : kSmallPrimes)
    if (big_mod_word(n, p) == 0) return false;
  return probably_prime(n, rounds, random);
}

namespace {

uint32_t read_le32(ConstByteView b, uint64_t at) {
  return static_cast<uint32_t>(b[at]) | static_cast<uint32_t>(b[at + 1]) << 8 | static_cast<uint32_t>(b[at + 2]) << 16 | static_cast<uint32_t>(b[at + 3]) << 24;
}
void write_le32(ByteView b, uint64_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// Writes the full private blob of e, p, q with these part sizes (each part left padded).
bool write_full_blob(ConstByteView exponent, uint32_t modulus_bytes, uint32_t prime1_bytes, uint32_t prime2_bytes, const Big& p, const Big& q, ByteView out) {
  if (out.size() != rsa_full_blob_size(static_cast<uint32_t>(exponent.size()), modulus_bytes, prime1_bytes, prime2_bytes)) [[unlikely]] return false;
  Big e;
  if (!big_load(exponent, &e) || big_limbs(e) > 2 || (big_limbs(e) == 1 && e.w[0] < 3) || !(e.w[0] & 1)) [[unlikely]] return false;
  const uint64_t e64 = static_cast<uint64_t>(e.w[1]) << 32 | e.w[0];
  Big n, p1 = p, q1 = q, phi, dp, dq, d;
  if (!big_mul(p, q, &n)) [[unlikely]] return false;
  big_sub_word(&p1, 1);
  big_sub_word(&q1, 1);
  if (!big_mul(p1, q1, &phi)) [[unlikely]] return false;
  if (!invert_small(p1, e64, &dp) || !invert_small(q1, e64, &dq) || !invert_small(phi, e64, &d)) [[unlikely]] return false;
  // qinv = q^(p - 2) mod p
  uint8_t p_be[kRsaMaxBytes], q_be[kRsaMaxBytes], pm2_be[kRsaMaxBytes];
  const uint32_t pb = big_bytes(p), qb = big_bytes(q);
  Big pm2 = p;
  big_sub_word(&pm2, 2);
  if (!big_store(p, ByteView(p_be, pb)) || !big_store(q, ByteView(q_be, qb)) || !big_store(pm2, ByteView(pm2_be, pb))) [[unlikely]] return false;
  MontRsaPrime mont;
  if (!mont.init(ConstByteView(p_be, pb))) [[unlikely]] return false;
  MontRsaPrime::Num qm, qinv;
  mont.reduce(ConstByteView(q_be, qb), &qm);
  mont.to_mont(qm, &qm);
  mont.pow_secret(qm, ConstByteView(pm2_be, pb), &qinv);
  mont.from_mont(qinv, &qinv);
  uint8_t qinv_be[kRsaMaxBytes];
  if (!mont.store(qinv, ByteView(qinv_be, pb))) [[unlikely]] return false;
  Big qinv_big;
  if (!big_load(ConstByteView(qinv_be, pb), &qinv_big)) [[unlikely]] return false;

  write_le32(out, 0, kRsaFullPrivateMagic);
  write_le32(out, 4, big_bits(n));
  write_le32(out, 8, static_cast<uint32_t>(exponent.size()));
  write_le32(out, 12, modulus_bytes);
  write_le32(out, 16, prime1_bytes);
  write_le32(out, 20, prime2_bytes);
  uint64_t at = kRsaBlobHeader;
  for (uint64_t i = 0; i < exponent.size(); ++i) out[at++] = exponent[i];
  const Big* parts[] = {&n, &p, &q, &dp, &dq, &qinv_big, &d};
  const uint32_t sizes[] = {modulus_bytes, prime1_bytes, prime2_bytes, prime1_bytes, prime2_bytes, prime1_bytes, modulus_bytes};
  for (uint32_t i = 0; i < 7; ++i) {
    if (!big_store(*parts[i], out.subview(at, sizes[i]))) [[unlikely]] return false;
    at += sizes[i];
  }
  return true;
}

// m^e mod n for public values; false if the input is not below the modulus. `out` is the modulus' bytes.
bool public_op(ConstByteView modulus, ConstByteView exponent, ConstByteView input, ByteView out) {
  MontRsaKey mont;
  if (!mont.init(modulus)) return false;
  MontRsaKey::Num x, r;
  if (!mont.load(input, &x) || !mont.below_modulus(x)) return false;
  mont.to_mont(x, &x);
  mont.pow(x, exponent, &r);
  mont.from_mont(r, &r);
  return mont.store(r, out);
}

// input^d mod n with the CRT, checked by raising the result to e again. `input` is the modulus' bytes and below it; so is `out`.
bool private_op(const RsaKeyParts& key, ConstByteView input, ByteView out) {
  if (key.magic != kRsaFullPrivateMagic) [[unlikely]] return false;
  MontRsaPrime mp, mq;
  if (!mp.init(key.prime1) || !mq.init(key.prime2)) [[unlikely]] return false;
  MontRsaPrime::Num cp, cq, m1, m2, m2p, diff, qinv, h;
  mp.reduce(input, &cp);
  mq.reduce(input, &cq);
  mp.to_mont(cp, &cp);
  mq.to_mont(cq, &cq);
  mp.pow_secret(cp, key.exponent1, &m1);
  mq.pow_secret(cq, key.exponent2, &m2);
  mp.from_mont(m1, &m1);
  mq.from_mont(m2, &m2);
  const uint32_t q_bytes = static_cast<uint32_t>(key.prime2.size());
  uint8_t m2_be[kRsaMaxBytes];
  if (q_bytes > sizeof m2_be || !mq.store(m2, ByteView(m2_be, q_bytes))) [[unlikely]] return false;
  mp.reduce(ConstByteView(m2_be, q_bytes), &m2p);
  mp.sub(m1, m2p, &diff);
  mp.reduce(key.coefficient, &qinv);
  mp.to_mont(qinv, &qinv);
  mp.mul(qinv, diff, &h);                     // qinv R * diff / R = qinv * diff mod p
  const uint32_t p_bytes = static_cast<uint32_t>(key.prime1.size());
  uint8_t h_be[kRsaMaxBytes];
  if (p_bytes > sizeof h_be || !mp.store(h, ByteView(h_be, p_bytes))) [[unlikely]] return false;
  Big hb, qb, m2b, m;
  if (!big_load(ConstByteView(h_be, p_bytes), &hb) || !big_load(key.prime2, &qb) || !big_load(ConstByteView(m2_be, q_bytes), &m2b)) [[unlikely]] return false;
  if (!big_mul(hb, qb, &m) || !big_add(m, m2b, &m)) [[unlikely]] return false;
  if (!big_store(m, out)) [[unlikely]] return false;
  // the result raised to e must give the input back (a wrong key or a fault would otherwise give out a signature that leaks a prime)
  uint8_t check[kRsaMaxBytes];
  if (out.size() > sizeof check || !public_op(key.modulus, key.exponent, ConstByteView(out.data(), out.size()), ByteView(check, out.size()))) [[unlikely]] return false;
  if (!equal_constant_time(check, input.data(), static_cast<uint32_t>(out.size()))) [[unlikely]] {
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = 0;
    return false;
  }
  return true;
}

uint32_t is_zero(uint32_t v) { return ((v | (0u - v)) >> 31) ^ 1u; }

}  // namespace

uint32_t rsa_modulus_bits(ConstByteView modulus) {
  uint64_t i = 0;
  while (i < modulus.size() && modulus[i] == 0) ++i;
  if (i == modulus.size()) return 0;
  uint32_t bits = static_cast<uint32_t>((modulus.size() - i - 1) * 8);
  for (uint8_t top = modulus[i]; top; top >>= 1) ++bits;
  return bits;
}

bool rsa_verify(RsaPadding padding, HashKind hash, ConstByteView modulus, ConstByteView exponent, const uint8_t* digest, ConstByteView signature) {
  return rsa_verify_ex(padding, digest_of(hash), hash, hash_size(hash), modulus, exponent, ConstByteView(digest, hash_size(hash)), signature);
}

bool rsa_verify_ex(RsaPadding padding, RsaDigest pkcs1_digest, HashKind pss_hash, uint32_t salt_length, ConstByteView modulus, ConstByteView exponent,
                   ConstByteView digest, ConstByteView signature) {
  const uint32_t mod_bits = rsa_modulus_bits(modulus);
  if (mod_bits < kRsaMinBits || mod_bits > kRsaMaxBits) return false;
  const uint32_t k = (mod_bits + 7) / 8;
  uint64_t skip = 0;
  while (skip < exponent.size() && exponent[skip] == 0) ++skip;
  if (exponent.size() - skip == 0 || exponent.size() - skip > 8) return false;   // (up to 64 bits)
  if (exponent.size() - skip == 1 && exponent[skip] < 3) return false;   // e of 0, 1 or 2
  if (signature.size() != k) return false;
  uint8_t em[kRsaMaxBytes];
  if (!public_op(modulus, exponent.subview(skip), signature, ByteView(em, k))) return false;

  if (padding == RsaPadding::Pkcs1V15) {
    ConstByteView prefix;
    uint32_t hlen = static_cast<uint32_t>(digest.size());
    if (pkcs1_digest != RsaDigest::None && (!digest_info(pkcs1_digest, &prefix, &hlen) || digest.size() != hlen)) return false;
    const uint64_t t_length = prefix.size() + hlen;
    if (k < t_length + 11) return false;
    uint32_t diff = em[0] | (em[1] ^ 1);
    const uint64_t ps_end = k - t_length - 1;
    for (uint64_t i = 2; i < ps_end; ++i) diff |= em[i] ^ 0xff;
    diff |= em[ps_end];
    for (uint64_t i = 0; i < prefix.size(); ++i) diff |= em[ps_end + 1 + i] ^ prefix[i];
    for (uint32_t i = 0; i < hlen; ++i) diff |= em[ps_end + 1 + prefix.size() + i] ^ digest[i];
    return diff == 0;
  }

  // PSS (RFC 8017 9.1.2)
  const uint32_t hlen = hash_size(pss_hash);
  if (digest.size() != hlen) return false;
  const uint32_t em_bits = mod_bits - 1;
  const uint32_t em_len = (em_bits + 7) / 8;
  const uint8_t* e = em + (k - em_len);   // when mod_bits - 1 is a multiple of 8, EM has one byte less than the modulus
  if (static_cast<uint64_t>(em_len) < static_cast<uint64_t>(hlen) + salt_length + 2 || e[em_len - 1] != 0xbc) return false;
  if (k != em_len && em[0] != 0) return false;
  const uint32_t db_len = em_len - hlen - 1;
  uint8_t db[kRsaMaxBytes];
  for (uint32_t i = 0; i < db_len; ++i) db[i] = e[i];
  const uint8_t* h = e + db_len;
  const uint32_t top_bits = 8 * em_len - em_bits;   // bits that must be zero in the first byte
  if (top_bits && (db[0] >> (8 - top_bits))) return false;
  mgf1_xor(pss_hash, ConstByteView(h, hlen), ByteView(db, db_len));
  if (top_bits) db[0] &= static_cast<uint8_t>(0xff >> top_bits);
  const uint32_t salt_start = db_len - salt_length;
  uint32_t diff = 0;
  for (uint32_t i = 0; i + 1 < salt_start; ++i) diff |= db[i];
  diff |= db[salt_start - 1] ^ 1;
  if (diff) return false;
  Hasher m(pss_hash);
  const uint8_t zeros[8] = {0};
  m.update(ConstByteView(zeros, 8));
  m.update(digest);
  m.update(ConstByteView(db + salt_start, salt_length));
  uint8_t expected[kMaxHashSize];
  m.finish(expected);
  return equal_constant_time(expected, h, hlen);
}

bool rsa_parse_blob(ConstByteView blob, RsaKeyParts* out) {
  *out = RsaKeyParts();
  if (blob.size() < kRsaBlobHeader) return false;
  const uint32_t magic = read_le32(blob, 0), e_size = read_le32(blob, 8), n_size = read_le32(blob, 12), p_size = read_le32(blob, 16), q_size = read_le32(blob, 20);
  if (magic != kRsaPublicMagic && magic != kRsaPrivateMagic && magic != kRsaFullPrivateMagic) return false;
  if (e_size == 0 || n_size == 0 || e_size > kRsaMaxBytes || n_size > kRsaMaxBytes || p_size > kRsaMaxBytes || q_size > kRsaMaxBytes) return false;
  uint64_t expected = kRsaBlobHeader + static_cast<uint64_t>(e_size) + n_size;
  if (magic != kRsaPublicMagic) {
    if (p_size == 0 || q_size == 0) return false;
    expected += static_cast<uint64_t>(p_size) + q_size;
    if (magic == kRsaFullPrivateMagic) expected += 2ull * p_size + q_size + n_size;
  }
  if (blob.size() != expected) return false;
  out->magic = magic;
  out->bit_length = read_le32(blob, 4);
  uint64_t at = kRsaBlobHeader;
  auto take = [&](uint32_t size) { ConstByteView v = blob.subview(at, size); at += size; return v; };
  out->exponent = take(e_size);
  out->modulus = take(n_size);
  if (magic == kRsaPublicMagic) return true;
  out->prime1 = take(p_size);
  out->prime2 = take(q_size);
  if (magic == kRsaPrivateMagic) return true;
  out->exponent1 = take(p_size);
  out->exponent2 = take(q_size);
  out->coefficient = take(p_size);
  out->private_exponent = take(n_size);
  return true;
}

uint64_t rsa_full_blob_size(uint32_t exponent_bytes, uint32_t modulus_bytes, uint32_t prime1_bytes, uint32_t prime2_bytes) {
  return kRsaBlobHeader + static_cast<uint64_t>(exponent_bytes) + 2ull * modulus_bytes + 3ull * prime1_bytes + 2ull * prime2_bytes;
}

static uint32_t exponent_bytes(uint32_t e) { return e > 0xFFFFFF ? 4 : e > 0xFFFF ? 3 : e > 0xFF ? 2 : 1; }

uint64_t rsa_generated_blob_size(uint32_t bits, uint32_t exponent) {
  const uint32_t p_bits = (bits + 1) / 2, q_bits = bits - p_bits;
  return rsa_full_blob_size(exponent_bytes(exponent), (bits + 7) / 8, (p_bits + 7) / 8, (q_bits + 7) / 8);
}

bool rsa_generate(uint32_t bits, uint32_t exponent, IRandom& random, ByteView out) {
  if (bits < kRsaMinBits || bits > kRsaMaxBits || exponent < 3 || !(exponent & 1)) [[unlikely]] return false;
  if (out.size() != rsa_generated_blob_size(bits, exponent)) [[unlikely]] return false;
  const uint32_t p_bits = (bits + 1) / 2, q_bits = bits - p_bits;
  uint8_t e_be[4];
  const uint32_t e_size = exponent_bytes(exponent);
  for (uint32_t i = 0; i < e_size; ++i) e_be[i] = static_cast<uint8_t>(exponent >> (8 * (e_size - 1 - i)));
  for (uint32_t attempt = 0; attempt < 100; ++attempt) {
    Big p, q, n, difference;
    if (!random_prime(p_bits, exponent, random, &p) || !random_prime(q_bits, exponent, random, &q)) [[unlikely]] return false;
    if (big_compare(p, q) < 0) { const Big t = p; p = q; q = t; }
    big_sub(p, q, &difference);
    if (big_bits(difference) + 100 <= p_bits) continue;   // FIPS 186-5 A.1.3: |p - q| > 2^(nlen/2 - 100)
    if (!big_mul(p, q, &n) || big_bits(n) != bits) continue;
    if (!write_full_blob(ConstByteView(e_be, e_size), (bits + 7) / 8, big_bytes(p), big_bytes(q), p, q, out)) continue;
    return true;
  }
  return false;
}

bool rsa_complete(ConstByteView private_blob, ByteView out) {
  RsaKeyParts key;
  if (!rsa_parse_blob(private_blob, &key) || key.magic == kRsaPublicMagic) return false;
  Big p, q, n, product;
  if (!big_load(key.prime1, &p) || !big_load(key.prime2, &q) || !big_load(key.modulus, &n)) return false;
  if (!(p.w[0] & 1) || !(q.w[0] & 1) || big_bits(p) < 2 || big_bits(q) < 2) return false;
  if (!big_mul(p, q, &product) || big_compare(product, n) != 0) return false;
  uint64_t skip = 0;
  while (skip < key.exponent.size() && key.exponent[skip] == 0) ++skip;
  if (key.exponent.size() - skip > 8) return false;   // (up to 64 bits)
  // the exponent goes into the new blob in its own size (leading zeros kept)
  return write_full_blob(key.exponent, static_cast<uint32_t>(key.modulus.size()), static_cast<uint32_t>(key.prime1.size()), static_cast<uint32_t>(key.prime2.size()), p, q,
                         out);
}

bool rsa_sign(RsaPadding padding, RsaDigest pkcs1_digest, HashKind pss_hash, uint32_t salt_length, const RsaKeyParts& key, ConstByteView digest,
              IRandom& random, ByteView signature) {
  const uint32_t mod_bits = rsa_modulus_bits(key.modulus);
  if (key.magic != kRsaFullPrivateMagic || mod_bits < 2) return false;
  const uint32_t k = (mod_bits + 7) / 8;
  if (signature.size() != k || k > kRsaMaxBytes) return false;
  uint8_t em[kRsaMaxBytes];
  if (padding == RsaPadding::Pkcs1V15) {
    ConstByteView prefix;
    uint32_t hlen = static_cast<uint32_t>(digest.size());
    if (pkcs1_digest != RsaDigest::None && (!digest_info(pkcs1_digest, &prefix, &hlen) || digest.size() != hlen)) return false;
    const uint64_t t_length = prefix.size() + digest.size();
    if (k < t_length + 11) return false;
    em[0] = 0;
    em[1] = 1;
    const uint64_t ps_end = k - t_length - 1;
    for (uint64_t i = 2; i < ps_end; ++i) em[i] = 0xff;
    em[ps_end] = 0;
    for (uint64_t i = 0; i < prefix.size(); ++i) em[ps_end + 1 + i] = prefix[i];
    for (uint64_t i = 0; i < digest.size(); ++i) em[ps_end + 1 + prefix.size() + i] = digest[i];
  } else {
    // PSS (RFC 8017 9.1.1)
    const uint32_t hlen = hash_size(pss_hash);
    if (digest.size() != hlen) return false;
    const uint32_t em_bits = mod_bits - 1, em_len = (em_bits + 7) / 8;
    if (static_cast<uint64_t>(em_len) < static_cast<uint64_t>(hlen) + salt_length + 2) return false;
    uint8_t salt[kRsaMaxBytes];
    if (salt_length && !random.fill(ByteView(salt, salt_length))) [[unlikely]] return false;
    uint8_t h[kMaxHashSize];
    Hasher m(pss_hash);
    const uint8_t zeros[8] = {0};
    m.update(ConstByteView(zeros, 8));
    m.update(digest);
    m.update(ConstByteView(salt, salt_length));
    m.finish(h);
    uint8_t* e = em + (k - em_len);
    if (k != em_len) em[0] = 0;
    const uint32_t db_len = em_len - hlen - 1;
    for (uint32_t i = 0; i < db_len; ++i) e[i] = 0;
    e[db_len - salt_length - 1] = 1;
    for (uint32_t i = 0; i < salt_length; ++i) e[db_len - salt_length + i] = salt[i];
    mgf1_xor(pss_hash, ConstByteView(h, hlen), ByteView(e, db_len));
    const uint32_t top_bits = 8 * em_len - em_bits;
    if (top_bits) e[0] &= static_cast<uint8_t>(0xff >> top_bits);
    for (uint32_t i = 0; i < hlen; ++i) e[db_len + i] = h[i];
    e[em_len - 1] = 0xbc;
  }
  return private_op(key, ConstByteView(em, k), signature);
}

bool rsa_encrypt(RsaEncryption padding, HashKind oaep_hash, ConstByteView label, ConstByteView modulus, ConstByteView exponent, ConstByteView message,
                 IRandom& random, ByteView out) {
  const uint32_t mod_bits = rsa_modulus_bits(modulus);
  if (mod_bits < 2 || mod_bits > kRsaMaxBits) return false;
  const uint32_t k = (mod_bits + 7) / 8;
  if (out.size() != k) return false;
  uint8_t em[kRsaMaxBytes];
  if (padding == RsaEncryption::None) {
    if (message.size() != k) return false;
    for (uint32_t i = 0; i < k; ++i) em[i] = message[i];
  } else if (padding == RsaEncryption::Pkcs1V15) {
    if (k < 11 || message.size() > k - 11) return false;
    const uint64_t ps_end = k - message.size() - 1;
    em[0] = 0;
    em[1] = 2;
    if (!random.fill(ByteView(em + 2, ps_end - 2))) [[unlikely]] return false;
    for (uint64_t i = 2; i < ps_end; ++i)
      while (em[i] == 0)
        if (!random.fill(ByteView(em + i, 1))) [[unlikely]] return false;
    em[ps_end] = 0;
    for (uint64_t i = 0; i < message.size(); ++i) em[ps_end + 1 + i] = message[i];
  } else {
    // OAEP (RFC 8017 7.1.1)
    const uint32_t hlen = hash_size(oaep_hash);
    if (k < 2 * hlen + 2 || message.size() > k - 2 * hlen - 2) return false;
    em[0] = 0;
    uint8_t* seed = em + 1;
    uint8_t* db = em + 1 + hlen;
    const uint32_t db_len = k - hlen - 1;
    hash(oaep_hash, label, db);
    for (uint64_t i = hlen; i < db_len - message.size() - 1; ++i) db[i] = 0;
    db[db_len - message.size() - 1] = 1;
    for (uint64_t i = 0; i < message.size(); ++i) db[db_len - message.size() + i] = message[i];
    if (!random.fill(ByteView(seed, hlen))) [[unlikely]] return false;
    mgf1_xor(oaep_hash, ConstByteView(seed, hlen), ByteView(db, db_len));
    mgf1_xor(oaep_hash, ConstByteView(db, db_len), ByteView(seed, hlen));
  }
  return public_op(modulus, exponent, ConstByteView(em, k), out);
}

int64_t rsa_decrypt(RsaEncryption padding, HashKind oaep_hash, ConstByteView label, const RsaKeyParts& key, ConstByteView ciphertext, ByteView out) {
  const uint32_t mod_bits = rsa_modulus_bits(key.modulus);
  if (key.magic != kRsaFullPrivateMagic || mod_bits < 2) return -1;
  const uint32_t k = (mod_bits + 7) / 8;
  if (ciphertext.size() != k || out.size() < k) return -1;
  uint8_t em[kRsaMaxBytes];
  if (!private_op(key, ciphertext, ByteView(em, k))) return -1;
  if (padding == RsaEncryption::None) {
    for (uint32_t i = 0; i < k; ++i) out[i] = em[i];
    return k;
  }
  // Both paddings are checked without branching on the secret bytes: `bad` collects every fault, `index` the end of the padding.
  uint32_t bad = 0, index = 0, found = 0;
  uint32_t start;
  if (padding == RsaEncryption::Pkcs1V15) {
    if (k < 11) return -1;
    bad |= em[0];
    bad |= em[1] ^ 2u;
    start = 2;
  } else {
    const uint32_t hlen = hash_size(oaep_hash);
    if (k < 2 * hlen + 2) return -1;
    uint8_t* seed = em + 1;
    uint8_t* db = em + 1 + hlen;
    const uint32_t db_len = k - hlen - 1;
    mgf1_xor(oaep_hash, ConstByteView(db, db_len), ByteView(seed, hlen));
    mgf1_xor(oaep_hash, ConstByteView(seed, hlen), ByteView(db, db_len));
    uint8_t lhash[kMaxHashSize];
    hash(oaep_hash, label, lhash);
    bad |= em[0];
    bad |= static_cast<uint32_t>(!equal_constant_time(lhash, db, hlen));
    start = 1 + 2 * hlen;
  }
  // the first separator after `start`: 0 for PKCS #1 v1.5, 1 for OAEP (after zeros, which are checked too)
  for (uint32_t i = start; i < k; ++i) {
    const uint32_t zero = is_zero(em[i]);
    const uint32_t one = is_zero(em[i] ^ 1u);
    const uint32_t separator = padding == RsaEncryption::Pkcs1V15 ? zero : one;
    const uint32_t first = separator & (found ^ 1u);
    index |= (0u - first) & i;
    found |= first;
    if (padding == RsaEncryption::Oaep) bad |= (found ^ 1u) & (zero ^ 1u) & (one ^ 1u);   // a nonzero byte before the 1
  }
  bad |= found ^ 1u;
  if (padding == RsaEncryption::Pkcs1V15) bad |= static_cast<uint32_t>(index < 10);   // at least 8 bytes of padding
  if (bad) return -1;
  const uint32_t length = k - index - 1;
  for (uint32_t i = 0; i < length; ++i) out[i] = em[index + 1 + i];
  return length;
}

}  // namespace crypto
