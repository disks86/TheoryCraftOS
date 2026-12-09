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

// HChaCha20 and AEAD_XChaCha20_Poly1305 (draft-irtf-cfrg-xchacha-03), on top of the ChaCha20-Poly1305 of Aead.cpp.
#include "Crypto/Aead.hpp"

namespace crypto {

namespace {

constexpr uint32_t rol32(uint32_t v, uint32_t n) { return (v << n) | (v >> (32 - n)); }
uint32_t load_le32(ConstByteView p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void store_le32(ByteView p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
void wipe_words(ArrayView<uint32_t> words) {
  volatile uint32_t* p = words.data();
  for (uint64_t i = 0; i < words.size(); ++i) p[i] = 0;
}

}  // namespace

void ChaCha20Poly1305::wipe() { crypto::wipe(ByteView(key_)); }

void hchacha20(const uint8_t key[32], const uint8_t nonce[16], uint8_t subkey[32]) {
  const ConstByteView k(key, 32), n(nonce, 16);
  uint32_t x[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
  for (uint32_t i = 0; i < 8; ++i) x[4 + i] = load_le32(k.subview(4 * i, 4));
  for (uint32_t i = 0; i < 4; ++i) x[12 + i] = load_le32(n.subview(4 * i, 4));
  const auto qr = [&](int a, int b, int c, int d) {
    x[a] += x[b]; x[d] = rol32(x[d] ^ x[a], 16);
    x[c] += x[d]; x[b] = rol32(x[b] ^ x[c], 12);
    x[a] += x[b]; x[d] = rol32(x[d] ^ x[a], 8);
    x[c] += x[d]; x[b] = rol32(x[b] ^ x[c], 7);
  };
  for (int round = 0; round < 10; ++round) {
    qr(0, 4, 8, 12); qr(1, 5, 9, 13); qr(2, 6, 10, 14); qr(3, 7, 11, 15);
    qr(0, 5, 10, 15); qr(1, 6, 11, 12); qr(2, 7, 8, 13); qr(3, 4, 9, 14);
  }
  // The first and last rows of the state, without the final addition ChaCha20's block function makes.
  const ByteView out(subkey, 32);
  for (uint32_t i = 0; i < 4; ++i) {
    store_le32(out.subview(4 * i, 4), x[i]);
    store_le32(out.subview(16 + 4 * i, 4), x[12 + i]);
  }
  wipe_words(ArrayView<uint32_t>(x));
}

XChaCha20Poly1305::~XChaCha20Poly1305() { wipe(ByteView(key_)); }

bool XChaCha20Poly1305::set_key(ConstByteView key) {
  if (key.size() != 32) [[unlikely]] return false;
  ByteView(key_).copy_from(key);
  return true;
}

void XChaCha20Poly1305::seal(const uint8_t nonce[24], ConstByteView aad, ByteView data, uint8_t tag[16]) const {
  uint8_t subkey[32], inner_nonce[12] = {};
  hchacha20(key_, nonce, subkey);
  ByteView(inner_nonce).subview(4).copy_from(ConstByteView(nonce, 24).subview(16, 8));
  ChaCha20Poly1305 aead;
  (void)aead.set_key(ConstByteView(subkey));
  aead.seal(inner_nonce, aad, data, tag);
  aead.wipe();
  wipe(ByteView(subkey));
}

bool XChaCha20Poly1305::open(const uint8_t nonce[24], ConstByteView aad, ByteView data, const uint8_t tag[16]) const {
  uint8_t subkey[32], inner_nonce[12] = {};
  hchacha20(key_, nonce, subkey);
  ByteView(inner_nonce).subview(4).copy_from(ConstByteView(nonce, 24).subview(16, 8));
  ChaCha20Poly1305 aead;
  (void)aead.set_key(ConstByteView(subkey));
  const bool good = aead.open(inner_nonce, aad, data, tag);
  aead.wipe();
  wipe(ByteView(subkey));
  return good;
}

}  // namespace crypto
