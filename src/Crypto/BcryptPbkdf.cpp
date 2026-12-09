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

#include "Crypto/BcryptPbkdf.hpp"
#include "Crypto/Crypto.hpp"

namespace crypto {

namespace {

#include "Crypto/BlowfishTables.inc"

constexpr uint32_t kHashBytes = 32, kHashWords = 8;

struct Blowfish {
  uint32_t s[4][256];
  uint32_t p[18];

  void reset() {
    for (uint32_t b = 0; b < 4; ++b)
      for (uint32_t i = 0; i < 256; ++i) s[b][i] = kBlowfishS[b][i];
    for (uint32_t i = 0; i < 18; ++i) p[i] = kBlowfishP[i];
  }
  uint32_t f(uint32_t x) const { return ((s[0][x >> 24] + s[1][(x >> 16) & 0xFF]) ^ s[2][(x >> 8) & 0xFF]) + s[3][x & 0xFF]; }
  void encipher(uint32_t* left, uint32_t* right) const {
    uint32_t l = *left ^ p[0], r = *right;
    for (uint32_t i = 1; i <= 16; i += 2) {
      r ^= f(l) ^ p[i];
      l ^= f(r) ^ p[i + 1];
    }
    *left = r ^ p[17];
    *right = l;
  }
  // The next four bytes of `data`, taken cyclically from *at, as a big endian word.
  static uint32_t stream_word(ConstByteView data, uint32_t* at) {
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      if (*at >= data.size()) *at = 0;
      word = (word << 8) | data[(*at)++];
    }
    return word;
  }
  // The key schedule with `key` alone (the salt is all zero), and with `data` as the salt.
  void expand(ConstByteView key) {
    uint32_t at = 0;
    for (uint32_t& word : p) word ^= stream_word(key, &at);
    uint32_t l = 0, r = 0;
    for (uint32_t i = 0; i < 18; i += 2) {
      encipher(&l, &r);
      p[i] = l;
      p[i + 1] = r;
    }
    for (uint32_t b = 0; b < 4; ++b)
      for (uint32_t i = 0; i < 256; i += 2) {
        encipher(&l, &r);
        s[b][i] = l;
        s[b][i + 1] = r;
      }
  }
  void expand(ConstByteView data, ConstByteView key) {
    uint32_t at = 0;
    for (uint32_t& word : p) word ^= stream_word(key, &at);
    at = 0;
    uint32_t l = 0, r = 0;
    for (uint32_t i = 0; i < 18; i += 2) {
      l ^= stream_word(data, &at);
      r ^= stream_word(data, &at);
      encipher(&l, &r);
      p[i] = l;
      p[i + 1] = r;
    }
    for (uint32_t b = 0; b < 4; ++b)
      for (uint32_t i = 0; i < 256; i += 2) {
        l ^= stream_word(data, &at);
        r ^= stream_word(data, &at);
        encipher(&l, &r);
        s[b][i] = l;
        s[b][i + 1] = r;
      }
  }
};

void wipe(volatile uint8_t* p, uint64_t count) {
  for (uint64_t i = 0; i < count; ++i) p[i] = 0;
}
// The bytes of plain integers (a cipher state, a block of words), to overwrite them.
template <typename T>
void wipe_object(T& object) { wipe(reinterpret_cast<volatile uint8_t*>(&object), sizeof object); }

// One bcrypt hash: the state keyed with the hashed salt and password 64 times over, then a fixed text encrypted 64 times.
void bcrypt_hash(Blowfish& state, const uint8_t password_hash[64], const uint8_t salt_hash[64], uint8_t out[kHashBytes]) {
  static constexpr uint8_t kText[kHashBytes + 1] = "OxychromaticBlowfishSwatDynamite";
  const ConstByteView password(password_hash, 64), salt(salt_hash, 64);
  state.reset();
  state.expand(salt, password);
  for (uint32_t i = 0; i < 64; ++i) {
    state.expand(salt);
    state.expand(password);
  }
  uint32_t words[kHashWords];
  uint32_t at = 0;
  for (uint32_t& word : words) word = Blowfish::stream_word(ConstByteView(kText, kHashBytes), &at);
  for (uint32_t i = 0; i < 64; ++i)
    for (uint32_t block = 0; block < kHashWords; block += 2) state.encipher(&words[block], &words[block + 1]);
  for (uint32_t i = 0; i < kHashWords; ++i) {   // (little endian, unlike everything else here)
    out[4 * i + 3] = static_cast<uint8_t>(words[i] >> 24);
    out[4 * i + 2] = static_cast<uint8_t>(words[i] >> 16);
    out[4 * i + 1] = static_cast<uint8_t>(words[i] >> 8);
    out[4 * i] = static_cast<uint8_t>(words[i]);
  }
  wipe_object(words);
}

}  // namespace

bool bcrypt_pbkdf(ConstByteView password, ConstByteView salt, uint32_t rounds, ByteView key) {
  if (rounds < 1 || password.empty() || salt.empty() || salt.size() > (1u << 20) || key.empty() || key.size() > kHashBytes * kHashBytes) [[unlikely]] {
    return false;
  }
  const uint64_t total = key.size();
  const uint64_t stride = (total + kHashBytes - 1) / kHashBytes;
  uint64_t amount = (total + stride - 1) / stride;
  uint8_t password_hash[64], salt_hash[64], out[kHashBytes], round_out[kHashBytes];
  hash(HashKind::Sha512, password, password_hash);
  Blowfish state;
  uint64_t left = total;
  for (uint32_t count = 1; left > 0; ++count) {
    const uint8_t counter[4] = {static_cast<uint8_t>(count >> 24), static_cast<uint8_t>(count >> 16), static_cast<uint8_t>(count >> 8),
                                static_cast<uint8_t>(count)};
    Hasher first(HashKind::Sha512);
    first.update(salt);
    first.update(ConstByteView(counter, 4));
    first.finish(salt_hash);
    bcrypt_hash(state, password_hash, salt_hash, round_out);
    for (uint32_t i = 0; i < kHashBytes; ++i) out[i] = round_out[i];
    for (uint32_t round = 1; round < rounds; ++round) {
      hash(HashKind::Sha512, ConstByteView(round_out, kHashBytes), salt_hash);
      bcrypt_hash(state, password_hash, salt_hash, round_out);
      for (uint32_t i = 0; i < kHashBytes; ++i) out[i] ^= round_out[i];
    }
    // This block's bytes go to every stride-th place of the key.
    amount = amount < left ? amount : left;
    uint64_t placed = 0;
    for (; placed < amount; ++placed) {
      const uint64_t destination = placed * stride + (count - 1);
      if (destination >= total) break;
      key[destination] = out[placed];
    }
    left -= placed;
  }
  wipe_object(state);
  wipe(password_hash, sizeof password_hash);
  wipe(salt_hash, sizeof salt_hash);
  wipe(out, sizeof out);
  wipe(round_out, sizeof round_out);
  return true;
}

}  // namespace crypto
