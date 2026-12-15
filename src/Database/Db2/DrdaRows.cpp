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

#include "Database/Db2/DrdaRows.hpp"

namespace database::db2 {

namespace {
constexpr uint8_t kGroup = 0x76, kGroupGoesOn = 0x7F, kScalar = 0x70, kMeta = 0x78, kRepeat = 0x71;   // the kinds of FD:OCA triplets
constexpr uint8_t kRowGroup = 0xD0;                                                                     // the group that is a row
constexpr uint16_t kPlaceHolder = 0x8000;

constexpr char kDigits[] = "0123456789abcdef";

ValueText written(bool fits) { return fits ? ValueText::Ok : ValueText::OutOfMemory; }

bool is_large(uint8_t type) { return (type >= fd::kXml && type <= fd::kMixedClob) || type >= fd::kXmlText; }
bool is_bytes(uint8_t type) {
  return type == fd::kFixedBytes || type == fd::kBytes || type == fd::kLongBytes || type == fd::kBytesToNul || type == fd::kPascalBytes || type == fd::kBinary || type == fd::kVarBinary ||
         type == fd::kBlob || type == fd::kRowId;
}
bool is_graphic(uint8_t type) { return type == fd::kGraphic || type == fd::kVarGraphic || type == fd::kLongVarGraphic || type == fd::kDbClob; }
bool is_mixed(uint8_t type) {
  return type == fd::kMixedChar || type == fd::kMixedVarChar || type == fd::kMixedLong || type == fd::kMixedToNul || type == fd::kPascalMixed || type == fd::kMixedDataLink || type == fd::kMixedClob;
}
bool is_xml(uint8_t type) { return type == fd::kXml || type >= fd::kXmlText; }

bool known_value_type(uint8_t type) {
  return (type >= fd::kInteger && type <= fd::kPascalMixed) || type == fd::kDataLink || type == fd::kMixedDataLink || type == fd::kDecFloat || type == fd::kBoolean ||
         (type >= fd::kBinary && type <= fd::kMixedClob && type != 0xC4) || (type >= fd::kXmlText && type <= fd::kXmlTextExternal);
}

bool append_hex(String* out, ConstByteView bytes) {
  if (bytes.size() > (~uint64_t{0} - out->size()) / 4 || !out->reserve(out->size() + 2 + bytes.size() * 2) || !out->append("\\x")) [[unlikely]] return false;
  for (const uint8_t b : bytes) {
    const char pair[2] = {kDigits[b >> 4], kDigits[b & 15]};
    if (!out->append(StringView(pair, 2))) [[unlikely]] return false;
  }
  return true;
}

// A whole number of 1, 2, 4 or 8 bytes with a sign.
int64_t signed_number(const ServerTypes& types, ConstByteView bytes) {
  uint64_t v = 0;
  for (uint64_t i = 0; i < bytes.size(); ++i) v = (v << 8) | bytes[types.little_endian ? bytes.size() - 1 - i : i];
  const uint32_t shift = static_cast<uint32_t>(64 - 8 * bytes.size());
  return static_cast<int64_t>(v << shift) >> shift;
}

// --- Dates and times. They are text, in the format that the server is set to: 2026-12-14, 12/14/2026 or 14.12.2026; 17.34.44, 17:34:44 or 05:34 PM.
bool digits_at(StringView text, uint64_t at, uint64_t count) {
  if (at > text.size() || count > text.size() - at) return false;
  bool all = true;
  for (const char c : text.substr(at, count)) all &= c >= '0' && c <= '9';
  return all;
}

// Appends a date as 2026-12-14. False when it is none.
bool append_date(String* out, StringView t, bool* fits) {
  StringView year, month, day;
  if (t.size() != 10) return false;
  if (t[4] == '-' && t[7] == '-') year = t.first(4), month = t.substr(5, 2), day = t.substr(8, 2);
  else if (t[2] == '/' && t[5] == '/') month = t.first(2), day = t.substr(3, 2), year = t.substr(6, 4);
  else if (t[2] == '.' && t[5] == '.') day = t.first(2), month = t.substr(3, 2), year = t.substr(6, 4);
  else return false;
  if (!digits_at(year, 0, 4) || !digits_at(month, 0, 2) || !digits_at(day, 0, 2)) return false;
  *fits = out->append(year) && out->push_back('-') && out->append(month) && out->push_back('-') && out->append(day);
  return true;
}

bool append_time(String* out, StringView t, bool* fits) {
  if (t.size() == 8 && digits_at(t, 0, 2) && digits_at(t, 3, 2) && (t[2] == '.' || t[2] == ':')) {
    if (t[5] == t[2] && digits_at(t, 6, 2)) {
      *fits = out->append(t.first(2)) && out->push_back(':') && out->append(t.substr(3, 2)) && out->push_back(':') && out->append(t.substr(6, 2));
      return true;
    }
    const bool evening = t[6] == 'P';
    if (t[5] == ' ' && t[7] == 'M' && (evening || t[6] == 'A')) {   // 12:05 AM is five past midnight
      const uint32_t hour = (static_cast<uint32_t>(t[0] - '0') * 10 + static_cast<uint32_t>(t[1] - '0')) % 12 + (evening ? 12 : 0);
      *fits = (hour >= 10 || out->push_back('0')) && out->append_uint(hour) && out->push_back(':') && out->append(t.substr(3, 2)) && out->append(":00");
      return true;
    }
  }
  return false;
}

// 2026-12-14-17.34.44.123456, perhaps with +02:00 behind it.
bool append_timestamp(String* out, StringView t, bool* fits) {
  if (t.size() < 19 || !append_date(out, t.first(10), fits)) return false;
  const uint64_t at = out->size();
  *fits = *fits && out->push_back(' ');
  if (!append_time(out, t.substr(11, 8), fits)) {
    out->truncate(at);
    return false;
  }
  *fits = *fits && out->append(t.substr(19));   // the fraction has its point already
  return true;
}

ValueText append_moment(const RowColumn& column, ConstByteView bytes, String* out) {
  String text(out->allocator());
  if (!append_protocol_text(&text, bytes)) [[unlikely]] return ValueText::OutOfMemory;   // (it finds out which code the text is in, and takes the blanks away)
  bool fits = true;
  const uint64_t at = out->size();
  const bool known = column.type == fd::kDate ? append_date(out, text.view(), &fits) : column.type == fd::kTime ? append_time(out, text.view(), &fits) : append_timestamp(out, text.view(), &fits);
  if (known) return written(fits);
  out->truncate(at);
  return written(out->append(text.view()));   // a format that somebody has made up: as it is
}
}  // namespace

// --- Descriptions

Parsed read_row_description(ConstByteView body, List<RowColumn>* columns) {
  // A type that is not one of the usual ones is first given a number of its own, by two triplets: which type it is, and how its characters are coded.
  struct Own {
    uint8_t type = 0;
    uint8_t character_size = 0;
    uint32_t ccsid = 0;
  };
  Own own[256];
  uint8_t last_type = 0;
  bool in_row = false;
  columns->clear();
  ByteReader in(body);
  while (!in.at_end()) {
    const uint32_t length = in.u8();
    const uint8_t kind = in.u8(), id = in.u8();
    if (length < 3) [[unlikely]] return Parsed::Short;
    const ConstByteView content = in.take(length - 3);
    if (!in.ok()) [[unlikely]] return Parsed::Short;
    if (kind == kMeta) {
      if (!content.empty()) last_type = content[content.size() - 1];
    } else if (kind == kScalar && content.size() == 9) {
      ByteReader c(content);
      c.skip(1);
      own[id].ccsid = c.be32();
      own[id].character_size = c.u8();
      own[id].type = last_type;
    } else if (kind == kGroup || kind == kGroupGoesOn) {
      if (kind == kGroup) in_row = id == kRowGroup;
      if (!in_row) continue;
      if (content.size() % 3 != 0) [[unlikely]] return Parsed::Short;
      for (uint64_t i = 0; i < content.size(); i += 3) {
        const Own& o = own[content[i]];
        const uint8_t type = o.type ? o.type : content[i];
        RowColumn c;
        c.type = type & static_cast<uint8_t>(~fd::kMayBeNull);
        c.nullable = (type & fd::kMayBeNull) != 0;
        c.length = static_cast<uint16_t>((content[i + 1] << 8) | content[i + 2]);
        c.ccsid = o.type ? o.ccsid : 0;
        c.wide = o.character_size == 2;
        if (!known_value_type(c.type)) [[unlikely]] return Parsed::Short;
        if (!columns->push_back(c)) [[unlikely]] return Parsed::OutOfMemory;
      }
    } else if (kind != kRepeat && kind != kScalar) [[unlikely]] {
      return Parsed::Short;
    }
  }
  return Parsed::Ok;
}

DbType db_type_of(const RowColumn& column) {
  if (is_bytes(column.type) || column.ccsid == kCcsidBitData) return DbType::Bytes;
  switch (column.type) {
    case fd::kInteger: case fd::kSmall: case fd::kOneByte: case fd::kBigInt: return DbType::Integer;
    case fd::kFloat16: case fd::kDouble: case fd::kReal: return DbType::Real;
    case fd::kPacked: case fd::kZoned: case fd::kNumericText: case fd::kDecFloat: return DbType::Decimal;
    case fd::kDate: return DbType::Date;
    case fd::kTime: return DbType::Time;
    case fd::kTimestamp: return DbType::Timestamp;
    case fd::kBoolean: return DbType::Boolean;
    case fd::kResultLocator: case fd::kBlobLocator: case fd::kClobLocator: case fd::kDbClobLocator: return DbType::Integer;
    default: return DbType::Text;
  }
}

DbType db_type_of(const SqlColumn& column) {
  switch (column.type) {
    case sqltype::kSmallInt: case sqltype::kInteger: case sqltype::kBigInt: return DbType::Integer;
    case sqltype::kFloat: return DbType::Real;
    case sqltype::kDecimal: case sqltype::kZoned: case sqltype::kNumeric: case sqltype::kDecFloat: return DbType::Decimal;
    case sqltype::kDate: return DbType::Date;
    case sqltype::kTime: return DbType::Time;
    case sqltype::kTimestamp: case sqltype::kTimestampZone: return DbType::Timestamp;
    case sqltype::kBoolean: return DbType::Boolean;
    case sqltype::kBlob: case sqltype::kBinary: case sqltype::kVarBinary: case sqltype::kRowId: return DbType::Bytes;
    case sqltype::kChar: case sqltype::kVarChar: case sqltype::kLongVarChar: return column.bit_data ? DbType::Bytes : DbType::Text;
    case 0: return DbType::Unknown;
    default: return DbType::Text;
  }
}

// --- Values

Scan read_value(const RowColumn& column, ServerReader& in, RowValue* out) {
  *out = RowValue();
  if (column.nullable) {
    const uint8_t indicator = in.u8();
    if (!in.ok()) return Scan::More;
    if (indicator & 0x80) {   // (0xFF; 0xFE is the result of an expression that went wrong, which is NULL as well)
      out->kind = RowValue::Kind::Null;
      return Scan::Ok;
    }
  }
  const uint32_t high = column.length >> 8, length = column.length;
  const uint32_t unit = is_graphic(column.type) || column.wide ? 2 : 1;
  const auto done = [&](ConstByteView bytes) {
    out->bytes = bytes;
    return in.ok() ? Scan::Ok : Scan::More;
  };
  const auto with_length = [&](uint32_t size) { return done(in.take(uint64_t{in.be16()} * size)); };
  const auto up_to_nul = [&]() {
    const uint64_t most = uint64_t{length} + 1;
    ServerReader ahead = in;
    uint64_t n = 0;
    while (ahead.u8() != 0 && ahead.ok()) ++n;
    if (!ahead.ok()) return n > most ? Scan::Malformed : Scan::More;
    out->bytes = in.take(n);
    in.skip(1);
    return Scan::Ok;
  };
  if (is_large(column.type) && (length & kPlaceHolder || is_xml(column.type) || length <= 8)) {
    const uint32_t size = length & 0x7FFF;
    out->kind = RowValue::Kind::External;
    if (size == 9) {   // how the object comes, and its length or its reference
      const uint8_t mode = in.u8();
      const uint64_t first = in.be16(), second = in.be16(), low = (uint64_t{in.be16()} << 16);
      const uint64_t n = (first << 48) | (second << 32) | low | in.be16();
      if (!in.ok()) return Scan::More;
      if (mode == fd::kReference) {
        out->kind = RowValue::Kind::Reference;
        out->reference = n;
        return Scan::Ok;
      }
      if (mode == fd::kExternal) {
        if (n == 0) out->kind = RowValue::Kind::Here;   // (nothing comes for an empty one)
        return Scan::Ok;
      }
      if (mode != fd::kInline || n > uint64_t{1} << 40) [[unlikely]] return Scan::Malformed;
      out->kind = RowValue::Kind::Here;
      return done(in.take(n * unit));
    }
    if (size == 0 || size > 8) [[unlikely]] return Scan::Malformed;
    uint64_t n = 0;
    for (uint32_t i = 0; i < size; ++i) n = (n << 8) | in.u8();
    if (!in.ok()) return Scan::More;
    if (n == 0) out->kind = RowValue::Kind::Here;
    return Scan::Ok;
  }
  switch (column.type) {
    case fd::kInteger: case fd::kReal: case fd::kResultLocator: case fd::kBlobLocator: case fd::kClobLocator: case fd::kDbClobLocator: return done(in.take(4));
    case fd::kSmall: return done(in.take(2));
    case fd::kOneByte: return done(in.take(1));
    case fd::kDouble: case fd::kBigInt: return done(in.take(8));
    case fd::kFloat16: return done(in.take(16));
    case fd::kPacked: return done(in.take(high / 2 + 1));
    case fd::kZoned: case fd::kNumericText: return done(in.take(high));
    case fd::kBoolean: return done(in.take(length ? length : 1));
    case fd::kDecFloat: case fd::kDate: case fd::kTime: case fd::kTimestamp: case fd::kFixedBytes: case fd::kBinary: case fd::kChar: case fd::kMixedChar: case fd::kGraphic:
      return done(in.take(uint64_t{length} * unit));
    case fd::kPascalBytes: case fd::kPascalText: case fd::kPascalMixed: return done(in.take(in.u8()));
    case fd::kBytesToNul: case fd::kTextToNul: case fd::kMixedToNul: return up_to_nul();
    default: return with_length(unit);   // (also large objects that are small enough to be sent like VARCHAR)
  }
}

ValueText append_value(const RowColumn& column, const ServerTypes& types, ConstByteView bytes, String* out) {
  const uint64_t n = bytes.size();
  const auto as_bits = [&](ConstByteView b) {
    uint64_t v = 0;
    for (uint64_t i = 0; i < b.size(); ++i) v = (v << 8) | b[types.little_endian ? b.size() - 1 - i : i];
    return v;
  };
  if (is_bytes(column.type) || column.ccsid == kCcsidBitData) return written(append_hex(out, bytes));
  switch (column.type) {
    case fd::kInteger: case fd::kSmall: case fd::kOneByte: case fd::kBigInt: case fd::kResultLocator: case fd::kBlobLocator: case fd::kClobLocator: case fd::kDbClobLocator:
      return written(out->append_int(signed_number(types, bytes)));
    case fd::kReal: {
      const uint64_t bits = as_bits(bytes);
      if (!types.hex_float) return written(append_shortest(out, bits, true));
      // Every number of the old format that is in the range of the new one is exactly one of it.
      const double v = __builtin_bit_cast(double, double_from_hex_float(bits << 32));
      const double size = __builtin_fabs(v);
      const bool fits = size == 0 || (size >= 1.17549435082228751e-38 && size <= 3.40282346638528860e+38);
      return written(fits ? append_shortest(out, __builtin_bit_cast(uint32_t, static_cast<float>(v)), true) : append_shortest(out, __builtin_bit_cast(uint64_t, v), false));
    }
    case fd::kDouble: {
      const uint64_t bits = as_bits(bytes);
      return written(append_shortest(out, types.hex_float ? double_from_hex_float(bits) : bits, false));
    }
    case fd::kFloat16: {
      if (n != 16) [[unlikely]] return ValueText::Malformed;
      const uint64_t a = as_bits(bytes.first(8)), b = as_bits(bytes.subview(8));
      return written(append_shortest(out, types.hex_float ? double_from_hex_float(a) : types.little_endian ? double_from_quad(b, a) : double_from_quad(a, b), false));
    }
    case fd::kPacked: return append_packed(out, bytes, column.length & 0xFF);
    case fd::kZoned: return append_zoned(out, bytes, column.length & 0xFF);
    case fd::kDecFloat: return append_decfloat(out, bytes);
    case fd::kNumericText: return written(append_protocol_text(out, bytes));
    case fd::kBoolean: {
      uint8_t any = 0;
      for (const uint8_t b : bytes) any |= b;
      return written(out->append(any ? "true" : "false"));
    }
    case fd::kDate: case fd::kTime: case fd::kTimestamp: return append_moment(column, bytes, out);
    default: break;
  }
  const bool wide = is_graphic(column.type) || column.wide;
  const uint32_t usual = is_xml(column.type) ? kCcsidUtf8 : wide ? types.graphic : is_mixed(column.type) ? types.mixed : types.single;
  return written(append_text(out, column.ccsid ? column.ccsid : usual, bytes, wide));
}

// --- Parameters

namespace {
constexpr uint32_t kGroupEntries = 84;   // what the one byte of length of a triplet has room for

// How a parameter is sent.
struct Sent {
  uint8_t type = fd::kMixedVarChar;
  uint16_t length = 0x7FFF;
  bool external = false;
};

Sent sent_null(const SqlColumn* wanted, const ParameterTypes& types) {
  if (!wanted) return Sent();
  switch (wanted->type) {
    case sqltype::kSmallInt: return {fd::kSmall, 2};
    case sqltype::kInteger: return {fd::kInteger, 4};
    case sqltype::kBigInt: return {fd::kBigInt, 8};
    case sqltype::kFloat: return {fd::kDouble, 8};
    case sqltype::kDecimal: case sqltype::kZoned: case sqltype::kNumeric: return {fd::kPacked, static_cast<uint16_t>(((wanted->precision & 0xFF) << 8) | (wanted->scale & 0xFF))};
    case sqltype::kDecFloat: return {fd::kDecFloat, static_cast<uint16_t>(wanted->length == 8 ? 8 : 16)};
    case sqltype::kDate: return {fd::kDate, 10};
    case sqltype::kTime: return {fd::kTime, 8};
    case sqltype::kTimestamp: return {fd::kTimestamp, 26};
    case sqltype::kBoolean: if (types.boolean) return {fd::kBoolean, 1}; return {fd::kSmall, 2};
    case sqltype::kBlob: return {fd::kBlob, kPlaceHolder | 9};
    case sqltype::kClob: case sqltype::kDbClob: return {fd::kMixedClob, kPlaceHolder | 9};
    case sqltype::kXml: return {fd::kXml, kPlaceHolder | 9};
    case sqltype::kBinary: case sqltype::kVarBinary: return {types.binary ? fd::kVarBinary : fd::kBytes, 0x7FFF};
    default: return {wanted->bit_data && (wanted->type == sqltype::kChar || wanted->type == sqltype::kVarChar || wanted->type == sqltype::kLongVarChar) ? fd::kBytes : fd::kMixedVarChar, 0x7FFF};
  }
}

Sent sent_as(const DbParam& p, const SqlColumn* wanted, const ParameterTypes& types) {
  const bool xml = wanted && wanted->type == sqltype::kXml;
  switch (p.kind) {
    case DbParam::Kind::Null: return sent_null(wanted, types);
    case DbParam::Kind::Boolean:
      if (types.boolean && (!wanted || wanted->type == sqltype::kBoolean)) return {fd::kBoolean, 1};
      return {fd::kSmall, 2};
    case DbParam::Kind::Integer: return {fd::kBigInt, 8};
    case DbParam::Kind::Real: return {fd::kDouble, 8};
    case DbParam::Kind::Text:
      if (xml && !p.text.empty()) return {fd::kXml, kPlaceHolder | 9, true};
      if (p.text.size() > kLongestInline) return {fd::kMixedClob, kPlaceHolder | 9, true};
      return Sent();
    case DbParam::Kind::Bytes:
      if (xml && !p.bytes.empty()) return {fd::kXml, kPlaceHolder | 9, true};
      if (p.bytes.size() > kLongestInline || (wanted && wanted->type == sqltype::kBlob && !p.bytes.empty())) return {fd::kBlob, kPlaceHolder | 9, true};
      return {types.binary && wanted && (wanted->type == sqltype::kBinary || wanted->type == sqltype::kVarBinary || wanted->type == sqltype::kBlob) ? fd::kVarBinary : fd::kBytes, 0x7FFF};
  }
  return Sent();
}
ConstByteView content_of(const DbParam& p) { return p.kind == DbParam::Kind::Text ? p.text.bytes() : p.bytes; }
}  // namespace

void write_parameters(DrdaRequest& request, ArrayView<const DbParam> params, ArrayView<const SqlColumn> wanted, const ParameterTypes& types) {
  const auto how = [&](uint64_t i) { return sent_as(params[i], wanted.size() == params.size() ? &wanted[i] : nullptr, types); };
  // Our own numbers are little endian: that is what ACCRDB said they would be (QTDSQLX86).
  const auto little = [&](uint64_t v, uint32_t bytes) {
    for (uint32_t i = 0; i < bytes; ++i) request.raw8(static_cast<uint8_t>(v >> (8 * i)));
  };
  request.object(cp::kSqlDta);
  const uint64_t description = request.begin_inner(cp::kFdoDsc);
  for (uint64_t i = 0; i < params.size(); ++i) {
    if (i % kGroupEntries == 0) {
      const uint64_t left = params.size() - i, here = left < kGroupEntries ? left : kGroupEntries;
      request.raw8(static_cast<uint8_t>(3 + 3 * here));
      request.raw8(i ? kGroupGoesOn : kGroup);
      request.raw8(i ? 0 : kRowGroup);
    }
    const Sent s = how(i);
    request.raw8(s.type | fd::kMayBeNull);
    request.raw16(s.length);
  }
  static constexpr uint8_t kOneRow[] = {6, kRepeat, 0xE4, kRowGroup, 0, 1};
  request.raw(ConstByteView(kOneRow));
  request.end_inner(description);

  const uint64_t data = request.begin_inner(cp::kFdoDta);
  request.raw8(0);   // there is a row
  for (uint64_t i = 0; i < params.size(); ++i) {
    const DbParam& p = params[i];
    const Sent s = how(i);
    if (p.kind == DbParam::Kind::Null) {
      request.raw8(0xFF);
      continue;
    }
    request.raw8(0);
    if (s.external) {
      request.raw8(fd::kExternal);
      request.raw64(content_of(p).size());
      continue;
    }
    switch (p.kind) {
      case DbParam::Kind::Boolean: little(p.boolean, s.length); break;
      case DbParam::Kind::Integer: little(static_cast<uint64_t>(p.integer), 8); break;
      case DbParam::Kind::Real: little(__builtin_bit_cast(uint64_t, p.real), 8); break;
      default:
        request.raw16(static_cast<uint32_t>(content_of(p).size()));
        request.raw(content_of(p));
        break;
    }
  }
  request.end_inner(data);

  for (uint64_t i = 0; i < params.size(); ++i) {
    if (!how(i).external) continue;
    request.object(cp::kExtDta);
    request.raw8(0);   // not NULL
    request.raw(content_of(params[i]));
  }
}

}  // namespace database::db2
