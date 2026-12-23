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

// Vertex attributes, varyings and instancing (docs/Hardware/Arm/MaliMidgard.md 11.3 and 11.4; Descriptors companion "Attribute",
// "Attribute Buffer", "Attribute Buffer Continuation NPOT", "Attribute Vertex ID", "Attribute Instance ID"): the 8-byte attribute records,
// the 16-byte buffer records with the 64-byte alignment rule, the buffer types of instanced draws (modulus, POT and NPOT divisors with the
// magic numerator), the gl_VertexID and gl_InstanceID records, the fragment shader's special inputs, and the varying, position and point-size
// buffers. Pure encoders: each checks its input and writes nothing on a refusal.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::attributes {

inline constexpr uint32_t kRecordWords = desc::Attribute::kBytes / 4;          // 2
inline constexpr uint32_t kBufferWords = desc::AttributeBuffer::kBytes / 4;    // 4
inline constexpr uint32_t kMaxBufferIndex = (1u << 9) - 1;                     // the record's 9-bit buffer index
inline constexpr uint32_t kBufferPointerAlignment = 64;                        // the low 6 bits of a buffer record hold its type
inline constexpr uint32_t kPositionStride = 16;                                // fp32 vec4 per vertex (11.4)
inline constexpr uint32_t kPointSizeStride = 2;                                // fp16 per vertex

// --- Attribute (and varying) record: buffer index, 22-bit pixel format word, signed byte offset; Offset enable is always 1.
struct Record {
  uint32_t buffer_index = 0;
  uint32_t format = 0;        // formats::format_word(); 22 bits
  int32_t offset = 0;
};
[[nodiscard]] bool encode_record(Words words, const Record& record);   // 2 words

// --- A buffer whose start is not 64-byte aligned is described from the aligned-down address; the remainder is added to the attribute offset
// and to the size (11.3).
struct AlignedBuffer {
  uint64_t pointer = 0;       // 64-byte aligned
  uint32_t size = 0;          // the size grown by the remainder
  uint32_t offset_adjust = 0; // add to every attribute offset that reads the buffer
};
[[nodiscard]] Optional<AlignedBuffer> align_buffer(uint64_t address, uint32_t size);

// How an attribute buffer advances (11.3).
enum class Rate : uint8_t { kPerVertex, kPerInstance };

struct Buffer {
  uint64_t address = 0;       // any alignment (align_buffer() is applied)
  uint32_t stride = 0;
  uint32_t size = 0;
  Rate rate = Rate::kPerVertex;
  uint32_t divisor = 1;       // per-instance data: the API divisor; 0 gives every instance the same element (stride 0)
};

// What encode_buffer() wrote.
struct BufferEncoding {
  uint32_t records = 0;       // 1, or 2 with an NPOT continuation
  uint32_t offset_adjust = 0; // add to the offsets of the attributes that read this buffer
};

// The NPOT divisor of 11.3 for d = hw divisor: r = floor(log2 d), the magic numerator and the rounding flag E.
struct NpotDivisor {
  uint32_t r = 0;
  uint32_t numerator = 0;
  uint32_t e = 0;
};
[[nodiscard]] Optional<NpotDivisor> npot_divisor(uint32_t d);   // d >= 2, not a power of two

// Writes the buffer record(s) of `buffer` for a draw with `padded_count` (draw::padded_vertex_count; 0 or `instanced` false: not instanced) at
// array index `index` (a record with a continuation must sit at an even index). `words` must hold 8 words when an NPOT record may result.
//   - not instanced: type 1D; a per-instance buffer gets stride 0
//   - instanced, per vertex: type 1D modulus, Divisor = padded_count (padded encoding)
//   - instanced, per instance, padded_count x divisor a power of two: 1D POT divisor, Divisor R = log2 of it
//   - instanced, per instance, otherwise: 1D NPOT divisor + a continuation holding the numerator and the API divisor
[[nodiscard]] bool encode_buffer(Words words, uint32_t index, const Buffer& buffer, bool instanced, uint32_t padded_count, BufferEncoding* out);

// The gl_VertexID and gl_InstanceID records (11.3), 4 words each.
[[nodiscard]] bool encode_vertex_id(Words words, bool instanced, uint32_t padded_count, int32_t offset = 0);
[[nodiscard]] bool encode_instance_id(Words words, bool instanced, uint32_t padded_count, int32_t offset = 0);

// The fragment shader's special inputs: a varying-buffer record whose low byte is an Attribute Special value (11.3).
enum class SpecialInput : uint8_t { kPointCoord, kFrontFacing, kFragCoord };
[[nodiscard]] bool encode_special_input(Words words, SpecialInput input, bool point_origin_lower_left = false);

// --- Varyings (11.4): the vertex job's outputs and the tiler job's fragment inputs use the same buffers. The unit gives every varying a buffer
// of its own (type 1D, stride = the varying's size), so no varying needs a layout rule the document does not give. Position and point size are
// separate buffers of fp32 vec4 (16-byte stride) and fp16 (2-byte stride).
// Bytes of a varying buffer of `stride` for `vertices` (padded count x instances for instanced draws); empty when it overflows 32 bits.
[[nodiscard]] Optional<uint32_t> varying_buffer_bytes(uint32_t vertices, uint32_t stride);
// A varying (or position, or point-size) buffer record: type 1D over a 64-byte aligned buffer.
[[nodiscard]] bool encode_varying_buffer(Words words, uint64_t address, uint32_t stride, uint32_t size);

}  // namespace hardware::mali_midgard::attributes
