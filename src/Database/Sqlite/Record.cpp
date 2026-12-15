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

#include "Database/Sqlite/Record.hpp"
#include "Database/Sqlite/Numeric.hpp"

namespace database::sqlite {

namespace {
int64_t read_signed(ConstByteView b) {
  if (b.empty()) return 0;
  uint64_t v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(b.data()[0])));
  for (uint64_t i = 1; i < b.size(); ++i) v = (v << 8) | b.data()[i];
  return static_cast<int64_t>(v);
}

// The serial type of a whole number.
uint64_t integer_type(int64_t v, bool format4) {
  const uint64_t u = v < 0 ? ~static_cast<uint64_t>(v) : static_cast<uint64_t>(v);
  if (u <= 127) return format4 && (v & 1) == v ? 8 + static_cast<uint64_t>(v) : 1;
  if (u <= 32767) return 2;
  if (u <= 8388607) return 3;
  if (u <= 2147483647) return 4;
  return u <= 140737488355327ull ? 5 : 6;
}
}  // namespace

bool decode_field(allocators::IAllocator& allocator, uint64_t type, ConstByteView bytes, TextEncoding encoding, bool copy, Value* out) {
  switch (type) {
    case 0: case 10: case 11: out->set_null(); return true;
    case 7: out->set_real(bits_real(static_cast<uint64_t>(read_signed(bytes)))); return true;
    case 8: case 9: out->set_integer(static_cast<int64_t>(type) - 8); return true;
    default: break;
  }
  if (type < 7) {
    out->set_integer(read_signed(bytes));
    return true;
  }
  const bool text = type & 1;
  if (text && encoding != TextEncoding::Utf8) {
    String converted(allocator);
    return utf16_to_utf8(bytes, encoding == TextEncoding::Utf16Be, &converted) && out->copy_text(allocator, converted.view());
  }
  const ValueType kind = text ? ValueType::Text : ValueType::Blob;
  if (copy) return out->copy(allocator, kind, StringView(bytes));
  out->borrow(kind, StringView(bytes));
  return true;
}

int compare_record(allocators::IAllocator& allocator, ConstByteView record, ArrayView<const Value> probe, const KeyInfo& key, bool* valid) {
  uint64_t header;
  uint64_t at = get_varint(record, 0, &header);
  if (at == 0 || header > record.size() || header < at) [[unlikely]] {
    *valid = false;
    return 0;
  }
  uint64_t body = header;
  for (uint64_t i = 0; i < probe.size() && i < key.columns.size(); ++i) {
    if (at >= header) return -1;   // the record is shorter
    uint64_t type;
    const uint32_t n = get_varint(record.first(header), at, &type);
    const uint64_t size = serial_bytes(type);
    if (n == 0 || size > record.size() - body) [[unlikely]] {
      *valid = false;
      return 0;
    }
    at += n;
    const ConstByteView bytes = record.subview(body, size);
    body += size;
    int c;
    if (type >= 1 && type <= 6 && probe[i].type() == ValueType::Integer) {
      const int64_t v = read_signed(bytes);
      c = v < probe[i].integer() ? -1 : v > probe[i].integer();
    } else {
      Value v;
      if (!decode_field(allocator, type, bytes, key.encoding, false, &v)) [[unlikely]] {
        *valid = false;
        return 0;
      }
      c = compare_values(v, probe[i], key.columns[i].collation, key.encoding);
    }
    if (c) return key.columns[i].descending ? -c : c;
  }
  return 0;
}

bool encode_record(ArrayView<const Value> values, TextEncoding encoding, bool format4, ArrayView<const bool> reals, ByteBuffer* out) {
  out->clear();
  // UTF-16 text is converted once, in front, to know its length.
  ByteBuffer wide(out->allocator());
  uint64_t header = 0, body = 0, wide_bytes = 0;
  const auto type_of = [&](uint64_t i, uint64_t text_bytes) -> uint64_t {
    const Value& v = values[i];
    switch (v.type()) {
      case ValueType::Null: return 0;
      case ValueType::Integer: {
        const uint64_t type = integer_type(v.integer(), format4);
        return type == 6 && i < reals.size() && reals[i] ? 7 : type;
      }
      case ValueType::Real: {
        if (i < reals.size() && reals[i]) {
          const int64_t whole = real_to_integer(v.real());
          if (static_cast<double>(whole) == v.real() && whole >= -140737488355328ll && whole <= 140737488355327ll) return integer_type(whole, format4);
        }
        return 7;
      }
      case ValueType::Text: return 13 + 2 * text_bytes;
      case ValueType::Blob: return 12 + 2 * v.text().size();
    }
    return 0;
  };
  const bool convert = encoding != TextEncoding::Utf8;
  List<uint64_t> lengths(out->allocator());   // of the converted texts
  for (uint64_t i = 0; i < values.size(); ++i) {
    uint64_t length = values[i].is_text() ? values[i].text().size() : 0;
    if (convert && values[i].is_text()) {
      if (!utf8_to_utf16(values[i].text(), encoding == TextEncoding::Utf16Be, &wide)) [[unlikely]] return false;
      length = wide.size() - wide_bytes;
      wide_bytes = wide.size();
    }
    if (convert && !lengths.push_back(length)) [[unlikely]] return false;
    const uint64_t type = type_of(i, length);
    header += varint_size(type);
    body += serial_bytes(type);
  }
  // The header counts its own length in.
  uint32_t own = varint_size(header);
  if (varint_size(header + own) > own) ++own;
  header += own;
  if (!out->append_unwritten(header + body)) [[unlikely]] return false;
  const ByteView record = out->writable_view();
  uint64_t at = put_varint(record, 0, header), data = header, from_wide = 0;
  for (uint64_t i = 0; i < values.size(); ++i) {
    const Value& v = values[i];
    const uint64_t type = type_of(i, convert ? lengths[i] : v.is_text() ? v.text().size() : 0);
    at += put_varint(record, at, type);
    const uint64_t size = serial_bytes(type);
    const ByteView place = record.subview(data, size);
    data += size;
    if (type >= 12) {
      if (convert && v.is_text()) {
        (void)place.copy_from(wide.view().subview(from_wide, size));
        from_wide += size;
      } else {
        (void)place.copy_from(v.bytes());
      }
      continue;
    }
    uint64_t bits = v.type() == ValueType::Integer ? static_cast<uint64_t>(v.integer()) : 0;
    if (v.type() == ValueType::Real) bits = type == 7 ? real_bits(v.real()) : static_cast<uint64_t>(real_to_integer(v.real()));
    else if (type == 7) bits = real_bits(static_cast<double>(v.integer()));
    for (uint64_t k = size; k-- > 0; bits >>= 8) place.data()[k] = static_cast<uint8_t>(bits);
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------

bool RecordReader::open(ConstByteView bytes, uint64_t total, TextEncoding encoding, ISource* source) {
  fields_.clear();
  converted_.clear();
  bytes_ = bytes;
  total_ = total;
  encoding_ = encoding;
  source_ = source;
  const uint32_t n = get_varint(bytes, 0, &header_size_);
  if (n == 0 || header_size_ < n || header_size_ > total) [[unlikely]] return false;
  header_at_ = n;
  next_offset_ = header_size_;
  return true;
}

bool RecordReader::need(uint64_t end) {
  if (end <= bytes_.size()) return true;
  if (end > total_ || !source_ || !source_->whole_record(&bytes_)) [[unlikely]] return false;
  return end <= bytes_.size();
}

bool RecordReader::parse_until(uint32_t index) {
  if (header_at_ < header_size_ && !need(header_size_)) [[unlikely]] return false;
  while (fields_.count() <= index && header_at_ < header_size_) {
    uint64_t type;
    const uint32_t n = get_varint(bytes_.first(header_size_), header_at_, &type);
    if (n == 0) [[unlikely]] return false;
    header_at_ += n;
    const uint64_t size = serial_bytes(type);
    if (size > total_ - next_offset_) [[unlikely]] return false;
    if (!fields_.push_back(Field{type, next_offset_})) [[unlikely]] return false;
    next_offset_ += size;
  }
  return true;
}

bool RecordReader::count(uint32_t* out) {
  if (!parse_until(~uint32_t{0} - 1)) [[unlikely]] return false;
  *out = static_cast<uint32_t>(fields_.count());
  return true;
}

bool RecordReader::field(uint32_t index, bool copy, Value* out, bool* present) {
  if (index >= fields_.count() && !parse_until(index)) [[unlikely]] return false;
  *present = index < fields_.count();
  if (!*present) {
    out->set_null();
    return true;
  }
  const Field f = fields_[index];
  const uint64_t size = serial_bytes(f.type);
  const bool keep = encoding_ != TextEncoding::Utf8 && size >= kLongBytes && (f.type & 1);
  if (keep)
    for (const Converted& c : converted_)
      if (c.index == index) {
        *out = c.text;
        return true;
      }
  if (size && !need(f.offset + size)) [[unlikely]] return false;
  if (!decode_field(allocator_, f.type, size ? bytes_.subview(f.offset, size) : ConstByteView(), encoding_, copy, out)) [[unlikely]] return false;
  return !keep || converted_.push_back(Converted{index, *out});
}

}  // namespace database::sqlite
