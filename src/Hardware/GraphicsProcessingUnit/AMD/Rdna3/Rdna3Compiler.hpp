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

// A compiler from TGSI (Gcn/TgsiParse.hpp) to RDNA 3 / 3.5 machine code (graphics 11, wave32) for the NGG graphics pipeline: vertex shaders run as
// passthrough primitive shaders (the hardware stage that replaced VS), pixel shaders as before. The code follows an ABI of this OS's own, since the
// OS programs the registers that feed it (Gfx11GraphicsDevice):
//
//   vertex shader (SPI_SHADER_PGM_*_GS, ES_VGPR_COMP_CNT 0, PRIMGEN_PASSTHRU_NO_MSG): the system SGPRs s2 (the subgroup's vertex and primitive
//     counts), s3 (the wave's: ES threads [7:0], GS threads [15:8], wave in the subgroup [27:24]) and s5 (the wave's offset in the attribute ring, bits 14:0 in 512-byte units);
//     user SGPRs from s8: s[8:9] the address of the constants (rows of four floats, row r at 16 * r), s[10:11] the address of the descriptor table,
//     s12 and s13 the attribute ring's address (low, high). v0 the packed primitive, v5 the vertex index. The attributes are fetched with
//     buffer_load_format_xyzw through the V# at table offset 16 * i (attribute i = TGSI IN[i]). The primitive goes out with `exp prim`, the
//     position with `exp pos0`, and each other output as a parameter: a 16-byte store to the attribute ring (swizzled, 16 * parameters a vertex),
//     where the pixel shader's parameter loads find it.
//   pixel shader: user SGPRs s[0:1] the constants, s[2:3] the descriptor table; s4 the primitive's parameter offset (for M0); v0, v1 the
//     barycentric coordinates i and j (SPI_PS_INPUT_ENA with PERSP_CENTER only); input i is parameter i, in the order of the inputs, read with
//     lds_param_load and v_interp_p10 / p2; the colours go out as exports mrt0, mrt1 ... (COLOR[n] as mrt n), the last with done; a texture is the
//     T# at table offset kImageOffset + 32 * i (the graphics 11 layout) and the sampler the S# at kSamplerOffset + 16 * i.
//
// The TGSI registers live in vector registers, four per register; constants in scalar registers loaded at the start. Each instruction is done
// per written component.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Isa.hpp"

namespace rdna3 {

using gcn::TgsiShader;

namespace abi {
constexpr uint32_t kVsUserSgprs = 6, kPsUserSgprs = 4;
constexpr uint32_t kVsConstSgpr = 8, kVsTableSgpr = 10, kVsAttrRingSgpr = 12;
constexpr uint32_t kPsConstSgpr = 0, kPsTableSgpr = 2, kPsPrimMaskSgpr = 4;
constexpr uint32_t kMaxAttributes = 16, kVertexBufferBytes = 16;
constexpr uint32_t kImageOffset = kMaxAttributes * kVertexBufferBytes, kImageBytes = 32;
constexpr uint32_t kMaxSamplers = 16;
constexpr uint32_t kSamplerOffset = kImageOffset + kMaxSamplers * kImageBytes, kSamplerBytes = 16;
constexpr uint32_t kTableBytes = kSamplerOffset + kMaxSamplers * kSamplerBytes;
constexpr uint32_t kPsInputEnablePerspCenter = 1u << 1;   // SPI_PS_INPUT_ENA.PERSP_CENTER_ENA
constexpr uint32_t kMaxColorExports = 8;                   // mrt0 .. mrt7
constexpr uint32_t kMaxParams = 32;
// The attribute ring's buffer descriptor, words 1 (with the address's high bits ORed in) and 3: stride 16 bytes a parameter, swizzled in
// 16-byte units, 32 elements an index stride, R32G32B32A32_FLOAT, out of bounds checked with the offset (ac_build_attr_ring_descriptor).
constexpr uint32_t attr_ring_word1(uint32_t params) { return (16u * params) << 16 | 3u << 30; }
constexpr uint32_t kAttrRingWord3 = 4u | 5u << 3 | 6u << 6 | 7u << 9 | 63u << 12 | 2u << 21;
}  // namespace abi

struct ShaderInfo {
  bool fragment = false;
  uint32_t vgprs = 0, sgprs = 0;              // the registers used (what the resource registers want)
  uint32_t user_sgprs = 0;
  uint32_t param_exports = 0;                 // vertex shader: the parameters it writes to the attribute ring
  uint32_t output_param[TgsiShader::kMaxOutputs] = {};      // vertex shader: an output's parameter (0xFF: not a parameter)
  uint32_t ps_inputs = 0;                     // pixel shader: the parameters it reads
  uint32_t input_attribute[TgsiShader::kMaxInputs] = {};    // pixel shader: an input's parameter slot (0xFF: unused)
  uint32_t ps_input_enable = 0;               // pixel shader: SPI_PS_INPUT_ENA
  uint32_t attributes_used = 0;               // vertex shader: bit i when attribute i is fetched
  uint32_t samplers_used = 0;                 // pixel shader: bit i when sampler i is used
  uint32_t color_outputs = 1;                 // pixel shader: COLOR[0] .. COLOR[n - 1] as mrt0 .. (with color0_broadcast: the copies of COLOR[0])
  bool color0_broadcast = false;              // pixel shader: FS_COLOR0_WRITES_ALL_CBUFS (compile again with the pipeline's target count)
  uint32_t const_rows = 0;                    // the constant rows read (the highest + 1)
  bool kills = false;
  uint32_t code_dwords = 0;
};

// Compiles; false with a static message in *error. `code` receives the instructions (ending in s_endpgm).
// `color_targets` is the colour targets of the pipeline: a pixel shader with FS_COLOR0_WRITES_ALL_CBUFS exports COLOR[0] to that many (1 to
// kMaxColorExports); the other shaders ignore it.
[[nodiscard]] bool compile_tgsi(const TgsiShader& shader, Code& code, ShaderInfo* info, const char** error, uint32_t color_targets = 1);

}  // namespace rdna3
