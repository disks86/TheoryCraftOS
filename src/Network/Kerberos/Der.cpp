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

#include "Network/Kerberos/Der.hpp"

namespace network::kerberos {

// --- Writer ---

uint64_t DerWriter::begin(uint8_t tag) {
  const uint64_t mark = out_.size();
  ok_ = ok_ && out_.put8(tag) && out_.put_zeros(kLengthRoom);
  return mark;
}

void DerWriter::end(uint64_t mark) {
  if (!ok_) return;
  const uint64_t start = mark + 1 + kLengthRoom;
  if (start > out_.size()) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint64_t length = out_.size() - start;
  if (length > 0xFFFFFFFFu) [[unlikely]] {
    ok_ = false;
    return;
  }
  uint8_t header[kLengthRoom];
  uint64_t n = 0;
  if (length < 0x80) {
    header[n++] = static_cast<uint8_t>(length);
  } else {
    const uint8_t bytes = length <= 0xFF ? 1 : length <= 0xFFFF ? 2 : length <= 0xFFFFFF ? 3 : 4;
    header[n++] = static_cast<uint8_t>(0x80 | bytes);
    for (int i = bytes - 1; i >= 0; --i) header[n++] = static_cast<uint8_t>(length >> (8 * i));
  }
  ByteView all = out_.writable_view();
  // The contents move down over the room not needed (copy_from handles the overlap), then the length goes in front of them.
  ok_ = all.subview(mark + 1 + n).copy_from(ConstByteView(all).subview(start, length)) && all.subview(mark + 1, n).copy_from(ConstByteView(header, n));
  out_.truncate(mark + 1 + n + length);
}

void DerWriter::tlv(uint8_t tag, ConstByteView content) {
  const uint64_t mark = begin(tag);
  ok_ = ok_ && out_.append(content);
  end(mark);
}

void DerWriter::raw(ConstByteView encoded) { ok_ = ok_ && out_.append(encoded); }

void DerWriter::integer(int64_t value) {
  uint8_t bytes[8];
  for (int i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(static_cast<uint64_t>(value) >> (56 - 8 * i));
  // The shortest two's-complement form: drop leading bytes that only repeat the sign of the next.
  uint32_t first = 0;
  while (first < 7 && ((bytes[first] == 0x00 && !(bytes[first + 1] & 0x80)) || (bytes[first] == 0xFF && (bytes[first + 1] & 0x80)))) ++first;
  tlv(der::kInteger, ConstByteView(bytes + first, 8 - first));
}

void DerWriter::boolean(bool value) {
  const uint8_t b = value ? 0xFF : 0x00;
  tlv(der::kBoolean, ConstByteView(&b, 1));
}

void DerWriter::time(uint64_t unix_seconds) {
  uint32_t year, month, day, hour, minute, second;
  civil_from_unix(unix_seconds, &year, &month, &day, &hour, &minute, &second);
  if (year > 9999) [[unlikely]] {
    ok_ = false;
    return;
  }
  uint8_t text[15];
  auto two = [&](uint32_t at, uint32_t v) {
    text[at] = static_cast<uint8_t>('0' + v / 10);
    text[at + 1] = static_cast<uint8_t>('0' + v % 10);
  };
  two(0, year / 100);
  two(2, year % 100);
  two(4, month);
  two(6, day);
  two(8, hour);
  two(10, minute);
  two(12, second);
  text[14] = 'Z';
  tlv(der::kGeneralizedTime, ConstByteView(text, 15));
}

void DerWriter::flags32(uint32_t flags) {
  const uint8_t bytes[5] = {0, static_cast<uint8_t>(flags >> 24), static_cast<uint8_t>(flags >> 16), static_cast<uint8_t>(flags >> 8), static_cast<uint8_t>(flags)};
  tlv(der::kBitString, ConstByteView(bytes, 5));
}

void DerWriter::explicit_integer(uint8_t n, int64_t value) {
  const uint64_t m = begin_explicit(n);
  integer(value);
  end(m);
}
void DerWriter::explicit_octets(uint8_t n, ConstByteView value) {
  const uint64_t m = begin_explicit(n);
  octets(value);
  end(m);
}
void DerWriter::explicit_string(uint8_t n, StringView value) {
  const uint64_t m = begin_explicit(n);
  general_string(value);
  end(m);
}
void DerWriter::explicit_time(uint8_t n, uint64_t unix_seconds) {
  const uint64_t m = begin_explicit(n);
  time(unix_seconds);
  end(m);
}
void DerWriter::explicit_flags(uint8_t n, uint32_t flags) {
  const uint64_t m = begin_explicit(n);
  flags32(flags);
  end(m);
}
void DerWriter::explicit_raw(uint8_t n, ConstByteView encoded) {
  const uint64_t m = begin_explicit(n);
  raw(encoded);
  end(m);
}

// --- Reader ---

uint8_t DerReader::peek() const {
  uint8_t tag = 0;
  return ok_ && in_.peek_u8(0, &tag) ? tag : 0;
}

bool DerReader::next(uint8_t* tag, ConstByteView* content, ConstByteView* encoded) {
  if (!ok_) [[unlikely]] return false;
  const uint64_t start = in_.position();
  const uint8_t t = in_.u8();
  const uint8_t first = in_.u8();
  if (!in_.ok() || (t & 0x1F) == 0x1F) [[unlikely]] return fail();   // (no multi-byte tags in these protocols)
  uint64_t length = first;
  if (first & 0x80) {
    const uint32_t bytes = first & 0x7F;
    if (bytes == 0 || bytes > 4) [[unlikely]] return fail();   // indefinite lengths are not DER
    length = 0;
    for (uint32_t i = 0; i < bytes; ++i) length = (length << 8) | in_.u8();
    if (!in_.ok()) [[unlikely]] return fail();
  }
  if (length > in_.remaining()) [[unlikely]] return fail();
  *content = in_.take(length);
  if (!in_.ok()) [[unlikely]] return fail();
  *tag = t;
  if (encoded) *encoded = in_.whole().subview(start, in_.position() - start);
  return true;
}

bool DerReader::expect(uint8_t tag, ConstByteView* content, ConstByteView* encoded) {
  uint8_t t;
  if (!next(&t, content, encoded)) [[unlikely]] return false;
  if (t != tag) [[unlikely]] return fail();
  return true;
}

bool DerReader::enter(uint8_t tag, DerReader* inner, ConstByteView* encoded) {
  ConstByteView content;
  if (!expect(tag, &content, encoded)) [[unlikely]] return false;
  *inner = DerReader(content);
  return true;
}

bool DerReader::optional_explicit(uint8_t n, DerReader* inner, bool* present) {
  *present = !at_end() && peek() == der::context(n);
  if (!*present) return ok_;
  return explicit_(n, inner);
}

bool DerReader::integer(int64_t* value) {
  ConstByteView c;
  if (!expect(der::kInteger, &c)) [[unlikely]] return false;
  if (c.empty() || c.size() > 8) [[unlikely]] return fail();
  uint64_t v = (c[0] & 0x80) ? ~uint64_t{0} : 0;
  for (uint8_t b : c) v = (v << 8) | b;
  *value = static_cast<int64_t>(v);
  return true;
}

bool DerReader::boolean(bool* value) {
  ConstByteView c;
  if (!expect(der::kBoolean, &c)) [[unlikely]] return false;
  if (c.size() != 1) [[unlikely]] return fail();
  *value = c[0] != 0;
  return true;
}

bool DerReader::string(StringView* value) {
  uint8_t tag;
  ConstByteView c;
  if (!next(&tag, &c)) [[unlikely]] return false;
  // GeneralString, IA5String, UTF8String, PrintableString
  if (tag != der::kGeneralString && tag != 0x16 && tag != 0x0C && tag != 0x13) [[unlikely]] return fail();
  *value = StringView(c);
  return true;
}

bool DerReader::time(uint64_t* unix_seconds) {
  ConstByteView c;
  if (!expect(der::kGeneralizedTime, &c)) [[unlikely]] return false;
  // "YYYYMMDDHHMMSSZ"; fractions of a second (".fff" before the Z, which Kerberos does not send but some encoders write) are dropped.
  if (c.size() < 15 || c[c.size() - 1] != 'Z') [[unlikely]] return fail();
  uint32_t d[14];
  for (uint32_t i = 0; i < 14; ++i) {
    const uint32_t digit = uint32_t(c[i]) - '0';
    if (digit > 9) [[unlikely]] return fail();
    d[i] = digit;
  }
  if (c.size() > 15) {
    if (c[14] != '.') [[unlikely]] return fail();
    for (uint64_t i = 15; i + 1 < c.size(); ++i)
      if (uint32_t(c[i]) - '0' > 9) [[unlikely]] return fail();
  }
  auto two = [&](uint32_t at) { return d[at] * 10 + d[at + 1]; };
  if (!unix_from_civil(two(0) * 100 + two(2), two(4), two(6), two(8), two(10), two(12), unix_seconds)) [[unlikely]] return fail();
  return true;
}

bool DerReader::flags32(uint32_t* flags) {
  ConstByteView c;
  if (!expect(der::kBitString, &c)) [[unlikely]] return false;
  if (c.empty() || c[0] > 7) [[unlikely]] return fail();
  // Bits past the 32nd are dropped; missing ones are zero.
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v = (v << 8) | (i + 1 < c.size() ? c[i + 1] : 0);
  *flags = v;
  return true;
}

namespace {
template <class F>
bool explicit_one(DerReader& self, uint8_t n, F&& read) {
  DerReader inner;
  if (!self.explicit_(n, &inner)) [[unlikely]] return false;
  if (!read(inner) || !inner.at_end()) [[unlikely]] return self.fail();
  return true;
}
}  // namespace

bool DerReader::explicit_integer(uint8_t n, int64_t* value) { return explicit_one(*this, n, [&](DerReader& r) { return r.integer(value); }); }
bool DerReader::explicit_octets(uint8_t n, ConstByteView* value) { return explicit_one(*this, n, [&](DerReader& r) { return r.octets(value); }); }
bool DerReader::explicit_string(uint8_t n, StringView* value) { return explicit_one(*this, n, [&](DerReader& r) { return r.string(value); }); }
bool DerReader::explicit_time(uint8_t n, uint64_t* value) { return explicit_one(*this, n, [&](DerReader& r) { return r.time(value); }); }
bool DerReader::explicit_flags(uint8_t n, uint32_t* value) { return explicit_one(*this, n, [&](DerReader& r) { return r.flags32(value); }); }
bool DerReader::explicit_raw(uint8_t n, ConstByteView* encoded) {
  return explicit_one(*this, n, [&](DerReader& r) {
    uint8_t tag;
    ConstByteView content;
    return r.next(&tag, &content, encoded);
  });
}

bool DerReader::skip_optional(uint8_t n) {
  if (at_end() || peek() != der::context(n)) return ok_;
  uint8_t tag;
  ConstByteView content;
  return next(&tag, &content);
}

// --- Civil time (Howard Hinnant's days_from_civil / civil_from_days) ---

bool unix_from_civil(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second, uint64_t* out) {
  if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) [[unlikely]]
    return false;
  const int64_t y = int64_t(year) - (month <= 2);
  const int64_t era = y / 400;
  const int64_t yoe = y - era * 400;
  const int64_t mp = (int64_t(month) + 9) % 12;
  const int64_t doy = (153 * mp + 2) / 5 + int64_t(day) - 1;
  const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  const int64_t days = era * 146097 + doe - 719468;
  *out = uint64_t(days) * 86400 + hour * 3600u + minute * 60u + second;
  return true;
}

void civil_from_unix(uint64_t unix_seconds, uint32_t* year, uint32_t* month, uint32_t* day, uint32_t* hour, uint32_t* minute, uint32_t* second) {
  const int64_t days = int64_t(unix_seconds / 86400);
  const uint64_t rest = unix_seconds % 86400;
  *hour = uint32_t(rest / 3600);
  *minute = uint32_t(rest / 60 % 60);
  *second = uint32_t(rest % 60);
  const int64_t z = days + 719468;
  const int64_t era = z / 146097;
  const int64_t doe = z - era * 146097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t d = doy - (153 * mp + 2) / 5 + 1;
  const int64_t m = mp < 10 ? mp + 3 : mp - 9;
  *year = uint32_t(yoe + era * 400 + (m <= 2));
  *month = uint32_t(m);
  *day = uint32_t(d);
}

}  // namespace network::kerberos
