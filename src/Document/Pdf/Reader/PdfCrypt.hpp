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

// The standard security handler of PDF (ISO 32000-1, 7.6, and ISO 32000-2 for AES-256): RC4 with 40 to 128 bits, AES-128 and AES-256, revisions 2 to 6. Most
// encrypted files open with the empty password (they only ask programs not to print or copy); the others need the user's.
#pragma once
#include "Document/Pdf/Reader/PdfObject.hpp"

namespace document::pdf {

class Decryption final : public Parser::IStringDecrypter {
 public:
  enum class Result : uint8_t { Ok, WrongPassword, Unsupported };

  explicit Decryption(allocators::IAllocator& allocator) : allocator_(allocator) {}

  // `encrypt` is the /Encrypt dictionary, every value in it direct; `id` the first string of the trailer's /ID. `password` is the user's or the owner's, as
  // UTF-8 (which is what AES-256 files take; the older ones take its bytes).
  Result open(const Dictionary& encrypt, ConstByteView id, ConstByteView password);

  bool decrypt_string(Reference owner, ByteBuffer* text) const override { return decrypt(string_method_, owner, text); }
  // `metadata`: the stream is the document's XMP metadata, which a file may leave readable.
  bool decrypt_stream(Reference owner, bool metadata, ByteBuffer* data) const { return (metadata && !encrypt_metadata_) || decrypt(stream_method_, owner, data); }

  // What the author allows those who do not have the owner's password (Table 22): copying text (bit 5) and printing (bit 3).
  bool may_copy() const { return owner_ || (permissions_ & (1u << 4)) != 0; }
  bool may_print() const { return owner_ || (permissions_ & (1u << 2)) != 0; }

 private:
  enum class Method : uint8_t { None, Rc4, Aes128, Aes256 };
  static constexpr uint32_t kMaxPassword = 127;

  bool decrypt(Method method, Reference owner, ByteBuffer* data) const;
  Method filter_method(const Dictionary& encrypt, StringView which) const;
  bool open_legacy(ConstByteView id, ConstByteView password);
  bool open_aes256(const Dictionary& encrypt, ConstByteView password);
  void legacy_key(ConstByteView id, const uint8_t padded[32], uint8_t key[16]) const;
  bool check_user(ConstByteView id, const uint8_t padded[32]);

  allocators::IAllocator& allocator_;
  Method stream_method_ = Method::None, string_method_ = Method::None;
  uint32_t revision_ = 0, key_bytes_ = 0, permissions_ = 0;
  bool encrypt_metadata_ = true, owner_ = false;
  uint8_t o_[48] = {}, u_[48] = {};
  uint8_t key_[32] = {};
};

}  // namespace document::pdf
