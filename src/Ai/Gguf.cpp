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

#include "Ai/Gguf.hpp"
#include "Utility/ByteStream.hpp"

namespace ai {

namespace {

constexpr uint32_t kMagic = 0x46554747;      // "GGUF"
constexpr uint32_t kText = 8, kArray = 9, kTypes = 13;
constexpr uint64_t kValueBytes[kTypes] = {1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8};      // u8 i8 u16 i16 u32 i32 f32 bool text array u64 i64 f64
constexpr uint64_t kFirstRead = 4u << 20, kMaxHead = 512u << 20;
constexpr uint64_t kMaxNames = 1u << 20, kMaxNameLength = 65535;

StringView read_text(ByteReader& r) {
  const uint64_t length = r.le64();
  return StringView(r.take(length));
}

bool skip_value(ByteReader& r, uint32_t type) {
  if (type == kText) {
    read_text(r);
    return r.ok();
  }
  return type < kTypes && type != kArray && r.skip(kValueBytes[type]);
}

double read_number(ByteReader& r, uint32_t type) {
  switch (type) {
    case 0: case 7: return r.u8();
    case 1: return static_cast<int8_t>(r.u8());
    case 2: return r.le16();
    case 3: return static_cast<int16_t>(r.le16());
    case 4: return r.le32();
    case 5: return static_cast<int32_t>(r.le32());
    case 6: return __builtin_bit_cast(float, r.le32());
    case 10: return static_cast<double>(r.le64());
    case 11: return static_cast<double>(static_cast<int64_t>(r.le64()));
    case 12: return __builtin_bit_cast(double, r.le64());
    default: return 0;
  }
}

bool is_number(uint32_t type) { return type < kTypes && type != kText && type != kArray; }

}  // namespace

bool GgufArray::next_text(StringView* out) {
  if (type_ != kText || at_ >= count_) return false;
  ByteReader r(data_);
  *out = read_text(r);
  if (!r.ok()) [[unlikely]] return false;
  data_ = r.rest();
  ++at_;
  return true;
}

bool GgufArray::next_number(double* out) {
  if (!is_number(type_) || at_ >= count_) return false;
  ByteReader r(data_);
  *out = read_number(r, type_);
  if (!r.ok()) [[unlikely]] return false;
  data_ = r.rest();
  ++at_;
  return true;
}

// Reads the head out of what of the file is loaded: NeedsMore when it goes on behind that.
GgufFile::Parsed GgufFile::parse(uint64_t* data_start) {
  values_.clear();
  tensors_.clear();
  ByteReader r(head_.view());
  const uint32_t magic = r.le32(), version = r.le32();
  const uint64_t tensor_count = r.le64(), value_count = r.le64();
  if (!r.ok()) return Parsed::NeedsMore;
  if (magic != kMagic || version < 2 || version > 3 || tensor_count > kMaxNames || value_count > kMaxNames) return Parsed::Damaged;
  for (uint64_t i = 0; i < value_count; ++i) {
    NamedValue v;
    v.key = read_text(r);
    v.type = r.le32();
    v.offset = r.position();
    if (r.ok() && (v.type >= kTypes || v.key.size() > kMaxNameLength)) return Parsed::Damaged;
    if (v.type == kArray) {
      const uint32_t type = r.le32();
      const uint64_t count = r.le64();
      if (r.ok() && (type >= kTypes || type == kArray)) return Parsed::Damaged;
      if (type == kText) {
        for (uint64_t k = 0; k < count && r.ok(); ++k) skip_value(r, type);
      } else if (r.ok()) {
        if (count > kMaxHead) return Parsed::Damaged;
        r.skip(count * kValueBytes[type]);
      }
    } else {
      skip_value(r, v.type);
    }
    if (!r.ok()) return Parsed::NeedsMore;
    if (!values_.push_back(v)) [[unlikely]] return Parsed::Damaged;
  }
  for (uint64_t i = 0; i < tensor_count; ++i) {
    TensorInfo t;
    t.name = read_text(r);
    const uint32_t dimensions = r.le32();
    if (!r.ok()) return Parsed::NeedsMore;
    if (dimensions == 0 || dimensions > 4) return Parsed::Damaged;
    uint64_t rows = 1;
    for (uint32_t d = 0; d < dimensions; ++d) {
      const uint64_t n = t.dimensions[d] = r.le64();
      if (r.ok() && (n == 0 || n > (uint64_t{1} << 31) || (d > 0 && __builtin_mul_overflow(rows, n, &rows)))) return Parsed::Damaged;
    }
    const uint32_t type = r.le32();
    t.offset = r.le64();
    if (!r.ok()) return Parsed::NeedsMore;
    // (a type this engine does not know leaves bytes at 0: the model says so when it needs the tensor)
    t.type = static_cast<TensorType>(type);
    if (tensor_type_info(type)) {
      const uint64_t row = tensor_row_bytes(t.type, t.dimensions[0]);
      if (row == 0 || __builtin_mul_overflow(row, rows, &t.bytes)) return Parsed::Damaged;
    }
    if (!tensors_.push_back(t)) [[unlikely]] return Parsed::Damaged;
  }
  *data_start = r.position();
  return Parsed::Ok;
}

bool GgufFile::open(IModelSource& source, String* error) {
  source_ = &source;
  head_.clear();
  names_.clear();
  tensor_bytes_ = 0;
  uint64_t data = 0;
  Parsed parsed = Parsed::NeedsMore;
  for (uint64_t want = kFirstRead; parsed == Parsed::NeedsMore; want *= 2) {
    const uint64_t have = head_.size(), end = want < source.size() ? want : source.size();
    if (have == source.size() || end > kMaxHead) break;
    if (!head_.append_filled(end - have, [&](ByteView out) { return source.read(have, out); })) [[unlikely]] {
      (void)error->assign("The model file could not be read.");
      return false;
    }
    parsed = parse(&data);
  }
  if (parsed != Parsed::Ok) {
    (void)error->assign("This is not a model file in the GGUF format, or it is damaged.");
    return false;
  }
  const uint64_t alignment = integer("general.alignment", 32);
  if (alignment == 0 || alignment > 65536 || (alignment & (alignment - 1)) != 0) [[unlikely]] {
    (void)error->assign("The model file is damaged: its alignment makes no sense.");
    return false;
  }
  data = (data + alignment - 1) & ~(alignment - 1);
  for (uint64_t i = 0; i < tensors_.count(); ++i) {
    TensorInfo& t = tensors_[i];
    const uint64_t room = source.size() > data ? source.size() - data : 0;
    const uint64_t key = hash_text(t.name);
    if (t.offset > room || t.bytes > room - t.offset || names_.contains(key) || !names_.put(key, static_cast<uint32_t>(i))) [[unlikely]] {
      (void)error->assign("The model file is incomplete or damaged: download it again.");
      return false;
    }
    t.offset += data;
    tensor_bytes_ += t.bytes;
  }
  return true;
}

const GgufFile::NamedValue* GgufFile::find(StringView key) const {
  for (const NamedValue& v : values_.view())
    if (v.key == key) return &v;
  return nullptr;
}

StringView GgufFile::text(StringView key) const {
  const NamedValue* v = find(key);
  if (!v || v->type != kText) return StringView();
  ByteReader r(head_.view().subview(v->offset));
  return read_text(r);
}

double GgufFile::number(StringView key, double fallback) const {
  const NamedValue* v = find(key);
  if (!v) return fallback;
  if (v->type == kArray) {
    double first = fallback;
    GgufArray items = array(key);
    return items.next_number(&first) ? first : fallback;
  }
  if (!is_number(v->type)) return fallback;
  ByteReader r(head_.view().subview(v->offset));
  return read_number(r, v->type);
}

uint64_t GgufFile::integer(StringView key, uint64_t fallback) const {
  const double n = number(key, -1);
  return n >= 0 && n < 9007199254740992.0 ? static_cast<uint64_t>(n) : fallback;
}

GgufArray GgufFile::array(StringView key) const {
  const NamedValue* v = find(key);
  if (!v || v->type != kArray) return GgufArray();
  ByteReader r(head_.view().subview(v->offset));
  const uint32_t type = r.le32();
  const uint64_t count = r.le64();
  return GgufArray(type, count, r.rest());
}

const TensorInfo* GgufFile::tensor(StringView name) const {
  const uint32_t* at = names_.find(hash_text(name));
  const TensorInfo* t = at ? tensors_.get(*at) : nullptr;
  return t && t->name == name ? t : nullptr;
}

}  // namespace ai
