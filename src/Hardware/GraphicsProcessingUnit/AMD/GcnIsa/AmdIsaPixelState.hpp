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

// Pixel shader state of docs/Hardware/AMD/GcnShaderIsa.md 11.2 and 11.5: the SPI_PS_INPUT_ENA/ADDR values with the hardware's
// barycentric requirement, the input VGPR layout they produce, the packed input values (ancillary, fixed-point position), the
// per-sample iteration mask, and the output side: SPI_SHADER_Z_FORMAT, SPI_SHADER_COL_FORMAT, CB_SHADER_MASK, the empty-export rule,
// SPI_PS_INPUT_CNTL_n and SPI_PS_IN_CONTROL (with SPI_SHADER_GS_OUT_CONFIG_PS, where GFX12 keeps the interpolant counts).
//
// Every register value is built through the generated register table, so GFX11.7, GFX12.5 and GFX13 (no layout in the companion) are
// refused with NotOnLevel.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaProgram.hpp"

namespace hardware::amd_isa {

// ---------------------------------------------------------------- inputs (11.2)

// The bits of SPI_PS_INPUT_ENA and SPI_PS_INPUT_ADDR, in the order the hardware loads the values from v0.
namespace ps_input {
inline constexpr uint32_t kPerspSample = 1u << 0, kPerspCenter = 1u << 1, kPerspCentroid = 1u << 2, kPerspPullModel = 1u << 3;
inline constexpr uint32_t kLinearSample = 1u << 4, kLinearCenter = 1u << 5, kLinearCentroid = 1u << 6, kLineStippleTex = 1u << 7;
inline constexpr uint32_t kPosXFloat = 1u << 8, kPosYFloat = 1u << 9, kPosZFloat = 1u << 10, kPosWFloat = 1u << 11;
inline constexpr uint32_t kFrontFace = 1u << 12, kAncillary = 1u << 13, kSampleCoverage = 1u << 14, kPosFixedPt = 1u << 15;
inline constexpr uint32_t kAll = 0xFFFFu;
inline constexpr uint32_t kPerspective = 0xFu;       // the four PERSP_* enables
inline constexpr uint32_t kRequiredAny = 0xFFu;      // the hardware needs one of PERSP_*, LINEAR_*, LINE_STIPPLE_TEX
inline constexpr uint32_t kCount = 16;
}  // namespace ps_input

// The VGPRs one input takes: 2 for each barycentric pair, 3 for the pull model, 1 for the others. 0 for a bit above 15.
uint32_t ps_input_vgprs(uint32_t bit);

// The VGPR each input lands in for an ADDR value: inputs are packed from v0 in bit order, each taking its VGPRs only when ADDR has it
// (an input ADDR declares and ENA does not load keeps its slot). kNoVgpr for inputs ADDR does not declare.
struct PsInputLayout {
  static constexpr uint8_t kNoVgpr = 0xFF;
  uint8_t first_vgpr[ps_input::kCount];
  uint8_t vgpr_count = 0;   // VGPRs the layout occupies (at most 20)
};
PsInputLayout ps_input_layout(uint32_t addr);

// ENA = ADDR for a shader that reads `used`, with the hardware's requirements applied (11.2): POS_W_FLOAT needs a set of perspective
// barycentrics (PERSP_CENTER is added when no PERSP_* is set), and one of PERSP_*, LINEAR_* or LINE_STIPPLE_TEX must be on (LINE_STIPPLE_TEX
// is added, except on GFX12, where it limits primitive throughput to one shader engine and PERSP_CENTER is added instead). Empty for bits
// above 15 or a level without a layout. The compiler must lay out its input VGPRs by the returned ADDR.
struct PsInputs {
  uint32_t ena = 0;
  uint32_t addr = 0;
};
[[nodiscard]] Optional<PsInputs> ps_inputs_for(const IsaTarget& target, uint32_t used);

// Checks a pair the compiler chose: ENA within ADDR, the requirements above met by ENA, no bits above 15.
[[nodiscard]] ProgramStatus check_ps_inputs(const IsaTarget& target, const PsInputs& inputs);

// SPI_PS_INPUT_ENA and SPI_PS_INPUT_ADDR. coverage_select is GFX12's COVERAGE_TO_SHADER_SELECT (0 INPUT_COVERAGE, 1 INNER, 2 DEPTH, 3
// RAW) in ENA; it must be 0 before GFX12.
struct PsInputRegisters {
  RegWrite ena, addr;
};
[[nodiscard]] ProgramStatus build_ps_input_registers(const IsaTarget& target, const PsInputs& inputs, uint32_t coverage_select,
                                                     PsInputRegisters* out, ProgramError* error = nullptr);

// The ancillary input VGPR: VRS rate x [3:2], y [5:4], sample ID [11:8], render target layer [28:16] (14 bits [29:16] on GFX12).
struct PsAncillary {
  uint8_t vrs_rate_x = 0, vrs_rate_y = 0, sample_id = 0;
  uint16_t layer = 0;
};
PsAncillary decode_ps_ancillary(const IsaTarget& target, uint32_t value);
// The fixed-point position VGPR: x [15:0], y [31:16].
struct PsFixedPosition {
  uint16_t x = 0, y = 0;
};
constexpr PsFixedPosition decode_ps_fixed_position(uint32_t value) {
  return PsFixedPosition{static_cast<uint16_t>(value), static_cast<uint16_t>(value >> 16)};
}
// The front-face float input: greater than zero means front facing (11.2). Takes the raw bits.
[[nodiscard]] bool ps_front_facing(uint32_t float_bits);

// ps_iter_mask for per-sample shading: 1 sample 0xFF, 2 0x55, 4 0x11, 8 0x01. Empty for other counts.
[[nodiscard]] Optional<uint8_t> ps_iter_mask(uint32_t samples);

// ---------------------------------------------------------------- outputs (11.5)

// The SPI_SHADER_*_FORMAT values for MRT and MRTZ exports.
enum class SpiExportFormat : uint8_t {
  Zero = 0, R32 = 1, GR32 = 2, AR32 = 3, Fp16Abgr = 4, Unorm16Abgr = 5, Snorm16Abgr = 6, Uint16Abgr = 7, Sint16Abgr = 8, Abgr32 = 9,
};
const char* spi_export_format_name(SpiExportFormat format);
// The 16-bit formats use compressed exports (compr before GFX11, packed VGPRs on GFX11+).
constexpr bool export_format_16bit(SpiExportFormat f) { return f >= SpiExportFormat::Fp16Abgr && f <= SpiExportFormat::Sint16Abgr; }
// The CB_SHADER_MASK nibble of a format: 32_R 0x1, 32_GR 0x3, 32_AR 0x9, the 16-bit formats and 32_ABGR 0xF, ZERO 0.
uint32_t cb_shader_mask_nibble(SpiExportFormat format);
// The EXP channel mask of an MRT or MRTZ export in that format, with channel 0 forced on for the GFX6 chips that need it (16).
uint8_t export_channel_mask(const IsaTarget& target, SpiExportFormat format);

// What a pixel shader writes to MRTZ.
struct PsDepthOutputs {
  bool depth = false, stencil = false, sample_mask = false, alpha_to_coverage = false;
};
// SPI_SHADER_Z_FORMAT's layout from the MRTZ channels the shader writes (R depth, G stencil, B sample mask, A alpha, 5.2.10): nothing
// ZERO, depth alone 32_R, stencil without the B and A channels 32_GR, alpha without stencil and sample mask 32_AR, otherwise 32_ABGR.
SpiExportFormat z_export_format(const PsDepthOutputs& outputs);

// SPI_SHADER_Z_FORMAT, SPI_SHADER_COL_FORMAT and CB_SHADER_MASK. CB_SHADER_MASK is not in the register companion, so it is returned as
// a value for the device unit to write.
struct PsOutputRegisters {
  RegWrite z_format, col_format;
  uint32_t cb_shader_mask = 0;
};
[[nodiscard]] ProgramStatus build_ps_output_registers(const IsaTarget& target, SpiExportFormat z_format, const SpiExportFormat (&mrt)[8],
                                                      PsOutputRegisters* out, ProgramError* error = nullptr);

// What decides whether a shader without colour or depth outputs still exports (11.5).
struct PsExportNeeds {
  bool has_color_or_depth = false;
  bool discard = false, pops = false, framebuffer_fetch = false, dual_source = false;
  bool dcc_decompress = false;   // GFX11 only
};
// The export such a shader must end with: on GFX6 to GFX9 always a NULL export (target 9, no channels, done and vm); on GFX10 and
// GFX10.3 a NULL export only when a need above applies; on GFX11+ an MRT0 export with no channels instead (there is no NULL target).
// Empty when no export is needed (including when the shader has colour or depth outputs: their last export carries done).
[[nodiscard]] Optional<ExportArgs> empty_ps_export(const IsaTarget& target, const PsExportNeeds& needs);

// SPI_PS_INPUT_CNTL_n: where input n comes from.
struct PsInputControl {
  uint8_t offset = 0;              // parameter index 0-31, ignored when use_default is set
  bool use_default = false;        // OFFSET = 0x20: a constant instead of a parameter
  uint8_t default_val = 0;         // 0 (0,0,0,0), 1 (0,0,0,1), 2 (1,1,1,0), 3 (1,1,1,1)
  bool flat_shade = false;
  bool pt_sprite_tex = false;
  bool fp16_interp_mode = false;   // GFX8+
  bool attr0_valid = false, attr1_valid = false;   // GFX8+
  bool rotate_pc_ptr = false;      // GFX10.3+
  bool prim_attr = false;          // GFX11+: a per-primitive input
};
inline constexpr uint32_t kPsInputControlCount = 32;   // SPI_PS_INPUT_CNTL_0 to _31
[[nodiscard]] ProgramStatus build_ps_input_control(const IsaTarget& target, uint32_t index, const PsInputControl& control, RegWrite* out,
                                                   ProgramError* error = nullptr);

// SPI_PS_IN_CONTROL and, on GFX12, SPI_SHADER_GS_OUT_CONFIG_PS (which holds the interpolant counts there).
struct PsInControl {
  uint8_t num_interp = 0;          // per-vertex inputs (0-32)
  uint8_t num_prim_interp = 0;     // per-primitive inputs (GFX10.3+)
  bool param_gen = false;
  bool uses_lds = false;           // GFX11 workaround: PARAM_GEN is set when there are no inputs but the shader uses LDS
  bool wave32 = false;             // PS_W32_EN (GFX10+)
  bool bc_optimize_disable = false;
  // GFX12, SPI_SHADER_GS_OUT_CONFIG_PS: the raw field values (the companion gives their widths, not their encoding).
  uint8_t vs_export_count = 0, prim_export_count = 0;
  bool no_pc_export = false;
};
struct PsInControlRegisters {
  RegWrite writes[2];
  uint8_t count = 0;
  ArrayView<const RegWrite> view() const { return ArrayView<const RegWrite>(writes, count); }
};
[[nodiscard]] ProgramStatus build_ps_in_control(const IsaTarget& target, const PsInControl& control, PsInControlRegisters* out,
                                                ProgramError* error = nullptr);

}  // namespace hardware::amd_isa
