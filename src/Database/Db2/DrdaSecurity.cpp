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

#include "Database/Db2/DrdaSecurity.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Crypto.hpp"

namespace database::db2 {

namespace {
constexpr uint8_t kDesPrime[32] = {
    0xC6, 0x21, 0x12, 0xD7, 0x3E, 0xE6, 0x13, 0xF0, 0x94, 0x7A, 0xB3, 0x1F, 0x0F, 0x68, 0x46, 0xA1,
    0xBF, 0xF5, 0xB3, 0xA4, 0xCA, 0x0D, 0x60, 0xBC, 0x1E, 0x4C, 0x7A, 0x0D, 0x8C, 0x16, 0xB3, 0xE3,
};
constexpr uint8_t kDesGenerator[32] = {
    0x46, 0x90, 0xFA, 0x1F, 0x7B, 0x9E, 0x1D, 0x44, 0x42, 0xC8, 0x6C, 0x91, 0x14, 0x60, 0x3F, 0xDE,
    0xCF, 0x07, 0x1E, 0xDC, 0xEC, 0x5F, 0x62, 0x6E, 0x21, 0xE2, 0x56, 0xAE, 0xD9, 0xEA, 0x34, 0xE4,
};
constexpr uint8_t kAesPrime[64] = {
    0xF2, 0x4F, 0x63, 0x15, 0x0E, 0xAA, 0x97, 0xCC, 0xE7, 0x8F, 0x57, 0x10, 0xC4, 0x5F, 0xAF, 0xBE,
    0xB7, 0x1C, 0xF6, 0xA8, 0x72, 0x4F, 0x63, 0x14, 0x0E, 0xAA, 0x97, 0xCC, 0xE7, 0x8F, 0x57, 0x10,
    0xC4, 0x5F, 0xAF, 0xBE, 0xB7, 0x1C, 0xF6, 0xA8, 0x72, 0x4F, 0x63, 0x13, 0x08, 0xE3, 0x2B, 0x26,
    0xEA, 0x15, 0x94, 0x88, 0x9C, 0xBB, 0xFC, 0x91, 0xF6, 0xDF, 0x75, 0x24, 0x35, 0x2E, 0xF9, 0x79,
};
constexpr uint8_t kAesGenerator[64] = {
    0xE8, 0xCE, 0x9E, 0x08, 0x44, 0xC6, 0x7A, 0x00, 0x9F, 0xB7, 0x84, 0x3C, 0xD9, 0x45, 0xA0, 0x58,
    0x93, 0x5D, 0xA5, 0x1B, 0x02, 0x8A, 0x49, 0xE5, 0xA9, 0x1F, 0x83, 0x1B, 0x78, 0x36, 0x44, 0x91,
    0xCD, 0x0E, 0x0A, 0x8F, 0x72, 0x34, 0x5D, 0xF8, 0x07, 0x69, 0x54, 0x99, 0x26, 0xFD, 0x16, 0xEC,
    0xD6, 0xF6, 0x85, 0x94, 0x81, 0x64, 0x7C, 0xA9, 0xEF, 0xB2, 0xBA, 0xAC, 0x7B, 0xC0, 0x9A, 0x92,
};

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();   // (or the compiler may leave it out: nobody reads them any more)
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// base ^ exponent in the group. False for a base that no honest side sends: 0, 1, or one that is not below the prime.
bool raise(Encryption kind, ConstByteView base, ConstByteView exponent, ByteView out) {
  crypto::MontEc group;
  crypto::MontEc::Num b, m, one;
  const bool aes = kind == Encryption::Aes;
  if (!group.init(aes ? ConstByteView(kAesPrime) : ConstByteView(kDesPrime)) || !group.load(base, &b) || !group.below_modulus(b)) [[unlikely]] return false;
  one.w[0] = 1;
  if (b.is_zero() || b == one) [[unlikely]] return false;
  group.to_mont(b, &m);
  group.pow_secret(m, exponent, &m);
  group.from_mont(m, &b);
  const bool fits = !b.is_zero() && !(b == one) && group.store(b, out);
  b = m = crypto::MontEc::Num();
  return fits;
}
}  // namespace

KeyExchange::~KeyExchange() {
  wipe(ByteView(secret_));
  wipe(ByteView(key_));
}

bool KeyExchange::start(Encryption kind, crypto::IRandom& random) {
  kind_ = kind;
  size_ = kind == Encryption::Aes ? 64 : 32;
  const ByteView secret = ByteView(secret_).first(size_);
  if (!random.fill(secret)) [[unlikely]] return false;
  secret[0] &= 0x3F;             // (below the prime)
  secret[size_ - 1] |= 2;        // (never 0 or 1)
  return raise(kind, kind == Encryption::Aes ? ConstByteView(kAesGenerator) : ConstByteView(kDesGenerator), secret, ByteView(public_).first(size_));
}

bool KeyExchange::finish(ConstByteView server) {
  if (server.size() == uint64_t{size_} + 1 && server[0] == 0) server = server.subview(1);   // (written as a number that must not look negative)
  if (size_ == 0 || server.size() != size_) [[unlikely]] return false;
  uint8_t shared[kMostBytes];
  if (!raise(kind_, server, ConstByteView(secret_).first(size_), ByteView(shared).first(size_))) [[unlikely]] return false;
  if (kind_ == Encryption::Des) {   // both from the middle of the numbers
    ByteView(key_).copy_from(ConstByteView(shared).subview(12, 8));
    ByteView(start_).copy_from(server.subview(12, 8));
  } else {
    uint8_t first[20], second[20];
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(shared).first(32), first);
    crypto::hash(crypto::HashKind::Sha1, ConstByteView(shared).subview(32, 32), second);
    ByteView(key_).copy_from(ConstByteView(first));
    for (uint32_t i = 0; i < 8; ++i) key_[12 + i] = static_cast<uint8_t>(first[12 + i] ^ second[i]);
    ByteView(key_).subview(20).copy_from(ConstByteView(second).subview(8));
    ByteView(start_).copy_from(server.subview(24, 16));
    wipe(ByteView(first));
    wipe(ByteView(second));
  }
  wipe(ByteView(shared));
  return true;
}

bool KeyExchange::encrypt(ConstByteView plain, const ConstByteView* user, ByteBuffer* out) const {
  const uint64_t block = kind_ == Encryption::Aes ? 16 : 8;
  const uint64_t padding = block - plain.size() % block, at = out->size();
  if (!out->append(plain)) [[unlikely]] return false;
  for (uint64_t i = 0; i < padding; ++i)
    if (!out->put8(static_cast<uint8_t>(padding))) [[unlikely]] return false;
  const ByteView data = out->writable_view().subview(at);
  if (kind_ == Encryption::Aes) {
    crypto::Aes aes;
    if (!aes.set_key(ConstByteView(key_))) [[unlikely]] return false;
    aes.cbc(start_, data, false);
    return true;
  }
  uint8_t start[8] = {};
  if (user) ByteView(start).copy_from(user->first(user->size() < 8 ? user->size() : 8));
  else ByteView(start).copy_from(ConstByteView(start_).first(8));
  crypto::Des des;
  des.set_key(key_);
  des.cbc(start, data, false);
  return true;
}

}  // namespace database::db2
