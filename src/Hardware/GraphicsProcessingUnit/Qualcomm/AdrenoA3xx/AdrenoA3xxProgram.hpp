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

// Program state of A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.3, 16): a vertex and a fragment shader compiled by the ir3 unit
// (Qualcomm/Ir3, AdrenoIr3Compiler.hpp) become the HLSQ, SP and VPC registers and the shader loads.
//
//   1. shader_info_from() reads what the registers need from the compiler's ShaderMetadata (the kTarget* words of AdrenoIr3Compiler.hpp);
//   2. link_program() decides the instruction storage (BUFFER or CACHE, sizes and the FS code offset), links the VS outputs to the FS inputs by
//      semantic, assigns the 2-bit interpolation and point-sprite slots, the flat-shade bits, the colour outputs per render target (alpha-only
//      targets read w, integer targets UINT/SINT, dual-source blending one more output) and computes every register value into a ProgramState;
//   3. emit_program() writes the registers and, in BUFFER mode, loads the code with CP_LOAD_STATE (then VFD_PERFCOUNTER0_SELECT = 0); with
//      `binning` it writes the binning-pass program instead (the VS alone, the FS fields of 11.3 "Binning-pass program").
//
// Varying layout. The ir3 compiler reads FS input i, component c at location 8 + 4 * i + c (AdrenoIr3Compiler.hpp: "4 components per input, in
// declaration order, plus 8 on A3xx"). The A3xx document counts slots in packed order ("each used component of an input takes the next 2-bit slot
// from the input's location"). Both agree when every input's components are used from x up to its highest component, so each linked output is
// sent with the contiguous mask x .. highest component the FS reads, and slot s = location - 8 + c. TOTALVSOUTVAR, VPC_ATTR.TOTALATTR and
// VPC_PACK carry the highest location read + 1 - 8.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxBins.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kInstructionStoreUnits = 256;   // 32-byte units shared by VS and FS
inline constexpr uint32_t kMaxLinkedVaryings = 16;        // SP_VS_OUT: 8 registers of 2; SP_VS_VPC_DST: 4 of 4
inline constexpr uint32_t kVaryingLocationBase = 8;       // OUTLOC 0-7: position and point size
inline constexpr uint32_t kMaxVaryingComponents = 64;     // 4 VPC_VARYING_INTERP registers of 16 slots
inline constexpr uint32_t kMaxFsInputs = 16;
inline constexpr uint32_t kMaxShaderVaryings = 32;        // TGSI outputs of a VS

// --- 1. what one compiled shader brings ---

struct ShaderVarying {
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::None;
  uint8_t index = 0;
  uint8_t mask = 0;          // components written (VS) or read (FS)
  uint16_t location = 0;     // VS: the first output register (regid); FS: the varying location of component x (8 + 4 * input)
  bool flat = false;         // FS: constant interpolation declared in the shader
};

struct ShaderInfo {
  bool fragment = false;
  uint32_t address = 0;            // GPU address of the code (32-byte aligned)
  uint32_t instrlen = 0;           // 32-byte units (4 instructions)
  uint32_t full_footprint = 0;     // highest full register + 1
  uint32_t half_footprint = 0;     // highest half register + 1
  uint32_t constlen = 0;           // vec4
  uint32_t private_bytes = 0;      // per-fiber private memory (0: none; the ir3 compiler does not spill, so 0 from shader_info_from)
  ShaderVarying varyings[kMaxShaderVaryings];   // VS outputs other than position / point size, or FS inputs
  uint32_t varying_count = 0;
  // Vertex shader.
  uint32_t input_components = 0;   // VS input components (attributes), INITIALOUTSTANDING
  uint8_t position_regid = kRegidNone;
  uint8_t point_size_regid = kRegidNone;
  // Fragment shader.
  uint32_t varying_end = 0;        // the highest varying location read + 1 (0: none)
  uint8_t ij_persp_center = kRegidNone;
  uint8_t frag_coord_regid = kRegidNone;   // gl_FragCoord.xy (zw in the next two registers); the ir3 compiler refuses it today
  uint8_t face_regid = kRegidNone;
  uint8_t frag_coord_mask = 0;     // components of gl_FragCoord read (RB_RENDER_CONTROL.COORD_MASK)
  uint8_t depth_regid = kRegidNone;
  uint16_t color_regid[4] = {kRegidNone, kRegidNone, kRegidNone, kRegidNone};   // per COLOR[n] (bit 8: half precision)
  bool discards = false;
  bool uses_lod_derivatives = false;   // PIXLODENABLE
};

enum class ProgramError : uint8_t { None, BadShader, NoInstructionSpace, TooManyVaryings, TooManyConstants, BadTarget };
const char* program_error_name(ProgramError error);

// The ShaderInfo of a shader compiled by the ir3 backend for A3xx and placed at `address`. BadShader: another generation, a misaligned address, an
// empty program, or an instrlen beyond the store.
[[nodiscard]] ProgramError shader_info_from(const gpu::ShaderMetadata& metadata, uint32_t address, ShaderInfo* out);

// --- 2. linking ---

enum class InstructionMode : uint8_t { Cache = 0, Buffer = 1 };   // a3xx_instrbuffermode
struct InstructionStorage {
  InstructionMode vs_mode = InstructionMode::Buffer, fs_mode = InstructionMode::Buffer;
  uint32_t vs_size = 0, fs_size = 0;   // 32-byte units: the buffer (or cache) size of each stage
  uint32_t fs_offset = 0;              // SP_FS_OBJ_OFFSET_REG.SHADEROBJOFFSET
};
// 11.3 "Instruction storage" for the two lengths (32-byte units, each at least 1).
[[nodiscard]] bool plan_instruction_storage(uint32_t vs_len, uint32_t fs_len, InstructionStorage* out);

struct RenderTargetFormat {
  Format format = Format::Count;   // Count: unbound
};

struct ProgramOptions {
  RenderTargetFormat targets[kMaxColourTargets];
  uint32_t target_count = 0;                 // bound render targets (0-4)
  bool dual_source = false;                  // dual-source blending on target 0: COLOR[1] goes out as the second output
  bool flat_shade_colors = false;            // flat shading of the COLOR inputs (the API's shade model)
  uint32_t sprite_coord_enable = 0;          // bit k: GENERIC[k] is replaced by the point-sprite coordinate
  bool sprite_origin_lower_left = false;     // T is 1 - T
};

struct ProgramState {
  InstructionStorage storage;
  const ShaderInfo* vs = nullptr;
  const ShaderInfo* fs = nullptr;
  bool constmode = false;
  uint32_t varying_components = 0;           // TOTALVSOUTVAR / TOTALATTR / VPC_PACK
  uint32_t stride_in_vpc = 0;                // PC_PRIM_VTX_CNTL.STRIDE_IN_VPC (rendering pass)
  bool writes_point_size = false;
  // Register values.
  uint32_t hlsq_control[4] = {};
  uint32_t hlsq_vs_control = 0, hlsq_fs_control = 0;
  uint32_t sp_ctrl = 0;
  uint32_t vs_ctrl0 = 0, vs_ctrl1 = 0, vs_param = 0;
  uint32_t vs_out[8] = {};
  uint32_t vs_vpc_dst[4] = {};
  uint32_t fs_ctrl0 = 0, fs_ctrl1 = 0, fs_obj_offset = 0;
  uint32_t fs_output = 0;
  uint32_t fs_mrt[4] = {};
  uint32_t fs_image_output[4] = {};
  uint32_t vpc_attr = 0, vpc_pack = 0;
  uint32_t interp[4] = {}, ps_repl[4] = {};
  uint32_t flat_shade[2] = {};
  uint32_t linked = 0;                       // VS output entries in SP_VS_OUT
  uint32_t output_count = 0;                 // colour outputs programmed (targets, + 1 with dual source)
};

// Links `vs` and `fs` for `options`. BadShader: a stage in the wrong slot, a FS input past 16; TooManyVaryings: more than 16 linked outputs or 64
// components; TooManyConstants: a constlen above 256 per stage; NoInstructionSpace: see plan_instruction_storage; BadTarget: more than 4 targets, an
// unrenderable format, dual source with more than one target.
[[nodiscard]] ProgramError link_program(const ShaderInfo& vs, const ShaderInfo& fs, const ProgramOptions& options, ProgramState* out);

// --- 3. emission ---

// The program registers (and the BUFFER-mode loads) of `state`, or with `binning` the binning-pass program. The private-memory registers are
// emitted by emit_private_memory (AdrenoA3xxState.hpp) with the plan of both stages.
void emit_program(adreno_cs::StreamWriter& out, const ProgramState& state, bool binning);
// CP_LOAD_STATE of `instrlen` units of code at `address` into the stage's instruction buffer, then VFD_PERFCOUNTER0_SELECT = 0.
void emit_shader_load(adreno_cs::StreamWriter& out, ShaderStage stage, uint32_t address, uint32_t instrlen);

}  // namespace hardware::adreno_a3xx
