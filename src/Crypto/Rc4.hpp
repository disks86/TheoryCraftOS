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

// RC4 (the "ARCFOUR" stream cipher): what MPPE (RFC 3078) encrypts PPP with. Broken as a cipher (its first output bytes are biased, and
// MPPE's related keys leak): it is here only because the protocols that need it are defined with it. Nothing new may use it. Its state
// lookups depend on the key and the data.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace crypto {

class Rc4 {
 public:
  Rc4() = default;
  ~Rc4() { wipe(); }
  Rc4(const Rc4&) = delete;
  Rc4& operator=(const Rc4&) = delete;

  // Key schedule: a key of 1 to 256 bytes. False (and the cipher left unkeyed) for any other length.
  [[nodiscard]] bool set_key(ConstByteView key);
  // XORs the key stream into `data` in place (encrypting and decrypting are the same), continuing where the last call stopped.
  void apply(ByteView data);
  // XORs the key stream over `in` into `out` (the same length; they may be the same bytes). False if the lengths differ.
  [[nodiscard]] bool apply(ConstByteView in, ByteView out);
  // Drops `count` bytes of key stream (RFC 6229's offsets).
  void skip(uint64_t count);
  bool keyed() const { return keyed_; }
  // Forgets the state, in a way the compiler may not drop.
  void wipe();

 private:
  uint8_t s_[256] = {};
  uint8_t i_ = 0, j_ = 0;
  bool keyed_ = false;
};

}  // namespace crypto
