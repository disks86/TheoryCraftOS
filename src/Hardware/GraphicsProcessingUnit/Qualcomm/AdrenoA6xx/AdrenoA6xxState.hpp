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

// The per-draw 3D state of the A6xx user-space library as PM4 (docs/Hardware/Qualcomm/AdrenoA6xx.md 11, the register companion
// AdrenoA6xx.Registers.md and its enums in AdrenoA6xx.CpAndDescriptors.md; the shader-facing registers come from the Ir3 unit,
// Ir3ShaderIsa.md 5.4, 10, 11.3, 11.4). These are the bodies of the draw-state groups of 11.2 (PROG, VTXSTATE, VBO, CONST, FS_TEX,
// RASTERIZER, ZSA, BLEND, SCISSOR, BLEND_COLOR) and the draw packet:
//
//   A6xxPm4Sink        the adreno_ir3::AdrenoIr3StateSink that frames the Ir3 unit's register writes and load-state bodies as type-4 and
//                      type-7 packets, merging its masked writes (SP_MODE_CNTL, GRAS_CL_INTERP_CNTL, SP_PS_INITIAL_TEX_LOAD_CNTL) with the
//                      other fields of the register
//   emit_program()     a vertex and a fragment shader compiled by the Ir3 backend: the stage registers and the load sequence (Ir3 10), the
//                      HS/DS/GS stages off, vertex fetch (VFD), the varying linkage with the position slot (VPC_VS_CNTL, PC_VS_CNTL), the
//                      fragment inputs and outputs
//   emit_raster()      clipping, cull, winding, depth, stencil and the Z mode
//   emit_blend()       RB_MRT[i].CONTROL / BLEND_CONTROL, RB_BLEND_CNTL, SP_BLEND_CNTL, the blend constant
//   emit_viewport()    GRAS_CL_VIEWPORT[0], its Z clamp (GRAS and RB copies), the viewport and screen scissors
//   emit_vertex_buffers(), emit_textures(), emit_constants(), emit_draw()
//
// Each emitter checks its whole input before it writes anything and appends through an adreno_cs::StreamWriter for Generation::A6xx; check
// the status it returns (Writer: the writer failed, out of memory mostly). Floats are bit patterns: nothing here computes in floating point, so
// this builds for the AArch64 kernel.
//
// Decisions the document leaves open (status file, open gaps): SP_MODE_CNTL is based on CONSTANT_DEMOTION_ENABLE with ISAMMODE_GL; for the
// texture block SB6_FS_TEX the sampler table is loaded as ST6_SHADER and the texture table as ST6_CONSTANTS; lines are 1 pixel wide and
// points 1 pixel; the first vertex provokes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a6xx {

// ---- Enums of AdrenoA6xx.CpAndDescriptors.md and AdrenoCommandStream.Packets.md that the state uses ----
namespace hw {
// adreno_compare_func
inline constexpr uint8_t kFuncNever = 0, kFuncLess = 1, kFuncEqual = 2, kFuncLequal = 3, kFuncGreater = 4, kFuncNotequal = 5, kFuncGequal = 6,
                         kFuncAlways = 7;
// adreno_stencil_op (KEEP .. DECR_WRAP)
inline constexpr uint8_t kStencilKeep = 0, kStencilReplace = 2, kStencilOpMax = 7;
// a6xx_ztest_mode
inline constexpr uint8_t kEarlyZ = 0, kLateZ = 1;
// a6xx_polygon_mode
inline constexpr uint8_t kPolymodeTriangles = 3;
// adreno_rb_blend_factor (the highest code, FACTOR_ONE_MINUS_SRC1_ALPHA; 2, 3 and 17-19 are holes) and a3xx_rb_blend_opcode
inline constexpr uint8_t kFactorZero = 0, kFactorOne = 1, kFactorSrcAlpha = 6, kFactorOneMinusSrcAlpha = 7, kFactorMax = 23;
inline constexpr uint8_t kBlendOpAdd = 0, kBlendOpMax = 4;
// a3xx_rop_code
inline constexpr uint8_t kRopCopy = 12;
// pc_di_primtype, pc_di_src_sel, pc_di_vis_cull_mode, a4xx_index_size
inline constexpr uint8_t kPrimPointList = 9, kPrimLineList = 2, kPrimLineStrip = 3, kPrimTriList = 4, kPrimTriFan = 5, kPrimTriStrip = 6;
inline constexpr uint8_t kSrcSelDma = 0, kSrcSelAutoIndex = 2;
inline constexpr uint8_t kIgnoreVisibility = 0, kUseVisibility = 1;
inline constexpr uint8_t kIndexSize16 = 1, kIndexSize32 = 2;
// a6xx_isam_mode
inline constexpr uint8_t kIsamModeGl = 2;
}  // namespace hw

enum class StateStatus : uint8_t {
  Ok,
  BadArgument,      // a value outside its register field, a shader of the wrong stage, more attributes or targets than the hardware has
  Unsupported,      // something these emitters do not drive (vertex-stage textures, more varyings than VPC holds)
  ProgramRefused,   // an Ir3 helper refused its input
  Writer,           // the stream writer failed (out of memory, mostly)
};
const char* state_status_name(StateStatus status);

// The SP_MODE_CNTL value the program state starts from: CONSTANT_DEMOTION_ENABLE with ISAMMODE_GL.
inline constexpr uint32_t kSpModeCntlBase = 1u | (uint32_t{hw::kIsamModeGl} << 1);

// The Ir3 unit's sink, writing PM4 through `out`. A masked write is merged with the last value this sink wrote (or set_base gave) to the
// register, and the merged value is written whole.
class A6xxPm4Sink final : public adreno_ir3::AdrenoIr3StateSink {
 public:
  explicit A6xxPm4Sink(adreno_cs::StreamWriter& out) : out_(out) {}
  [[nodiscard]] bool write_register(uint32_t offset, uint32_t value, uint32_t mask) override;
  [[nodiscard]] bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) override;
  // Writes `value` now and keeps it as the register's value for the masked writes that follow.
  [[nodiscard]] bool set_base(uint32_t offset, uint32_t value);

 private:
  [[nodiscard]] bool write(uint32_t offset, uint32_t value, uint32_t mask, bool keep);
  struct Entry {
    uint32_t offset = 0, value = 0;
  };
  static constexpr uint32_t kEntries = 16;   // registers written whole and then masked; the Ir3 sequence uses three
  Entry entries_[kEntries];
  uint32_t count_ = 0;
  adreno_cs::StreamWriter& out_;
};

// ---------------------------------------------------------------------------------------------------------------------------- program

inline constexpr uint32_t kMaxFetches = 32;        // VFD_FETCH_INSTR / VFD_DEST_CNTL
inline constexpr uint32_t kMaxVertexBuffers = 32;  // VFD_VERTEX_BUFFER
inline constexpr uint32_t kMaxColorTargets = 8;    // RB_MRT
inline constexpr uint32_t kMaxOutputMap = 32;      // SP_VS_OUTPUT (two per register, 16 registers)
inline constexpr uint32_t kVaryingComponents = 128;
inline constexpr uint32_t kMaxTextures = 16;

// One vertex attribute: the vertex shader input it feeds, the buffer and byte offset it is read from, its FMT6 code and swap.
struct AttributeFetch {
  uint8_t input = 0;          // the TGSI input index (IN[input])
  uint8_t buffer = 0;         // VFD_VERTEX_BUFFER index
  uint16_t offset = 0;        // bytes from the start of the vertex (12 bits)
  uint8_t format = 0;         // fmt6 (a format with a vertex column in AdrenoA6xx.Formats.md)
  uint8_t swap = 0;           // a3xx_color_swap
  bool integer = false;       // a pure-integer format (FLOAT clear)
  bool instanced = false;
  uint32_t step_rate = 1;     // VFD_FETCH_INSTR[i].STEP_RATE (instanced only), at least 1
};

struct ProgramInput {
  const adreno_ir3::ChipInfo* isa = nullptr;
  const gpu::ShaderMetadata* vs = nullptr;
  uint64_t vs_code = 0;       // GPU address of the vertex shader object (128-byte aligned)
  const gpu::ShaderMetadata* fs = nullptr;
  uint64_t fs_code = 0;
  bool fs_color0_writes_all = false;   // TGSI FS_COLOR0_WRITES_ALL_CBUFS: every target takes COLOR[0]
  uint32_t color_targets = 1;          // 1 .. 8
  ArrayView<const AttributeFetch> attributes;
};

struct ProgramInfo {
  uint32_t vs_constlen = 0, fs_constlen = 0;   // vec4
  uint32_t fs_textures = 0;                    // highest sampler used + 1
  bool fs_late_z = false;                      // the fragment shader may discard or writes depth (the Z mode must be LATE_Z)
  uint32_t vpc_stride = 0;                     // STRIDE_IN_VPC (components)
  uint32_t position_location = 0;
  uint32_t fetches = 0;                        // attributes fetched (DECODE_CNT)
  uint32_t vertex_buffers = 0;                 // FETCH_CNT
};

// The whole program state of a pipeline. The Z mode is emit_raster()'s (it depends on the depth test as well). Refused before anything is
// written: a missing or wrong-stage shader, an unaligned code address, more targets or attributes than the hardware has, an attribute that
// names an input the shader lacks, an offset beyond 12 bits or a step rate of 0, a vertex shader without a position or with textures.
[[nodiscard]] StateStatus emit_program(const ProgramInput& input, adreno_cs::StreamWriter& out, ProgramInfo* info);

// ---------------------------------------------------------------------------------------------------------------------------- raster

struct StencilFace {
  uint8_t func = hw::kFuncAlways, fail = 0, zpass = 0, zfail = 0;   // adreno_compare_func, adreno_stencil_op
  uint8_t ref = 0, mask = 0xff, write_mask = 0xff;
};

struct RasterInput {
  bool cull_front = false, cull_back = false;
  bool front_cw = false;          // FRONT_CW: a clockwise triangle (as the framebuffer shows it) is a front face
  bool depth_test = false, depth_write = false;
  uint8_t depth_func = hw::kFuncLequal;
  bool stencil = false;
  bool separate_back = false;     // the back face has its own state (else it takes the front's)
  StencilFace front, back;
  bool late_z = false;            // the fragment shader may discard or writes depth (ProgramInfo::fs_late_z)
  bool depth_clip = true;         // clip against the near and far planes (else clamp to the viewport's range)
};
// GRAS_CL_CNTL (Z range 0..1), GRAS_SU_CNTL, the point size and polygon offset, RB_DEPTH_CNTL / GRAS_SU_DEPTH_CNTL, the Z mode of both
// planes (LATE_Z without a depth test or with a shader that may discard or write depth, else EARLY_Z), RB_STENCIL_CNTL / GRAS_SU_STENCIL_CNTL
// and the reference, mask and write mask. Refused: a compare function or stencil operation outside its enum.
[[nodiscard]] StateStatus emit_raster(const RasterInput& input, adreno_cs::StreamWriter& out);

// ---------------------------------------------------------------------------------------------------------------------------- blend

struct BlendTarget {
  bool enable = false;
  uint8_t src_rgb = hw::kFactorOne, dst_rgb = hw::kFactorZero, op_rgb = hw::kBlendOpAdd;
  uint8_t src_alpha = hw::kFactorOne, dst_alpha = hw::kFactorZero, op_alpha = hw::kBlendOpAdd;
  uint8_t write_mask = 0xf;
};
struct BlendInput {
  uint32_t targets = 1;                  // 1 .. 8; targets past it write nothing
  BlendTarget target[kMaxColorTargets];
  bool independent = false;
  uint32_t constant[4] = {0, 0, 0, 0};   // binary32 bit patterns, red .. alpha
};
// Refused: no targets or more than 8, a factor that is not one of the enum's (the holes 2, 3, 17-19 included), an opcode above MAX, a write
// mask above 0xf.
[[nodiscard]] StateStatus emit_blend(const BlendInput& input, adreno_cs::StreamWriter& out);

// ---------------------------------------------------------------------------------------------------------------------------- viewport

struct Rect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // inclusive corners
  bool empty = false;                        // nothing passes (TL (1, 1), BR (0, 0) is written)
};
struct ViewportInput {
  uint32_t offset[3] = {}, scale[3] = {};   // GRAS_CL_VIEWPORT[0] X/Y/Z OFFSET and SCALE (binary32 bits)
  uint32_t z_min = 0, z_max = 0x3f800000;   // the Z clamp (binary32 bits), GRAS_CL_VIEWPORT_ZCLAMP[0] and RB_VIEWPORT_ZCLAMP
  Rect viewport;                            // GRAS_SC_VIEWPORT_SCISSOR[0]: the viewport's pixels inside the framebuffer
  Rect scissor;                             // GRAS_SC_SCREEN_SCISSOR[0]
};
// Refused: a rectangle with inverted corners or a corner at or beyond 16384 (the 14-bit window coordinates).
[[nodiscard]] StateStatus emit_viewport(const ViewportInput& input, adreno_cs::StreamWriter& out);

// ---------------------------------------------------------------------------------------------------------------------------- resources

struct VertexBuffer {
  uint64_t address = 0;
  uint32_t size = 0, stride = 0;   // stride below 4096 (12 bits)
};
// VFD_VERTEX_BUFFER[0 .. n-1] and SIZE 0 for the rest of the 32, so a stale address is never fetched. Refused: more than 32 buffers, an
// address above 49 bits, a stride beyond 12 bits.
[[nodiscard]] StateStatus emit_vertex_buffers(ArrayView<const VertexBuffer> buffers, adreno_cs::StreamWriter& out);

// The fragment stage's non-bindless texture state: CP_LOAD_STATE6_FRAG of the sampler table (ST6_SHADER) and the texture table
// (ST6_CONSTANTS) from memory (SS6_INDIRECT, block SB6_FS_TEX), SP_PS_SAMPLER_BASE, SP_PS_TEXMEMOBJ_BASE and SP_PS_TSIZE. `count` 1 .. 16;
// the texture table 64-byte aligned (16-dword descriptors), the sampler table 16-byte aligned (4-dword descriptors), both below 2^49.
[[nodiscard]] StateStatus emit_textures(uint64_t textures, uint64_t samplers, uint32_t count, adreno_cs::StreamWriter& out);

// The push constants of a stage at c0 (CP_LOAD_STATE6_GEOM / FRAG, direct), cut at the stage's constlen. Nothing for no data or constlen 0.
[[nodiscard]] StateStatus emit_constants(const adreno_ir3::ChipInfo& isa, adreno_ir3::Stage stage, uint32_t constlen,
                                         ArrayView<const uint32_t> dwords, adreno_cs::StreamWriter& out);

// ---------------------------------------------------------------------------------------------------------------------------- draw

struct DrawInput {
  uint8_t primitive = hw::kPrimTriList;   // pc_di_primtype (6 bits)
  bool indexed = false;
  uint8_t index_size = hw::kIndexSize16;  // a4xx_index_size: 16-bit or 32-bit (8-bit indices are not offered)
  uint64_t index_address = 0;     // the first index read, aligned to the index size
  uint32_t max_indices = 0;       // indices readable from index_address (INDX_SIZE)
  uint32_t count = 0;             // vertices or indices
  uint32_t instances = 1;
  uint32_t first_vertex = 0;      // non-indexed: VFD_INDEX_OFFSET
  int32_t vertex_offset = 0;      // indexed: VFD_INDEX_OFFSET (the base vertex)
  uint32_t first_instance = 0;    // VFD_INSTANCE_START_OFFSET
  bool use_visibility = false;    // VIS_CULL USE_VISIBILITY: the draw is in a pass whose bins skip it by the binning pass's stream
};
// VFD_INDEX_OFFSET, VFD_INSTANCE_START_OFFSET and CP_DRAW_INDX_OFFSET (DI_SRC_SEL_AUTO_INDEX with three payload dwords, or DI_SRC_SEL_DMA
// with the first index 0, the index address and INDX_SIZE). Nothing for a count or instance count of 0. Refused: a primitive beyond 6 bits,
// an index size other than 16 or 32 bits, an index address above 49 bits or not aligned to the index size, fewer readable indices than the
// count.
[[nodiscard]] StateStatus emit_draw(const DrawInput& input, adreno_cs::StreamWriter& out);

}  // namespace hardware::adreno_a6xx
