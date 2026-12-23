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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPacketCodec.hpp"

namespace hardware::vc6_v3d::cl {

namespace {

constexpr uint32_t kMaxLayoutBytes = 64;   // the longest layout (a shader state record) is 36 bytes
constexpr uint32_t kMaxFields = 64;

constexpr bool layouts_fit() {
  for (const Layout& l : kLayouts)
    if (l.bytes > kMaxLayoutBytes || l.field_count > kMaxFields) return false;
  return true;
}
static_assert(layouts_fit(), "a generated layout is larger than the staging buffers");

constexpr uint64_t low_mask(uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

// Bits [first, first + bits) of a little-endian bit stream (bit N is bit N % 8 of byte N / 8). The caller has checked the range.
uint64_t read_bits(ConstByteView bytes, uint32_t first, uint32_t bits) {
  uint64_t value = 0;
  uint32_t done = 0;
  while (done < bits) {
    const uint32_t bit = first + done;
    const uint32_t shift = bit & 7;
    const uint32_t take = (8 - shift) < (bits - done) ? (8 - shift) : (bits - done);
    const uint64_t piece = (uint64_t(bytes[bit >> 3]) >> shift) & low_mask(take);
    value |= piece << done;
    done += take;
  }
  return value;
}

// ORs `value` (already within `bits`) into the stream.
void or_bits(ByteView bytes, uint32_t first, uint32_t bits, uint64_t value) {
  uint32_t done = 0;
  while (done < bits) {
    const uint32_t bit = first + done;
    const uint32_t shift = bit & 7;
    const uint32_t take = (8 - shift) < (bits - done) ? (8 - shift) : (bits - done);
    bytes[bit >> 3] = uint8_t(bytes[bit >> 3] | (((value >> done) & low_mask(take)) << shift));
    done += take;
  }
}

bool in_enumeration(uint16_t enumeration, uint64_t raw, uint8_t mask) {
  if (enumeration >= kEnumCount) [[unlikely]] return false;
  const EnumLayout& e = kEnums[enumeration];
  for (uint32_t i = 0; i < e.count; ++i) {
    const EnumValue& v = kEnumValues[e.first + i];
    if (v.value == raw && (v.versions & mask)) return true;
  }
  return false;
}

const Layout* layout_of(uint16_t layout) { return layout < kLayoutCount ? &kLayouts[layout] : nullptr; }
const FieldLayout& field_of(const Layout& l, uint32_t field) { return kFields[l.first_field + field]; }

// The 7.1 rule of the encoding notes: log2 tile width == log2 tile height or log2 tile height + 1.
CodecError tile_ratio(uint16_t layout, ConstByteView bytes) {
  uint8_t width_field = 0, height_field = 0;
  if (layout == kTileBinningModeCfgV71) {
    width_field = tile_binning_mode_cfg_v71::kLog2TileWidth;
    height_field = tile_binning_mode_cfg_v71::kLog2TileHeight;
  } else if (layout == kTileRenderingModeCfgCommonV71) {
    width_field = tile_rendering_mode_cfg_common_v71::kLog2TileWidth;
    height_field = tile_rendering_mode_cfg_common_v71::kLog2TileHeight;
  } else {
    return CodecError::None;
  }
  const Layout& l = kLayouts[layout];
  const FieldLayout& w = field_of(l, width_field);
  const FieldLayout& h = field_of(l, height_field);
  const uint64_t lw = read_bits(bytes, w.first_bit, w.bits);
  const uint64_t lh = read_bits(bytes, h.first_bit, h.bits);
  if (lw != lh && lw != lh + 1) [[unlikely]] return CodecError::TileRatio;
  return CodecError::None;
}

}  // namespace

const char* codec_error_name(CodecError error) {
  switch (error) {
    case CodecError::None: return "none";
    case CodecError::UnsupportedVersion: return "no packet layouts for this version";
    case CodecError::NoSuchLayout: return "unknown layout";
    case CodecError::WrongVersion: return "layout not on this version";
    case CodecError::NoSuchField: return "unknown field";
    case CodecError::DuplicateField: return "field given twice";
    case CodecError::FixedField: return "sub-id given another value";
    case CodecError::OutOfRange: return "value does not fit its field";
    case CodecError::Misaligned: return "misaligned address";
    case CodecError::NotInEnumeration: return "value not in the enumeration";
    case CodecError::MissingField: return "enumerated field not given";
    case CodecError::TileRatio: return "7.1 tile width and height ratio";
    case CodecError::ShortBuffer: return "no room for the packet";
    case CodecError::Truncated: return "truncated packet";
    case CodecError::UnknownOpcode: return "unknown opcode";
    case CodecError::WrongList: return "packet not allowed in this list";
    case CodecError::BadSubId: return "no layout matches the sub-id";
    case CodecError::ReservedBits: return "reserved bits set";
  }
  return "?";
}

uint8_t version_mask(uint32_t version) {
  if (version >= 71) return kVersion71;
  if (version >= 42) return kVersion42;
  return 0;
}

uint32_t layout_bytes(uint16_t layout) {
  const Layout* l = layout_of(layout);
  return l ? l->bytes : 0;
}

CodecError encode(uint32_t version, uint16_t layout, ArrayView<const FieldValue> values, ByteView out) {
  const uint8_t mask = version_mask(version);
  if (!mask) [[unlikely]] return CodecError::UnsupportedVersion;
  const Layout* l = layout_of(layout);
  if (!l) [[unlikely]] return CodecError::NoSuchLayout;
  if (!(l->versions & mask)) [[unlikely]] return CodecError::WrongVersion;
  if (out.size() < l->bytes) [[unlikely]] return CodecError::ShortBuffer;

  uint8_t staging[kMaxLayoutBytes] = {};
  ByteView stage(staging, l->bytes);
  bool given[kMaxFields] = {};
  if (l->opcode >= 0) stage[0] = uint8_t(l->opcode);

  for (const FieldValue& v : values) {
    if (v.field >= l->field_count) [[unlikely]] return CodecError::NoSuchField;
    if (given[v.field]) [[unlikely]] return CodecError::DuplicateField;
    given[v.field] = true;
    const FieldLayout& f = field_of(*l, v.field);
    uint64_t raw = v.value;
    switch (f.kind) {
      case FieldKind::Uint:
      case FieldKind::FixedUnsigned:
        if (f.minus_one) {
          if (raw == 0) [[unlikely]] return CodecError::OutOfRange;
          raw -= 1;
        }
        if (raw > low_mask(f.bits)) [[unlikely]] return CodecError::OutOfRange;
        break;
      case FieldKind::Int:
      case FieldKind::FixedSigned: {
        const int64_t s = int64_t(raw);
        const int64_t limit = int64_t(1) << (f.bits - 1);
        if (s < -limit || s >= limit) [[unlikely]] return CodecError::OutOfRange;
        raw &= low_mask(f.bits);
        break;
      }
      case FieldKind::Bool:
        if (raw > 1) [[unlikely]] return CodecError::OutOfRange;
        break;
      case FieldKind::Address:
        if (raw > 0xFFFFFFFFull) [[unlikely]] return CodecError::OutOfRange;
        if (raw & low_mask(f.align)) [[unlikely]] return CodecError::Misaligned;
        raw >>= f.shift;
        break;
      case FieldKind::Float:
        if (raw > 0xFFFFFFFFull) [[unlikely]] return CodecError::OutOfRange;
        break;
      case FieldKind::F187:
        if (raw > 0xFFFFFFFFull) [[unlikely]] return CodecError::OutOfRange;
        raw >>= 16;   // the encoding notes allow truncating the low half
        break;
    }
    if (f.fixed && raw != f.fixed_value) [[unlikely]] return CodecError::FixedField;
    if (f.enumeration != kNoEnum && !in_enumeration(f.enumeration, raw, mask)) [[unlikely]] return CodecError::NotInEnumeration;
    or_bits(stage, f.first_bit, f.bits, raw);
  }
  for (uint32_t i = 0; i < l->field_count; ++i) {
    if (given[i]) continue;
    const FieldLayout& f = field_of(*l, i);
    if (f.fixed) {
      or_bits(stage, f.first_bit, f.bits, f.fixed_value);
    } else if (f.enumeration != kNoEnum && !in_enumeration(f.enumeration, 0, mask)) [[unlikely]] {
      return CodecError::MissingField;
    }
  }
  const CodecError ratio = tile_ratio(layout, stage);
  if (ratio != CodecError::None) [[unlikely]] return ratio;
  (void)out.copy_from(ConstByteView(stage));   // room checked above
  return CodecError::None;
}

bool field_value(uint16_t layout, ConstByteView bytes, uint8_t field, uint64_t* out) {
  const Layout* l = layout_of(layout);
  if (!l || field >= l->field_count || bytes.size() < l->bytes) [[unlikely]] return false;
  const FieldLayout& f = field_of(*l, field);
  uint64_t raw = read_bits(bytes, f.first_bit, f.bits);
  switch (f.kind) {
    case FieldKind::Int:
    case FieldKind::FixedSigned:
      if (f.bits < 64 && (raw >> (f.bits - 1)) & 1) raw |= ~low_mask(f.bits);
      break;
    case FieldKind::Address: raw <<= f.shift; break;
    case FieldKind::F187: raw <<= 16; break;
    default:
      if (f.minus_one) raw += 1;
      break;
  }
  *out = raw;
  return true;
}

CodecError check_layout(uint32_t version, uint16_t layout, ConstByteView bytes) {
  const uint8_t mask = version_mask(version);
  if (!mask) [[unlikely]] return CodecError::UnsupportedVersion;
  const Layout* l = layout_of(layout);
  if (!l) [[unlikely]] return CodecError::NoSuchLayout;
  if (!(l->versions & mask)) [[unlikely]] return CodecError::WrongVersion;
  if (bytes.size() < l->bytes) [[unlikely]] return CodecError::Truncated;
  uint8_t covered_bytes[kMaxLayoutBytes] = {};
  ByteView covered(covered_bytes, l->bytes);
  if (l->opcode >= 0) {
    if (bytes[0] != uint8_t(l->opcode)) [[unlikely]] return CodecError::UnknownOpcode;
    covered[0] = 0xFF;
  }
  for (uint32_t i = 0; i < l->field_count; ++i) {
    const FieldLayout& f = field_of(*l, i);
    or_bits(covered, f.first_bit, f.bits, low_mask(f.bits));
    const uint64_t raw = read_bits(bytes, f.first_bit, f.bits);
    if (f.fixed && raw != f.fixed_value) [[unlikely]] return CodecError::BadSubId;
    if (f.enumeration != kNoEnum && !in_enumeration(f.enumeration, raw, mask)) [[unlikely]] return CodecError::NotInEnumeration;
  }
  for (uint32_t i = 0; i < l->bytes; ++i) {
    if (bytes[i] & ~covered[i]) [[unlikely]] return CodecError::ReservedBits;
  }
  return tile_ratio(layout, bytes);
}

CodecError decode(uint32_t version, ListKind list, ConstByteView bytes, Decoded* out) {
  const uint8_t mask = version_mask(version);
  if (!mask) [[unlikely]] return CodecError::UnsupportedVersion;
  if (bytes.empty()) [[unlikely]] return CodecError::Truncated;
  const uint8_t opcode = bytes[0];
  bool any = false, listed = false;
  CodecError last = CodecError::BadSubId;
  for (uint16_t i = 0; i < kLayoutCount; ++i) {
    const Layout& l = kLayouts[i];
    if (l.opcode != int16_t(opcode) || !(l.versions & mask)) continue;
    any = true;
    if (list != ListKind::Either && l.list != ListKind::Either && l.list != list) continue;
    listed = true;
    if (bytes.size() < l.bytes) [[unlikely]] return CodecError::Truncated;
    // Several layouts share opcode 121: the one whose sub-id matches is the packet.
    bool sub_id_matches = true;
    for (uint32_t f = 0; f < l.field_count; ++f) {
      const FieldLayout& field = field_of(l, f);
      if (field.fixed && read_bits(bytes, field.first_bit, field.bits) != field.fixed_value) sub_id_matches = false;
    }
    if (!sub_id_matches) continue;
    last = check_layout(version, i, bytes);
    if (last != CodecError::None) [[unlikely]] return last;
    out->layout = i;
    out->bytes = l.bytes;
    return CodecError::None;
  }
  if (!any) [[unlikely]] return CodecError::UnknownOpcode;
  if (!listed) [[unlikely]] return CodecError::WrongList;
  return last;
}

ListCheck check_control_list(uint32_t version, ListKind list, ConstByteView bytes) {
  ListCheck result;
  uint64_t offset = 0;
  while (offset < bytes.size()) {
    Decoded d;
    const CodecError error = decode(version, list, bytes.subview(offset), &d);
    if (error != CodecError::None) [[unlikely]] {
      result.error = error;
      result.offset = offset;
      return result;
    }
    // Transform Feedback Specs is followed by its 16-bit Output Data Specs, which belong to the packet (Packets companion).
    const uint32_t trailing = trailing_bytes(d.layout, bytes.subview(offset, d.bytes));
    if (trailing > bytes.size() - offset - d.bytes) [[unlikely]] {
      result.error = CodecError::Truncated;
      result.offset = offset;
      return result;
    }
    for (uint32_t spec = 0; spec < trailing; spec += kOutputDataSpecBytes) {
      const CodecError spec_error = check_layout(version, kTransformFeedbackOutputDataSpec, bytes.subview(offset + d.bytes + spec, kOutputDataSpecBytes));
      if (spec_error != CodecError::None) [[unlikely]] {
        result.error = spec_error;
        result.offset = offset;
        return result;
      }
    }
    offset += d.bytes + trailing;
    ++result.packets;
  }
  result.offset = offset;
  return result;
}

uint32_t trailing_bytes(uint16_t layout, ConstByteView packet) {
  if (layout != kTransformFeedbackSpecs) return 0;
  uint64_t count = 0;
  if (!field_value(layout, packet, transform_feedback_specs::kNumberOf16BitOutputDataSpecsFollowing, &count)) [[unlikely]] return 0;
  return uint32_t(count) * kOutputDataSpecBytes;
}

bool Writer::emit(uint16_t layout, ArrayView<const FieldValue> values) {
  if (error_ != CodecError::None) [[unlikely]] return false;
  ByteView rest;
  const uint32_t bytes = layout_bytes(layout);
  if (!out_.try_subview(used_, out_.size() - used_, &rest)) [[unlikely]] {
    error_ = CodecError::ShortBuffer;
    failed_layout_ = layout;
    return false;
  }
  const CodecError error = encode(version_, layout, values, rest);
  if (error != CodecError::None) [[unlikely]] {
    error_ = error;
    failed_layout_ = layout;
    return false;
  }
  used_ += bytes;
  return true;
}

bool Writer::append(ConstByteView bytes) {
  if (error_ != CodecError::None) [[unlikely]] return false;
  if (bytes.size() > out_.size() - used_) [[unlikely]] {
    error_ = CodecError::ShortBuffer;
    return false;
  }
  (void)out_.subview(used_).copy_from(bytes);
  used_ += bytes.size();
  return true;
}

}  // namespace hardware::vc6_v3d::cl
