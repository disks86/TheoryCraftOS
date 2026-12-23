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

// Attribute buffers and instancing (docs/Hardware/Arm/MaliBifrost.md section 11 "Attribute buffers and instancing"): the 16-byte Attribute Buffer
// records and 8-byte Attribute records a Draw points at, for plain, instanced per-vertex (1D Modulus by the padded vertex count) and per-instance
// attributes (1D POT Divisor, or 1D NPOT Divisor with its continuation record and magic numbers), the 64-byte pointer alignment, the offset
// corrections for a first index and a base instance, the all-zero record that stops the prefetcher, CONSTANT attributes for inputs nothing is bound
// to, and the records of texel buffers and images read through the attribute path.
//
//   AttributeDraw draw{instances, padded_vertex_count(vertices, idvs), first_index, base_instance};
//   AttributeCounts counts;
//   if (attribute_records_needed(attributes, draw, &counts) != AttributeError::None) ...
//   ... allocate counts.buffer_records x 16 and counts.attributes x 8 bytes (32-byte aligned) ...
//   if (write_vertex_attributes(buffers, attributes, draw, records, attribute_view, &counts) != AttributeError::None) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kAttributeBufferRecordBytes = 16;
inline constexpr uint32_t kAttributeRecordBytes = 8;
inline constexpr uint32_t kAttributePointerAlignment = 64;
inline constexpr uint32_t kMaxAttributeBufferRecords = 512;   // the 9-bit Buffer index

// A vertex buffer as the draw binds it.
struct VertexBufferBinding {
  uint64_t gpu_va = 0;     // start of the data the attributes' offsets count from (any alignment)
  uint32_t size = 0;       // bytes readable from gpu_va
  uint32_t stride = 0;     // bytes from one element to the next
};

// One input of the vertex shader.
struct AttributeInput {
  bool bound = true;          // false: the shader reads it but nothing is bound (CONSTANT, reads 0)
  uint32_t buffer = 0;        // which VertexBufferBinding
  uint32_t format_word = 0;   // the pixel format word (vertex_format_word)
  uint32_t offset = 0;        // bytes from the element start
  bool per_instance = false;
  uint32_t divisor = 1;       // a per-instance attribute steps every `divisor` instances (0: every instance reads the first element)
};

struct AttributeDraw {
  uint32_t instances = 1;
  uint32_t padded_vertices = 0;   // p: padded_vertex_count of the draw (instanced draws)
  uint32_t offset_start = 0;      // the Draw's Offset start (the first index or vertex)
  uint32_t base_instance = 0;
  // How the base instance moves a per-instance attribute: false (the graphics interface) by base_instance elements, true (the document's rule,
  // Mesa's OpenGL) by base_instance / divisor elements.
  bool divide_base_instance = false;
};

struct AttributeCounts {
  uint32_t buffer_records = 0;    // records written, the zero terminator included
  uint32_t attributes = 0;
};

enum class AttributeError : uint8_t {
  None,
  BadBuffer,         // an attribute names a buffer that is not bound, or a buffer's address plus size wraps
  BadDraw,           // no instances, or an instanced draw without a padded vertex count of the shift/odd form
  TooMany,           // more records than the 9-bit buffer index reaches
  DivisorTooLarge,   // p x divisor does not fit 32 bits
  OffsetOutOfRange,  // an attribute offset after the corrections does not fit the signed 32-bit field
  ShortOutput,       // the record or attribute views are too short
  BadImage,          // an image or texel buffer whose size, stride or index cannot be encoded
};
const char* attribute_error_name(AttributeError error);

// The records the attributes need: one per attribute (two for an NPOT divisor, at an even index), plus the terminator.
[[nodiscard]] AttributeError attribute_records_needed(ArrayView<const AttributeInput> attributes, const AttributeDraw& draw, AttributeCounts* out);
// Writes the Attribute Buffer records into `records` and the Attribute records into `attribute_out` (both zeroed first over the counted size).
[[nodiscard]] AttributeError write_vertex_attributes(ArrayView<const VertexBufferBinding> buffers, ArrayView<const AttributeInput> attributes,
                                                     const AttributeDraw& draw, ByteView records, ByteView attribute_out, AttributeCounts* out);

// The NPOT divisor magic numbers of D = p x d (section 11): r = floor(log2(D)), numerator = floor((2^(32+r) + floor(D/2)) / D) - 2^31, E = 1 when the
// remainder exceeds floor(D/2). False for D below 2 or a power of two (they take the POT form).
struct NpotDivisor {
  uint32_t r = 0;
  uint32_t numerator = 0;
  uint32_t e = 0;
};
[[nodiscard]] bool npot_divisor(uint32_t divisor, NpotDivisor* out);

// A texel buffer read through the attribute path: one 1D record (stride the texel size). The pointer is aligned down to 64 bytes like a vertex
// buffer's; *offset_adjust is what the Attribute record reading it must add to its offset.
[[nodiscard]] AttributeError write_texel_buffer_record(ByteView record, uint64_t gpu_va, uint32_t size, uint32_t texel_bytes, uint32_t* offset_adjust);
// An image read through the attribute path: a 3D Linear (or 3D Interleaved for u-interleaved images) record and its 3D continuation, 32 bytes at an
// even record index. `bytes_per_pixel` is the stride; row and slice strides as the image layout gives them; the image starts 64-byte aligned.
struct AttributeImage {
  uint64_t gpu_va = 0;
  uint32_t size = 0;
  uint32_t bytes_per_pixel = 0;
  uint32_t width = 1, height = 1, depth = 1;
  uint32_t row_stride = 0, slice_stride = 0;
  bool interleaved = false;
};
[[nodiscard]] AttributeError write_image_records(ByteView two_records, uint32_t record_index, const AttributeImage& image);

}  // namespace hardware::mali_bifrost
