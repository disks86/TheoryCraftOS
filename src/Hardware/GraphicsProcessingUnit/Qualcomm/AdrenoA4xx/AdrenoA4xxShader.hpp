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

// Shader compilation for the A4xx (docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Shaders and program state", 16; checklist U2). The instruction
// selection, register allocation and encoding are the ir3 unit's (AdrenoIr3ShaderBackend in its A4xx mode); this module adds what the family
// document asks of the compiler on top of it:
//
//   - the A4xx parameters: the ir3 chip row of the part (A418, which the ir3 table does not list, takes the A420 row: same generation and
//     parameters), checked to be generation 4 with 16-instruction units and 4-vec4 constant units;
//   - the result checked against the A4xx limits: the code a whole number of 16-instruction units (128 bytes each; the length programmed
//     covers the whole object, the trailing nops ir3 puts after the last instruction included), the constlen rounded up to
//     4 vec4 and within the stage's area of the shared constant memory (VS 66 units = 264 vec4, FS 62 units = 248 vec4), the register
//     footprints within their 6-bit fields;
//   - flat varyings: the code fetches them with bary.f like any other; the flat mode is the VPC's (AdrenoA4xxProgram programs
//     VPC_VARYING_INTERP_MODE from the inputs' ShaderLink::flat);
//   - the A420 ASTC sRGB workaround of section 16: a sample of a texture bound to an ASTC sRGB view takes its RGB from that descriptor and its
//     alpha from an extra descriptor without the SRGB bit. The program is rewritten before compilation: each such TEX/TXB/TXL writing alpha
//     becomes a sample of the extra slot into a new temporary, the original sample for RGB, and a move of the temporary's alpha. The extra
//     slots follow the program's own (slot = declared samplers + k), and `extra_source` says which texture each one repeats, so the device
//     loads astc_srgb_alpha_descriptor() and the same sampler state there;
//   - the gather workaround needs nothing here: the parsed TGSI form has no gather instruction, so no program can reach it (status file);
//   - whether the fragment shader needs pixel LOD (SP_FS_CTRL_REG0.PIXLODENABLE): it samples with an implicit LOD (TEX, TXB).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a4xx {

// The shared on-chip memories (section 11, "Layout of the shared on-chip memories").
inline constexpr uint32_t kInstructionMemoryUnits = 64;    // units of 16 instructions
inline constexpr uint32_t kVsConstantUnits = 66;           // units of 4 vec4, at offset 0
inline constexpr uint32_t kFsConstantUnits = 62;           // the rest of the 128, at offset 66
inline constexpr uint32_t kConstantMemoryUnits = kVsConstantUnits + kFsConstantUnits;
inline constexpr uint32_t kMaxFootprint = 63;              // HALF/FULLREGFOOTPRINT: 6 bits

// The ir3 parameters of an A4xx part. Empty when the ir3 table has no A4xx row for it (it then cannot compile for the part).
[[nodiscard]] Optional<adreno_ir3::ChipInfo> shader_chip(const ChipInfo& chip);

struct ShaderCompileOptions {
  uint32_t color_targets = 1;        // fragment: the render targets bound (for FS_COLOR0_WRITES_ALL_CBUFS)
  uint16_t astc_srgb_samplers = 0;   // bit s: SAMP[s] is bound to an ASTC sRGB view (the workaround is applied on A420 only)
  uint32_t max_code_bytes = 0;       // 0: no limit beyond the hardware's
};

// A compiled A4xx shader: the code and metadata of the ir3 unit, and the facts the program registers need.
class AdrenoA4xxShader {
 public:
  explicit AdrenoA4xxShader(allocators::IAllocator& allocator) : binary(allocator) {}

  gpu::ShaderBinary binary;          // code (units x 128 bytes, little-endian) and the ir3 metadata with its target words
  adreno_ir3::ChipInfo chip;         // the parameters it was compiled for
  Stage stage = Stage::Vertex;
  uint32_t units = 0;                // length of the whole object in 16-instruction units (SP_xS_LENGTH_REG, CP_LOAD_STATE4 NUM_UNIT)
  uint32_t constlen = 0;             // vec4, a multiple of 4: the constants the code reads, rounded to the upload unit
  uint8_t half_footprint = 0;        // HALF/FULLREGFOOTPRINT: the highest register used + 1
  uint8_t full_footprint = 0;
  bool four_quads = false;           // compiled for the doubled thread size (FSTHREADSIZE, SP_xS_CTRL_REG0.THREADSIZE); A4xx ir3 never is
  bool pixel_lod = false;            // fragment: samples with an implicit LOD
  uint8_t texture_slots = 0;         // sampler and texture slots the code uses, the extra ASTC slots included
  uint8_t extra_count = 0;           // the extra ASTC sRGB alpha slots, at texture_slots - extra_count + k
  uint8_t extra_source[gcn::TgsiShader::kMaxSamplers] = {};   // the texture slot each extra slot repeats without SRGB
};

// Compiles `source` for `chip` (an A4xx part of the catalog). On ShaderError::None `out` is complete; on anything else `out.binary.message`
// says why. TooLarge for a constlen beyond the stage's constant area or a footprint beyond 63; Unsupported when the ASTC workaround needs more
// sampler slots (16) or temporaries (128) than the parsed form has, or when the ir3 table has no row for the part.
[[nodiscard]] gpu::ShaderError compile_shader(allocators::IAllocator& allocator, const ChipInfo& chip, const gpu::ShaderSource& source,
                                              const ShaderCompileOptions& options, AdrenoA4xxShader& out);

// The constant area (vec4) of a stage: 264 for the vertex shader, 248 for the fragment shader (and the HS, DS and GS, which share its
// offsets), 0 for compute (its constants are not in this layout).
uint32_t constant_area_vec4(Stage stage);

// The ASTC rewrite on its own, for the tests: `program` with every alpha-writing sample of a sampler in `astc_samplers` split as above, into
// `out` (which must be empty). `extra_source`/`extra_count` receive the extra slots. Unsupported with `*message` when the slots or temporaries
// run out, OutOfMemory when memory does.
[[nodiscard]] gpu::ShaderError rewrite_astc_srgb(const gcn::TgsiShader& program, uint16_t astc_samplers, gcn::TgsiShader& out,
                                                 uint8_t (&extra_source)[gcn::TgsiShader::kMaxSamplers], uint8_t* extra_count,
                                                 const char** message);

}  // namespace hardware::adreno_a4xx
