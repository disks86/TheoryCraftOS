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

// The shader-state descriptors of a draw on the Mali CSF GPUs (docs/Hardware/Arm/MaliValhallCsf.md 11; the Descriptors companion's Shader Program,
// Local Storage, Resource, Buffer, Attribute, Sampler, Texture, Generic Plane and Null Descriptor; MaliValhallJm.md 11.2..11.4 and 11.11 for what
// the fields mean, the Valhall descriptors the CSF document shares):
//
//   - Shader Program (SPD): Stage, register allocation, the 16-bit preload mask, the binary; for fragment shaders the GL coverage bitmask type and
//     "requires helper threads"; for vertex shaders on v10/v11 the warp limit (half for the position shader, full for the varying shader; the
//     field is gone from v12).
//   - Local Storage (TSD) without thread or workgroup storage (the MaliIsa back end spills nothing and TGSI has no shared memory).
//   - Resource tables: 16-byte Resource entries, 64-byte aligned, the count padded to 4, each pointing at an array of 32-byte descriptors of one
//     kind ("contains descriptors", size = count x 32); the SRT value is the table address with the entry count in its low 6 bits.
//   - Buffer descriptors (Simple) for vertex buffers: address = buffer + offset, size = buffer size - offset (Size hi from v11).
//   - Attribute descriptors of the vertex inputs (table 1, the buffers in table 2): 1D with offset enable per vertex; per instance "1D POT
//     Divisor" with the shift ctz(divisor), or "1D NPOT Divisor" with the magic multiplier of MaliValhallJm.md 11.4 (r = floor(log2 d),
//     f0 = 2^(32 + r) + d / 2, fi = f0 / d, ff = f0 - fi x d; D = fi - 2^31, R = r, E = ff > d / 2). A step rate of 0 (every instance reads
//     element 0) is a POT divisor of 1 with stride 0.
//   - Samplers: filters (Minify / Magnify nearest), wrap modes, Mipmap Mode None (one level), comparison off (Never), "round to nearest even"
//     cleared when both filters are nearest (MaliValhallJm.md 11.11), normalized or unnormalized coordinates, the border colour bit patterns.
//   - Textures: a 32-byte Texture descriptor (2D, the Pixel Format word, identity swizzle, one level, one sample, linear so no texel
//     interleave) followed by its one Generic Plane (clump ordering Linear, clump format RAW32: four bytes a texel, the row stride and the size).
//
// Unit decisions (recorded in the status file): the Texture's own "Normalize coordinates" bit (v10..v13) is left clear and the sampler's field
// decides; the vertex formats are the 32-bit float ones the back end reads without conversion, as Pixel Format words built from the Format enum
// (R32F, RG32F, RGB32F with order RGB1, RGBA32F with RGBA: MaliValhallJm.Formats.md, whose Format names the CSF enums share).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kResourceDescriptorBytes = 32;   // every descriptor a resource table points at
inline constexpr uint32_t kResourceEntryBytes = 16;
inline constexpr uint32_t kResourceTableAlignment = 64;
inline constexpr uint32_t kLocalStorageBytes = 32;
inline constexpr uint32_t kLocalStorageAlignment = 64;
// The resource tables of the MaliIsa conventions (MaliValhallJm.md 11.3, Mesa's Gallium driver): table 61 (the IDVS buffers) is the hardware's.
inline constexpr uint32_t kTableAttribute = 1, kTableAttributeBuffer = 2, kTableSampler = 3, kTableTexture = 4;
inline constexpr uint32_t kMaxResourceTableEntries = 60;   // the 6-bit count of the SRT value, padded to 4

// ---- Shader Program ----

enum class ShaderStage : uint8_t { Compute, Fragment, Vertex };
enum class WarpLimit : uint8_t { Full, Half };
struct ShaderProgramDesc {
  ShaderStage stage = ShaderStage::Fragment;
  uint64_t binary = 0;                 // 16-byte aligned code address
  uint32_t register_allocation = 0;    // 0: 64 registers per thread, 2: 32
  uint32_t preload_mask = 0;           // bit n: r(48 + n)
  bool helper_threads = false;         // fragment: needs derivatives (texture lookups)
  WarpLimit warp_limit = WarpLimit::Full;   // vertex, v10/v11 only
};
// One 32-byte SPD at `memory`. InvalidArgument for a bad binary, allocation or mask; Unsupported for an architecture without the layout.
[[nodiscard]] Status encode_shader_program(uint32_t arch, const ShaderProgramDesc& program, ByteView memory);

// ---- Local Storage ----

// The Local Storage descriptor of a shader with no stack and no workgroup memory.
[[nodiscard]] Status encode_local_storage(uint32_t arch, ByteView memory);

// ---- Resource tables ----

struct ResourceEntry {
  uint64_t va = 0;       // the descriptor array (32-byte aligned); 0 with count 0: a null entry
  uint32_t count = 0;    // descriptors in it
};
// Writes the table (entries in table-number order, `entries.size()` tables, padded to a multiple of 4 with null entries) into `arena` and returns
// the SRT value (address | entry count). InvalidArgument for no entries, more than kMaxResourceTableEntries, an entry with a count but no array, a
// misaligned array or one past 2^56; OutOfMemory when the arena is full.
[[nodiscard]] Status encode_resource_table(uint32_t arch, ArrayView<const ResourceEntry> entries, DescriptorArena& arena, uint64_t* srt_value);

// ---- Buffers, attributes ----

[[nodiscard]] Status encode_null_descriptor(uint32_t arch, ByteView memory);
// A Simple Buffer of `bytes` at `va` (non-zero both; v10 takes 32-bit sizes only).
[[nodiscard]] Status encode_buffer(uint32_t arch, uint64_t va, uint64_t bytes, ByteView memory);

enum class VertexFormat : uint8_t { Float1, Float2, Float3, Float4 };
// The Pixel Format word of a vertex format; -1 when the architecture's enums lack it.
int64_t vertex_pixel_format(VertexFormat format, uint32_t arch);

struct NpotDivisor {
  uint32_t r = 0, d = 0;
  bool e = false;
};
// The NPOT divisor fields for `divisor` (2 or more, not a power of two). False otherwise.
[[nodiscard]] bool npot_divisor(uint32_t divisor, NpotDivisor* out);

struct AttributeDesc {
  VertexFormat format = VertexFormat::Float4;
  uint32_t buffer_index = 0;     // the Buffer in table 2
  uint32_t offset = 0;           // bytes into each element (below 2^31)
  uint32_t stride = 0;
  bool per_instance = false;
  uint32_t divisor = 1;          // per instance: the step rate (0: every instance reads element 0)
};
[[nodiscard]] Status encode_attribute(uint32_t arch, const AttributeDesc& attribute, ByteView memory);

// ---- Samplers, textures ----

enum class WrapMode : uint8_t { Repeat, ClampToEdge, ClampToBorder, MirroredRepeat, MirroredClampToEdge };
struct SamplerState {
  bool linear_min = false, linear_mag = false;
  WrapMode wrap_s = WrapMode::ClampToEdge, wrap_t = WrapMode::ClampToEdge, wrap_r = WrapMode::ClampToEdge;
  bool normalized = true;
  uint32_t border[4] = {};       // the border colour R, G, B, A as IEEE-754 single bit patterns
};
[[nodiscard]] Status encode_sampler(uint32_t arch, const SamplerState& sampler, ByteView memory);

struct TextureDesc {
  ColorFormat format = ColorFormat::R8G8B8A8Unorm;
  uint32_t width = 0, height = 0;    // 1..65536
  uint64_t va = 0;                   // the first texel (64-byte aligned)
  uint32_t row_stride = 0;           // bytes, at least width x 4, a multiple of 16
};
// The Texture descriptor at `texture` (32 bytes) and its Generic Plane at `plane` (32 bytes, GPU address `plane_va`, 32-byte aligned).
[[nodiscard]] Status encode_texture(uint32_t arch, const TextureDesc& desc, ByteView texture, ByteView plane, uint64_t plane_va);

}  // namespace hardware::mali_csf
