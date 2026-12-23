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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardAttributes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMath.hpp"

namespace hardware::mali_midgard::attributes {

namespace A = desc::Attribute;
namespace B = desc::AttributeBuffer;
namespace AT = desc::enums::AttributeType;
namespace AS = desc::enums::AttributeSpecial;

namespace {

constexpr uint64_t kVaLimit = uint64_t{1} << 48;

bool store(Words words, const uint32_t* w, uint32_t count) {
  if (words.size() < count) [[unlikely]] return false;
  return words.first(count).copy_from(ConstWords(w, count));
}

}  // namespace

bool encode_record(Words words, const Record& r) {
  if (r.buffer_index > kMaxBufferIndex || r.format >= (1u << 22)) [[unlikely]] return false;
  uint32_t w[kRecordWords] = {};
  Words v(w, kRecordWords);
  bool ok = pack(v, A::kBufferIndex, r.buffer_index);
  ok &= pack(v, A::kOffsetEnable, 1);
  ok &= pack(v, A::kFormat, r.format);
  ok &= pack_signed(v, A::kOffset, r.offset);
  if (!ok) [[unlikely]] return false;
  return store(words, w, kRecordWords);
}

Optional<AlignedBuffer> align_buffer(uint64_t address, uint32_t size) {
  if (address >= kVaLimit) [[unlikely]] return {};
  const uint32_t remainder = static_cast<uint32_t>(address & (kBufferPointerAlignment - 1));
  if (size > 0xFFFF'FFFFu - remainder) [[unlikely]] return {};
  AlignedBuffer out;
  out.pointer = address - remainder;
  out.size = size + remainder;
  out.offset_adjust = remainder;
  return out;
}

Optional<NpotDivisor> npot_divisor(uint32_t d) {
  if (d < 3 || math::is_pow2(d)) [[unlikely]] return {};
  const uint32_t r = math::floor_log2(d);
  const uint64_t f0 = (uint64_t{1} << (32 + r)) + d / 2;
  const uint64_t fi = f0 / d;
  const uint64_t ff = f0 - fi * d;
  NpotDivisor out;
  out.r = r;
  out.numerator = static_cast<uint32_t>(fi - (uint64_t{1} << 31));
  out.e = ff > d / 2 ? 1 : 0;
  return out;
}

bool encode_buffer(Words words, uint32_t index, const Buffer& buffer, bool instanced, uint32_t padded_count, BufferEncoding* out) {
  const Optional<AlignedBuffer> aligned = align_buffer(buffer.address, buffer.size);
  if (!aligned.has_value() || buffer.address == 0) [[unlikely]] return false;
  instanced = instanced && padded_count != 0;
  uint32_t w[2 * kBufferWords] = {};
  Words v(w, 2 * kBufferWords);
  uint32_t records = 1;
  uint32_t type = AT::k1d;
  uint32_t stride = buffer.stride;
  bool ok = true;
  if (!instanced) {
    if (buffer.rate == Rate::kPerInstance) stride = 0;
  } else if (buffer.rate == Rate::kPerVertex) {
    const Optional<uint8_t> divisor = draw::encode_padded(padded_count);
    if (!divisor.has_value()) [[unlikely]] return false;
    type = AT::k1dModulus;
    ok &= pack(v, B::kDivisor, divisor.value());
  } else if (buffer.divisor == 0) {
    stride = 0;   // every instance reads element 0
  } else {
    const uint64_t hw_divisor = uint64_t{padded_count} * buffer.divisor;
    if (hw_divisor > 0xFFFF'FFFFu) [[unlikely]] return false;
    if (math::is_pow2(hw_divisor)) {
      type = AT::k1dPotDivisor;
      ok &= pack(v, B::kDivisorR, math::floor_log2(hw_divisor));
    } else {
      const Optional<NpotDivisor> npot = npot_divisor(static_cast<uint32_t>(hw_divisor));
      if (!npot.has_value() || (index & 1) != 0 || index + 1 > kMaxBufferIndex) [[unlikely]] return false;
      type = AT::k1dNpotDivisor;
      ok &= pack(v, B::kDivisorR, npot.value().r);
      ok &= pack(v, B::kDivisorE, npot.value().e);
      Words cont = v.subview(kBufferWords, kBufferWords);
      ok &= pack(cont, desc::AttributeBufferContinuationNpot::kType, AT::kContinuation);
      ok &= pack(cont, desc::AttributeBufferContinuationNpot::kDivisorNumerator, npot.value().numerator);
      ok &= pack(cont, desc::AttributeBufferContinuationNpot::kDivisor, buffer.divisor);
      records = 2;
    }
  }
  if (index > kMaxBufferIndex || words.size() < records * kBufferWords) [[unlikely]] return false;
  ok &= pack(v, B::kType, type);
  ok &= pack(v, B::kPointer, aligned.value().pointer >> 6);
  ok &= pack(v, B::kStride, stride);
  ok &= pack(v, B::kSize, aligned.value().size);
  if (!ok) [[unlikely]] return false;
  if (!store(words, w, records * kBufferWords)) [[unlikely]] return false;
  out->records = records;
  out->offset_adjust = aligned.value().offset_adjust;
  return true;
}

bool encode_vertex_id(Words words, bool instanced, uint32_t padded_count, int32_t offset) {
  namespace V = desc::AttributeVertexId;
  uint32_t w[kBufferWords] = {};
  Words v(w, kBufferWords);
  uint32_t r = 0x1F, p = 4;
  if (instanced && padded_count != 0) {
    if (!draw::encode_padded(padded_count).has_value()) [[unlikely]] return false;
    r = static_cast<uint32_t>(__builtin_ctz(padded_count));
    p = padded_count >> (r + 1);
  }
  bool ok = pack(v, V::kType, AS::kVertexId);
  ok &= pack(v, V::kDivisorR, r);
  ok &= pack(v, V::kDivisorP, p);
  ok &= pack_signed(v, V::kOffset, offset);
  if (!ok) [[unlikely]] return false;
  return store(words, w, kBufferWords);
}

bool encode_instance_id(Words words, bool instanced, uint32_t padded_count, int32_t offset) {
  namespace N = desc::AttributeInstanceId;
  uint32_t w[kBufferWords] = {};
  Words v(w, kBufferWords);
  uint32_t r = 0x1F, e = 1, p = 0x7FFF'FFFF;   // always yields 0
  if (instanced && padded_count > 1) {
    if (math::is_pow2(padded_count)) {
      r = static_cast<uint32_t>(__builtin_ctz(padded_count)) - 1;
      e = 0;
      p = 0;
    } else {
      const Optional<NpotDivisor> npot = npot_divisor(padded_count);
      if (!npot.has_value()) [[unlikely]] return false;
      r = npot.value().r;
      e = npot.value().e;
      p = npot.value().numerator;
    }
  }
  bool ok = pack(v, N::kType, AS::kInstanceId);
  ok &= pack(v, N::kDivisorR, r);
  ok &= pack(v, N::kDivisorE, e);
  ok &= pack(v, N::kDivisorP, p);
  ok &= pack_signed(v, N::kOffset, offset);
  if (!ok) [[unlikely]] return false;
  return store(words, w, kBufferWords);
}

bool encode_special_input(Words words, SpecialInput input, bool point_origin_lower_left) {
  uint32_t w[kBufferWords] = {};
  Words v(w, kBufferWords);
  uint32_t special = AS::kFragCoord;
  if (input == SpecialInput::kPointCoord) special = point_origin_lower_left ? AS::kPointCoordMaxY : AS::kPointCoordMinY;
  else if (input == SpecialInput::kFrontFacing) special = AS::kFrontFacing;
  if (!pack(v, B::kSpecial, special)) [[unlikely]] return false;
  return store(words, w, kBufferWords);
}

Optional<uint32_t> varying_buffer_bytes(uint32_t vertices, uint32_t stride) {
  const uint64_t bytes = uint64_t{vertices} * stride;
  if (bytes == 0 || bytes > 0xFFFF'FFFFu) [[unlikely]] return {};
  return static_cast<uint32_t>(bytes);
}

bool encode_varying_buffer(Words words, uint64_t address, uint32_t stride, uint32_t size) {
  if (address == 0 || (address & (kBufferPointerAlignment - 1)) != 0 || address >= kVaLimit || stride == 0) [[unlikely]] return false;
  uint32_t w[kBufferWords] = {};
  Words v(w, kBufferWords);
  bool ok = pack(v, B::kType, AT::k1d);
  ok &= pack(v, B::kPointer, address >> 6);
  ok &= pack(v, B::kStride, stride);
  ok &= pack(v, B::kSize, size);
  if (!ok) [[unlikely]] return false;
  return store(words, w, kBufferWords);
}

}  // namespace hardware::mali_midgard::attributes
