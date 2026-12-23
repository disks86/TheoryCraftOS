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

// The interface between a shader and the fixed-function stages around it (docs/Hardware/Nvidia/ShaderIsa.md 11.2-11.4):
//
//   - the attribute address space a[] that ALD, AST, IPA and the SPH maps index, as functions from a semantic to a byte address and back;
//   - the GPRs a pixel program leaves its outputs in at EXIT (11.3);
//   - the interpolation and sample modes of IPA and where each generation keeps them, as the link-time fixups rewrite them (11.4), the
//     select-predicate bit of SELP that codegen flips at upload, and the NV50 alpha-test condition.
//
// The fixups work on code that is already encoded: they replace a field in place (the instruction words as they are in memory), which is
// what a driver does when a pipeline state changes a mode without recompiling.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// --- 11.2 attribute addresses ------------------------------------------------------------------------------------------------------------

// The per-vertex attributes a compiler names (the per-patch space is separate, below). Unknown is what attribute_at() gives for an address
// the table does not name (system values A at 0x000-0x058, the fixed-function colours at 0x280-0x2bc, the gaps).
enum class VertexAttribute : uint8_t {
  Unknown,
  VprsTableIndex,             // 0x05c
  PrimitiveId,                // 0x060
  Layer,                      // 0x064
  ViewportIndex,              // 0x068
  PointSize,                  // 0x06c
  Position,                   // 0x070-0x07c, components x, y, z, w
  Generic,                    // 0x080 + 16 * index (0-31) + 4 * component
  ClipDistance,               // 0x2c0 + 4 * index (0-7)
  PointSpriteCoordinate,      // 0x2e0 s, 0x2e4 t
  FogCoordinate,              // 0x2e8
  TessellationCoordinate,     // 0x2f0 u, 0x2f4 v
  InstanceId,                 // 0x2f8
  VertexId,                   // 0x2fc
  ViewportMask,               // 0x3a0
  BarycentricNoPerspective,   // 0x3a8-0x3b0, components 0-2
  BarycentricPerspective,     // 0x3b4-0x3bc, components 0-2
  FrontFace,                  // 0x3fc
};

enum class PatchAttribute : uint8_t {
  Unknown,
  TessLevelOuter,   // 0x000-0x00c: left, right, bottom, top (component 0-3)
  TessLevelInner,   // 0x010 U, 0x014 V (component 0-1)
  Generic,          // 0x020 + 16 * index + 4 * component
};

inline constexpr uint32_t kGenericAttributes = 32;
inline constexpr uint32_t kClipDistances = 8;
// Per-patch generics: the SPH's PER_PATCH_ATTRIBUTE_COUNT is 8 bits of 32-bit words counted from address 0, so the space ends at 0x3fc.
inline constexpr uint32_t kPatchSpaceEnd = 0x400;
inline constexpr uint32_t kPatchGenerics = (kPatchSpaceEnd - 0x020) / 16;   // 62

// The byte address of `component` of `attribute` (with `index` for the arrays: generics, clip distances). False for an index or component
// the attribute does not have (a scalar has only component 0).
[[nodiscard]] bool vertex_attribute_address(VertexAttribute attribute, uint32_t index, uint32_t component, uint32_t* out);
[[nodiscard]] bool patch_attribute_address(PatchAttribute attribute, uint32_t index, uint32_t component, uint32_t* out);

struct AttributeLocation {
  VertexAttribute attribute = VertexAttribute::Unknown;
  uint8_t index = 0;
  uint8_t component = 0;
};
struct PatchLocation {
  PatchAttribute attribute = PatchAttribute::Unknown;
  uint8_t index = 0;
  uint8_t component = 0;
};
// The attribute an address names (the inverse of the functions above). Unknown for an address no row names, beyond the space or not a
// multiple of 4.
AttributeLocation vertex_attribute_at(uint32_t address);
PatchLocation patch_attribute_at(uint32_t address);

// --- 11.3 pixel outputs --------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kColorTargets = 8;
inline constexpr uint8_t kNoOutputRegister = 0xff;

// NAK's output addresses for a pixel program: 16n for colour target n (component c at 16n + 4c), 0x80 sample mask, 0x84 depth.
inline constexpr uint32_t kPixelOutputSampleMask = 0x80, kPixelOutputDepth = 0x84;

struct PixelOutputLayout {
  uint8_t color[kColorTargets] = {kNoOutputRegister, kNoOutputRegister, kNoOutputRegister, kNoOutputRegister,
                                  kNoOutputRegister, kNoOutputRegister, kNoOutputRegister, kNoOutputRegister};   // first of R, G, B, A
  uint8_t sample_mask = kNoOutputRegister;   // also reserved (value ignored) when depth is written without the mask
  uint8_t depth = kNoOutputRegister;
  uint8_t registers = 0;                     // R0 to registers - 1 hold outputs
};

// The registers in order from R0: 4 per target whose OMAP bits are non-zero (`target_mask` bit n), then the sample mask register if it is
// written or depth is, then depth. False for a mask wider than 8 targets.
[[nodiscard]] bool pixel_output_layout(uint32_t target_mask, bool writes_sample_mask, bool writes_depth, PixelOutputLayout* out);
// The GPR of NAK's output address (16n + 4c, 0x80, 0x84) in `layout`. False when that output is not part of the layout.
[[nodiscard]] bool pixel_output_register(const PixelOutputLayout& layout, uint32_t address, uint8_t* out);

// --- 11.4 interpolation ------------------------------------------------------------------------------------------------------------------

// Codegen's encodings, which its link-time fixups rewrite.
enum class InterpolationMode : uint8_t { Linear = 0, Perspective = 1, Flat = 2, ScreenColor = 3 };
enum class SampleMode : uint8_t { Default = 0, Centroid = 1, Offset = 2, SampleId = 3 };

// The fields of an encoded IPA per generation. NV50 has only a per-sample flag (bit 48 long, bit 24 short); SM 2.x/3.0 one 4-bit value
// `mode | sample << 2` at 9:6; SM 3.2 and SM 5.x separate fields; SM 7.x sample 77:76 and interpolation 79:78 with their own values
// (no sample-id mode). The offset register operand (63 or 255 = none) exists from SM 2.x to 5.x.
struct InterpolationFields {
  bool combined = false;          // SM 2.x/3.0: the 4-bit value at `mode_bit`
  uint8_t mode_bit = 0, mode_width = 0;
  uint8_t sample_bit = 0, sample_width = 0;
  uint8_t register_bit = 0, register_width = 0;   // width 0: no register operand
  uint8_t no_register = 0;
};
[[nodiscard]] bool interpolation_fields(const Generation& generation, InterpolationFields* out);

// The values the fields take on a generation: on SM 7.x linear and perspective are both 0 (pass), flat 1, screen colour 2, and the sample
// modes default 0, centroid 1, offset 2. False for a combination the generation cannot express (sample id on SM 7.x; anything but the
// per-sample flag on NV50).
[[nodiscard]] bool interpolation_values(const Generation& generation, InterpolationMode mode, SampleMode sample, uint32_t* mode_value,
                                        uint32_t* sample_value);

// Rewrites the interpolation and sample mode of an encoded IPA in place. `instruction` is the instruction as 64-bit words (one before
// Volta, two from Volta). False (nothing changed) for a generation, mode or view size that does not fit. NV50: use nv50_set_per_sample.
[[nodiscard]] bool patch_interpolation(const Generation& generation, ArrayView<uint64_t> instruction, InterpolationMode mode, SampleMode sample);
// Rewrites the offset register operand (SM 2.x to 5.x; `reg` = kNoRegister for none, encoded as 63 or 255).
[[nodiscard]] bool patch_interpolation_register(const Generation& generation, ArrayView<uint64_t> instruction, uint8_t reg);
// NV50: the per-sample flag of an interpolation instruction, bit 48 of the long form or bit 24 of the short form (a short instruction is
// the low 32 bits of the word).
[[nodiscard]] bool nv50_set_per_sample(uint64_t& instruction, bool long_form, bool per_sample);

// The bit codegen flips in an encoded SELP to switch between the per-sample and the per-pixel path or between MSAA and non-MSAA: 52 (SM
// 2.x, 3.0), 45 (SM 3.2), 42 (SM 5.x), 90 (SM 7.x). False for NV50.
[[nodiscard]] bool selp_select_predicate_bit(const Generation& generation, uint32_t* bit);
[[nodiscard]] bool flip_selp_select_predicate(const Generation& generation, ArrayView<uint64_t> instruction);
// NV50 alpha test: the condition code of the SET instruction at bits 50:46.
inline constexpr uint32_t kNv50AlphaConditionBit = 46;
[[nodiscard]] bool nv50_set_alpha_condition(uint64_t& instruction, Nv50Condition condition);

}  // namespace hardware::nv_isa
