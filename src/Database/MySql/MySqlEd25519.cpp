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

// The Ed25519 signature of MariaDB's client_ed25519 login. src/Crypto signs with RFC 8032 keys, whose secret is always 32 bytes; here it is the password itself,
// of any length, so the hash of the secret differs and with it everything built on it. The arithmetic is TweetNaCl's (as in src/Crypto/X25519.cpp): simple,
// constant time, and fast enough for one login.
#include "Crypto/Crypto.hpp"
#include "Database/MySql/MySqlAuth.hpp"

namespace database::mysql {

namespace {

// A number modulo 2^255 - 19 in sixteen limbs of 16 bits (with room for carries).
struct Field {
  int64_t limb[16];
};
// A point of the curve in extended coordinates (X, Y, Z, T = XY/Z).
struct Point {
  Field x, y, z, t;
};

constexpr Field kZero = {{0}}, kOne = {{1}};
constexpr Field kTwoD = {{0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406}};
constexpr Field kBaseX = {{0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169}};
constexpr Field kBaseY = {{0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666}};
// The order of the base point, little endian bytes.
constexpr int64_t kOrder[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};

void carry(Field& f) {
  for (int i = 0; i < 16; ++i) {
    const int64_t c = f.limb[i] >> 16;
    f.limb[i] -= c * 65536;
    if (i < 15) f.limb[i + 1] += c;
    else f.limb[0] += 38 * c;   // 2^256 = 38 (mod p)
  }
}

Field operator+(const Field& a, const Field& b) {
  Field r;
  for (int i = 0; i < 16; ++i) r.limb[i] = a.limb[i] + b.limb[i];
  return r;
}
Field operator-(const Field& a, const Field& b) {
  Field r;
  for (int i = 0; i < 16; ++i) r.limb[i] = a.limb[i] - b.limb[i];
  return r;
}
Field operator*(const Field& a, const Field& b) {
  int64_t t[31] = {};
  for (int i = 0; i < 16; ++i)
    for (int j = 0; j < 16; ++j) t[i + j] += a.limb[i] * b.limb[j];
  Field r;
  for (int i = 0; i < 15; ++i) r.limb[i] = t[i] + 38 * t[i + 16];
  r.limb[15] = t[15];
  carry(r);
  carry(r);
  return r;
}

// Exchanges a and b if `bit` is 1, in the same time either way.
void swap_if(Field& a, Field& b, int64_t bit) {
  const int64_t mask = -bit;
  for (int i = 0; i < 16; ++i) {
    const int64_t d = mask & (a.limb[i] ^ b.limb[i]);
    a.limb[i] ^= d;
    b.limb[i] ^= d;
  }
}
void swap_if(Point& a, Point& b, int64_t bit) {
  swap_if(a.x, b.x, bit);
  swap_if(a.y, b.y, bit);
  swap_if(a.z, b.z, bit);
  swap_if(a.t, b.t, bit);
}

// The one number below p that `f` stands for, little endian.
void pack(const Field& f, uint8_t (&out)[32]) {
  Field t = f;
  for (int i = 0; i < 3; ++i) carry(t);
  for (int round = 0; round < 2; ++round) {
    Field m;   // t - p
    m.limb[0] = t.limb[0] - 0xffed;
    for (int i = 1; i < 15; ++i) {
      m.limb[i] = t.limb[i] - 0xffff - ((m.limb[i - 1] >> 16) & 1);
      m.limb[i - 1] &= 0xffff;
    }
    m.limb[15] = t.limb[15] - 0x7fff - ((m.limb[14] >> 16) & 1);
    m.limb[14] &= 0xffff;
    const int64_t borrowed = (m.limb[15] >> 16) & 1;
    swap_if(t, m, 1 - borrowed);
  }
  for (int i = 0; i < 16; ++i) {
    out[2 * i] = static_cast<uint8_t>(t.limb[i]);
    out[2 * i + 1] = static_cast<uint8_t>(t.limb[i] >> 8);
  }
}

// f^(p - 2) = 1 / f
Field invert(const Field& f) {
  Field r = f;
  for (int i = 253; i >= 0; --i) {
    r = r * r;
    if (i != 2 && i != 4) r = r * f;
  }
  return r;
}

Point add(const Point& p, const Point& q) {
  const Field a = (p.y - p.x) * (q.y - q.x), b = (p.x + p.y) * (q.x + q.y), c = p.t * q.t * kTwoD, zz = p.z * q.z;
  const Field d = zz + zz, e = b - a, f = d - c, g = d + c, h = b + a;
  return {e * f, h * g, g * f, e * h};
}

void wipe(void* secret, uint64_t size) {
  volatile uint8_t* p = static_cast<volatile uint8_t*>(secret);
  for (uint64_t i = 0; i < size; ++i) p[i] = 0;
}

// scalar * B, packed (the y coordinate and the lowest bit of x).
void multiply_base(const uint8_t* scalar, uint8_t (&out)[32]) {
  Point p = {kZero, kOne, kOne, kZero}, q = {kBaseX, kBaseY, kOne, kBaseX * kBaseY};
  for (int i = 255; i >= 0; --i) {
    const int64_t bit = (scalar[i / 8] >> (i & 7)) & 1;
    swap_if(p, q, bit);
    q = add(q, p);
    p = add(p, p);
    swap_if(p, q, bit);
  }
  const Field z = invert(p.z);
  uint8_t x[32];
  pack(p.x * z, x);
  pack(p.y * z, out);
  out[31] ^= static_cast<uint8_t>((x[0] & 1) << 7);
  wipe(&p, sizeof p);
  wipe(&q, sizeof q);
}

// The 64 byte number in `x` modulo the order of the base point.
void reduce(int64_t (&x)[64], uint8_t* out) {
  for (int i = 63; i >= 32; --i) {
    int64_t c = 0;
    int j = i - 32;
    for (; j < i - 12; ++j) {
      x[j] += c - 16 * x[i] * kOrder[j - (i - 32)];
      c = (x[j] + 128) >> 8;
      x[j] -= c * 256;
    }
    x[j] += c;
    x[i] = 0;
  }
  int64_t c = 0;
  const int64_t top = x[31] >> 4;
  for (int j = 0; j < 32; ++j) {
    x[j] += c - top * kOrder[j];
    c = x[j] >> 8;
    x[j] &= 255;
  }
  for (int j = 0; j < 32; ++j) x[j] -= c * kOrder[j];
  for (int i = 0; i < 32; ++i) {
    x[i + 1] += x[i] >> 8;
    out[i] = static_cast<uint8_t>(x[i] & 255);
  }
}

void reduce_hash(const uint8_t (&hash)[64], uint8_t* out) {
  int64_t x[64];
  for (int i = 0; i < 64; ++i) x[i] = hash[i];
  reduce(x, out);
  wipe(x, sizeof x);
}

// The secret number (first half) and the secret prefix (second half) of a password.
void expand_password(StringView password, uint8_t (&out)[64]) {
  crypto::hash(crypto::HashKind::Sha512, password.bytes(), out);
  out[0] &= 248;
  out[31] &= 63;
  out[31] |= 64;
}

}  // namespace

void ed25519_password_key(StringView password, uint8_t (&out)[32]) {
  uint8_t secret[64];
  expand_password(password, secret);
  multiply_base(secret, out);
  wipe(secret, sizeof secret);
}

void ed25519_password_signature(StringView password, ConstByteView nonce, uint8_t (&out)[64]) {
  uint8_t secret[64], key[32], hash[64], r[32], k[32], point[32];
  expand_password(password, secret);
  multiply_base(secret, key);
  // r = SHA512(prefix + nonce), R = r * B
  crypto::Hasher hasher(crypto::HashKind::Sha512);
  hasher.update(ConstByteView(secret).subview(32));
  hasher.update(nonce);
  hasher.finish(hash);
  reduce_hash(hash, r);
  multiply_base(r, point);
  // S = r + SHA512(R + key + nonce) * secret
  hasher.update(ConstByteView(point));
  hasher.update(ConstByteView(key));
  hasher.update(nonce);
  hasher.finish(hash);
  reduce_hash(hash, k);
  int64_t x[64] = {};
  for (int i = 0; i < 32; ++i) x[i] = r[i];
  for (int i = 0; i < 32; ++i)
    for (int j = 0; j < 32; ++j) x[i + j] += int64_t{k[i]} * int64_t{secret[j]};
  (void)ByteView(out).copy_from(ConstByteView(point));
  reduce(x, out + 32);
  wipe(secret, sizeof secret);
  wipe(hash, sizeof hash);
  wipe(r, sizeof r);
  wipe(x, sizeof x);
}

}  // namespace database::mysql
