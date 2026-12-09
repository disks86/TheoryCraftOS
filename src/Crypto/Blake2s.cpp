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

#include "Crypto/Blake2s.hpp"

namespace crypto {

namespace {

constexpr uint32_t kIv[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
constexpr uint8_t kSigma[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};

constexpr uint32_t rotr32(uint32_t v, uint32_t n) { return (v >> n) | (v << (32 - n)); }
uint32_t load_le32(ConstByteView p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void store_le32(ByteView p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

// Overwrites key material so that it does not outlive its use (volatile: the stores are not optimized away).
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
void wipe_words(ArrayView<uint32_t> words) {
  volatile uint32_t* p = words.data();
  for (uint64_t i = 0; i < words.size(); ++i) p[i] = 0;
}

}  // namespace

Blake2s::Blake2s(uint32_t digest_size, ConstByteView key) {
  digest_size_ = digest_size == 0 ? 1 : digest_size > kBlake2sMaxDigest ? kBlake2sMaxDigest : digest_size;
  const uint32_t key_size = key.size() > kBlake2sMaxKey ? kBlake2sMaxKey : static_cast<uint32_t>(key.size());
  for (uint32_t i = 0; i < 8; ++i) h_[i] = kIv[i];
  h_[0] ^= 0x01010000u ^ (key_size << 8) ^ digest_size_;
  ByteView(buffer_).fill(0);
  if (key_size) {
    ByteView(buffer_).copy_from(key.first(key_size));
    buffered_ = kBlake2sBlock;   // (the key, zero-padded, is a block of its own)
  }
}

Blake2s::~Blake2s() {
  wipe_words(ArrayView<uint32_t>(h_));
  wipe(ByteView(buffer_));
}

void Blake2s::compress(bool last) {
  uint32_t m[16], v[16];
  const ConstByteView block(buffer_);
  for (uint32_t i = 0; i < 16; ++i) m[i] = load_le32(block.subview(4 * i, 4));
  for (uint32_t i = 0; i < 8; ++i) {
    v[i] = h_[i];
    v[i + 8] = kIv[i];
  }
  v[12] ^= total_low_;
  v[13] ^= total_high_;
  v[14] ^= 0 - uint32_t{last};
  const auto g = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t x, uint32_t y) {
    v[a] = v[a] + v[b] + x;
    v[d] = rotr32(v[d] ^ v[a], 16);
    v[c] = v[c] + v[d];
    v[b] = rotr32(v[b] ^ v[c], 12);
    v[a] = v[a] + v[b] + y;
    v[d] = rotr32(v[d] ^ v[a], 8);
    v[c] = v[c] + v[d];
    v[b] = rotr32(v[b] ^ v[c], 7);
  };
  for (const auto& s : kSigma) {
    g(0, 4, 8, 12, m[s[0]], m[s[1]]);
    g(1, 5, 9, 13, m[s[2]], m[s[3]]);
    g(2, 6, 10, 14, m[s[4]], m[s[5]]);
    g(3, 7, 11, 15, m[s[6]], m[s[7]]);
    g(0, 5, 10, 15, m[s[8]], m[s[9]]);
    g(1, 6, 11, 12, m[s[10]], m[s[11]]);
    g(2, 7, 8, 13, m[s[12]], m[s[13]]);
    g(3, 4, 9, 14, m[s[14]], m[s[15]]);
  }
  for (uint32_t i = 0; i < 8; ++i) h_[i] ^= v[i] ^ v[i + 8];
  wipe_words(ArrayView<uint32_t>(m));
  wipe_words(ArrayView<uint32_t>(v));
}

void Blake2s::update(ConstByteView data) {
  for (uint64_t at = 0; at < data.size();) {
    // A full buffer is compressed only once more data follows: the last block is finish()'s (it carries the final flag).
    if (buffered_ == kBlake2sBlock) {
      total_low_ += kBlake2sBlock;
      total_high_ += total_low_ < kBlake2sBlock;
      compress(false);
      buffered_ = 0;
    }
    const uint64_t room = kBlake2sBlock - buffered_;
    const uint64_t take = data.size() - at < room ? data.size() - at : room;
    ByteView(buffer_).subview(buffered_, take).copy_from(data.subview(at, take));
    buffered_ += static_cast<uint32_t>(take);
    at += take;
  }
}

void Blake2s::finish(ByteView out) {
  total_low_ += buffered_;
  total_high_ += total_low_ < buffered_;
  ByteView(buffer_).subview(buffered_).fill(0);
  compress(true);
  uint8_t all[kBlake2sMaxDigest];
  for (uint32_t i = 0; i < 8; ++i) store_le32(ByteView(all).subview(4 * i, 4), h_[i]);
  out.first(digest_size_).copy_from(ConstByteView(all).first(digest_size_));
  wipe(ByteView(all));
}

void blake2s(uint32_t digest_size, ConstByteView key, ConstByteView data, ByteView out) {
  Blake2s h(digest_size, key);
  h.update(data);
  h.finish(out);
}

void hmac_blake2s(ConstByteView key, ConstByteView data, ByteView out) {
  uint8_t k[kBlake2sBlock] = {};
  if (key.size() > kBlake2sBlock) blake2s(kBlake2sMaxDigest, ConstByteView(), key, ByteView(k));
  else ByteView(k).copy_from(key);
  uint8_t pad[kBlake2sBlock], inner[kBlake2sMaxDigest];
  for (uint32_t i = 0; i < kBlake2sBlock; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
  {
    Blake2s h;
    h.update(ConstByteView(pad));
    h.update(data);
    h.finish(ByteView(inner));
  }
  for (uint32_t i = 0; i < kBlake2sBlock; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x5C);
  {
    Blake2s h;
    h.update(ConstByteView(pad));
    h.update(ConstByteView(inner));
    h.finish(out);
  }
  wipe(ByteView(k));
  wipe(ByteView(pad));
  wipe(ByteView(inner));
}

bool hkdf_blake2s(ConstByteView salt, ConstByteView ikm, ConstByteView info, ByteView out) {
  if (out.size() > 255u * kBlake2sMaxDigest) [[unlikely]] return false;
  uint8_t prk[kBlake2sMaxDigest];
  hmac_blake2s(salt, ikm, ByteView(prk));
  // T(i) = HMAC(PRK, T(i-1) | info | i); the message is built in a small buffer when it fits, else hashed in pieces through the inner HMAC.
  uint8_t t[kBlake2sMaxDigest];
  uint32_t t_size = 0;
  uint8_t counter = 1;
  for (uint64_t at = 0; at < out.size(); at += kBlake2sMaxDigest, ++counter) {
    uint8_t k[kBlake2sBlock] = {}, pad[kBlake2sBlock], inner[kBlake2sMaxDigest];
    ByteView(k).copy_from(ConstByteView(prk));
    for (uint32_t i = 0; i < kBlake2sBlock; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
    {
      Blake2s h;
      h.update(ConstByteView(pad));
      h.update(ConstByteView(t).first(t_size));
      h.update(info);
      h.update(ConstByteView(&counter, 1));
      h.finish(ByteView(inner));
    }
    for (uint32_t i = 0; i < kBlake2sBlock; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x5C);
    {
      Blake2s h;
      h.update(ConstByteView(pad));
      h.update(ConstByteView(inner));
      h.finish(ByteView(t));
    }
    t_size = kBlake2sMaxDigest;
    const uint64_t n = out.size() - at < kBlake2sMaxDigest ? out.size() - at : kBlake2sMaxDigest;
    out.subview(at, n).copy_from(ConstByteView(t).first(n));
    wipe(ByteView(k));
    wipe(ByteView(pad));
    wipe(ByteView(inner));
  }
  wipe(ByteView(prk));
  wipe(ByteView(t));
  return true;
}

}  // namespace crypto
