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

// Attribute buffers and instancing (docs/Hardware/Arm/MaliBifrost.md section 11, MaliBifrostAttributes): the NPOT divisor magic numbers (checked as
// a divider: ((x + E) * (numerator + 2^31)) >> (32 + r) == x / D for random and edge x over many D), the record types of plain, instanced per-vertex
// and per-instance attributes (POT, NPOT at an even index with its continuation, divisor 0), the 64-byte pointer alignment with its size and offset
// corrections, the first-index and base-instance offset rules, the zero terminator, CONSTANT attributes, texel buffer and image records, and the
// refusals (unbound buffers, wrapping, too many records, divisor overflow, offsets out of range, short views, truncation).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAttributes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace ab = desc::common::attribute_buffer;
namespace npot = desc::common::attribute_buffer_continuation_npot;
namespace at = desc::common::attribute;
namespace type = desc::common::attribute_type;

uint64_t field(ConstByteView d, const desc::DescField& f) {
  uint64_t v = 0;
  if (!desc::unpack(d, f, &v)) return ~uint64_t{0};
  return v;
}

void test_npot() {
  NpotDivisor m;
  CHECK(!npot_divisor(0, &m) && !npot_divisor(1, &m) && !npot_divisor(64, &m));
  CHECK(npot_divisor(3, &m) && m.r == 1 && m.e == 0 && m.numerator == 0x2AAAAAAB);
  srand(11);
  const uint32_t divisors[] = {3, 5, 6, 7, 9, 10, 11, 12, 13, 24, 100, 1000, 12345, 65537, 3u << 20, 0x80000001u, 0xFFFFFFFFu, 0xFFFFFFFEu, 48 * 7};
  for (uint32_t D : divisors) {
    CHECK(npot_divisor(D, &m));
    const uint64_t multiplier = uint64_t{m.numerator} + (uint64_t{1} << 31);
    bool ok = true;
    for (uint32_t i = 0; i < 20000 && ok; ++i) {
      const uint64_t x = i < 4000 ? i : i < 4010 ? 0xFFFFFFFFull - (i - 4000) : (uint64_t(rand()) << 16 ^ uint64_t(rand())) & 0xFFFFFFFF;
      const unsigned __int128 product = static_cast<unsigned __int128>(x + m.e) * multiplier;
      ok = static_cast<uint64_t>(product >> (32 + m.r)) == x / D;
    }
    if (!ok) printf("  divisor %u fails\n", D);
    CHECK(ok);
  }
}

struct Output {
  uint8_t records[32 * 16];
  uint8_t attributes[32 * 8];
  ConstByteView record(uint32_t i) const { return ConstByteView(records + i * 16, 16); }
  ConstByteView attribute(uint32_t i) const { return ConstByteView(attributes + i * 8, 8); }
};

void test_plain() {
  uint32_t fmt = 0;
  CHECK(vertex_format_word(7, static_cast<uint8_t>(graphics::VertexFormat::Float3), &fmt));
  const VertexBufferBinding buffers[2] = {{0x10000, 4096, 12}, {0x20030, 100, 16}};
  AttributeInput attrs[3];
  attrs[0] = {true, 0, fmt, 0, false, 1};
  attrs[1] = {true, 1, fmt, 4, false, 1};
  attrs[2] = {false, 0, constant_zero_format_word(7), 0, false, 1};
  AttributeDraw draw;
  Output o;
  memset(&o, 0xCD, sizeof(o));
  AttributeCounts counts;
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 2), ArrayView<const AttributeInput>(attrs, 3), draw,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(counts.buffer_records == 3 && counts.attributes == 3);
  CHECK(field(o.record(0), ab::kType) == type::k1D && field(o.record(0), ab::kPointer) == 0x10000 && field(o.record(0), ab::kStride) == 12 &&
        field(o.record(0), ab::kSizeField) == 4096);
  // 0x20030: pointer 0x20000, size + 0x30, the attribute offset + 0x30.
  CHECK(field(o.record(1), ab::kPointer) == 0x20000 && field(o.record(1), ab::kSizeField) == 100 + 0x30);
  CHECK(field(o.attribute(1), at::kBufferIndex) == 1 && field(o.attribute(1), at::kOffset) == 4 + 0x30 && field(o.attribute(1), at::kFormat) == fmt &&
        field(o.attribute(1), at::kOffsetEnable) == 1);
  // The terminator is all zero; the unbound attribute is CONSTANT.
  bool zero = true;
  for (uint32_t i = 0; i < 16; ++i) zero = zero && o.records[2 * 16 + i] == 0;
  CHECK(zero && field(o.attribute(2), at::kFormat) == constant_zero_format_word(7));
  // Nothing past the counted records is touched.
  CHECK(o.records[3 * 16] == 0xCD && o.attributes[3 * 8] == 0xCD);
  // A per-instance attribute in a draw of one instance reads element base_instance with stride 0.
  AttributeInput inst[1] = {{true, 0, fmt, 8, true, 3}};
  draw.base_instance = 5;
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(inst, 1), draw,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.record(0), ab::kType) == type::k1D && field(o.record(0), ab::kStride) == 0 && field(o.attribute(0), at::kOffset) == 8 + 5 * 12);
}

void test_instanced() {
  uint32_t fmt = 0;
  CHECK(vertex_format_word(7, static_cast<uint8_t>(graphics::VertexFormat::Float4), &fmt));
  const VertexBufferBinding buffers[1] = {{0x40000, 1 << 20, 16}};
  AttributeDraw draw;
  draw.instances = 10;
  draw.padded_vertices = padded_vertex_count(36, false);   // 36 -> 40 (5 << 3)
  CHECK(draw.padded_vertices == 40);
  AttributeInput attrs[5];
  attrs[0] = {true, 0, fmt, 0, false, 1};    // per vertex: modulus p
  attrs[1] = {true, 0, fmt, 0, true, 1};     // D = 40: NPOT, records 2, 3
  attrs[2] = {true, 0, fmt, 0, true, 0};     // divisor 0: POT, R 0, stride 0
  attrs[3] = {true, 0, fmt, 0, true, 8};     // D = 320: NPOT, records 6, 7 (index 5 skipped)
  attrs[4] = {true, 0, fmt, 0, false, 1};    // modulus again at 8
  Output o;
  AttributeCounts counts;
  CHECK(attribute_records_needed(ArrayView<const AttributeInput>(attrs, 5), draw, &counts) == AttributeError::None && counts.buffer_records == 10);
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(attrs, 5), draw,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.record(0), ab::kType) == type::k1DModulus && field(o.record(0), ab::kDivisor) == 40);
  CHECK(field(o.record(2), ab::kType) == type::k1DNPOTDivisor && field(o.attribute(1), at::kBufferIndex) == 2);
  NpotDivisor m;
  CHECK(npot_divisor(40, &m) && field(o.record(2), ab::kDivisorR) == m.r && field(o.record(2), ab::kDivisorE) == m.e);
  CHECK(field(o.record(3), npot::kType) == type::kContinuation && field(o.record(3), npot::kDivisorNumerator) == m.numerator &&
        field(o.record(3), npot::kDivisor) == 1);
  CHECK(field(o.record(4), ab::kType) == type::k1DPOTDivisor && field(o.record(4), ab::kDivisorR) == 0 && field(o.record(4), ab::kStride) == 0);
  CHECK(field(o.attribute(3), at::kBufferIndex) == 6 && field(o.record(6), ab::kType) == type::k1DNPOTDivisor && field(o.record(7), npot::kDivisor) == 8);
  bool gap_zero = true;
  for (uint32_t i = 0; i < 16; ++i) gap_zero = gap_zero && o.records[5 * 16 + i] == 0 && o.records[9 * 16 + i] == 0;
  CHECK(gap_zero && field(o.attribute(4), at::kBufferIndex) == 8);
  // POT: p = 32 instances of divisor 2: D = 64, R = 6.
  AttributeDraw pot;
  pot.instances = 4, pot.padded_vertices = 32;
  AttributeInput one[1] = {{true, 0, fmt, 0, true, 2}};
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(one, 1), pot,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.record(0), ab::kType) == type::k1DPOTDivisor && field(o.record(0), ab::kDivisorR) == 6 && field(o.record(0), ab::kStride) == 16 &&
        counts.buffer_records == 2);
  // Offsets: a first index reduces a per-instance attribute by stride x offset_start; the base instance adds base x stride (or base / d with the
  // document's rule).
  pot.offset_start = 3, pot.base_instance = 4;
  one[0].offset = 1000;
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(one, 1), pot,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.attribute(0), at::kOffset) == 1000 - 48 + 64);
  pot.divide_base_instance = true;
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(one, 1), pot,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.attribute(0), at::kOffset) == 1000 - 48 + 32);
  // A negative result is a two's-complement offset.
  one[0].offset = 0, pot.base_instance = 0;
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(one, 1), pot,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::None);
  CHECK(field(o.attribute(0), at::kOffset) == static_cast<uint32_t>(-48));
}

void test_refusals() {
  uint32_t fmt = 0;
  CHECK(vertex_format_word(6, 0, &fmt));
  const VertexBufferBinding buffers[2] = {{0x40000, 4096, 16}, {0xFFFFFFFFFFFFFF00ull, 0x200, 4}};
  Output o;
  AttributeCounts counts;
  AttributeDraw draw;
  AttributeInput a[1] = {{true, 2, fmt, 0, false, 1}};
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 2), ArrayView<const AttributeInput>(a, 1), draw,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::BadBuffer);
  a[0].buffer = 1;   // wraps
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 2), ArrayView<const AttributeInput>(a, 1), draw,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::BadBuffer);
  a[0].buffer = 0;
  AttributeDraw zero;
  zero.instances = 0;
  CHECK(attribute_records_needed(ArrayView<const AttributeInput>(a, 1), zero, &counts) == AttributeError::BadDraw);
  AttributeDraw unpadded;
  unpadded.instances = 2, unpadded.padded_vertices = 17;   // not of the shift/odd form
  CHECK(attribute_records_needed(ArrayView<const AttributeInput>(a, 1), unpadded, &counts) == AttributeError::BadDraw);
  AttributeDraw big;
  big.instances = 2, big.padded_vertices = 1u << 20;
  AttributeInput huge[1] = {{true, 0, fmt, 0, true, 1u << 13}};
  CHECK(attribute_records_needed(ArrayView<const AttributeInput>(huge, 1), big, &counts) == AttributeError::DivisorTooLarge);
  // Too many records.
  std::vector<AttributeInput> many(600, a[0]);
  CHECK(attribute_records_needed(ArrayView<const AttributeInput>(many.data(), many.size()), draw, &counts) == AttributeError::TooMany);
  // Offset out of range.
  AttributeDraw shift;
  shift.instances = 2, shift.padded_vertices = 4, shift.offset_start = 0x7FFFFFFF;
  AttributeInput far[1] = {{true, 0, fmt, 0, true, 1}};
  CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(far, 1), shift,
                                ByteView(o.records, sizeof(o.records)), ByteView(o.attributes, sizeof(o.attributes)), &counts) ==
        AttributeError::OffsetOutOfRange);
  // Every short view is refused and nothing is written.
  for (uint32_t n = 0; n < 32; ++n) {
    std::vector<uint8_t> records(n, 0xEE);
    CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(a, 1), draw,
                                  ByteView(records.data(), n), ByteView(o.attributes, sizeof(o.attributes)), &counts) == AttributeError::ShortOutput);
    bool untouched = true;
    for (uint8_t b : records) untouched = untouched && b == 0xEE;
    CHECK(untouched);
  }
  for (uint32_t n = 0; n < 8; ++n) {
    std::vector<uint8_t> attributes(n);
    CHECK(write_vertex_attributes(ArrayView<const VertexBufferBinding>(buffers, 1), ArrayView<const AttributeInput>(a, 1), draw,
                                  ByteView(o.records, sizeof(o.records)), ByteView(attributes.data(), n), &counts) == AttributeError::ShortOutput);
  }
}

void test_images() {
  uint8_t r[32];
  uint32_t adjust = 0;
  CHECK(write_texel_buffer_record(ByteView(r, 16), 0x10010, 256, 4, &adjust) == AttributeError::None && adjust == 16);
  CHECK(field(ConstByteView(r, 16), ab::kType) == type::k1D && field(ConstByteView(r, 16), ab::kPointer) == 0x10000 &&
        field(ConstByteView(r, 16), ab::kStride) == 4 && field(ConstByteView(r, 16), ab::kSizeField) == 272);
  CHECK(write_texel_buffer_record(ByteView(r, 15), 0x10000, 256, 4, &adjust) == AttributeError::ShortOutput);
  CHECK(write_texel_buffer_record(ByteView(r, 16), 0x10000, 256, 0, &adjust) == AttributeError::BadImage);
  AttributeImage image;
  image.gpu_va = 0x80000, image.size = 65536, image.bytes_per_pixel = 4, image.width = 64, image.height = 32, image.depth = 2;
  image.row_stride = 256, image.slice_stride = 8192;
  CHECK(write_image_records(ByteView(r, 32), 4, image) == AttributeError::None);
  namespace c3d = desc::common::attribute_buffer_continuation_3d;
  ConstByteView second(r + 16, 16);
  CHECK(field(ConstByteView(r, 16), ab::kType) == type::k3DLinear && field(ConstByteView(r, 16), ab::kPointer) == 0x80000 &&
        field(ConstByteView(r, 16), ab::kStride) == 4 && field(second, c3d::kType) == type::kContinuation && field(second, c3d::kSDimension) == 64 &&
        field(second, c3d::kTDimension) == 32 && field(second, c3d::kRDimension) == 2 && field(second, c3d::kRowStride) == 256 &&
        field(second, c3d::kSliceStride) == 8192);
  image.interleaved = true;
  CHECK(write_image_records(ByteView(r, 32), 4, image) == AttributeError::None && field(ConstByteView(r, 16), ab::kType) == type::k3DInterleaved);
  CHECK(write_image_records(ByteView(r, 32), 5, image) == AttributeError::BadImage);    // odd index
  CHECK(write_image_records(ByteView(r, 31), 4, image) == AttributeError::ShortOutput);
  image.gpu_va = 0x80010;
  CHECK(write_image_records(ByteView(r, 32), 4, image) == AttributeError::BadImage);
  image.gpu_va = 0x80000, image.width = 0;
  CHECK(write_image_records(ByteView(r, 32), 4, image) == AttributeError::BadImage);
}

}  // namespace

int main() {
  test_npot();
  test_plain();
  test_instanced();
  test_refusals();
  test_images();
  if (g_failed) {
    printf("MaliBifrostAttributesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostAttributesTest: all passed\n");
  return 0;
}
