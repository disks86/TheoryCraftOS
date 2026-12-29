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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCommands.hpp"

namespace hardware::mali_csf {

namespace {

constexpr uint64_t low_mask(uint32_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

ArrayView<const desc::Field> fields_of(const desc::Layout& layout) {
  return ArrayView<const desc::Field>(desc::kFields).subview(layout.first_field, layout.field_count);
}

}  // namespace

const desc::Layout* find_layout(const char* name, uint32_t arch) {
  for (const desc::Layout& layout : desc::kLayouts)
    if (arch >= layout.first_arch && arch <= layout.last_arch && cs::text_equal(layout.name, name)) return &layout;
  return nullptr;
}

const desc::Field* find_field(const desc::Layout& layout, const char* name) {
  for (const desc::Field& field : fields_of(layout))
    if (cs::text_equal(field.name, name)) return &field;
  return nullptr;
}

int64_t descriptor_enum(const char* enumeration, const char* name, uint32_t arch) {
  for (const desc::EnumValue& e : desc::kEnums)
    if (arch >= e.first_arch && arch <= e.last_arch && cs::text_equal(e.enumeration, enumeration) && cs::text_equal(e.name, name)) return e.value;
  return -1;
}

uint32_t layout_bytes(const desc::Layout& layout) {
  if (layout.size != 0) return layout.size;
  uint32_t end = 0;
  for (const desc::Field& field : fields_of(layout)) {
    const uint32_t field_end = static_cast<uint32_t>(field.shift) + field.bits;
    end = field_end > end ? field_end : end;
  }
  return (end + 31) / 32 * 4;
}

uint32_t layout_alignment(const desc::Layout& layout) { return layout.align > 4 ? layout.align : 4; }

int32_t aggregate_offset(const char* aggregate, const char* section, uint32_t arch) {
  for (const desc::AggregateSection& a : desc::kAggregates)
    if (arch >= a.first_arch && arch <= a.last_arch && cs::text_equal(a.aggregate, aggregate) && cs::text_equal(a.section, section)) return a.offset;
  return -1;
}

const char* pack_error_name(PackError error) {
  switch (error) {
    case PackError::None: return "none";
    case PackError::NoLayout: return "no layout";
    case PackError::NoField: return "no such field";
    case PackError::NoEnumValue: return "no such enum value";
    case PackError::Range: return "out of range";
    case PackError::Alignment: return "misaligned";
    case PackError::NotPowerOfTwo: return "not a power of two";
    case PackError::WrongKind: return "wrong kind of field";
  }
  return "unknown";
}

PackError encode_field(const desc::Field& field, uint64_t value, uint64_t* stored) {
  if (field.bits == 0 || field.bits > 64) [[unlikely]] return PackError::WrongKind;
  for (const desc::Modifier& m : field.ops) {
    switch (m.op) {
      case desc::Op::None: break;
      case desc::Op::Align:
        if (m.arg == 0 || value % m.arg != 0) [[unlikely]] return PackError::Alignment;
        break;
      case desc::Op::Shr:
        if ((value & low_mask(m.arg)) != 0) [[unlikely]] return PackError::Alignment;
        value >>= m.arg;
        break;
      case desc::Op::Minus:
        if (value < m.arg) [[unlikely]] return PackError::Range;
        value -= m.arg;
        break;
      case desc::Op::Log2:
        if (value == 0 || (value & (value - 1)) != 0) [[unlikely]] return PackError::NotPowerOfTwo;
        value = static_cast<uint64_t>(__builtin_ctzll(value));
        break;
    }
  }
  if (field.kind == desc::Kind::Int && field.bits < 64) {
    // Two's complement: the bits above the field must all equal its sign bit.
    const int64_t signed_value = static_cast<int64_t>(value);
    const int64_t limit = int64_t{1} << (field.bits - 1);
    if (signed_value < -limit || signed_value >= limit) [[unlikely]] return PackError::Range;
    value &= low_mask(field.bits);
  } else if ((value & ~low_mask(field.bits)) != 0) [[unlikely]] {
    return PackError::Range;
  }
  *stored = value;
  return PackError::None;
}

uint64_t decode_field(const desc::Field& field, uint64_t stored) {
  uint64_t value = stored & low_mask(field.bits);
  if (field.kind == desc::Kind::Int && field.bits < 64 && (value >> (field.bits - 1)) != 0) value |= ~low_mask(field.bits);
  for (uint32_t i = 3; i-- > 0;) {
    const desc::Modifier& m = field.ops[i];
    switch (m.op) {
      case desc::Op::None:
      case desc::Op::Align: break;
      case desc::Op::Shr: value <<= m.arg; break;
      case desc::Op::Minus: value += m.arg; break;
      case desc::Op::Log2: value = value < 64 ? uint64_t{1} << value : 0; break;
    }
  }
  return value;
}

bool insert_bits(ByteView memory, uint32_t shift, uint32_t bits, uint64_t value) {
  if (bits == 0 || bits > 64 || uint64_t{shift} + bits > memory.size() * 8) [[unlikely]] return false;
  value &= low_mask(bits);
  for (uint32_t done = 0; done < bits;) {
    const uint32_t bit = shift + done;
    const uint32_t offset = bit % 8;
    const uint32_t room = 8 - offset, left = bits - done;
    const uint32_t take = room < left ? room : left;
    const uint8_t mask = static_cast<uint8_t>(((1u << take) - 1) << offset);
    const uint8_t part = static_cast<uint8_t>((value >> done) << offset) & mask;
    uint8_t& byte = memory[bit / 8];
    byte = static_cast<uint8_t>((byte & ~mask) | part);
    done += take;
  }
  return true;
}

bool extract_bits(ConstByteView memory, uint32_t shift, uint32_t bits, uint64_t* value) {
  if (bits == 0 || bits > 64 || uint64_t{shift} + bits > memory.size() * 8) [[unlikely]] return false;
  uint64_t result = 0;
  for (uint32_t done = 0; done < bits;) {
    const uint32_t bit = shift + done;
    const uint32_t offset = bit % 8;
    const uint32_t room = 8 - offset, left = bits - done;
    const uint32_t take = room < left ? room : left;
    const uint64_t part = (static_cast<uint64_t>(memory[bit / 8]) >> offset) & ((1u << take) - 1);
    result |= part << done;
    done += take;
  }
  *value = result;
  return true;
}

DescriptorWriter::DescriptorWriter(const desc::Layout& layout, uint32_t arch, ByteView memory) : DescriptorWriter(&layout, arch, memory) {}

DescriptorWriter::DescriptorWriter(const desc::Layout* layout, uint32_t arch, ByteView memory) : arch_(arch) {
  if (layout == nullptr) [[unlikely]] {
    fail(PackError::NoLayout, "");
    return;
  }
  const uint32_t bytes = layout_bytes(*layout);
  if (memory.size() < bytes) [[unlikely]] {
    fail(PackError::NoLayout, layout->name);
    return;
  }
  layout_ = layout;
  memory_ = memory.first(bytes);
  memory_.fill(0);
  for (const desc::Field& field : fields_of(*layout)) {
    if (!field.has_default) continue;
    uint64_t stored = 0;
    const PackError error = encode_field(field, field.default_value, &stored);
    if (error != PackError::None) [[unlikely]] {
      fail(error, field.name);
      continue;
    }
    if (!insert_bits(memory_, field.shift, field.bits, stored)) [[unlikely]] fail(PackError::Range, field.name);
  }
}

DescriptorWriter& DescriptorWriter::set(const char* name, uint64_t value) {
  if (layout_ == nullptr) [[unlikely]] return fail(PackError::NoLayout, name);
  const desc::Field* field = find_field(*layout_, name);
  if (field == nullptr) [[unlikely]] return fail(PackError::NoField, name);
  uint64_t stored = 0;
  const PackError error = encode_field(*field, value, &stored);
  if (error != PackError::None) [[unlikely]] return fail(error, name);
  if (!insert_bits(memory_, field->shift, field->bits, stored)) [[unlikely]] return fail(PackError::Range, name);
  return *this;
}

DescriptorWriter& DescriptorWriter::set_enum(const char* name, const char* value) {
  if (layout_ == nullptr) [[unlikely]] return fail(PackError::NoLayout, name);
  const desc::Field* field = find_field(*layout_, name);
  if (field == nullptr) [[unlikely]] return fail(PackError::NoField, name);
  if (field->kind != desc::Kind::Enum) [[unlikely]] return fail(PackError::WrongKind, name);
  const int64_t number = descriptor_enum(field->type_name, value, arch_);
  if (number < 0) [[unlikely]] return fail(PackError::NoEnumValue, name);
  return set(name, static_cast<uint64_t>(number));
}

DescriptorWriter& DescriptorWriter::set_bytes(const char* name, ConstByteView packed) {
  if (layout_ == nullptr) [[unlikely]] return fail(PackError::NoLayout, name);
  const desc::Field* field = find_field(*layout_, name);
  if (field == nullptr) [[unlikely]] return fail(PackError::NoField, name);
  if (field->kind != desc::Kind::Struct || field->shift % 8 != 0 || field->bits % 8 != 0) [[unlikely]] return fail(PackError::WrongKind, name);
  const uint32_t bytes = field->bits / 8;
  if (packed.size() > bytes) [[unlikely]] return fail(PackError::Range, name);
  ByteView target;
  if (!memory_.try_subview(field->shift / 8, bytes, &target)) [[unlikely]] return fail(PackError::Range, name);
  target.fill(0);
  if (!target.copy_from(packed)) [[unlikely]] return fail(PackError::Range, name);
  return *this;
}

bool DescriptorArena::allocate(uint64_t bytes, uint64_t alignment, ByteView* host, uint64_t* va) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0 || bytes == 0) [[unlikely]] return false;
  // Align the GPU address (the host view starts at va_, so the same offset aligns both).
  const uint64_t address = va_ + used_;
  const uint64_t padding = (alignment - (address & (alignment - 1))) & (alignment - 1);
  const uint64_t room = host_.size() - used_;
  if (padding > room || bytes > room - padding) [[unlikely]] return false;
  const uint64_t offset = used_ + padding;
  *host = host_.subview(offset, bytes);
  host->fill(0);
  *va = va_ + offset;
  used_ = offset + bytes;
  return true;
}

bool read_field(const desc::Layout& layout, ConstByteView memory, const char* name, uint64_t* value) {
  const desc::Field* field = find_field(layout, name);
  if (field == nullptr || field->bits > 64) [[unlikely]] return false;
  uint64_t stored = 0;
  if (!extract_bits(memory, field->shift, field->bits, &stored)) [[unlikely]] return false;
  *value = decode_field(*field, stored);
  return true;
}

bool read_value_field(const char* layout_name, uint32_t arch, uint64_t value, const char* field, uint64_t* out) {
  const desc::Layout* layout = find_layout(layout_name, arch);
  if (layout == nullptr) [[unlikely]] return false;
  uint8_t bytes[8];
  for (uint32_t i = 0; i < sizeof(bytes); ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
  return read_field(*layout, ConstByteView(bytes), field, out);
}

}  // namespace hardware::mali_csf
