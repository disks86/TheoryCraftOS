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

#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderEncoder.hpp"

namespace hardware::agx {
namespace {

constexpr bool fields_fit() {
  for (const AgxOpcodeInfo& op : kAgxOpcodes)
    if (op.field_count > kAgxMaxInstructionFields || op.long_bytes > kAgxMaxInstructionBytes) return false;
  return true;
}
static_assert(fields_fit(), "an instruction has more fields or bytes than AgxDecoded holds");

// A 96-bit value (two words, bits 0..63 and 64..95) with the set of bits already decided.
struct Bits {
  uint64_t value[2] = {};
  uint64_t decided[2] = {};

  static bool bit(const uint64_t (&w)[2], uint32_t pos) { return (w[pos >> 6] >> (pos & 63)) & 1; }
  [[nodiscard]] bool write(uint32_t pos, bool b) {
    const uint32_t word = pos >> 6;
    const uint64_t m = 1ull << (pos & 63);
    if ((decided[word] & m) && (((value[word] & m) != 0) != b)) [[unlikely]] return false;
    decided[word] |= m;
    value[word] = b ? (value[word] | m) : (value[word] & ~m);
    return true;
  }
};

uint32_t range_width(const AgxBitRange& r) { return static_cast<uint32_t>(r.high) - r.low + 1; }

ArrayView<const AgxBitRange> ranges_of(uint16_t first, uint8_t count) { return ArrayView<const AgxBitRange>(kAgxBitRanges).subview(first, count); }

// An operand's raw field: its bits and the set of them that the chosen case decides.
struct RawOperand {
  uint32_t value = 0, decided = 0;
  [[nodiscard]] bool put(ArrayView<const AgxBitRange> ranges, uint32_t bits) {
    uint32_t shift = 0;
    for (const AgxBitRange& r : ranges) {
      for (uint32_t pos = r.low; pos <= r.high; ++pos, ++shift) {
        const uint32_t m = 1u << pos;
        const bool b = shift < 32 && ((bits >> shift) & 1);
        if ((decided & m) && (((value & m) != 0) != b)) [[unlikely]] return false;
        decided |= m;
        value = b ? (value | m) : (value & ~m);
      }
    }
    return true;
  }
};

uint32_t gather(ArrayView<const AgxBitRange> ranges, uint32_t raw) {
  uint32_t out = 0, shift = 0;
  for (const AgxBitRange& r : ranges)
    for (uint32_t pos = r.low; pos <= r.high; ++pos, ++shift)
      if (shift < 32) out |= ((raw >> pos) & 1) << shift;
  return out;
}

uint32_t ranges_width(ArrayView<const AgxBitRange> ranges) {
  uint32_t w = 0;
  for (const AgxBitRange& r : ranges) w += range_width(r);
  return w;
}

struct EncodingFacts {
  bool mentions_size = false, mentions_count = false;
};

EncodingFacts facts_of(const AgxOperandEncodingInfo& enc) {
  EncodingFacts f;
  auto scan_items = [&](uint16_t first, uint8_t count) {
    for (const AgxOperandItem& item : ArrayView<const AgxOperandItem>(kAgxOperandItems).subview(first, count)) {
      if (item.type != AgxItemType::Modifier) continue;
      const auto m = static_cast<AgxOperandModifier>(item.which);
      f.mentions_size |= m == AgxOperandModifier::Size32 || m == AgxOperandModifier::Size64;
    }
  };
  scan_items(enc.common_first, enc.common_count);
  for (const AgxOperandCase& c : ArrayView<const AgxOperandCase>(kAgxOperandCases).subview(enc.case_first, enc.case_count)) {
    scan_items(c.item_first, c.item_count);
    f.mentions_size |= c.size != 0;
    f.mentions_count |= c.count != 0;
  }
  return f;
}

// The value of a modifier item for `op`, or false when it does not fit `width` bits.
bool modifier_value(const AgxOperand& op, AgxOperandModifier m, uint32_t width, uint32_t* out) {
  uint32_t v = 0;
  switch (m) {
    case AgxOperandModifier::Size32: v = op.size >= 32; break;
    case AgxOperandModifier::Size64: v = op.size == 64; break;
    case AgxOperandModifier::Hint: v = static_cast<uint8_t>(op.hint); break;
    case AgxOperandModifier::Cache: v = op.cache; break;
    case AgxOperandModifier::Abs: v = op.abs; break;
    case AgxOperandModifier::Neg: v = op.neg; break;
    case AgxOperandModifier::Sx: v = op.sx; break;
    case AgxOperandModifier::Zx: v = op.zx; break;
    case AgxOperandModifier::Lu: v = op.lu; break;
    case AgxOperandModifier::Count: v = op.count_field; break;
    case AgxOperandModifier::Mask: v = op.mask; break;
  }
  if (width < 32 && v >> width) [[unlikely]] return false;
  *out = v;
  return true;
}

// Tries one case. Error::None with the raw operand, or the reason the case does not fit.
AgxEncodeError try_case(const AgxOperandEncodingInfo& enc, const AgxOperandCase& c, const EncodingFacts& facts, const AgxOperand& op,
                        RawOperand* out) {
  const ArrayView<const AgxOperandItem> items(kAgxOperandItems);
  const ArrayView<const AgxOperandItem> common = items.subview(enc.common_first, enc.common_count);
  const ArrayView<const AgxOperandItem> own = items.subview(c.item_first, c.item_count);
  const ArrayView<const AgxOperandItem> lists[2] = {common, own};

  // The value item, and the size modifiers this case has.
  const AgxOperandItem* value_item = nullptr;
  bool has_size32 = false, has_size64 = false;
  for (const ArrayView<const AgxOperandItem>& list : lists) {
    for (const AgxOperandItem& item : list) {
      if (item.type == AgxItemType::Value) value_item = &item;
      if (item.type == AgxItemType::Modifier) {
        has_size32 |= static_cast<AgxOperandModifier>(item.which) == AgxOperandModifier::Size32;
        has_size64 |= static_cast<AgxOperandModifier>(item.which) == AgxOperandModifier::Size64;
      }
    }
  }
  const AgxValueKind kind = value_item ? static_cast<AgxValueKind>(value_item->which) : AgxValueKind::None;
  if (kind != op.kind) return AgxEncodeError::NoCase;

  if (facts.mentions_size && kind != AgxValueKind::None) {
    bool size_ok;
    if (c.size != 0) size_ok = op.size == c.size;
    else if (has_size64) size_ok = op.size == 16 || op.size == 32 || op.size == 64;
    else if (has_size32) size_ok = op.size == 16 || op.size == 32;
    else size_ok = op.size == 16;
    if (!size_ok) return AgxEncodeError::NoCase;
  }
  if (facts.mentions_count && op.count != (c.count != 0 ? c.count : 1)) return AgxEncodeError::NoCase;

  RawOperand raw;
  for (const ArrayView<const AgxOperandItem>& list : lists) {
    for (const AgxOperandItem& item : list) {
      const ArrayView<const AgxBitRange> ranges = ranges_of(item.range_first, item.range_count);
      const uint32_t width = ranges_width(ranges);
      uint32_t bits = 0;
      switch (item.type) {
        case AgxItemType::Fixed:
          bits = item.fixed;
          break;
        case AgxItemType::Value: {
          uint32_t v = op.value;
          if (item.shift != 0) {
            if (v & ((1u << item.shift) - 1)) return AgxEncodeError::Misaligned;
            v = item.is_signed ? static_cast<uint32_t>(static_cast<int32_t>(v) >> item.shift) : v >> item.shift;
          }
          if (item.is_signed) {
            const int32_t s = static_cast<int32_t>(v);
            const int64_t lo = -(int64_t{1} << (width - 1)), hi = (int64_t{1} << (width - 1)) - 1;
            if (s < lo || s > hi) return AgxEncodeError::Range;
            bits = width >= 32 ? v : v & ((1u << width) - 1);
          } else {
            if (width < 32 && v >> width) return AgxEncodeError::Range;
            bits = v;
          }
          break;
        }
        case AgxItemType::Modifier:
          if (!modifier_value(op, static_cast<AgxOperandModifier>(item.which), width, &bits)) return AgxEncodeError::Range;
          break;
      }
      if (!raw.put(ranges, bits)) return AgxEncodeError::Conflict;
    }
  }
  *out = raw;
  return AgxEncodeError::None;
}

AgxEncodeError encode_operand(AgxOperandEncoding encoding, const AgxOperand& op, RawOperand* out) {
  const AgxOperandEncodingInfo& enc = kAgxOperandEncodings[static_cast<uint8_t>(encoding)];
  const EncodingFacts facts = facts_of(enc);
  const ArrayView<const AgxOperandCase> cases = ArrayView<const AgxOperandCase>(kAgxOperandCases).subview(enc.case_first, enc.case_count);
  if (op.force_case >= 0) {
    if (static_cast<uint32_t>(op.force_case) >= cases.size()) [[unlikely]] return AgxEncodeError::NoCase;
    return try_case(enc, cases[static_cast<uint32_t>(op.force_case)], facts, op, out);
  }
  AgxEncodeError best = AgxEncodeError::NoCase;
  for (const AgxOperandCase& c : cases) {
    const AgxEncodeError e = try_case(enc, c, facts, op, out);
    if (e == AgxEncodeError::None) return e;
    if (best == AgxEncodeError::NoCase) best = e;   // a case that held the kind but not the value says more than one of another kind
  }
  return best;
}

[[nodiscard]] bool scatter(Bits& bits, ArrayView<const AgxBitRange> ranges, uint32_t value, uint32_t decided_mask) {
  uint32_t shift = 0;
  for (const AgxBitRange& r : ranges) {
    for (uint32_t pos = r.low; pos <= r.high; ++pos, ++shift) {
      if (shift < 32 && ((decided_mask >> shift) & 1))
        if (!bits.write(pos, (value >> shift) & 1)) [[unlikely]] return false;
    }
  }
  return true;
}

// The raw field value in operand-bit order: bit i of the result is the i-th bit of the ranges.
uint32_t to_field_order(const RawOperand& raw, uint32_t width, uint32_t* decided) {
  // An operand encoding's positions are already in operand-bit order; the field's ranges map operand bit i to instruction bit i.
  const uint32_t m = width >= 32 ? ~0u : (1u << width) - 1;
  *decided = raw.decided & m;
  return raw.value & m;
}

uint32_t popcount96(const uint64_t (&w)[2]) { return static_cast<uint32_t>(__builtin_popcountll(w[0]) + __builtin_popcountll(w[1])); }

uint32_t extract(const uint8_t* bytes, uint32_t length, ArrayView<const AgxBitRange> ranges) {
  uint32_t out = 0, shift = 0;
  for (const AgxBitRange& r : ranges)
    for (uint32_t pos = r.low; pos <= r.high; ++pos, ++shift)
      if (shift < 32 && (pos >> 3) < length) out |= static_cast<uint32_t>((bytes[pos >> 3] >> (pos & 7)) & 1) << shift;
  return out;
}

}  // namespace

const char* agx_encode_error_name(AgxEncodeError error) {
  static constexpr const char* kNames[] = {"none", "operand count", "no case for the operand", "out of range", "misaligned", "unknown field",
                                           "value not in its enumeration", "conflicting bits"};
  const uint32_t i = static_cast<uint8_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

AgxEncodeError agx_encode(AgxOp op, ArrayView<const AgxOperand> operands, ArrayView<const AgxFieldValue> fields, AgxInstruction& out,
                          int32_t* failed_operand) {
  int32_t ignored;
  int32_t& failed = failed_operand ? *failed_operand : ignored;
  failed = -1;
  if (static_cast<uint32_t>(op) >= kAgxOpCount) [[unlikely]] return AgxEncodeError::UnknownField;
  const AgxOpcodeInfo& info = kAgxOpcodes[static_cast<uint8_t>(op)];
  const ArrayView<const AgxInstructionField> layout = ArrayView<const AgxInstructionField>(kAgxInstructionFields).subview(info.field_first, info.field_count);

  Bits bits;
  for (uint32_t w = 0; w < 2; ++w) {
    bits.value[w] = info.match[w];
    bits.decided[w] = info.mask[w];
  }

  uint32_t operand_fields = 0;
  for (const AgxInstructionField& f : layout) operand_fields += f.kind == AgxFieldKind::Operand;
  if (operands.size() != operand_fields) [[unlikely]] return AgxEncodeError::OperandCount;

  // Every named field once, and only fields the instruction has.
  bool named[kAgxFieldNameCount] = {};
  for (const AgxFieldValue& v : fields) {
    const uint32_t id = static_cast<uint8_t>(v.field);
    if (id >= kAgxFieldNameCount || named[id]) [[unlikely]] return AgxEncodeError::UnknownField;
    named[id] = true;
    bool found = false;
    for (const AgxInstructionField& f : layout) found |= f.role == AgxFieldRole::Value && f.name == id;
    if (!found) [[unlikely]] return AgxEncodeError::UnknownField;
  }

  uint32_t operand_index = 0;
  const AgxInstructionField* length_field = nullptr;
  for (const AgxInstructionField& f : layout) {
    const ArrayView<const AgxBitRange> ranges = ranges_of(f.range_first, f.range_count);
    switch (f.kind) {
      case AgxFieldKind::Operand: {
        RawOperand raw;
        const AgxEncodeError e = encode_operand(static_cast<AgxOperandEncoding>(f.detail), operands[operand_index], &raw);
        if (e != AgxEncodeError::None) [[unlikely]] {
          failed = static_cast<int32_t>(operand_index);
          return e;
        }
        uint32_t decided;
        const uint32_t value = to_field_order(raw, f.width, &decided);
        if ((raw.value & raw.decided & ~decided) != 0) [[unlikely]] {   // a set bit past the field's width (exreg32 stores 8 bits in 7)
          failed = static_cast<int32_t>(operand_index);
          return AgxEncodeError::Range;
        }
        if (!scatter(bits, ranges, value, decided)) [[unlikely]] {
          failed = static_cast<int32_t>(operand_index);
          return AgxEncodeError::Conflict;
        }
        ++operand_index;
        break;
      }
      case AgxFieldKind::Length:
        length_field = &f;
        break;
      case AgxFieldKind::Int:
      case AgxFieldKind::Signed:
      case AgxFieldKind::Enum: {
        const AgxFieldValue* given = nullptr;
        for (const AgxFieldValue& v : fields)
          if (static_cast<uint8_t>(v.field) == f.name) given = &v;
        uint32_t value;
        if (given) {
          value = given->value;
        } else if (f.kind == AgxFieldKind::Enum && kAgxEnumerationDefault[f.detail] != 0) {
          value = kAgxEnumerationDefault[f.detail];
        } else {
          break;   // left as the match value has it (zero, or fixed by an alias)
        }
        if (f.kind == AgxFieldKind::Signed) {
          if (f.width < 32) {
            const int32_t s = static_cast<int32_t>(value);
            if (s < -(1 << (f.width - 1)) || s >= (1 << (f.width - 1))) [[unlikely]] return AgxEncodeError::Range;
            value &= (1u << f.width) - 1;
          }
        } else if (f.width < 32 && value >> f.width) [[unlikely]] {
          return AgxEncodeError::Range;
        }
        if (f.kind == AgxFieldKind::Enum && (value >= 256 || !((kAgxEnumerationValid[f.detail][value >> 6] >> (value & 63)) & 1))) [[unlikely]]
          return AgxEncodeError::BadEnum;
        const uint32_t decided_mask = f.width >= 32 ? ~0u : (1u << f.width) - 1;
        if (!scatter(bits, ranges, value, decided_mask)) {
          if (!given) break;   // a default the instruction fixes otherwise
          return AgxEncodeError::Conflict;
        }
        break;
      }
    }
  }

  // Short or long form.
  uint32_t length = info.long_bytes;
  bool long_form = false;
  if (length_field) {
    const uint32_t short_bits = info.short_bytes * 8u;
    bool extra = false;
    for (uint32_t pos = short_bits; pos < info.long_bytes * 8u; ++pos) extra |= Bits::bit(bits.value, pos);
    long_form = extra;
    length = extra ? info.long_bytes : info.short_bytes;
    const uint32_t pos = kAgxBitRanges[length_field->range_first].low;
    if (!bits.write(pos, extra)) [[unlikely]] return AgxEncodeError::Conflict;
  }

  AgxInstruction result;
  result.length = static_cast<uint8_t>(length);
  result.long_form = long_form;
  for (uint32_t i = 0; i < length; ++i) result.bytes[i] = static_cast<uint8_t>(bits.value[i >> 3] >> ((i & 7) * 8));
  out = result;
  return AgxEncodeError::None;
}

bool agx_decode(ArrayView<const uint8_t> code, AgxDecoded& out) {
  uint8_t bytes[kAgxMaxInstructionBytes] = {};
  const uint32_t available = code.size() < kAgxMaxInstructionBytes ? static_cast<uint32_t>(code.size()) : kAgxMaxInstructionBytes;
  for (uint32_t i = 0; i < available; ++i) bytes[i] = code[i];

  int32_t best = -1;
  uint32_t best_bits = 0, best_length = 0;
  for (uint32_t index = 0; index < kAgxOpCount; ++index) {
    const AgxOpcodeInfo& info = kAgxOpcodes[index];
    if (available < info.short_bytes) continue;
    uint32_t length = info.short_bytes;
    for (const AgxInstructionField& f : ArrayView<const AgxInstructionField>(kAgxInstructionFields).subview(info.field_first, info.field_count)) {
      if (f.kind != AgxFieldKind::Length) continue;
      const uint32_t pos = kAgxBitRanges[f.range_first].low;
      if ((bytes[pos >> 3] >> (pos & 7)) & 1) length = info.long_bytes;
    }
    if (available < length) continue;
    uint64_t mask[2] = {info.mask[0], info.mask[1]};
    const uint32_t bits = length * 8;   // keep the mask to the bytes the instruction has
    if (bits < 64) {
      mask[0] &= (1ull << bits) - 1;
      mask[1] = 0;
    } else if (bits < 128) {
      mask[1] &= bits - 64 >= 64 ? ~0ull : (1ull << (bits - 64)) - 1;
    }
    uint64_t word[2] = {};
    for (uint32_t i = 0; i < length; ++i) word[i >> 3] |= static_cast<uint64_t>(bytes[i]) << ((i & 7) * 8);
    if ((word[0] & mask[0]) != (info.match[0] & mask[0]) || (word[1] & mask[1]) != (info.match[1] & mask[1])) continue;
    const uint32_t specificity = popcount96(mask);
    if (best < 0 || specificity > best_bits) {
      best = static_cast<int32_t>(index);
      best_bits = specificity;
      best_length = length;
    }
  }
  if (best < 0) return false;

  const AgxOpcodeInfo& info = kAgxOpcodes[best];
  AgxDecoded result;
  result.op = static_cast<AgxOp>(best);
  result.length = static_cast<uint8_t>(best_length);
  result.long_form = info.short_bytes != info.long_bytes && best_length == info.long_bytes;
  result.field_count = info.field_count;
  uint32_t i = 0;
  for (const AgxInstructionField& f : ArrayView<const AgxInstructionField>(kAgxInstructionFields).subview(info.field_first, info.field_count))
    result.raw[i++] = extract(bytes, best_length, ranges_of(f.range_first, f.range_count));
  out = result;
  return true;
}

bool agx_decode_operand(AgxOperandEncoding encoding, uint32_t raw, AgxOperand& out) {
  if (static_cast<uint32_t>(encoding) >= kAgxOperandEncodingCount) [[unlikely]] return false;
  const AgxOperandEncodingInfo& enc = kAgxOperandEncodings[static_cast<uint8_t>(encoding)];
  const ArrayView<const AgxOperandItem> items(kAgxOperandItems);
  const ArrayView<const AgxOperandItem> common = items.subview(enc.common_first, enc.common_count);
  int8_t index = 0;
  for (const AgxOperandCase& c : ArrayView<const AgxOperandCase>(kAgxOperandCases).subview(enc.case_first, enc.case_count)) {
    const ArrayView<const AgxOperandItem> own = items.subview(c.item_first, c.item_count);
    const ArrayView<const AgxOperandItem> lists[2] = {common, own};
    bool matches = true;
    for (const ArrayView<const AgxOperandItem>& list : lists)
      for (const AgxOperandItem& item : list)
        if (item.type == AgxItemType::Fixed) matches &= gather(ranges_of(item.range_first, item.range_count), raw) == item.fixed;
    if (!matches) {
      ++index;
      continue;
    }
    AgxOperand op;
    op.force_case = index;
    op.size = c.size != 0 ? c.size : 16;
    op.count = c.count != 0 ? c.count : 1;
    bool size32 = false, size64 = false;
    for (const ArrayView<const AgxOperandItem>& list : lists) {
      for (const AgxOperandItem& item : list) {
        const ArrayView<const AgxBitRange> ranges = ranges_of(item.range_first, item.range_count);
        const uint32_t v = gather(ranges, raw);
        if (item.type == AgxItemType::Value) {
          op.kind = static_cast<AgxValueKind>(item.which);
          const uint32_t width = ranges_width(ranges);
          uint32_t value = v;
          if (item.is_signed && width < 32 && ((v >> (width - 1)) & 1)) value |= ~0u << width;
          op.value = value << item.shift;
        } else if (item.type == AgxItemType::Modifier) {
          switch (static_cast<AgxOperandModifier>(item.which)) {
            case AgxOperandModifier::Size32: size32 = v; break;
            case AgxOperandModifier::Size64: size64 = v; break;
            case AgxOperandModifier::Hint: op.hint = static_cast<AgxHint>(v); break;
            case AgxOperandModifier::Cache: op.cache = v; break;
            case AgxOperandModifier::Abs: op.abs = v; break;
            case AgxOperandModifier::Neg: op.neg = v; break;
            case AgxOperandModifier::Sx: op.sx = v; break;
            case AgxOperandModifier::Zx: op.zx = v; break;
            case AgxOperandModifier::Lu: op.lu = v; break;
            case AgxOperandModifier::Count: op.count_field = static_cast<uint8_t>(v); break;
            case AgxOperandModifier::Mask: op.mask = static_cast<uint8_t>(v); break;
          }
        }
      }
    }
    if (c.size == 0) op.size = size64 ? 64 : size32 ? 32 : 16;
    out = op;
    return true;
  }
  return false;
}

bool agx_decoded_field(const AgxDecoded& decoded, AgxField field, uint32_t& value) {
  const AgxOpcodeInfo& info = kAgxOpcodes[static_cast<uint8_t>(decoded.op)];
  uint32_t i = 0;
  for (const AgxInstructionField& f : ArrayView<const AgxInstructionField>(kAgxInstructionFields).subview(info.field_first, info.field_count)) {
    if (f.role == AgxFieldRole::Value && f.name == static_cast<uint8_t>(field)) {
      value = decoded.raw[i];
      return true;
    }
    ++i;
  }
  return false;
}

bool agx_operand_encoding(AgxOp op, uint32_t n, AgxOperandEncoding& out) {
  if (static_cast<uint32_t>(op) >= kAgxOpCount) [[unlikely]] return false;
  const AgxOpcodeInfo& info = kAgxOpcodes[static_cast<uint8_t>(op)];
  uint32_t seen = 0;
  for (const AgxInstructionField& f : ArrayView<const AgxInstructionField>(kAgxInstructionFields).subview(info.field_first, info.field_count)) {
    if (f.kind != AgxFieldKind::Operand) continue;
    if (seen++ == n) {
      out = static_cast<AgxOperandEncoding>(f.detail);
      return true;
    }
  }
  return false;
}

bool AgxProgramWriter::emit(AgxOp op, ArrayView<const AgxOperand> operands, ArrayView<const AgxFieldValue> fields) {
  if (!ok()) [[unlikely]] return false;
  AgxInstruction ins;
  const AgxEncodeError e = agx_encode(op, operands, fields, ins);
  if (e != AgxEncodeError::None) [[unlikely]] {
    error_ = e;
    failed_op_ = op;
    return false;
  }
  if (!code_.append(ins.view())) [[unlikely]] {
    out_of_memory_ = true;
    failed_op_ = op;
    return false;
  }
  return true;
}

bool AgxProgramWriter::jump(AgxOp op, uint32_t* site) {
  if (op != AgxOp::JmpAny && op != AgxOp::JmpNone && op != AgxOp::Call) [[unlikely]] {
    if (ok()) {
      error_ = AgxEncodeError::UnknownField;
      failed_op_ = op;
    }
    return false;
  }
  *site = offset();
  return emit(op);
}

bool AgxProgramWriter::bind(uint32_t site, uint32_t target) {
  if (!ok()) [[unlikely]] return false;
  ByteView window;
  AgxDecoded d;
  if (!code_.writable_view().try_subview(site, 6, &window) || !agx_decode(window, d) ||
      (d.op != AgxOp::JmpAny && d.op != AgxOp::JmpNone && d.op != AgxOp::Call)) [[unlikely]] {
    error_ = AgxEncodeError::Range;
    failed_op_ = AgxOp::JmpAny;
    return false;
  }
  const uint32_t relative = target - site;   // two's complement: a backward jump is negative
  for (uint32_t i = 0; i < 4; ++i) window[2 + i] = static_cast<uint8_t>(relative >> (8 * i));
  return true;
}

bool AgxProgramWriter::end() {
  if (!emit(AgxOp::Stop)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 8; ++i)
    if (!emit(AgxOp::Trap)) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::agx
