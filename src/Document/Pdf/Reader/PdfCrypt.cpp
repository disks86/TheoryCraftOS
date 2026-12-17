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

#include "Document/Pdf/Reader/PdfCrypt.hpp"

#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"

namespace document::pdf {

namespace {

using crypto::HashKind;

// What short passwords are filled up with (Algorithm 2).
constexpr uint8_t kPadding[32] = {0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E, 0x56, 0xFF, 0xFA, 0x01, 0x08,
                                  0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68, 0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};

void pad_password(ConstByteView password, uint8_t out[32]) {
  const ConstByteView used = password.at_most(32);
  const ByteView room(out, 32);
  (void)room.copy_from(used);
  (void)room.dropped(used.size()).copy_from(ConstByteView(kPadding).first(32 - used.size()));
}

void rc4(ConstByteView key, ByteView data) {
  crypto::Rc4 cipher;
  if (cipher.set_key(key)) cipher.apply(data);
}

// The key with every byte XORed with `pass`, as revision 3 runs RC4 twenty times.
void rc4_pass(const uint8_t* key, uint32_t key_bytes, uint8_t pass, ByteView data) {
  uint8_t turned[16];
  for (uint32_t i = 0; i < key_bytes; ++i) turned[i] = key[i] ^ pass;
  rc4(ConstByteView(turned, key_bytes), data);
}

// The hash of revisions 5 (one SHA-256) and 6 (ISO 32000-2, Algorithm 2.B). `user` is the /U string when the owner's password is checked. False: memory ran out.
bool aes256_hash(allocators::IAllocator& allocator, uint32_t revision, ConstByteView password, ConstByteView salt, ConstByteView user, uint8_t out[32]) {
  crypto::Hasher first(HashKind::Sha256);
  first.update(password);
  first.update(salt);
  first.update(user);
  uint8_t k[64] = {};
  first.finish(k);
  uint32_t k_size = 32;
  if (revision >= 6) {
    ByteBuffer block(allocator);
    for (uint32_t round = 0;; ++round) {
      block.clear();
      for (uint32_t i = 0; i < 64; ++i)
        if (!block.append(password) || !block.append(ConstByteView(k, k_size)) || !block.append(user)) [[unlikely]] return false;
      crypto::Aes aes;
      if (!aes.set_key(ConstByteView(k, 16))) [[unlikely]] return false;
      aes.cbc(k + 16, block.writable_view(), false);
      uint32_t sum = 0;
      for (const uint8_t b : block.view().at_most(16)) sum += b;   // (the 16 bytes as a number, modulo 3: 256 is 1 modulo 3)
      constexpr HashKind kKinds[3] = {HashKind::Sha256, HashKind::Sha384, HashKind::Sha512};
      const HashKind kind = kKinds[sum % 3];
      crypto::hash(kind, block.view(), k);
      k_size = crypto::hash_size(kind);
      if (round >= 63 && block.view()[block.size() - 1] <= round - 31) break;   // (round counts from 0: after 64 rounds, until the last byte is small enough)
    }
  }
  (void)ByteView(out, 32).copy_from(ConstByteView(k, 32));
  return true;
}

}  // namespace

Decryption::Method Decryption::filter_method(const Dictionary& encrypt, StringView which) const {
  const Object& name = encrypt.get(which);
  if (!name.is_name() || name.is_name("Identity")) return Method::None;
  const Dictionary* filters = encrypt.get("CF").as_dictionary();
  const Dictionary* filter = filters ? filters->get(name.text_view()).as_dictionary() : nullptr;
  if (!filter) return Method::None;
  const Object& method = filter->get("CFM");
  return method.is_name("V2") ? Method::Rc4 : method.is_name("AESV2") ? Method::Aes128 : method.is_name("AESV3") ? Method::Aes256 : Method::None;
}

Decryption::Result Decryption::open(const Dictionary& encrypt, ConstByteView id, ConstByteView password) {
  if (!encrypt.get("Filter").is_name("Standard")) return Result::Unsupported;   // (certificates: the key is on a smart card or in a key store)
  const int64_t version = encrypt.get("V").as_int(), revision = encrypt.get("R").as_int();
  if (version < 1 || version > 5 || version == 3 || revision < 2 || revision > 6) return Result::Unsupported;
  revision_ = static_cast<uint32_t>(revision);
  permissions_ = static_cast<uint32_t>(encrypt.get("P").as_int());
  encrypt_metadata_ = encrypt.get("EncryptMetadata").as_bool(true);
  owner_ = false;
  const ConstByteView o = encrypt.get("O").bytes(), u = encrypt.get("U").bytes();
  const uint64_t needed = version == 5 ? 48 : 32;
  if (o.size() < needed || u.size() < needed) return Result::Unsupported;
  (void)ByteView(o_).copy_from(o.first(needed));
  (void)ByteView(u_).copy_from(u.first(needed));
  if (version >= 4) {
    stream_method_ = filter_method(encrypt, "StmF");
    string_method_ = filter_method(encrypt, "StrF");
  } else {
    stream_method_ = string_method_ = Method::Rc4;
  }
  if (version == 5) return open_aes256(encrypt, password.at_most(kMaxPassword)) ? Result::Ok : Result::WrongPassword;
  int64_t bits = version == 1 ? 40 : version == 4 ? 128 : encrypt.get("Length").as_int(40);
  if (bits < 40) bits *= 8;   // (some programs write bytes)
  if (bits < 40 || bits > 128 || bits % 8 != 0) return Result::Unsupported;
  key_bytes_ = revision_ == 2 ? 5 : static_cast<uint32_t>(bits / 8);
  return open_legacy(id, password) ? Result::Ok : Result::WrongPassword;
}

// Algorithm 2: the file's key from the (padded) user password.
void Decryption::legacy_key(ConstByteView id, const uint8_t padded[32], uint8_t key[16]) const {
  crypto::Hasher md5(HashKind::Md5);
  md5.update(ConstByteView(padded, 32));
  md5.update(ConstByteView(o_, 32));
  const uint8_t p[4] = {static_cast<uint8_t>(permissions_), static_cast<uint8_t>(permissions_ >> 8), static_cast<uint8_t>(permissions_ >> 16), static_cast<uint8_t>(permissions_ >> 24)};
  md5.update(p);
  md5.update(id);
  constexpr uint8_t kNoMetadata[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  if (revision_ >= 4 && !encrypt_metadata_) md5.update(kNoMetadata);
  md5.finish(key);
  if (revision_ >= 3)
    for (uint32_t i = 0; i < 50; ++i) crypto::hash(HashKind::Md5, ConstByteView(key, key_bytes_), key);
}

// Algorithms 4, 5 and 6: whether the password is the user's. key_ is the file's key then.
bool Decryption::check_user(ConstByteView id, const uint8_t padded[32]) {
  uint8_t key[16];
  legacy_key(id, padded, key);
  uint8_t check[32];
  if (revision_ == 2) {
    (void)ByteView(check).copy_from(ConstByteView(kPadding));
    rc4(ConstByteView(key, key_bytes_), ByteView(check));
    if (!crypto::equal_constant_time(check, u_, 32)) return false;
  } else {
    crypto::Hasher md5(HashKind::Md5);
    md5.update(kPadding);
    md5.update(id);
    md5.finish(check);
    for (uint32_t pass = 0; pass < 20; ++pass) rc4_pass(key, key_bytes_, static_cast<uint8_t>(pass), ByteView(check, 16));
    if (!crypto::equal_constant_time(check, u_, 16)) return false;
  }
  (void)ByteView(key_).copy_from(ConstByteView(key));
  return true;
}

bool Decryption::open_legacy(ConstByteView id, ConstByteView password) {
  uint8_t padded[32];
  pad_password(password, padded);
  // Algorithm 7: the owner's password opens /O, which is the user's. Tried first, as it allows more.
  uint8_t digest[16];
  crypto::hash(HashKind::Md5, ConstByteView(padded), digest);
  if (revision_ >= 3)
    for (uint32_t i = 0; i < 50; ++i) crypto::hash(HashKind::Md5, ConstByteView(digest), digest);
  uint8_t user[32];
  (void)ByteView(user).copy_from(ConstByteView(o_, 32));
  if (revision_ == 2) rc4(ConstByteView(digest, key_bytes_), ByteView(user));
  else
    for (uint32_t pass = 20; pass-- > 0;) rc4_pass(digest, key_bytes_, static_cast<uint8_t>(pass), ByteView(user));
  owner_ = !password.empty() && check_user(id, user);
  return owner_ || check_user(id, padded);
}

// ISO 32000-2, Algorithm 2.A.
bool Decryption::open_aes256(const Dictionary& encrypt, ConstByteView password) {
  const ConstByteView oe = encrypt.get("OE").bytes(), ue = encrypt.get("UE").bytes();
  if (oe.size() < 32 || ue.size() < 32) return false;
  const ConstByteView o(o_), u(u_);
  uint8_t digest[32];
  ConstByteView wrapped;
  if (!aes256_hash(allocator_, revision_, password, o.subview(32, 8), u, digest)) [[unlikely]] return false;
  if (crypto::equal_constant_time(digest, o_, 32)) {
    owner_ = true;
    wrapped = oe.first(32);
    if (!aes256_hash(allocator_, revision_, password, o.subview(40, 8), u, digest)) [[unlikely]] return false;
  } else {
    if (!aes256_hash(allocator_, revision_, password, u.subview(32, 8), ConstByteView(), digest)) [[unlikely]] return false;
    if (!crypto::equal_constant_time(digest, u_, 32)) return false;
    wrapped = ue.first(32);
    if (!aes256_hash(allocator_, revision_, password, u.subview(40, 8), ConstByteView(), digest)) [[unlikely]] return false;
  }
  (void)ByteView(key_).copy_from(wrapped);
  crypto::Aes aes;
  constexpr uint8_t kZero[16] = {};
  if (!aes.set_key(ConstByteView(digest))) [[unlikely]] return false;
  aes.cbc(kZero, ByteView(key_), true);
  key_bytes_ = 32;
  return true;
}

// Algorithm 1 and 1.A, in place.
bool Decryption::decrypt(Method method, Reference owner, ByteBuffer* data) const {
  if (method == Method::None) return true;
  uint8_t key[32];
  uint32_t key_bytes = 32;
  if (method == Method::Aes256) {
    (void)ByteView(key).copy_from(ConstByteView(key_));
  } else {
    crypto::Hasher md5(HashKind::Md5);
    md5.update(ConstByteView(key_, key_bytes_));
    const uint8_t object[5] = {static_cast<uint8_t>(owner.number), static_cast<uint8_t>(owner.number >> 8), static_cast<uint8_t>(owner.number >> 16), static_cast<uint8_t>(owner.generation),
                               static_cast<uint8_t>(owner.generation >> 8)};
    md5.update(object);
    constexpr uint8_t kAes[4] = {'s', 'A', 'l', 'T'};
    if (method == Method::Aes128) md5.update(kAes);
    md5.finish(key);
    key_bytes = method == Method::Aes128 ? 16 : key_bytes_ + 5 < 16 ? key_bytes_ + 5 : 16;
  }
  if (method == Method::Rc4) {
    rc4(ConstByteView(key, key_bytes), data->writable_view());
    return true;
  }
  // AES: the first block is the initialization vector, the last one is padded.
  const ByteView all = data->writable_view();
  if (all.size() < 32) {
    data->clear();
    return true;
  }
  crypto::Aes aes;
  if (!aes.set_key(ConstByteView(key, key_bytes))) [[unlikely]] return false;
  uint8_t vector[16];
  (void)ByteView(vector).copy_from(all.first(16));
  const uint64_t length = (all.size() - 16) & ~uint64_t{15};
  const ByteView body = all.subview(16, length);
  aes.cbc(vector, body, true);
  const uint8_t pad = body[length - 1];
  const uint64_t plain = pad >= 1 && pad <= 16 ? length - pad : length;
  (void)all.copy_from(body.first(plain));
  data->truncate(plain);
  return true;
}

}  // namespace document::pdf
