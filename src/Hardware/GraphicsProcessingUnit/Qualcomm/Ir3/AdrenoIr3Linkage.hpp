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

// Where a compiled shader's inputs and outputs are, as A6xx-A8xx register writes (docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections
// 11.3.1, 11.3.2 and 11.4, the register companion Ir3ShaderIsa.StageRegisters.md):
//
// - vertex shader: the GPRs the vertex fetcher writes attributes to (VFD_DEST_CNTL_INSTR) and the system-value registers VFD_CNTL_1-6
//   (vertex/instance/primitive/view ids, the HS, DS and GS ids and headers);
// - fragment shader: the system values the hardware places (SP_REG_PROG_ID_0-3, the A7xx+ SYSVAL_REGS_COUNT), the barycentric
//   enables of GRAS_CL_INTERP_CNTL and RB_INTERP_CNTL with their extra rules, RB_PS_INPUT_CNTL, the texture prefetch state, and the
//   colour, depth, sample-mask and stencil outputs;
// - varying linkage: the output map of the last geometry stage (SP_xS_OUTPUT_CNTL, SP_xS_OUTPUT[n], SP_xS_VPC_DEST[n]), VPC_PS_CNTL
//   (with the QCTDD08049535 padding), the interpolation and replacement modes, VPC_VARYING_LM_TRANSFER_CNTL_DISABLE, and for A3xx-A5xx
//   the location offset of bary.f and the completion of the output map that those chips need.
//
// Registers that hold fields this unit does not own are written with a mask; the family unit merges its own fields (the IJ enables
// share GRAS_CL_INTERP_CNTL with nothing else of the shader, but SP_PS_CNTL_1 also holds wave-allocation fields of the family unit).
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Operands.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

// --- 11.3.1 vertex shader inputs -------------------------------------------------------------------------------------------------------

struct VertexAttribute {
  uint8_t regid = 0;        // first GPR component the attribute is written to
  uint8_t writemask = 0xf;  // components written (bit 0 = x)
};
// VFD_DEST_CNTL_INSTR[i] for each attribute (at most 32). VFD_CNTL_0 (the fetch and decode counts) depends on the vertex buffers and is
// the family unit's.
[[nodiscard]] ProgramStatus write_vertex_attributes(const ChipInfo& chip, ArrayView<const VertexAttribute> attributes,
                                                    AdrenoIr3StateSink& sink);

// VFD_CNTL_1 .. VFD_CNTL_6 (0xa001-0xa006 on A6xx, A7xx and A8xx; the ISA document gives VFD_CNTL_1 and the fields, the device
// documents the offsets of the others). Unused values are kRegNotUsed (0xfc).
inline constexpr uint32_t kVfdCntl1 = 0xa001;
struct VertexSystemValues {
  uint8_t vertex_id = kRegNotUsed, instance_id = kRegNotUsed, primitive_id = kRegNotUsed, view_id = kRegNotUsed;   // VFD_CNTL_1
  uint8_t hs_rel_patch_id = kRegNotUsed, invocation_id = kRegNotUsed;                                              // VFD_CNTL_2
  uint8_t ds_primitive_id = kRegNotUsed, ds_rel_patch_id = kRegNotUsed, tess_x = kRegNotUsed, tess_y = kRegNotUsed; // VFD_CNTL_3
  uint8_t ds_view_id = kRegNotUsed;                                                                                // VFD_CNTL_4
  uint8_t gs_header = kRegNotUsed, gs_view_id = kRegNotUsed;                                                       // VFD_CNTL_5
  bool primitive_id_to_fs = false;                                                                                 // VFD_CNTL_6
};
// The six values (index 0 = VFD_CNTL_1). BadArgument for a regid that is neither a GPR component nor 0xfc.
[[nodiscard]] ProgramStatus vertex_system_value_registers(const VertexSystemValues& values, uint32_t (&out)[6]);
// Writes VFD_CNTL_1-6 and, on A8xx, PC_VS_INPUT_CNTL.SIDEBAND_CNT (the number of the vertex id, instance id and view id that are used;
// masked, INSTR_CNT is the family unit's).
[[nodiscard]] ProgramStatus write_vertex_system_values(const ChipInfo& chip, const VertexSystemValues& values, AdrenoIr3StateSink& sink);

// --- 11.3.2 fragment shader inputs ---------------------------------------------------------------------------------------------------------

// The barycentric pairs, in the order of SP_REG_PROG_ID_1/2 and of the IJ enables.
enum class Barycentric : uint8_t { PerspPixel, LinearPixel, PerspCentroid, LinearCentroid, PerspSample, LinearSample };
inline constexpr uint32_t kBarycentricCount = 6;

struct FragmentInputs {
  uint8_t face = kRegNotUsed;          // front-facing flag
  uint8_t sample_id = kRegNotUsed;
  uint8_t sample_mask = kRegNotUsed;   // coverage mask
  uint8_t center_rhw = kRegNotUsed;    // 1/w at the pixel centre
  uint8_t ij[kBarycentricCount] = {kRegNotUsed, kRegNotUsed, kRegNotUsed, kRegNotUsed, kRegNotUsed, kRegNotUsed};   // i at regid, j at +1
  uint8_t frag_coord = kRegNotUsed;    // x, y at the regid; z, w at regid + 2
  uint8_t frag_coord_mask = 0;         // components of the fragment coordinate read (bit 0 = x); 0 when frag_coord is unused
  uint8_t shading_rate = kRegNotUsed;  // the fragment shading rate (FOVEATIONQUALITYREGID)
  bool sample_shading = false;         // per-sample shading (the frag coord sample mode, the per-sample enable for CENTERRHW)
  bool post_depth_coverage = false;
  bool varyings = false;               // the shader fetches varyings (RB_INTERP_CNTL.INTERP_EN)
};

struct FragmentInputRegisters {
  uint32_t prog_id[4] = {};            // SP_REG_PROG_ID_0-3
  uint32_t sysval_regs = 0;            // SP_PS_CNTL_1.SYSVAL_REGS_COUNT (A7xx+)
  uint32_t interp = 0;                 // the GRAS_CL_INTERP_CNTL fields (IJ enables, COORD_MASK; FACENESS and CENTERRHW on A7xx+)
  uint32_t interp_mask = 0;
  uint32_t rb_interp = 0;              // RB_INTERP_CNTL (IJ enables, COORD_MASK, INTERP_EN)
  uint32_t ps_input = 0;               // RB_PS_INPUT_CNTL
};
// The values; BadArgument for a regid that does not name the GPR components it needs (two for an i/j pair, four for the fragment
// coordinate when z or w is read), a frag_coord_mask without a frag_coord, or a shading rate read without the sample mask on chips with
// reading_shading_rate_requires_smask_quirk.
[[nodiscard]] ProgramStatus fragment_input_registers(const ChipInfo& chip, const FragmentInputs& inputs, FragmentInputRegisters* out);
[[nodiscard]] ProgramStatus write_fragment_inputs(const ChipInfo& chip, const FragmentInputs& inputs, AdrenoIr3StateSink& sink);

// The fragment texture prefetch (SP_PS_INITIAL_TEX_LOAD_*): up to 4 samples issued before the shader starts, with the i/j pair at r0.x.
enum class PrefetchCommand : uint8_t { Sam = 1, Gather4r = 2, Gather4g = 3, Gather4b = 4, Gather4a = 5 };
struct TexturePrefetch {
  uint8_t src_location = 0;            // the varying location (in components) of the coordinates
  uint8_t samp = 0, tex = 0;           // sampler and texture index, or with `bindless` their descriptor sets
  bool bindless = false;
  uint16_t bindless_samp = 0, bindless_tex = 0;   // SP_PS_INITIAL_TEX_INDEX_CMD: the descriptor indices (bindless only)
  uint8_t dst = 0;                     // destination regid (6-bit field: r0.x-r15.w)
  uint8_t wrmask = 0xf;
  bool half = false;
  PrefetchCommand command = PrefetchCommand::Sam;
};
struct TexturePrefetchState {
  ArrayView<const TexturePrefetch> prefetches;
  uint8_t ij_persp_pixel = kRegNotUsed;   // the shader's own use of the perspective per-pixel i/j: must be r0.x when there are prefetches
  bool helpers_needed_after = true;       // an instruction other than the prefetches needs helper invocations (ENDOFQUAD otherwise)
};
// SP_PS_INITIAL_TEX_LOAD_CNTL (COUNT, IJ_WRITE_DISABLE, ENDOFQUAD; on A7xx+ CONSTSLOTID and CONSTSLOTID4COORD 0x1ff), then the command
// and, when there are prefetches, the index of each. NotSupported for prefetches on chips without texture prefetch.
[[nodiscard]] ProgramStatus write_texture_prefetch(const ChipInfo& chip, const TexturePrefetchState& state, AdrenoIr3StateSink& sink);

// --- 11.3.2 fragment shader outputs ----------------------------------------------------------------------------------------------------

struct ColorOutput {
  uint8_t regid = kRegNotUsed;
  bool half = false;                   // HALF_PRECISION
  uint8_t components = 0xf;            // the components the render target receives
};
struct FragmentOutputs {
  uint8_t depth = kRegNotUsed, sample_mask = kRegNotUsed, stencil_ref = kRegNotUsed;
  bool dual_source = false;            // dual-source blending (colour 0 and 1 feed one target)
  ArrayView<const ColorOutput> colors; // render targets 0 .. n-1 (at most 8); a target the shader does not write has regid 0xfc
};
// SP_PS_OUTPUT_CNTL, SP_PS_MRT_CNTL, SP_PS_OUTPUT_REG[n], SP_PS_OUTPUT_MASK, RB_PS_OUTPUT_CNTL, RB_PS_MRT_CNTL, RB_PS_OUTPUT_MASK.
[[nodiscard]] ProgramStatus write_fragment_outputs(const ChipInfo& chip, const FragmentOutputs& outputs, AdrenoIr3StateSink& sink);

// --- 11.4 varying linkage ------------------------------------------------------------------------------------------------------------

struct VaryingOutput {
  uint8_t regid = 0;                   // first GPR component of the output
  uint8_t compmask = 0xf;              // components written
  uint8_t location = 0;                // OUTLOC: the varying location in components
};
// SP_xS_OUTPUT_CNTL, SP_xS_OUTPUT[n] (two outputs per register) and SP_xS_VPC_DEST[n] (four locations per register) of the last
// geometry stage (VS, DS or GS; at most 32 outputs). `gs_flags_regid` is the GS vertex-flags output (SP_GS_OUTPUT_CNTL.FLAGS_REGID).
[[nodiscard]] ProgramStatus write_output_map(const ChipInfo& chip, Stage stage, ArrayView<const VaryingOutput> outputs, uint8_t gs_flags_regid,
                                             AdrenoIr3StateSink& sink);

struct FragmentVaryings {
  uint32_t total_components = 0;       // the varying components the FS reads up to (highest location + size): NUMNONPOSVAR
  uint32_t read_mask[4] = {};          // bit n: location n is read (VPC_VARYING_LM_TRANSFER_CNTL_DISABLE is the inverse)
  uint8_t primitive_id_location = 0xff;// 0xff when the FS does not read it
  uint8_t view_id_location = 0xff;
};
// VPC_PS_CNTL (NUMNONPOSVAR padded by 4 when the vec4 count is odd on chips with QCTDD08049535, PRIMIDLOC, VARYING, VIEWIDLOC) and the
// four VPC_VARYING_LM_TRANSFER_CNTL_DISABLE registers.
[[nodiscard]] ProgramStatus write_fragment_varyings(const ChipInfo& chip, const FragmentVaryings& varyings, AdrenoIr3StateSink& sink);

// VPC_VARYING_INTERP_MODE and VPC_VARYING_REPLACE_MODE: 2 bits per component, 16 components per register, 8 registers each. `interp`
// and `replace` hold one code (0-3) per component location (at most 128 each); the codes are the hardware's, passed through.
[[nodiscard]] ProgramStatus write_varying_modes(const ChipInfo& chip, ArrayView<const uint8_t> interp, ArrayView<const uint8_t> replace,
                                                AdrenoIr3StateSink& sink);

// The location bary.f sees for an output location: OUTLOC + 8 on A3xx/A4xx (the first 8 locations hold the position), OUTLOC later.
constexpr uint32_t bary_location(const ChipInfo& chip, uint32_t outloc) {
  return chip.generation <= Generation::A4xx ? outloc + 8 : outloc;
}

// A3xx-A5xx: the output map must name every location the fragment shader reads, unwritten ones pointing at r0.x, or the GPU hangs; A3xx
// also needs a position output. Appends to `out` (starting at `*count`) an r0.x entry for each read location (bit n of `fs_read_mask`)
// that no output covers, and says whether a position output at r0.x must be added. Nothing on chips without the quirk. False when `out`
// is too small.
struct LegacyMapCompletion {
  uint32_t added = 0;
  bool position_at_r0 = false;
};
[[nodiscard]] bool complete_legacy_output_map(const ChipInfo& chip, ArrayView<const VaryingOutput> outputs, const uint32_t (&fs_read_mask)[4],
                                              bool has_position, ArrayView<VaryingOutput> out, LegacyMapCompletion* result);

}  // namespace hardware::adreno_ir3
