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

// The unit's own TGSI compiler (status file C56, C57): the parsed TGSI form (Gcn/TgsiParse.hpp) of a vertex or pixel shader compiled to
// the machine code of any graphics level from GFX6 to GFX12 on this unit's assembler, with the unit's wait-counter tracker and hazard pass
// run over every program (docs/Hardware/AMD/GcnShaderIsa.md 3.3, 6.2 to 6.6, 11, 16, 18 items 3 to 5).
//
// The compiler first lowers the program to a list of machine instructions, each with the description the scheduling passes read
// (SchedInstr); compute_waits() then decides the s_waitcnt / s_wait_* in front of each instruction, compute_hazards() runs on the list
// with those waits in it, and only then is the list assembled, with the hazard fixes in front of their instructions and every branch
// pointing at the first word in front of its target. Nothing is computed in floating point: TGSI immediates are taken as bit patterns
// (negation and absolute value flip or clear the sign bit, as the float operations do), so the compiler builds into every kernel image.
//
// Two register ABIs, by level (both are this OS's own: the device-family units program the registers that feed them):
//
//   Legacy (GFX6 to GFX10.3; ShaderMetadata::target[kTargetAbi] == kAbiLegacy, the GFX8 compiler's ABI extended):
//     wave64 everywhere. User SGPRs s[0:1] the address of the constants (rows of four 32-bit values, row r at 16 * r), s[2:3] the address
//     of the descriptor table (tgsi_abi below).
//     vertex shader (the VS hardware stage, VGPR_COMP_CNT from kTargetVgprCompCnt): v0 the vertex ID (the index the attributes are fetched
//     with), the instance ID where 11.2 puts it (v1 on GFX6 to GFX9, v3 on GFX10/10.3). Input i that is an attribute is fetched with
//     buffer_load_format_xyzw through the V# at table offset 16 * i, idxen with the vertex ID; an input declared VERTEXID or INSTANCEID
//     holds that ID (as an integer) in all four components. The outputs leave as parameter exports PARAM0, PARAM1 ... in the order of
//     the outputs (POSITION and PSIZE excluded), then POS0 with done.
//     pixel shader: s4 the primitive mask (M0 of the interpolation). SPI_PS_INPUT_ENA (kTargetPsInputEna) is PERSP_CENTER, plus
//     POS_X/Y/Z/W_FLOAT when an input is declared POSITION and FRONT_FACE when one is declared FACE; the VGPRs follow 11.2 from v0.
//     Input i that is interpolated is parameter n (n counting the interpolated inputs in order), read with v_interp_p1/p2_f32 (flat:
//     v_interp_mov_f32 P0). The colours go out as 32_ABGR exports mrt0 ... (COLOR[n] as mrt n), a POSITION output's z as MRTZ (32_R);
//     the last export has done and vm. A shader without colour or depth outputs ends with the empty export of 11.5.
//   NGG (GFX11 to GFX12; kAbiNggAttrRing): wave32 everywhere.
//     vertex shader (NGG passthrough in the GS hardware stage): system SGPRs s2 gs_tg_info, s3 merged_wave_info, s5 gs_attr_offset; user
//     SGPRs s[8:9] the constants, s[10:11] the descriptor table, s[12:15] the attribute ring's buffer descriptor, complete (the device
//     unit builds it, with a record stride of 16 * kTargetParamExports bytes, swizzled in 16-byte elements). v0 the primitive (GFX11
//     family: the passthrough PRIM export word; GFX12: the three 8-bit vertex indices of 11.2, which the code masks into the PRIM word of
//     11.6), the vertex ID and instance ID in the ES VGPRs (from v5 on the GFX11 family, v3 on GFX12). The first wave of the subgroup
//     sends GS_ALLOC_REQ with the subgroup's counts (6.6, 11.6), so the device unit must not select a "no message" mode. The lanes below
//     the subgroup's primitive count export PRIM; the ES lanes fetch as above, store each parameter (16 bytes) to the attribute ring at
//     index = the lane's place in the subgroup, offset 16 * parameter, wait for the stores, and export POS0 with done.
//     pixel shader: user SGPRs s[0:1] constants, s[2:3] table, s4 the primitive mask. Inputs as in the legacy ABI, read with lds_param_load
//     and v_interp_p10 / p2 in whole quad mode; colours packed to FP16_ABGR (v_cvt_pkrtz_f16_f32, channel mask 0x3) as mrt0 ...; depth as
//     MRTZ 32_R; the last export has done.
//
// Descriptor table (both ABIs): V# of attribute i at 16 * i (i < 16), the T# of texture i at 256 + 32 * i, the S# of sampler i at
// 768 + 16 * i. A pixel shader that samples textures runs its whole body in whole quad mode and keeps the exact lanes in a mask, so the
// derivatives of computed coordinates are right in partly covered quads; discard removes lanes from that mask.
//
// What the parsed form cannot express (loops, geometry, tessellation and compute, storage and image opcodes) does not reach here
// (DriverArchitecture.md 4.4); the compiler refuses, with a message, what the hardware or this lowering cannot do (a cube array with a
// bias or lod, more registers than the level has, nesting deeper than kMaxIfDepth).
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_isa {

namespace tgsi_abi {
inline constexpr uint32_t kMaxAttributes = 16, kVertexBufferBytes = 16;
inline constexpr uint32_t kImageOffset = kMaxAttributes * kVertexBufferBytes, kImageBytes = 32;
inline constexpr uint32_t kMaxSamplers = 16;
inline constexpr uint32_t kSamplerOffset = kImageOffset + kMaxSamplers * kImageBytes, kSamplerBytes = 16;
inline constexpr uint32_t kTableBytes = kSamplerOffset + kMaxSamplers * kSamplerBytes;
inline constexpr uint32_t kMaxColorExports = 8;
inline constexpr uint32_t kMaxParams = 32;
inline constexpr uint32_t kMaxIfDepth = 8;

// Legacy ABI.
inline constexpr uint32_t kLegacyConstSgpr = 0, kLegacyTableSgpr = 2, kLegacyUserSgprs = 4, kLegacyPrimMaskSgpr = 4;
// NGG ABI.
inline constexpr uint32_t kNggVsConstSgpr = 8, kNggVsTableSgpr = 10, kNggVsAttrRingSgpr = 12, kNggVsUserSgprs = 8;
inline constexpr uint32_t kNggVsGsTgInfoSgpr = 2, kNggVsWaveInfoSgpr = 3, kNggVsAttrOffsetSgpr = 5;
inline constexpr uint32_t kNggPsConstSgpr = 0, kNggPsTableSgpr = 2, kNggPsUserSgprs = 4, kNggPsPrimMaskSgpr = 4;

// SPI_PS_INPUT_ENA bits the compiler uses (11.2).
inline constexpr uint32_t kPsInputPerspCenter = 1u << 1;
inline constexpr uint32_t kPsInputPosX = 1u << 8, kPsInputPosY = 1u << 9, kPsInputPosZ = 1u << 10, kPsInputPosW = 1u << 11;
inline constexpr uint32_t kPsInputFrontFace = 1u << 12;

// The PRIM export word's index bits on GFX12 (11.6): [7:0], [16:9], [25:18].
inline constexpr uint32_t kGfx12PrimIndexMask = 0x000000FFu | 0x0001FE00u | 0x03FC0000u;
}  // namespace tgsi_abi

enum class TgsiAbi : uint8_t { Legacy, Ngg };

enum class TgsiCompileStatus : uint8_t {
  Ok,
  Unsupported,   // the program uses something this level or this lowering cannot express (message says what)
  TooLarge,      // more registers or parameters than the level has
  OutOfMemory,
  BadArgument,   // a level the compiler does not serve, a colour target count outside 1 to 8
};

struct TgsiCompileOptions {
  uint32_t color_targets = 1;   // FS_COLOR0_WRITES_ALL_CBUFS: COLOR[0] goes to this many targets (1 to 8)
};

// What the device-family unit needs besides the code.
struct TgsiProgramInfo {
  TgsiAbi abi = TgsiAbi::Legacy;
  bool fragment = false;
  uint32_t wave_size = 64;
  uint32_t vgprs = 0, sgprs = 0;               // registers used
  uint32_t user_sgprs = 0;
  uint32_t vgpr_comp_cnt = 0;                  // vertex: VGPR_COMP_CNT (the last system VGPR read, counted from the ES/VS base)
  uint32_t param_exports = 0;                  // vertex: parameters exported (legacy) or stored to the attribute ring (NGG)
  uint8_t output_param[gcn::TgsiShader::kMaxOutputs] = {};   // vertex: an output's parameter (0xFF: none)
  uint32_t ps_inputs = 0;                      // fragment: parameters read (NUM_INTERP)
  uint8_t input_param[gcn::TgsiShader::kMaxInputs] = {};     // fragment: an input's parameter (0xFF: none or a system value)
  uint32_t ps_input_ena = 0;                   // fragment: SPI_PS_INPUT_ENA (= SPI_PS_INPUT_ADDR)
  uint32_t attributes_used = 0;                // vertex: bit i when attribute i is fetched
  uint32_t samplers_used = 0;
  uint32_t color_outputs = 0;                  // fragment: mrt0 .. mrt(n - 1) exported
  bool color0_broadcast = false;
  uint32_t col_format = 0;                     // fragment: SPI_SHADER_COL_FORMAT (4 bits per exported MRT)
  uint32_t z_format = 0;                       // fragment: SPI_SHADER_Z_FORMAT (SpiExportFormat; R32 when depth is written)
  bool writes_depth = false;
  bool kills = false;
  bool gs_alloc_req = false;                   // NGG vertex: the code sends GS_ALLOC_REQ
  uint32_t const_rows = 0;
  uint32_t instructions = 0;                   // machine instructions after the scheduling passes (fixes and waits included)
  uint32_t waits_inserted = 0, hazard_fixes = 0;
};

struct TgsiCompileResult {
  TgsiCompileStatus status = TgsiCompileStatus::Ok;
  const char* message = "";                    // static text
  uint32_t line = 0;                           // the TGSI line it refers to (0: none)
};

// Whether the compiler serves `target`: GFX6 to GFX12 graphics levels (not GFX12.5, which has no graphics, 5.9.1; not GFX13, whose
// launch state the document does not give, status file; not CDNA).
[[nodiscard]] bool tgsi_compiler_serves(const IsaTarget& target);
TgsiAbi tgsi_abi_for(const IsaTarget& target);

// Compiles `shader` for `target` into `code` (cleared first; the program ends with s_endpgm). Reentrant.
[[nodiscard]] TgsiCompileResult compile_tgsi_program(allocators::IAllocator& allocator, const IsaTarget& target, const gcn::TgsiShader& shader,
                                                     const TgsiCompileOptions& options, List<uint32_t>& code, TgsiProgramInfo* info);

}  // namespace hardware::amd_isa
