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

// Shader program state of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 11 "Shaders"), for shaders compiled by the ir3 unit
// (src/Hardware/GraphicsProcessingUnit/Qualcomm/Ir3, docs/Hardware/Qualcomm/Ir3ShaderIsa.md):
//
//   compile_shader             TGSI to an ir3 object for this chip (AdrenoIr3ShaderBackend), never encoded here
//   stage_from_binary          the per-stage facts the registers need (instrlen, footprints, branch stack, constlen) from the metadata
//   place_instructions         the 64 shared 16-instruction units of VS + FS: both, the FS alone, the VS alone, or neither preloaded
//   link_varyings              VS outputs to FS input locations, unread FS inputs pointed at r0.x (the A3xx-A5xx hang quirk),
//                              position, point size, clip distances and stream-out-only outputs appended after the FS inputs
//   emit_graphics_program      HLSQ/SP config, control, constlen/instrlen, object starts and private memory of VS and FS (HS, DS,
//                              GS and CS written disabled), the code preloads (CP_LOAD_STATE4 ST4_SHADER), the output map, VPC
//                              packing and interpolation, the FS system values (HLSQ_CONTROL_0..4, RB_RENDER_CONTROL0/1, GRAS_CNTL),
//                              the FS outputs and MRT formats, then HLSQ_UPDATE_CNTL 0x020fffff, VPC_GS_SIV_CNTL, SP_SP_CNTL
//   emit_vertex_fetch          VFD_FETCH, VFD_DECODE, VFD_DEST_CNTL, VFD_CONTROL_0..5
//   emit_stream_out            CP_CONTEXT_REG_BUNCH with VPC_SO_BUF_CNTL, the strides, VPC_SO_MAPPING_WPTR reset and VPC_SO_PROG
//   emit_compute_program       the CS registers, HLSQ_CS_CNTL_0/1, the preload (32 units at most), HLSQ_UPDATE_CNTL 0x1f00000
//
// Register offsets are dword offsets. Constant offsets and lengths are programmed in units of 4 vec4 (section 11); the VS constants
// start at 0 and the FS constants follow them.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxLimits.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a5xx {

enum class ProgramError : uint8_t {
  None,
  BadArgument,   // a missing stage, a misaligned address, a register id or location outside its field, a shader of another generation
  TooLarge,      // more outputs, locations, constants or attributes than the registers hold
  Compile,       // the ir3 backend refused the program (ShaderBinary::message says why)
  Stream,        // the command writer failed
};
const char* program_error_name(ProgramError error);

inline constexpr uint8_t kNoRegister = 0xfc;            // r63.x: "not used" in every regid field
inline constexpr uint32_t kInstructionUnits = 64;       // shared VS + FS instruction memory, units of 16 instructions
inline constexpr uint32_t kComputePreloadUnits = 32;    // compute shaders longer than this run from memory
inline constexpr uint32_t kConstantFileVec4 = 512;      // the shared constant space
inline constexpr uint32_t kMaxGraphicsConstVec4 = 448;  // per graphics stage (the top 64 vec4 hold the UAV table)
inline constexpr uint32_t kMaxComputeConstVec4 = 192;
inline constexpr uint32_t kMaxVaryingLocations = 128;   // VPC_VAR_DISABLE[0..3], 2-bit modes in 8 registers of 16
inline constexpr uint32_t kMaxOutputEntries = 32;       // SP_VS_OUT_REG[16] x 2, SP_VS_VPC_DST_REG[8] x 4
inline constexpr uint32_t kMaxVertexElements = 32;

// --- Compiling through ir3 ---

// The ir3 parameters of an A5xx chip ID (0x05030002 ...); empty for an ID the ir3 table does not know or of another generation.
[[nodiscard]] Optional<adreno_ir3::ChipInfo> ir3_chip(uint32_t chip_id);
// Compiles TGSI text (or the parsed form) for the chip. Compile with ShaderBinary::message on refusal.
[[nodiscard]] ProgramError compile_shader(allocators::IAllocator& allocator, const adreno_ir3::ChipInfo& chip, const gpu::ShaderSource& source,
                                          const gpu::ShaderOptions& options, gpu::ShaderBinary& out);

// --- One stage ---

struct StageState {
  bool present = false;
  uint64_t address = 0;            // the object in GPU memory (SP_xS_OBJ_START and the preload source), 32-byte aligned
  uint32_t instrlen = 0;           // code length in units of 16 instructions (at least 1)
  uint32_t full_footprint = 0;     // highest full register + 1 (FULLREGFOOTPRINT, 6 bits)
  uint32_t half_footprint = 0;     // highest half register + 1 (HALFREGFOOTPRINT, 6 bits)
  uint32_t branch_stack = 0;       // BRANCHSTACK as programmed (adreno_ir3::branch_stack_field)
  bool four_quads = false;         // THREADSIZE FOUR_QUADS (double wave size); TWO_QUADS otherwise
  uint32_t constlen = 0;           // vec4, a multiple of 4
  bool ssbo = false;               // HLSQ_xS_CNTL.SSBO_ENABLE
  bool pixlod = false;             // FS: PIXLODENABLE (implicit-LOD texture sampling)
  uint32_t private_bytes_per_fiber = 0;   // spills and stack; 0: none
  uint64_t private_address = 0;    // SP_xS_PVT_MEM_ADDR (32-byte aligned) when there is private memory
  ArrayView<const uint32_t> inline_code;  // non-empty: preload with the code inline in the packet instead of from `address`
};

// The stage's facts from an ir3 binary of this generation placed at `address`. BadArgument for a binary of another generation, merged
// registers, or a misaligned address.
[[nodiscard]] ProgramError stage_from_binary(const adreno_ir3::ChipInfo& chip, const gpu::ShaderBinary& binary, uint64_t address, StageState* out);

// --- Instruction memory placement ---

struct InstructionPlacement {
  bool vs_preloaded = false, fs_preloaded = false;
  uint32_t vs_offset = 0;          // SHADEROBJOFFSET of the VS (0)
  uint32_t fs_offset = 0;          // 64 - FS length
};
// VS + FS within 64 units: both; otherwise the FS if it fits, otherwise the VS, otherwise neither (section 11).
InstructionPlacement place_instructions(uint32_t vs_units, uint32_t fs_units);
constexpr bool compute_preloaded(uint32_t cs_units) { return cs_units <= kComputePreloadUnits; }

// --- Varying linkage ---

enum class OutputKind : uint8_t { Varying, Position, PointSize, ClipDistance };
struct VertexOutput {
  OutputKind kind = OutputKind::Varying;
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::Generic;   // Varying: the semantic and index matched with the FS inputs
  uint8_t index = 0;               // ClipDistance: 0 (distances 0-3) or 1 (4-7)
  uint8_t regid = 0;               // first GPR component written
  uint8_t mask = 0xf;              // components written
};
struct FragmentInput {
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::Generic;
  uint8_t index = 0;
  uint8_t location = 0;            // first varying location (component), as the FS fetches it
  uint8_t mask = 0xf;              // components read
  bool flat = false;
};
// An output that only stream-out reads gets a location after the FS inputs and the position.
struct StreamOutTarget {
  uint32_t output = 0;             // index into the VS outputs
  uint8_t first_component = 0;
  uint8_t components = 1;          // 1-4
  uint8_t buffer = 0;              // 0-3
  uint32_t byte_offset = 0;        // within the vertex in that buffer, 4-byte aligned, below 2048
};
struct StreamOut {
  ArrayView<const StreamOutTarget> targets;
  uint32_t strides[4] = {};        // bytes per vertex of each buffer (0: unused)
};

struct LinkOptions {
  bool flat_shade_colors = false;  // COLOR inputs flat (glShadeModel(GL_FLAT))
  uint32_t sprite_coord_enable = 0;// GENERIC indices replaced by the point-sprite coordinate
  bool sprite_coord_upper_left = true;   // T (upper-left origin) or 1 - T
  uint8_t clip_plane_enable = 0;   // clip distances used as clip planes (bit n: distance n)
  uint8_t cull_distance_mask = 0;  // distances used for culling
  const StreamOut* stream_out = nullptr;
};

struct OutputEntry {
  uint8_t regid = 0;
  uint8_t mask = 0;
  uint8_t location = 0;
};
struct Linkage {
  OutputEntry entries[kMaxOutputEntries];
  uint32_t entry_count = 0;
  uint32_t read_mask[4] = {};      // locations the FS reads (VPC_VAR_DISABLE is the inverse)
  uint32_t fs_components = 0;      // NUMNONPOSVAR: the varying components the FS reads up to
  uint32_t stride = 0;             // STRIDE_IN_VPC: highest location written + 1
  uint8_t position_location = 0xff, point_size_location = 0xff;
  uint8_t clip_location[2] = {0xff, 0xff};
  uint8_t clip_mask = 0, cull_mask = 0;
  uint8_t interp[kMaxVaryingLocations] = {};   // a5xx_varying_interp_mode per location
  uint8_t replace[kMaxVaryingLocations] = {};  // point-sprite replacement per location (0 none, 1 S, 2 T, 3 1-T)
  uint8_t stream_location[16] = {};            // the location of each stream-out target's first component
  uint32_t stream_targets = 0;
  bool fs_reads_varyings = false;
};
[[nodiscard]] ProgramError link_varyings(const adreno_ir3::ChipInfo& chip, ArrayView<const VertexOutput> vs, ArrayView<const FragmentInput> fs,
                                         const LinkOptions& options, Linkage* out);

// The VS outputs and FS inputs an ir3 binary declares (ShaderMetadata outputs/inputs with the target masks). Up to `out.size()` entries;
// the count, or empty when the binary is of the other stage or `out` is too small.
[[nodiscard]] Optional<uint32_t> vertex_outputs_of(const gpu::ShaderBinary& vs, ArrayView<VertexOutput> out);
[[nodiscard]] Optional<uint32_t> fragment_inputs_of(const gpu::ShaderBinary& fs, ArrayView<FragmentInput> out);

// --- Fragment system values and outputs ---

struct FragmentSystemValues {
  uint8_t face = kNoRegister, sample_id = kNoRegister, sample_mask = kNoRegister, center_rhw = kNoRegister;
  uint8_t ij_persp_pixel = kNoRegister, ij_linear_pixel = kNoRegister, ij_persp_centroid = kNoRegister, ij_linear_centroid = kNoRegister;
  uint8_t ij_persp_sample = kNoRegister, ij_linear_sample = kNoRegister;
  uint8_t frag_coord_xy = kNoRegister, frag_coord_zw = kNoRegister;
  uint8_t frag_coord_mask = 0;     // COORD_MASK: the components of the fragment coordinate read
};
struct RenderTargetFormat {
  uint32_t color_format = 0;       // a5xx_color_fmt (SP_FS_MRT_REG)
  bool srgb = false, sint = false, uint = false;
};
struct FragmentOutputs {
  uint8_t color_regid[kMaxRenderTargets] = {kNoRegister, kNoRegister, kNoRegister, kNoRegister,
                                            kNoRegister, kNoRegister, kNoRegister, kNoRegister};
  bool color_half[kMaxRenderTargets] = {};
  uint8_t depth = kNoRegister, sample_mask = kNoRegister;
  bool dual_source = false;
  uint32_t render_targets = 0;     // MRT count (0-8)
  RenderTargetFormat formats[kMaxRenderTargets];
};

// The FS system values and colour/depth outputs of an ir3 binary (the i/j pair, COLOR[k], the depth output; FS_COLOR0_WRITES_ALL_CBUFS
// spreads colour 0). BadArgument for a binary of the other stage.
[[nodiscard]] ProgramError fragment_state_of(const gpu::ShaderBinary& fs, FragmentSystemValues* values, FragmentOutputs* outputs);

// --- Whole programs ---

struct GraphicsProgram {
  StageState vs, fs;
  const Linkage* linkage = nullptr;
  FragmentSystemValues fs_values;
  FragmentOutputs fs_outputs;
};
// Everything of section 11 "Shaders" for a VS + FS pipeline, the stream-out excepted (emit_stream_out).
[[nodiscard]] ProgramError emit_graphics_program(const adreno_ir3::ChipInfo& chip, adreno_cs::StreamWriter& out, const GraphicsProgram& program);

struct VertexBufferBinding {
  uint64_t address = 0;
  uint32_t size = 0;               // bytes from address
  uint32_t stride = 0;
};
struct VertexElement {
  uint32_t buffer = 0;             // fetch slot (VFD_DECODE.IDX)
  uint32_t format = 0;             // a5xx_vtx_fmt
  uint32_t swap = 0;               // a3xx_color_swap
  bool pure_integer = false;       // UINT/SINT: no FLOAT conversion
  uint32_t offset = 0;             // byte offset in the vertex (12 bits)
  bool instanced = false;
  uint32_t step_rate = 1;          // instances per element when instanced
  uint8_t regid = 0;               // VFD_DEST_CNTL REGID: where the VS reads the attribute
  uint8_t writemask = 0xf;
};
struct VertexFetch {
  ArrayView<const VertexBufferBinding> buffers;
  ArrayView<const VertexElement> elements;
  uint8_t vertex_id = kNoRegister, instance_id = kNoRegister;   // VFD_CONTROL_1
};
[[nodiscard]] ProgramError emit_vertex_fetch(adreno_cs::StreamWriter& out, const VertexFetch& fetch);

// A vertex element of a format from the Formats companion by name ("R32G32B32A32_FLOAT"): format, swap and pure_integer. Empty for a
// name the table does not have or a format without a vertex form.
struct VertexFormat {
  uint32_t format = 0, swap = 0;
  bool pure_integer = false;
};
[[nodiscard]] Optional<VertexFormat> vertex_format(StringView name);

// The stream-out programme for the linkage's targets (link_varyings with LinkOptions::stream_out), with the buffers enabled.
[[nodiscard]] ProgramError emit_stream_out(adreno_cs::StreamWriter& out, const Linkage& linkage, const StreamOut& stream_out);

struct ComputeProgram {
  StageState cs;
  uint8_t work_group_id = kNoRegister;   // HLSQ_CS_CNTL_0 WGIDCONSTID (x; y and z follow)
  uint8_t local_id = kNoRegister;        // LOCALIDREGID
};
[[nodiscard]] ProgramError emit_compute_program(const adreno_ir3::ChipInfo& chip, adreno_cs::StreamWriter& out, const ComputeProgram& program);

// SP_xS_CTRL_REG0 of a VS-like stage (FS extras: VARYING, PIXLODENABLE, 0x40000), for tests.
uint32_t ctrl_reg0(const StageState& stage, bool preloaded, bool fragment, bool varyings);

}  // namespace hardware::adreno_a5xx
