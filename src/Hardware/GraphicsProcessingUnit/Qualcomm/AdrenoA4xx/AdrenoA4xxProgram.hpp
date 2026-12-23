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

// The program state of A4xx rendering (docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Shaders and program state"; checklist U3):
//
//   - the layout of the shared instruction memory (64 units of 16 instructions: VS at 0, FS at the top; when both do not fit, the FS stays
//     inside first, then the VS, else neither, and a stage outside runs from SP_xS_OBJ_START with INSTRLENGTH 0) and of the shared constant
//     memory (VS 66 units at 0, FS the other 62 at 66; HS, DS and GS take the FS offsets), with SP_INSTR_CACHE_CTRL;
//   - the private memory sizes (one buffer for all stages: per-fiber size in 512-byte units, x 256 fibers per SP, x the SP count);
//   - the VS-to-FS varying linkage (SP_VS_OUT, SP_VS_VPC_DST, the r0.x completion every A3xx-A5xx needs) and the VPC interpolation and
//     point-sprite replacement modes;
//   - the program registers in the order of the section (steps 1-16), for the normal and the binning pass.
//
// The shaders come from AdrenoA4xxShader (the ir3 conventions of AdrenoIr3Compiler.hpp: a fragment input i is fetched at varying location
// 8 + 4i + component, a vertex output o is in the GPRs from its ShaderLink::location). A varying occupies four consecutive locations, so its
// SP_VS_OUT component mask is contiguous from x to the highest component the fragment shader reads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a4xx {

// --- Shared on-chip memories ---
struct StageLayout {
  bool internal = false;            // the code is in the shared instruction memory (else it runs from SP_xS_OBJ_START)
  uint32_t instr_offset = 0;        // SHADEROBJOFFSET, 16-instruction units
  uint32_t instr_length = 0;        // HLSQ_xS_CONTROL_REG.INSTRLENGTH: the length when internal, 0 when run from memory
  uint32_t const_offset = 0;        // CONSTOBJECTOFFSET, 4-vec4 units
  uint32_t const_length = 0;        // CONSTLENGTH, 4-vec4 units: the stage's area
};
struct ProgramLayout {
  StageLayout vs, fs;
  uint32_t instr_cache_ctrl = 0;    // SP_INSTR_CACHE_CTRL
};
// The layout for a VS and an FS of these lengths (16-instruction units, at least 1 each).
ProgramLayout layout_program(uint32_t vs_units, uint32_t fs_units);

// --- Private memory ---
inline constexpr uint32_t kPrivateUnitBytes = 512;
inline constexpr uint32_t kFibersPerSp = 256;
inline constexpr uint32_t kFibersPerSpComputeTwoQuads = 128;   // a compute shader running two-quad thread size on its own
struct PrivateMemory {
  uint32_t per_fiber = 0;   // bytes, a multiple of 512 (MEMSIZEPERITEM x 512)
  uint32_t per_sp = 0;      // bytes (HWSTACKOFFSET, TOTALPVTMEMSIZE)
  uint32_t total = 0;       // bytes of the buffer: per_sp x the SP count
};
// The sizes for the largest per-fiber need of the stages (bytes; rounded up to 512). Empty when a field cannot hold the result
// (MEMSIZEPERITEM 8 bits of 512 bytes, HWSTACKOFFSET 16 bits of 512 bytes, TOTALPVTMEMSIZE 18 bits of 1 KiB) or the total overflows.
// No need (0 bytes) gives all zero.
[[nodiscard]] Optional<PrivateMemory> private_memory_layout(uint32_t per_fiber_bytes, uint32_t sp_count, bool compute_two_quads_alone);

// --- Varying linkage ---
inline constexpr uint32_t kMaxLinkEntries = 32;        // SP_VS_OUT holds 16 x 2, SP_VS_VPC_DST 8 x 4
inline constexpr uint32_t kVaryingComponents = 128;    // VPC_VARYING_INTERP_MODE / _PS_REPL_MODE: 8 registers x 16 components
inline constexpr uint32_t kVaryingBase = 8;            // the location of packed component 0 (OUTLOC = packed location + 8)

// Interpolation (VPC_VARYING_INTERP_MODE) and replacement (VPC_VARYING_PS_REPL_MODE) codes.
inline constexpr uint8_t kInterpSmooth = 0, kInterpFlat = 1, kInterpZero = 2, kInterpOne = 3;
inline constexpr uint8_t kReplaceNone = 0, kReplaceS = 1, kReplaceT = 2, kReplaceOneMinusT = 3;

struct PointSprite {
  uint32_t generic_mask = 0;       // bit i: GENERIC[i] / TEXCOORD[i] is replaced by the sprite coordinate (0: no sprite replacement)
  bool lower_left_origin = false;  // T is 1 - T
};

struct LinkEntry {
  uint8_t regid = 0;      // the VS register of the first component
  uint8_t compmask = 0;   // contiguous from x
  uint8_t outloc = 0;     // OUTLOC: the FS location of x (8 + packed location)
};
struct VaryingLink {
  LinkEntry entries[kMaxLinkEntries];
  uint32_t count = 0;
  uint32_t varying_inputs = 0;      // FS inputs fetched (SP_VS_PARAM_REG.TOTALVSOUTVAR)
  uint32_t components = 0;          // FS input components, up to the highest read location (VPC_ATTR.TOTALATTR, VPC_PACK)
  uint8_t interp[kVaryingComponents] = {};
  uint8_t replace[kVaryingComponents] = {};
};
// Links `vs` to `fs`: one entry per FS input that is read, at the VS output of the same semantic and index (an output the VS does not write
// is read from r0.x, as the A3xx-A5xx output-map rule requires), then the modes: flat inputs, and colour inputs with `flat_shading`, are flat;
// a sprite coordinate gets S, T (or 1 - T) and the constants 0 and 1. False when an input has no VS output and no room is left, an entry's
// register range leaves the register file, or more than 32 entries are needed.
[[nodiscard]] bool link_varyings(const AdrenoA4xxShader& vs, const AdrenoA4xxShader& fs, bool flat_shading, const PointSprite& sprite,
                                 VaryingLink* out);

// --- Fragment system values (HLSQ_CONTROL_1-3, GRAS_CNTL, RB_RENDER_CONTROL2, SP_FS_CTRL_REG1) ---
struct FragmentSystemValues {
  uint8_t frag_coord = kRegidNone;   // x, y at the regid, z, w at regid + 2
  uint8_t frag_coord_mask = 0;       // the components of gl_FragCoord read
  uint8_t face = kRegidNone;
  uint8_t sample_id = kRegidNone;
  uint8_t sample_mask = kRegidNone;
  uint8_t ij_persp_pixel = kRegidNone, ij_linear_pixel = kRegidNone, ij_persp_centroid = kRegidNone, ij_linear_centroid = kRegidNone;
};
// What a compiled fragment shader reads: the perspective per-pixel pair from its metadata. The ir3 unit refuses gl_FragCoord and the face
// (AdrenoIr3Compiler: their value formats are not documented), so those stay unused.
FragmentSystemValues fragment_system_values(const AdrenoA4xxShader& fs);

// --- The program registers ---
struct ProgramStage {
  const AdrenoA4xxShader* shader = nullptr;
  uint32_t address = 0;              // the code's GPU address, 128-byte aligned
  bool uses_storage = false;         // SSBOs or images: HLSQ_xS_CONTROL_REG.SSBO_ENABLE
};
struct ProgramTarget {
  Optional<formats::ApiFormat> format;   // empty: unbound
  bool srgb = true;                      // apply COLOR_SRGB for an sRGB format
};
struct ProgramState {
  ProgramStage vs, fs;
  bool binning_pass = false;
  bool flat_shading = false;
  PointSprite sprite;
  ProgramTarget targets[kMaxRenderTargets];
  bool depth_stencil_bound = false;  // MRT is at least 1 with a depth/stencil buffer
  uint32_t private_address = 0;      // the shared private-memory buffer (0 with private.per_fiber 0)
  PrivateMemory private_memory;
};
// Steps 1-16 of the section, for the normal pass or the binning pass. Refused (StreamWriter::reject(BadArgument), nothing appended): a
// missing or wrong-stage shader, an address of 0 or not 128-byte aligned, a varying linkage that does not fit (link_varyings), a bound
// render target whose format the RB cannot render, private memory not matching its sizes or without a buffer.
void emit_program(adreno_cs::StreamWriter& out, const ProgramState& state);

// SP_SP_CTRL_REG (bit 19 BINNING_PASS for the binning pass) and the values the section gives without field names.
inline constexpr uint32_t kSpSpCtrl = 0x00140010u;
inline constexpr uint32_t kHlsqControl4 = 0x00fcfcfcu;
inline constexpr uint32_t kSpFsCtrlReg1Bit31 = 1u << 31;
inline constexpr uint32_t kVpcAttrBit30 = 1u << 30;
inline constexpr uint32_t kInstrCacheCtrlBase = 0x7f;

}  // namespace hardware::adreno_a4xx
