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

#include "Network/RemoteDesktop/Rdp/RdpShortNames.hpp"
#include "Utility/Move.hpp"

namespace network::remote::rdp {

namespace {

// Characters an 8.3 name cannot hold (besides the control characters, the space and the dot, which are dealt with apart).
bool illegal_in_short(uint8_t c) {
  switch (c) {
    case '"': case '*': case '+': case ',': case '/': case ':': case ';': case '<': case '=': case '>': case '?': case '[': case '\\': case ']': case '|':
      return true;
    default:
      return c < 0x20 || c >= 0x7F;
  }
}

char upper(char c) { return static_cast<uint8_t>(c - 'a') < 26 ? static_cast<char>(c - 32) : c; }
char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

// The next code point of UTF-8 `text` at *at (a byte that is not valid UTF-8 counts as itself).
uint32_t next_code_point(StringView text, uint64_t* at) {
  const uint8_t b = static_cast<uint8_t>(text[*at]);
  uint32_t extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
  if (extra > text.size() - *at - 1) extra = 0;
  uint32_t cp = extra == 0 ? b : b & (0x3F >> extra);
  for (uint32_t k = 1; k <= extra; ++k) cp = (cp << 6) | (static_cast<uint8_t>(text[*at + k]) & 0x3F);
  *at += extra + 1;
  return cp;
}

// One part (the name or the extension) in one case, as FAT keeps it without a long name (the NT case flags cover a whole part).
bool one_case(StringView part) {
  bool has_upper = false, has_lower = false;
  for (char c : part) {
    has_upper |= static_cast<uint8_t>(c - 'A') < 26;
    has_lower |= static_cast<uint8_t>(c - 'a') < 26;
  }
  return !(has_upper && has_lower);
}

}  // namespace

bool is_short_name(StringView name) {
  if (name.empty() || name.size() > 12 || name.equals(".") || name.equals("..")) return false;
  uint64_t dot = StringView::npos;
  for (uint64_t i = 0; i < name.size(); ++i) {
    const uint8_t c = static_cast<uint8_t>(name[i]);
    if (c == '.') {
      if (dot != StringView::npos) return false;
      dot = i;
      continue;
    }
    if (c == ' ' || illegal_in_short(c)) return false;
  }
  const StringView base = dot == StringView::npos ? name : name.first(dot);
  const StringView ext = dot == StringView::npos ? StringView() : name.substr(dot + 1);
  if (base.empty() || base.size() > 8 || ext.size() > 3 || (dot != StringView::npos && ext.empty())) return false;
  return one_case(base) && one_case(ext);
}

uint16_t short_name_checksum(StringView name) {
  // RtlGenerate8dot3Name's checksum, over the name's UTF-16 units, in 16-bit arithmetic.
  uint16_t units[512];
  uint32_t count = 0;
  for (uint64_t at = 0; at < name.size() && count + 2 <= 512;) {
    const uint32_t cp = next_code_point(name, &at);
    if (cp >= 0x10000) {
      units[count++] = static_cast<uint16_t>(0xD800 + ((cp - 0x10000) >> 10));
      units[count++] = static_cast<uint16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
    } else {
      units[count++] = static_cast<uint16_t>(cp);
    }
  }
  if (count == 0) return 0;
  if (count == 1) return units[0];
  uint16_t hash = static_cast<uint16_t>((units[0] << 8) + units[1]);
  if (count == 2) return hash;
  uint16_t saved = hash;
  for (uint32_t i = 2; i < count; i += 2) {
    hash = static_cast<uint16_t>((hash << 7) + units[i]);
    hash = static_cast<uint16_t>((saved >> 1) + (hash << 8));
    if (i + 1 < count) hash = static_cast<uint16_t>(hash + units[i + 1]);
    saved = hash;
  }
  return hash;
}

bool short_name_candidate(StringView name, uint32_t attempt, FixedString<16>* out) {
  out->clear();
  if (attempt == 0 || attempt > ShortNameTable::kMaxAttempts) [[unlikely]] return false;
  // The last dot that has something after it splits the name from the extension; a leading one does not count (".profile").
  uint64_t dot = name.rfind('.');
  if (dot == 0 || dot == name.size() - 1) dot = StringView::npos;
  if (dot != StringView::npos) {
    bool rest = false;
    for (uint64_t i = 0; i < dot; ++i) rest |= name[i] != '.' && name[i] != ' ';
    if (!rest) dot = StringView::npos;
  }
  // The characters kept: no spaces, no dots, '_' for what 8.3 cannot hold (one per code point), upper case.
  char base[8], ext[3];
  uint32_t base_length = 0, ext_length = 0;
  const StringView base_part = dot == StringView::npos ? name : name.first(dot);
  for (uint64_t at = 0; at < base_part.size() && base_length < 6;) {
    const uint32_t cp = next_code_point(base_part, &at);
    if (cp == ' ' || cp == '.') continue;
    base[base_length++] = cp < 0x80 && !illegal_in_short(static_cast<uint8_t>(cp)) ? upper(static_cast<char>(cp)) : '_';
  }
  if (dot != StringView::npos) {
    const StringView ext_part = name.substr(dot + 1);
    for (uint64_t at = 0; at < ext_part.size() && ext_length < 3;) {
      const uint32_t cp = next_code_point(ext_part, &at);
      if (cp == ' ' || cp == '.') continue;
      ext[ext_length++] = cp < 0x80 && !illegal_in_short(static_cast<uint8_t>(cp)) ? upper(static_cast<char>(cp)) : '_';
    }
  }
  if (base_length == 0) [[unlikely]] return false;
  // ~1 to ~4 after six characters; then two characters and the checksum, counting again from ~1.
  char prefix[8];
  uint32_t prefix_length = 0;
  uint32_t number = attempt;
  if (attempt <= 4) {
    for (uint32_t i = 0; i < base_length; ++i) prefix[prefix_length++] = base[i];
  } else {
    number = attempt - 4;
    const uint32_t keep = base_length < 2 ? base_length : 2;
    for (uint32_t i = 0; i < keep; ++i) prefix[prefix_length++] = base[i];
    const uint16_t sum = short_name_checksum(name);
    constexpr char kHex[] = "0123456789ABCDEF";
    for (int shift = 12; shift >= 0; shift -= 4) prefix[prefix_length++] = kHex[(sum >> shift) & 0xF];
  }
  char digits[8];
  uint32_t digit_count = 0;
  for (uint32_t n = number; n; n /= 10) digits[digit_count++] = static_cast<char>('0' + n % 10);
  const uint32_t room = 8 - 1 - digit_count;
  if (prefix_length > room) prefix_length = room;
  char text[13];
  uint32_t n = 0;
  for (uint32_t i = 0; i < prefix_length; ++i) text[n++] = prefix[i];
  text[n++] = '~';
  while (digit_count) text[n++] = digits[--digit_count];
  if (ext_length) {
    text[n++] = '.';
    for (uint32_t i = 0; i < ext_length; ++i) text[n++] = ext[i];
  }
  return out->assign(StringView(text, n));
}

uint64_t ShortNameTable::key(StringView directory, StringView name) {
  uint64_t h = 1469598103934665603ull;   // FNV-1a of the folder, a separator and the name, folded to lower case
  for (char c : directory) h = (h ^ static_cast<uint8_t>(lower(c))) * 1099511628211ull;
  h = (h ^ 0x2F) * 1099511628211ull;
  for (char c : name) h = (h ^ static_cast<uint8_t>(lower(c))) * 1099511628211ull;
  return h;
}

const ShortNameTable::Name* ShortNameTable::find_long(StringView directory, StringView name) const {
  const uint32_t* first = by_long_.find(key(directory, name));
  for (uint32_t i = first ? *first : kNone; i != kNone; i = names_[i]->next_long) {
    const Name& n = *names_[i];
    if (n.directory.view().equals_ignore_case(directory) && n.long_name.view().equals_ignore_case(name)) return &n;
  }
  return nullptr;
}

const ShortNameTable::Name* ShortNameTable::find_short(StringView directory, StringView name) const {
  const uint32_t* first = by_short_.find(key(directory, name));
  for (uint32_t i = first ? *first : kNone; i != kNone; i = names_[i]->next_short) {
    const Name& n = *names_[i];
    if (n.directory.view().equals_ignore_case(directory) && n.short_name.view().equals_ignore_case(name)) return &n;
  }
  return nullptr;
}

ShortNameTable::Result ShortNameTable::short_name(StringView directory, StringView name, IShortNameFolder& folder, FixedString<16>* out) {
  out->clear();
  if (is_short_name(name)) return Result::None;
  if (const Name* known = find_long(directory, name)) {
    *out = known->short_name;
    return Result::Ok;
  }
  if (names_.count() >= kMaxNames) return Result::Full;
  FixedString<16> candidate;
  uint32_t attempt = 1;
  for (;; ++attempt) {
    if (!short_name_candidate(name, attempt, &candidate)) return Result::None;   // (nothing to make one of, or every number taken)
    if (find_short(directory, candidate.view()) || find_long(directory, candidate.view())) continue;
    if (!folder.has_name(candidate.view())) break;
  }
  UniquePointer<Name> entry = UniquePointer<Name>::make(allocator_, allocator_);
  if (!entry || !entry->directory.assign(directory) || !entry->long_name.assign(name)) [[unlikely]] return Result::OutOfMemory;
  entry->short_name = candidate;
  const uint32_t index = static_cast<uint32_t>(names_.count());
  const uint64_t long_key = key(directory, name), short_key = key(directory, candidate.view());
  // The new name goes first in the chains of its two keys.
  const uint32_t* long_head = by_long_.find(long_key);
  const uint32_t* short_head = by_short_.find(short_key);
  const uint32_t next_long = long_head ? *long_head : kNone, next_short = short_head ? *short_head : kNone;
  entry->next_long = next_long;
  entry->next_short = next_short;
  if (!by_long_.put(long_key, index)) [[unlikely]] return Result::OutOfMemory;
  if (!by_short_.put(short_key, index)) [[unlikely]] {
    // (back as it was: the long chain without the name that is not being kept)
    if (next_long == kNone) (void)by_long_.remove(long_key);
    else (void)by_long_.put(long_key, next_long);
    return Result::OutOfMemory;
  }
  if (!names_.push_back(util::move(entry))) [[unlikely]] {
    if (next_long == kNone) (void)by_long_.remove(long_key);
    else (void)by_long_.put(long_key, next_long);
    if (next_short == kNone) (void)by_short_.remove(short_key);
    else (void)by_short_.put(short_key, next_short);
    return Result::OutOfMemory;
  }
  *out = candidate;
  return Result::Ok;
}

bool ShortNameTable::long_name(StringView directory, StringView short_name, String* out) const {
  const Name* n = find_short(directory, short_name);
  if (!n) return false;
  return out->assign(n->long_name.view());
}

}  // namespace network::remote::rdp
