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
#include "Database/Mongo/MongoAuth.hpp"
#include "Crypto/Kdf.hpp"
#include "Database/Mongo/Bson.hpp"
#include "Database/NumberText.hpp"
#include "Script/UnicodeText.hpp"

namespace database::mongo {

namespace {
constexpr uint32_t kMaxHash = 32;

// The value of "x=value" when the list starts with attribute `name`; `*list` goes on behind it.
bool take_attribute(StringView* list, char name, StringView* value) {
  StringView item;
  if (!list->next_token(',', &item) || item.size() < 2 || item[0] != name || item[1] != '=') return false;
  *value = item.substr(2);
  return true;
}

// The next character of UTF-8 text. False for bytes that are none.
bool next_character(StringView text, uint64_t* at, uint32_t* code) {
  const uint8_t b = static_cast<uint8_t>(text[*at]);
  const uint32_t more = b < 0x80 ? 0 : (b & 0xE0) == 0xC0 ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b & 0xF8) == 0xF0 ? 3 : 4;
  if (more == 4 || text.size() - *at <= more) return false;
  uint32_t v = more ? b & (0x3Fu >> more) : b;
  for (uint32_t i = 1; i <= more; ++i) {
    const uint8_t c = static_cast<uint8_t>(text[*at + i]);
    if ((c & 0xC0) != 0x80) return false;
    v = (v << 6) | (c & 0x3Fu);
  }
  static constexpr uint32_t kLeast[] = {0, 0x80, 0x800, 0x10000};
  if (v < kLeast[more] || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000)) return false;
  *at += more + 1;
  *code = v;
  return true;
}

bool append_character(String* out, uint32_t c) {
  if (c < 0x80) return out->push_back(static_cast<char>(c));
  if (c < 0x800) return out->push_back(static_cast<char>(0xC0 | (c >> 6))) && out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
  if (c < 0x10000)
    return out->push_back(static_cast<char>(0xE0 | (c >> 12))) && out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F))) && out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
  return out->push_back(static_cast<char>(0xF0 | (c >> 18))) && out->push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F))) && out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F))) &&
         out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
}

struct Range {
  uint32_t first, last;
};
template <uint64_t N>
bool in_ranges(const Range (&ranges)[N], uint32_t c) {
  for (const Range& r : ranges)
    if (c >= r.first && c <= r.last) return true;
  return false;
}
// RFC 3454: tables B.1 (what is left out), C.1.2 (blanks other than the ASCII one) and C.2 to C.9 (what may not be there).
constexpr Range kLeftOut[] = {{0xAD, 0xAD}, {0x34F, 0x34F}, {0x1806, 0x1806}, {0x180B, 0x180D}, {0x200B, 0x200D}, {0x2060, 0x2060}, {0xFE00, 0xFE0F}, {0xFEFF, 0xFEFF}};
constexpr Range kBlanks[] = {{0xA0, 0xA0}, {0x1680, 0x1680}, {0x2000, 0x200A}, {0x202F, 0x202F}, {0x205F, 0x205F}, {0x3000, 0x3000}};
constexpr Range kForbidden[] = {{0x0, 0x1F},         {0x7F, 0x9F},         {0x340, 0x341},       {0x6DD, 0x6DD},         {0x70F, 0x70F},         {0x180E, 0x180E},       {0x200E, 0x200F},
                                {0x2028, 0x202E},    {0x2060, 0x2063},     {0x206A, 0x206F},     {0x2FF0, 0x2FFB},       {0xD800, 0xF8FF},       {0xFDD0, 0xFDEF},       {0xFFF9, 0xFFFF},
                                {0x1D173, 0x1D17A},  {0x1FFFE, 0x1FFFF},   {0x2FFFE, 0x2FFFF},   {0x3FFFE, 0x3FFFF},     {0x4FFFE, 0x4FFFF},     {0x5FFFE, 0x5FFFF},     {0x6FFFE, 0x6FFFF},
                                {0x7FFFE, 0x7FFFF},  {0x8FFFE, 0x8FFFF},   {0x9FFFE, 0x9FFFF},   {0xAFFFE, 0xAFFFF},     {0xBFFFE, 0xBFFFF},     {0xCFFFE, 0xCFFFF},     {0xDFFFE, 0xDFFFF},
                                {0xE0001, 0xE0001},  {0xE0020, 0xE007F},   {0xEFFFE, 0x10FFFF}};
}  // namespace

const char* mechanism_name(Mechanism mechanism) { return mechanism == Mechanism::ScramSha256 ? "SCRAM-SHA-256" : "SCRAM-SHA-1"; }

bool prepare_password(StringView password, String* out) {
  out->clear();
  List<uint32_t> characters(out->allocator()), normal(out->allocator());
  for (uint64_t at = 0; at < password.size();) {
    uint32_t c;
    if (!next_character(password, &at, &c)) return false;
    if (in_ranges(kLeftOut, c)) continue;
    if (!characters.push_back(in_ranges(kBlanks, c) ? ' ' : c)) [[unlikely]] return false;
  }
  if (!normal.reserve(characters.count())) [[unlikely]] return false;
  if (!script::unicode_text::normalize(characters, 2, &normal, out->allocator())) [[unlikely]] return false;   // NFKC
  for (const uint32_t c : normal)
    if (in_ranges(kForbidden, c) || !append_character(out, c)) return false;
  return true;
}

bool ScramConversation::start(Mechanism mechanism, StringView user, StringView password, StringView nonce, String* client_first) {
  if (nonce.empty() || nonce.contains(',')) return false;
  first_bare_.clear();
  password_.wipe();
  expected_.clear();
  if (mechanism == Mechanism::ScramSha256) {
    hash_ = crypto::HashKind::Sha256;
    if (!prepare_password(password, &password_)) return false;
  } else {
    // The password of a SCRAM-SHA-1 login is what MongoDB kept before it had SCRAM: md5("user:mongo:password") in hex digits.
    hash_ = crypto::HashKind::Sha1;
    uint8_t digest[16];
    crypto::Hasher md5(crypto::HashKind::Md5);
    md5.update(user.bytes());
    md5.update(StringView(":mongo:").bytes());
    md5.update(password.bytes());
    md5.finish(digest);
    if (!append_hex(&password_, ConstByteView(digest, sizeof digest))) [[unlikely]] return false;
  }
  if (!nonce_.assign(nonce) || !first_bare_.append("n=")) [[unlikely]] return false;
  for (const char c : user)   // "=" and "," in a name are written =3D and =2C
    if (!(c == '=' ? first_bare_.append("=3D") : c == ',' ? first_bare_.append("=2C") : first_bare_.push_back(c))) [[unlikely]] return false;
  client_first->clear();
  return first_bare_.append(",r=") && first_bare_.append(nonce) && client_first->append("n,,") && client_first->append(first_bare_.view());
}

bool ScramConversation::handle_server_first(StringView server_first, String* client_final) {
  StringView rest = server_first, r, s, i;
  if (!take_attribute(&rest, 'r', &r) || !take_attribute(&rest, 's', &s) || !take_attribute(&rest, 'i', &i)) return false;
  if (r.size() <= nonce_.size() || !r.starts_with(nonce_.view())) return false;   // (it must go on from ours)
  int64_t iterations;
  if (!parse_int64(i, &iterations) || iterations < kMinIterations || iterations > kMaxIterations) return false;
  ByteBuffer salt(client_final->allocator());
  if (!parse_base64(s, &salt) || salt.size() == 0) return false;

  const uint32_t size = crypto::hash_size(hash_);
  uint8_t salted[kMaxHash], client_key[kMaxHash], stored_key[kMaxHash], signature[kMaxHash], server_key[kMaxHash], server_signature[kMaxHash];
  if (!crypto::pbkdf2(hash_, password_.view().bytes(), salt.view(), static_cast<uint32_t>(iterations), ByteView(salted, size))) [[unlikely]] return false;
  crypto::hmac(hash_, ConstByteView(salted, size), StringView("Client Key").bytes(), client_key);
  crypto::hash(hash_, ConstByteView(client_key, size), stored_key);

  // The final message without its proof, and the text both signatures are made over.
  client_final->clear();
  if (!client_final->append("c=biws,r=") || !client_final->append(r)) [[unlikely]] return false;
  String message(client_final->allocator());
  if (!message.append(first_bare_.view()) || !message.push_back(',') || !message.append(server_first) || !message.push_back(',') || !message.append(client_final->view())) [[unlikely]] return false;
  crypto::hmac(hash_, ConstByteView(stored_key, size), message.view().bytes(), signature);
  for (uint32_t k = 0; k < size; ++k) client_key[k] ^= signature[k];
  if (!client_final->append(",p=") || !append_base64(client_final, ConstByteView(client_key, size))) [[unlikely]] return false;

  crypto::hmac(hash_, ConstByteView(salted, size), StringView("Server Key").bytes(), server_key);
  crypto::hmac(hash_, ConstByteView(server_key, size), message.view().bytes(), server_signature);
  expected_.clear();
  return append_base64(&expected_, ConstByteView(server_signature, size));
}

bool ScramConversation::verify_server_final(StringView server_final) const {
  StringView v;
  if (expected_.empty() || !take_attribute(&server_final, 'v', &v) || v.size() != expected_.size()) return false;
  return crypto::equal_constant_time(v.bytes().data(), expected_.view().bytes().data(), static_cast<uint32_t>(v.size()));
}

}  // namespace database::mongo
