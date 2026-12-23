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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAttributes.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace ab = desc::common::attribute_buffer;
namespace npot = desc::common::attribute_buffer_continuation_npot;
namespace c3d = desc::common::attribute_buffer_continuation_3d;
namespace at = desc::common::attribute;
namespace type = desc::common::attribute_type;

constexpr bool is_pot(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t floor_log2(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }

// How an attribute's buffer record looks for this draw.
enum class Kind : uint8_t { Plain, Modulus, Pot, Npot };
struct Plan {
  Kind kind = Kind::Plain;
  uint64_t divisor = 0;   // D = p x d for Pot / Npot; p for Modulus
};

bool plan_of(const AttributeInput& a, const AttributeDraw& draw, Plan* out) {
  Plan plan;
  if (draw.instances > 1) {
    if (!a.per_instance) {
      plan.kind = Kind::Modulus;
      plan.divisor = draw.padded_vertices;
    } else {
      plan.divisor = uint64_t{draw.padded_vertices} * a.divisor;
      if (plan.divisor > UINT32_MAX) [[unlikely]] return false;
      plan.kind = plan.divisor == 0 || is_pot(plan.divisor) ? Kind::Pot : Kind::Npot;
    }
  }
  *out = plan;
  return true;
}

}  // namespace

const char* attribute_error_name(AttributeError error) {
  switch (error) {
    case AttributeError::None: return "none";
    case AttributeError::BadBuffer: return "bad buffer";
    case AttributeError::BadDraw: return "bad draw";
    case AttributeError::TooMany: return "too many records";
    case AttributeError::DivisorTooLarge: return "divisor too large";
    case AttributeError::OffsetOutOfRange: return "offset out of range";
    case AttributeError::ShortOutput: return "short output";
    case AttributeError::BadImage: return "bad image";
  }
  return "?";
}

bool npot_divisor(uint32_t divisor, NpotDivisor* out) {
  if (divisor < 2 || is_pot(divisor)) [[unlikely]] return false;
  const uint32_t r = floor_log2(divisor);
  const uint64_t half = divisor / 2;
  const uint64_t f0 = (uint64_t{1} << (32 + r)) + half;   // (r <= 31: at most 2^63 + 2^31)
  const uint64_t q = f0 / divisor;
  const uint64_t rem = f0 - q * divisor;
  NpotDivisor result;
  result.r = r;
  result.numerator = static_cast<uint32_t>(q - (uint64_t{1} << 31));   // q lies in (2^31, 2^32]
  result.e = rem > half ? 1u : 0u;
  *out = result;
  return true;
}

AttributeError attribute_records_needed(ArrayView<const AttributeInput> attributes, const AttributeDraw& draw, AttributeCounts* out) {
  if (draw.instances == 0) [[unlikely]] return AttributeError::BadDraw;
  uint32_t dummy = 0;
  if (draw.instances > 1 && !desc::encode_padded(draw.padded_vertices, &dummy)) [[unlikely]] return AttributeError::BadDraw;
  uint64_t records = 0;
  for (const AttributeInput& a : attributes) {
    if (!a.bound) continue;
    Plan plan;
    if (!plan_of(a, draw, &plan)) [[unlikely]] return AttributeError::DivisorTooLarge;
    if (plan.kind == Kind::Npot) records = ((records + 1) & ~uint64_t{1}) + 2;   // two records from an even index
    else records += 1;
  }
  records += 1;   // the all-zero record that stops the attribute prefetcher
  if (records > kMaxAttributeBufferRecords || attributes.size() > kMaxAttributeBufferRecords) [[unlikely]] return AttributeError::TooMany;
  out->buffer_records = static_cast<uint32_t>(records);
  out->attributes = static_cast<uint32_t>(attributes.size());
  return AttributeError::None;
}

AttributeError write_vertex_attributes(ArrayView<const VertexBufferBinding> buffers, ArrayView<const AttributeInput> attributes,
                                       const AttributeDraw& draw, ByteView records, ByteView attribute_out, AttributeCounts* out) {
  AttributeCounts counts;
  const AttributeError need = attribute_records_needed(attributes, draw, &counts);
  if (need != AttributeError::None) [[unlikely]] return need;
  const uint64_t record_bytes = uint64_t{counts.buffer_records} * kAttributeBufferRecordBytes;
  const uint64_t attribute_bytes = uint64_t{counts.attributes} * kAttributeRecordBytes;
  if (records.size() < record_bytes || attribute_out.size() < attribute_bytes) [[unlikely]] return AttributeError::ShortOutput;
  // Every buffer an attribute reads must be bound and not wrap; checked before anything is written.
  for (const AttributeInput& a : attributes) {
    if (!a.bound) continue;
    if (a.buffer >= buffers.size()) [[unlikely]] return AttributeError::BadBuffer;
    const VertexBufferBinding& b = buffers[a.buffer];
    if (b.gpu_va > UINT64_MAX - b.size || uint64_t{b.size} + (b.gpu_va & 63) > UINT32_MAX) [[unlikely]] return AttributeError::BadBuffer;
  }
  ByteView record_area = records.first(record_bytes);
  ByteView attribute_area = attribute_out.first(attribute_bytes);
  record_area.fill(0);
  attribute_area.fill(0);

  const bool instanced = draw.instances > 1;
  uint32_t next = 0;
  for (uint32_t i = 0; i < attributes.size(); ++i) {
    const AttributeInput& a = attributes[i];
    ByteView attribute = attribute_area.subview(uint64_t{i} * kAttributeRecordBytes, kAttributeRecordBytes);
    if (!a.bound) {
      // CONSTANT with swizzle 0000: reads zero; the buffer index is not followed.
      if (!desc::pack(attribute, at::kFormat, a.format_word) || !desc::pack(attribute, at::kOffsetEnable, 1)) [[unlikely]]
        return AttributeError::ShortOutput;
      continue;
    }
    const VertexBufferBinding& b = buffers[a.buffer];
    Plan plan;
    (void)plan_of(a, draw, &plan);   // (checked by attribute_records_needed)
    if (plan.kind == Kind::Npot) next = (next + 1) & ~1u;
    const uint32_t index = next;
    ByteView record = record_area.subview(uint64_t{index} * kAttributeBufferRecordBytes, kAttributeBufferRecordBytes);
    const uint32_t misalign = static_cast<uint32_t>(b.gpu_va & 63);
    const uint64_t pointer = b.gpu_va - misalign;
    // Strides: a per-instance attribute of a single-instance draw, and one that every instance reads the same element of, stay on element 0.
    const bool fixed_element = a.per_instance && (!instanced || a.divisor == 0);
    const uint32_t stride = fixed_element ? 0 : b.stride;

    // The offset: the misalignment of the pointer, then the per-instance corrections.
    int64_t offset = int64_t{a.offset} + misalign;
    if (a.per_instance) {
      if (instanced && a.divisor != 0 && draw.offset_start != 0) offset -= int64_t{b.stride} * draw.offset_start;
      // The element of the first instance: the base instance itself (the graphics interface: first_instance + n / step_rate), or
      // base_instance / d with divide_base_instance (Mesa's rule for OpenGL). A divisor of 0 reads the base instance's element throughout.
      const uint64_t base = draw.divide_base_instance && a.divisor != 0 ? uint64_t{draw.base_instance} / a.divisor : draw.base_instance;
      const uint64_t moved = base * b.stride;   // (both below 2^32: no wrap)
      if (moved > uint64_t{UINT32_MAX}) [[unlikely]] return AttributeError::OffsetOutOfRange;
      offset += static_cast<int64_t>(moved);
    }
    if (offset < INT32_MIN || offset > INT32_MAX) [[unlikely]] return AttributeError::OffsetOutOfRange;

    bool ok = desc::pack(record, ab::kPointer, pointer) && desc::pack(record, ab::kStride, stride) &&
              desc::pack(record, ab::kSizeField, uint64_t{b.size} + misalign);
    switch (plan.kind) {
      case Kind::Plain: ok = ok && desc::pack(record, ab::kType, type::k1D); break;
      case Kind::Modulus: ok = ok && desc::pack(record, ab::kType, type::k1DModulus) && desc::pack(record, ab::kDivisor, plan.divisor); break;
      case Kind::Pot:
        ok = ok && desc::pack(record, ab::kType, type::k1DPOTDivisor) &&
             desc::pack(record, ab::kDivisorR, plan.divisor ? floor_log2(plan.divisor) : 0);
        break;
      case Kind::Npot: {
        NpotDivisor magic;
        ok = ok && npot_divisor(static_cast<uint32_t>(plan.divisor), &magic) && desc::pack(record, ab::kType, type::k1DNPOTDivisor) &&
             desc::pack(record, ab::kDivisorR, magic.r) && desc::pack(record, ab::kDivisorE, magic.e);
        ByteView continuation = record_area.subview(uint64_t{index + 1} * kAttributeBufferRecordBytes, kAttributeBufferRecordBytes);
        ok = ok && desc::pack(continuation, npot::kType, type::kContinuation) && desc::pack(continuation, npot::kDivisorNumerator, magic.numerator) &&
             desc::pack(continuation, npot::kDivisor, a.divisor);
        break;
      }
    }
    if (!ok) [[unlikely]] return AttributeError::ShortOutput;
    next = index + (plan.kind == Kind::Npot ? 2 : 1);
    if (!desc::pack(attribute, at::kBufferIndex, index) || !desc::pack(attribute, at::kOffsetEnable, 1) ||
        !desc::pack(attribute, at::kFormat, a.format_word) || !desc::pack(attribute, at::kOffset, static_cast<uint32_t>(static_cast<int32_t>(offset))))
      [[unlikely]]
      return AttributeError::ShortOutput;
  }
  // records[next .. ] stay zero: the terminator.
  out->buffer_records = counts.buffer_records;
  out->attributes = counts.attributes;
  return AttributeError::None;
}

AttributeError write_texel_buffer_record(ByteView record, uint64_t gpu_va, uint32_t size, uint32_t texel_bytes, uint32_t* offset_adjust) {
  if (record.size() < kAttributeBufferRecordBytes) [[unlikely]] return AttributeError::ShortOutput;
  const uint32_t misalign = static_cast<uint32_t>(gpu_va & 63);
  if (texel_bytes == 0 || gpu_va > UINT64_MAX - size || uint64_t{size} + misalign > UINT32_MAX) [[unlikely]] return AttributeError::BadImage;
  uint8_t staging[kAttributeBufferRecordBytes] = {};
  ByteView out(staging, sizeof(staging));
  if (!desc::pack(out, ab::kType, type::k1D) || !desc::pack(out, ab::kPointer, gpu_va - misalign) || !desc::pack(out, ab::kStride, texel_bytes) ||
      !desc::pack(out, ab::kSizeField, uint64_t{size} + misalign)) [[unlikely]]
    return AttributeError::BadImage;
  if (!record.first(kAttributeBufferRecordBytes).copy_from(ConstByteView(staging, sizeof(staging)))) [[unlikely]] return AttributeError::ShortOutput;
  *offset_adjust = misalign;
  return AttributeError::None;
}

AttributeError write_image_records(ByteView two_records, uint32_t record_index, const AttributeImage& image) {
  if (two_records.size() < 2 * kAttributeBufferRecordBytes) [[unlikely]] return AttributeError::ShortOutput;
  if ((record_index & 1) != 0 || record_index + 1 >= kMaxAttributeBufferRecords) [[unlikely]] return AttributeError::BadImage;
  if ((image.gpu_va & (kAttributePointerAlignment - 1)) != 0 || image.bytes_per_pixel == 0 || image.width == 0 || image.height == 0 || image.depth == 0 ||
      image.width > 65536 || image.height > 65536 || image.depth > 65536) [[unlikely]]
    return AttributeError::BadImage;
  uint8_t staging[2 * kAttributeBufferRecordBytes] = {};
  ByteView first(staging, kAttributeBufferRecordBytes);
  ByteView second(staging + kAttributeBufferRecordBytes, kAttributeBufferRecordBytes);
  const bool ok = desc::pack(first, ab::kType, image.interleaved ? type::k3DInterleaved : type::k3DLinear) && desc::pack(first, ab::kPointer, image.gpu_va) &&
                  desc::pack(first, ab::kStride, image.bytes_per_pixel) && desc::pack(first, ab::kSizeField, image.size) &&
                  desc::pack(second, c3d::kType, type::kContinuation) && desc::pack(second, c3d::kSDimension, image.width) &&
                  desc::pack(second, c3d::kTDimension, image.height) && desc::pack(second, c3d::kRDimension, image.depth) &&
                  desc::pack(second, c3d::kRowStride, image.row_stride) && desc::pack(second, c3d::kSliceStride, image.slice_stride);
  if (!ok) [[unlikely]] return AttributeError::BadImage;
  if (!two_records.first(sizeof(staging)).copy_from(ConstByteView(staging, sizeof(staging)))) [[unlikely]] return AttributeError::ShortOutput;
  return AttributeError::None;
}

}  // namespace hardware::mali_bifrost
