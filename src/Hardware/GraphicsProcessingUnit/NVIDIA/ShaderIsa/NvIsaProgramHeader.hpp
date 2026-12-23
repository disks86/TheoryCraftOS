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

// The shader program header (SPH) that precedes every graphics program from Fermi on (docs/Hardware/Nvidia/ShaderIsa.md 11.1, 9, 11.2, 11.3;
// every field in ShaderIsa.ProgramHeader.md, generated into NvIsaSphFields.hpp). A compiler describes what the program does; this file turns
// that into header words with the rules NAK follows:
//
//   - version 3 (20 words) before SM 7.3, version 4 (32 words) from SM 7.3; type 2 for pixel programs, type 1 for the rest;
//   - the power and permission bits (DOES_GLOBAL_STORE, DOES_LOAD_OR_STORE, DOES_FP64, KILLS_PIXELS) set whenever the program may need them,
//     because a clear bit silently drops the instructions (16); the version 3 positions of the load/store and FP64 bits are written in version
//     4 headers too, as NAK does;
//   - the local memory low size rounded to 16 bytes, the high size 0 (9); the CRS size from the nesting depth (version 3, before Volta);
//   - the per-patch attribute count in PER_PATCH_ATTRIBUTE_COUNT and in the nibbles at 127:124 and 151:148 (merged, not overwritten);
//   - IMAP/OMAP bits from attribute addresses (one bit per 32-bit component, the 2-bit interpolation mode for pixel inputs); a tessellation
//     evaluation program always gets the OMAP bits of the tessellation coordinate (or the hardware reports an SPH error).
//
// Compute programs have no header (their parameters are in the QMD); NV50 has none either (3D-class methods).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

enum class ShaderStage : uint8_t { Vertex, TessellationControl, TessellationEvaluation, Geometry, Fragment, Compute, Task, Mesh };

// The interpolation of a pixel input component (SPH PixelImap values).
enum class PixelInput : uint8_t { Unused = 0, Constant = 1, Perspective = 2, ScreenLinear = 3 };

// One bit per 32-bit attribute word of the per-vertex attribute space a[] (addresses 0x000-0x3fc, 11.2).
class AttributeWords {
 public:
  static constexpr uint32_t kWords = 256;
  // False (nothing set) for an address beyond 0x3fc or not a multiple of 4.
  [[nodiscard]] bool add(uint32_t address) {
    if (address > 0x3fc || (address & 3) != 0) [[unlikely]] return false;
    bits_[address / 256] |= uint64_t{1} << ((address / 4) % 64);
    return true;
  }
  [[nodiscard]] bool add_range(uint32_t address, uint32_t words) {
    for (uint32_t i = 0; i < words; ++i)
      if (!add(address + 4 * i)) [[unlikely]] return false;
    return true;
  }
  bool has(uint32_t word) const { return word < kWords && ((bits_[word / 64] >> (word % 64)) & 1) != 0; }
  bool empty() const { return (bits_[0] | bits_[1] | bits_[2] | bits_[3]) == 0; }

 private:
  uint64_t bits_[4] = {0, 0, 0, 0};
};

// Fixed attribute addresses (11.2).
namespace attr {
inline constexpr uint32_t kVprsTableIndex = 0x05c, kPrimitiveId = 0x060, kLayer = 0x064, kViewportIndex = 0x068, kPointSize = 0x06c;
inline constexpr uint32_t kPosition = 0x070, kGeneric = 0x080, kGenericEnd = 0x280, kColor = 0x280, kClipDistance = 0x2c0;
inline constexpr uint32_t kPointSprite = 0x2e0, kFogCoordinate = 0x2e8, kTessCoord = 0x2f0, kInstanceId = 0x2f8, kVertexId = 0x2fc;
inline constexpr uint32_t kViewportMask = 0x3a0, kBarycentricNoPerspective = 0x3a8, kBarycentricPerspective = 0x3b4, kFrontFace = 0x3fc;
// The per-patch space (ALD.P / AST.P; no map bits).
inline constexpr uint32_t kPatchTessLevelOuter = 0x000, kPatchTessLevelInner = 0x010, kPatchGeneric = 0x020;
inline constexpr uint32_t generic(uint32_t index, uint32_t component) { return kGeneric + index * 16 + component * 4; }
}  // namespace attr

struct ProgramHeaderDesc {
  ShaderStage stage = ShaderStage::Vertex;
  bool mesh_after_task = false;       // a mesh program preceded by a task stage takes the tessellation shader type
  // Permission and power bits.
  bool kills_pixels = false;          // pixel: may discard (also: reads the depth/stencil attachment in the same pass)
  bool global_access = false;         // loads or stores global memory (DOES_LOAD_OR_STORE)
  bool global_store = false;          // stores, atomics or SUST to global memory (DOES_GLOBAL_STORE)
  bool fp64 = false;                  // uses double precision (DOES_FP64)
  // Memory (9).
  uint32_t local_memory_bytes = 0;    // per thread, before rounding
  uint32_t crs_depth = 0;             // maximum reconvergence nesting (Fermi to Pascal)
  // Stage parameters.
  uint8_t stream_out_mask = 0;        // geometry: transform-feedback streams written
  uint8_t threads_per_input_primitive = 0;   // geometry invocations, or the tessellation-control output patch size
  uint8_t output_topology = 0;        // geometry: 1 point list, 6 line strip, 7 triangle strip
  uint16_t max_output_vertices = 0;   // geometry: 1-1024
  uint32_t per_patch_words = 0;       // tessellation control: highest per-patch store end address / 4
  bool geometry_passthrough = false;  // bit 24
  bool isbe_space_sharing = false;    // vertex: no attribute load can follow an attribute store on any path (bit 25)
  // Attribute usage.
  AttributeWords inputs;              // VTG: per-vertex attributes read (ALD, ISBERD)
  AttributeWords outputs;             // VTG: per-vertex attributes written (AST, ISBEWR)
  AttributeWords stores;              // attribute words written with AST/ISBEWR, for the STORE_REQ range (outputs read back)
  PixelInput pixel_inputs[AttributeWords::kWords] = {};   // pixel: per attribute word
  AttributeWords pixel_per_vertex;    // pixel, version 4: generic components read per vertex (barycentric)
  uint32_t color_outputs = 0;         // pixel: 4 bits (R, G, B, A) per render target 0-7
  bool writes_sample_mask = false, writes_depth = false;
  bool reads_interlock_ticket = false, uses_inner_coverage = false;   // pixel, version 4
};

enum class HeaderError : uint8_t { None, NoHeader, BadStage, BadAttribute, TooLarge, BufferTooSmall };

// The header words of `desc` for `generation` into `out` (20 or 32 words; `*words` says how many). A compute program and NV50 give
// HeaderError::NoHeader and 0 words. Errors: an attribute no map covers for this stage and version (front/back colours, system values D on
// version 3), a value wider than its field, a local memory size beyond 24 bits, a CRS size beyond 1 MiB.
[[nodiscard]] HeaderError build_program_header(const Generation& generation, const ProgramHeaderDesc& desc, ArrayView<uint32_t> out, uint32_t* words);

// The geometry header a mesh program with per-primitive outputs gets in addition (11.1): type 1, SASS version 1, passthrough, no streams,
// one thread per input primitive, point list, one output vertex, the per-primitive outputs as its OMAP.
[[nodiscard]] HeaderError build_mesh_geometry_header(const Generation& generation, const AttributeWords& primitive_outputs, ArrayView<uint32_t> out,
                                                     uint32_t* words);

// The CRS spill size NAK gives a nesting depth (9): 0 up to 16, 1024 up to 32, else (depth + 32) * 16 rounded up to 512.
uint32_t crs_bytes_for_depth(uint32_t depth);
// The header size in bytes (0x50 version 3, 0x80 version 4, 0 without a header).
uint32_t program_header_bytes(const Generation& generation, ShaderStage stage);

}  // namespace hardware::nv_isa
