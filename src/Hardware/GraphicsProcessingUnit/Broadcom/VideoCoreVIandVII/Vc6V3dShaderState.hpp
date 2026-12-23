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

// The shader state a draw points at (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 11.5 and 11.6, the Packets companion's structures):
// the GL Shader State Record (4.2, 7.1, and the 7.1 Draw Index variant that rev 10 and later always use), one Attribute Record per vertex
// attribute, the optional geometry-shader prefix (Geometry Shader State Record, Tessellation/Geometry Common Params, two Shader Params records),
// the 4.2 default attribute values, and the VPM segment sizes and VCM cache size with GFXH-1744 and GFXH-930/1602 (section 16).
//
// The records are plain memory the BCL's GL Shader State packet points at; nothing here touches the device. The caller places the result at a
// 32-byte aligned GPU address (the packet's address field holds bits 31:5).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dPacketCodec.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc6_v3d {

// Section 11.6: a VPM sector is 16 lanes x 4 bytes x 8 rows; a segment holds one 16-vertex batch of `size` sectors.
inline constexpr uint32_t kVpmSectorBytes = 512;
inline constexpr uint32_t kVpmWordsPerSector = 8;     // words per vertex one sector holds
inline constexpr uint32_t kMaxSegmentSectors = 15;    // the 4-bit segment size fields
inline constexpr uint32_t kVcmMinBatches = 2, kVcmMaxBatches = 4;   // GFXH-1744: 1 is unreliable
inline constexpr uint32_t kMaxAttributes = 31;        // the 5-bit "number of attribute arrays" field
inline constexpr uint32_t kShaderStateAlignment = 32; // the GL Shader State packet's address holds bits 31:5
inline constexpr uint32_t kDefaultAttributeBytes = 16;   // 4.2: one vec4 per attribute

// One shader of the record: code (8-byte aligned), uniform stream (4-byte aligned), and its flags.
struct ShaderStage {
  uint32_t code_address = 0;
  uint32_t uniforms_address = 0;
  bool four_thread = false;          // "4-way threadable"
  bool single_segment = false;       // "start in final thread section"
  bool propagate_nans = false;
};

// The attribute record's "Type" field (Packets companion).
enum class AttributeType : uint8_t { HalfFloat = 1, Float = 2, Fixed = 3, Byte = 4, Short = 5, Int = 6, Int2_10_10_10 = 7 };

struct VertexAttribute {
  uint32_t address = 0;
  uint32_t stride = 0;
  uint32_t max_index = 0;            // the highest vertex index the buffer holds (the hardware's bounds limit)
  uint32_t instance_divisor = 0;     // 16 bits; 0 = per vertex
  AttributeType type = AttributeType::Float;
  uint8_t components = 4;            // 1 .. 4
  bool normalized = false;
  bool is_signed = false;
  bool read_as_int = false;
  uint8_t vs_reads = 0;              // components the vertex shader reads (0 .. 4)
  uint8_t cs_reads = 0;              // components the coordinate shader reads (0 .. 4)
};

// What the vertex and coordinate shaders read besides attributes (each adds one input word, section 11.6).
struct BuiltinReads {
  bool vertex_id = false;
  bool instance_id = false;
  bool base_instance = false;
  bool draw_index = false;           // 7.1 Draw Index record only (no VPM word: delivered by the record)
  bool base_vertex = false;          // 7.1 Draw Index record only
};

// The geometry-shader prefix (11.5). Its VPM sizing is the caller's: section 11.6 says Mesa fits the VS and GS outputs by lowering the GS SIMD
// width but gives no formula (Open gaps). Each params record is given as the field values of Tessellation/Geometry Shader Params.
struct GeometryStage {
  ShaderStage bin;
  ShaderStage render;
  uint32_t instances = 1;            // 1 .. 32 (stored as given: the 5-bit field)
  uint32_t output_format = 0;        // 0 points, 1 line strip, 2 triangle strip
  ArrayView<const cl::FieldValue> params[2];   // the two Shader Params records in the order they follow the common params
};

struct ShaderStateInput {
  ShaderStage coordinate, vertex, fragment;
  VertexAttribute attributes[kMaxAttributes];
  uint32_t attribute_count = 0;
  uint32_t vs_output_words = 0;      // words per vertex the vertex shader writes (section 11.6 layout)
  uint32_t cs_output_words = 0;      // words per vertex the coordinate shader writes
  BuiltinReads vs, cs;
  uint32_t fragment_varyings = 0;    // 8 bits
  bool clipping = false;
  bool point_size_in_vertex_data = false;
  bool fragment_writes_z = false;    // also when the fragment shader discards or writes the sample mask (11.5)
  bool early_z_off = false;          // "turn off early-z test"
  bool sample_rate_shading = false;
  bool real_pixel_centre_w = false;
  bool reads_primitive_id = false;   // "any shader reads hardware-written Primitive ID"
  bool insert_primitive_id = false;  // "insert Primitive ID as first varying to fragment shader"
  bool scoreboard_wait_on_first_switch = false;
  bool disable_implicit_point_line_varyings = false;
  bool no_prim_pack = false;
  bool turn_off_scoreboard = false;
  bool never_defer_fep_depth_writes = false;   // 7.1
  uint32_t default_attributes_address = 0;     // 4.2: required, 16-byte vec4 per attribute (fill_default_attributes)
  uint32_t dummy_attribute_address = 0;        // 4.x GFXH-930/1602: the buffer a dummy attribute reads when there is no attribute
  const GeometryStage* geometry = nullptr;     // GL Shader State including GS
};

struct VpmConfig {
  uint32_t cs_input = 0, cs_output = 0, vs_input = 0, vs_output = 0;   // segment sizes in sectors as written to the record
  bool separate = false;             // 4.2 "has separate input and output VPM blocks" (Mesa: shared)
  uint32_t min_input_segments = 1;   // "min ... input segments required in play"
  uint32_t min_output_extra = 0;     // "min ... output segments required in play in addition to VCM cache size"
  uint32_t vcm_binning = 0;          // VCM Cache Size packet: 16-vertex batches for binning (coordinate shader)
  uint32_t vcm_rendering = 0;        // and for rendering (vertex shader)
};

enum class ShaderStateError : uint8_t {
  None,
  UnsupportedVersion,   // not 4.2 or 7.1
  BadVpm,               // no VPM size
  TooManyAttributes,
  BadAttribute,         // components, reads or divisor out of range
  NoAttributeBuffer,    // GFXH-930/1602 needs a dummy attribute and no dummy address was given
  NoDefaultAttributes,  // 4.2 without a default attribute address
  SegmentTooLarge,      // more than 15 sectors per vertex batch
  Misaligned,           // a code or uniform address, or the output buffer's GPU address
  ShortBuffer,
  BadGeometry,
  Encode,               // the codec refused a value (see codec_error)
};
const char* shader_state_error_name(ShaderStateError error);

// Section 11.6 without geometry shaders. `attributes` is the list after apply_attribute_workaround.
[[nodiscard]] ShaderStateError vpm_config(uint32_t version, uint32_t vpm_bytes, ArrayView<const VertexAttribute> attributes, uint32_t vs_output_words,
                                          uint32_t cs_output_words, const BuiltinReads& vs, const BuiltinReads& cs, VpmConfig* out);

// GFXH-930/1602 (4.x): the coordinate and vertex shaders must each read at least one attribute. With no attribute at all a dummy (one float the
// shaders ignore, stride 0, from `dummy_address`) is appended; when the attributes exist but a shader reads none of them, the first attribute is
// read by it (one component). Returns false when a dummy is needed and `dummy_address` is 0 or there is no room. 7.1 is left unchanged.
[[nodiscard]] bool apply_attribute_workaround(uint32_t version, VertexAttribute* attributes, uint32_t* count, uint32_t capacity, uint32_t dummy_address);

// The 4.2 default attribute values: one vec4 (0, 0, 0, 1) per attribute, 1 as 1.0f or as integer 1 for read_as_int attributes.
[[nodiscard]] bool fill_default_attributes(ArrayView<const VertexAttribute> attributes, ByteView out);

struct ShaderStateResult {
  uint16_t record_layout = 0;        // the GL Shader State Record variant used
  uint16_t packet_layout = 0;        // cl::kGlShaderState or cl::kGlShaderStateIncludingGs
  uint32_t bytes = 0;                // everything written
  uint32_t record_offset = 0;        // of the GL record within the output (after the geometry prefix)
  uint32_t attribute_count = 0;      // the packet's "number of attribute arrays" (after GFXH-930/1602)
  VpmConfig vpm;
  cl::CodecError codec_error = cl::CodecError::None;
};

// Writes [geometry prefix] GL record, attribute records into `out`, which the GPU sees at `gpu_address` (32-byte aligned). `draw_index_record` is
// Vc6V3dFeatures::draw_index_record (7.1 rev 10 and later). Nothing is promised about `out` on failure.
[[nodiscard]] ShaderStateError encode_shader_state(uint32_t version, bool draw_index_record, uint32_t vpm_bytes, const ShaderStateInput& input,
                                                   uint32_t gpu_address, ByteView out, ShaderStateResult* result);

// The bytes encode_shader_state needs for `attribute_count` attributes (before the workaround, which can add one).
constexpr uint32_t shader_state_bytes(uint32_t version, uint32_t attribute_count, bool geometry) {
  return (geometry ? 16u + 4u + 8u + 8u : 0u) + (version >= 71 ? 32u : 36u) + 16u * (attribute_count + 1);
}

}  // namespace hardware::vc6_v3d
