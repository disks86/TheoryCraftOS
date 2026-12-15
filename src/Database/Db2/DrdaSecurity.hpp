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

// How Db2 keeps a password from being read on its way: both sides agree on a secret with Diffie-Hellman, in a group that the standard gives, and the user's
// name and password are encrypted with a key made from it. With DES the group has 256 bits, with AES (Db2 9.7 and later, "ENCALG") 512: neither stands up to
// somebody with computers to spare, and nothing proves who the server is. It keeps a password out of logs and captures; only TLS keeps it safe.
#pragma once
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"

namespace database::db2 {

enum class Encryption : uint8_t { Des, Aes };

class KeyExchange {
 public:
  static constexpr uint32_t kMostBytes = 64;
  KeyExchange() = default;
  ~KeyExchange();
  KeyExchange(const KeyExchange&) = delete;
  KeyExchange& operator=(const KeyExchange&) = delete;

  // Picks a secret. False when there are no random numbers.
  [[nodiscard]] bool start(Encryption kind, crypto::IRandom& random);
  Encryption kind() const { return kind_; }
  // The number for the server (its SECTKN): 32 bytes for DES, 64 for AES.
  ConstByteView public_key() const { return ConstByteView(public_).first(size_); }

  // Takes the server's number. False when it is not one that can be (a wrong length, or a number that gives no secret).
  [[nodiscard]] bool finish(ConstByteView server);
  // Appends `plain` encrypted. With `user` (when only the password is encrypted), DES starts from the user's name instead of from the server's number. False when memory ran out.
  [[nodiscard]] bool encrypt(ConstByteView plain, const ConstByteView* user, ByteBuffer* out) const;

 private:
  Encryption kind_ = Encryption::Des;
  uint32_t size_ = 0;
  uint8_t secret_[kMostBytes] = {};
  uint8_t public_[kMostBytes] = {};
  uint8_t key_[32] = {};      // 8 bytes for DES
  uint8_t start_[16] = {};    // the initialization vector, 8 bytes for DES
};

}  // namespace database::db2
