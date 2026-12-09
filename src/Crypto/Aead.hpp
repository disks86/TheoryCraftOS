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

#pragma once
#include <stdint.h>
#include "Crypto/Crypto.hpp"

namespace crypto {

// Authenticated encryption as TLS uses it (RFC 5116 / 8439): AES-GCM and ChaCha20-Poly1305, both with a 12-byte nonce and a 16-byte tag.
// seal() encrypts `data` in place and writes the tag; open() checks the tag first and decrypts in place only if it is right.
constexpr uint32_t kAeadNonceSize = 12, kAeadTagSize = 16;

class AesGcm {
 public:
  // 16, 24 or 32 byte key (AES-128 / AES-192 / AES-256).
  bool set_key(ConstByteView key);
  void seal(const uint8_t nonce[12], ConstByteView aad, ByteView data, uint8_t tag[16]) const;
  bool open(const uint8_t nonce[12], ConstByteView aad, ByteView data, const uint8_t tag[16]) const;

  // The parts of GCM (NIST SP 800-38D) for a message that comes in pieces, as CNG's chained calls give it. `y` is the GHASH value so far
  // (16 bytes, big-endian; all zero to start). Every piece but the last of the AAD, and of the data, must be whole blocks.
  // Absorbs `data` into `y`, a last partial block zero-padded.
  void ghash(uint8_t y[16], ConstByteView data) const;
  // Encrypts or decrypts `data` in place with the key stream from block `first_block` of the data on (counter 2 + first_block).
  void ctr_at(const uint8_t nonce[12], uint64_t first_block, ByteView data) const;
  // The tag of a message whose AAD and ciphertext (aad_bytes and data_bytes long) are absorbed in `y`.
  void finish(const uint8_t nonce[12], const uint8_t y[16], uint64_t aad_bytes, uint64_t data_bytes, uint8_t tag[16]) const;

 private:
  void ctr(const uint8_t nonce[12], ByteView data) const;  // from counter 2
  void tag_for(const uint8_t nonce[12], ConstByteView aad, ConstByteView cipher, uint8_t tag[16]) const;
  Aes aes_;
  uint64_t h_hi_ = 0, h_lo_ = 0;
};

// AES-CCM (NIST SP 800-38C, RFC 3610) under `aes`: a nonce of 7 to 13 bytes, a tag of 4 to 16 bytes in steps of 2, AAD of any length, and a
// message no longer than the length field the nonce leaves (15 - nonce bytes) can count. aes_ccm_sizes() is false for anything else.
// seal() encrypts `data` in place and writes tag.size() bytes of tag; open() checks the tag first (in constant time) and decrypts in place
// only if it is right.
bool aes_ccm_sizes(uint64_t nonce_bytes, uint64_t tag_bytes, uint64_t data_bytes);
bool aes_ccm_seal(const Aes& aes, ConstByteView nonce, ConstByteView aad, ByteView data, ByteView tag);
bool aes_ccm_open(const Aes& aes, ConstByteView nonce, ConstByteView aad, ByteView data, ConstByteView tag);

class ChaCha20Poly1305 {
 public:
  bool set_key(ConstByteView key);  // 32 bytes
  void seal(const uint8_t nonce[12], ConstByteView aad, ByteView data, uint8_t tag[16]) const;
  bool open(const uint8_t nonce[12], ConstByteView aad, ByteView data, const uint8_t tag[16]) const;
  // Overwrites the key (for an object that held a session key and is done with it).
  void wipe();

 private:
  uint8_t key_[32] = {};
};

// HChaCha20 (draft-irtf-cfrg-xchacha-03 2.2): a 32-byte subkey from a 32-byte key and a 16-byte nonce (XChaCha20's first step).
void hchacha20(const uint8_t key[32], const uint8_t nonce[16], uint8_t subkey[32]);

// AEAD_XChaCha20_Poly1305 (draft-irtf-cfrg-xchacha-03 2.3): ChaCha20-Poly1305 under the HChaCha20 subkey of the first 16 nonce bytes, with
// the 12-byte nonce 0000 || the last 8. A 24-byte nonce, so random nonces are safe; a 16-byte tag. Used for WireGuard's cookie replies.
constexpr uint32_t kXChaChaNonceSize = 24;
class XChaCha20Poly1305 {
 public:
  ~XChaCha20Poly1305();
  bool set_key(ConstByteView key);  // 32 bytes
  void seal(const uint8_t nonce[24], ConstByteView aad, ByteView data, uint8_t tag[16]) const;
  bool open(const uint8_t nonce[24], ConstByteView aad, ByteView data, const uint8_t tag[16]) const;

 private:
  uint8_t key_[32] = {};
};

// The ChaCha20 stream cipher alone (RFC 8439 2.4): XOR the keystream starting at block `counter` into `data`.
void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], ByteView data);

// Poly1305 (RFC 8439 2.5) under a 32-byte one-time key, fed in pieces.
class Poly1305 {
 public:
  explicit Poly1305(const uint8_t key[32]);
  void update(ConstByteView data);
  void finish(uint8_t tag[16]);

 private:
  void blocks(const uint8_t* p, uint32_t count, uint32_t hibit);
  uint32_t r_[5], h_[5], pad_[4];
  uint8_t buffer_[16];
  uint32_t buffered_ = 0;
};
void poly1305(const uint8_t key[32], ConstByteView data, uint8_t tag[16]);

// X25519 (RFC 7748). shared_secret() is false if the result is all zero (a peer that sent a low-order point).
void x25519_public_key(const uint8_t private_key[32], uint8_t public_key[32]);
bool x25519_shared_secret(const uint8_t private_key[32], const uint8_t peer_public[32], uint8_t secret[32]);

// Ed25519 (RFC 8032) signature check: true if `signature` (64 bytes) is valid for `message` under `public_key`.
bool ed25519_verify(const uint8_t public_key[32], ConstByteView message, const uint8_t signature[64]);
// Ed25519 signing (RFC 8032 5.1.5, 5.1.6). A private key is its 32 byte seed; the public key is derived from it. Both run in time that does
// not depend on the seed (a fixed ladder for the scalar multiplications) and wipe what they derived from it.
void ed25519_public_key(const uint8_t seed[32], uint8_t public_key[32]);
// Signs `message`: 64 bytes to `signature`. `public_key` must be the one ed25519_public_key() gives for `seed`.
void ed25519_sign(const uint8_t seed[32], const uint8_t public_key[32], ConstByteView message, uint8_t signature[64]);

}  // namespace crypto
