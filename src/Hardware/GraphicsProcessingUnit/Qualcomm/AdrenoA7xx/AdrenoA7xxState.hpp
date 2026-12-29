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

// The draw state of the A7xx 3D path as PM4 packets (docs/Hardware/Qualcomm/AdrenoA7xx.md 11, which takes the A6xx 3D state of AdrenoA6xx.md
// and the register companion AdrenoA7xx.Registers.md; the shader-facing registers come from the Ir3 unit, Ir3ShaderIsa.md 5.4, 10, 11.3, 11.4):
//
//   Pm4StateSink       the adreno_ir3::AdrenoIr3StateSink that frames the Ir3 unit's register writes and load-state bodies as type-4/type-7
//                      packets, merging its masked writes with the fields this unit owns (SP_MODE_CNTL, SP_PS_WAVE_CNTL, SP_PS_CNTL_1, ...)
//   emit_program()     a vertex and a fragment shader compiled by the Ir3 backend: the stage registers and load sequence (Ir3 10), the other
//                      stages disabled, the vertex fetch (VFD), the varying linkage with the position slot (VPC_VS_CNTL, PC_VS_CNTL), the
//                      fragment inputs, outputs and the Z mode
//   emit_raster()      cull, winding, depth and stencil
//   emit_blend()       RB_MRT_CONTROL / RB_MRT_BLEND_CONTROL per target, RB_BLEND_CNTL, SP_BLEND_CNTL, the blend constant
//   emit_viewport()    GRAS_CL_VIEWPORT, the viewport and screen scissors, the Z clamp
//   emit_vertex_buffers(), emit_textures(), emit_constants(), emit_draw()
//
// Floats are taken as bit patterns (the device computes them): nothing here uses floating point, so it builds for the AArch64 kernel too.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a7xx {

enum class StateStatus : uint8_t {
  Ok,
  BadArgument,      // a value outside its register field, a shader of the wrong stage, more attributes or targets than the hardware has
  Unsupported,      // something the device does not drive (a shader with private memory, a stage input it cannot feed)
  ProgramRefused,   // an Ir3 helper refused its input (program_status says why)
  Writer,           // the stream writer failed (out of memory, mostly)
};
const char* state_status_name(StateStatus status);

// The Ir3 unit's sink, writing PM4 through `out`. A masked write is merged with the last value this sink wrote (or set_base gave) to the
// register; the merged value is written whole.
class Pm4StateSink final : public adreno_ir3::AdrenoIr3StateSink {
 public:
  explicit Pm4StateSink(adreno_cs::StreamWriter& out) : out_(out) {}
  [[nodiscard]] bool write_register(uint32_t offset, uint32_t value, uint32_t mask) override;
  [[nodiscard]] bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) override;
  // The value of a register's other fields, for the masked writes that follow (written now).
  [[nodiscard]] bool set_base(uint32_t offset, uint32_t value) { return write_register(offset, value, 0xffffffffu); }

 private:
  struct Entry {
    uint32_t offset = 0, value = 0;
  };
  static constexpr uint32_t kEntries = 32;
  Entry entries_[kEntries];
  uint32_t count_ = 0;
  adreno_cs::StreamWriter& out_;
};

// ------------------------------------------------------------------------------------------------------------------- program

inline constexpr uint32_t kMaxFetches = 32;       // VFD_FETCH_INSTR / VFD_DEST_CNTL
inline constexpr uint32_t kMaxVertexBuffers = 32; // VFD_VERTEX_BUFFER
inline constexpr uint32_t kMaxColorTargets = 8;
inline constexpr uint32_t kMaxOutputMap = 32;     // SP_VS_OUTPUT entries
inline constexpr uint32_t kVaryingComponents = 128;

// One vertex attribute: the vertex shader input it feeds, the buffer and byte offset it is read from, and its FMT6 code.
struct AttributeFetch {
  uint8_t input = 0;          // the TGSI input index (IN[input])
  uint8_t buffer = 0;         // VFD_VERTEX_BUFFER index
  uint16_t offset = 0;        // bytes from the start of the vertex (12 bits)
  uint8_t format = 0;         // FMT6 (vertex column)
  uint8_t swap = 0;           // a3xx_color_swap
  bool integer = false;       // a pure-integer format (FLOAT clear)
  bool instanced = false;
  uint32_t step_rate = 1;     // VFD_FETCH_INSTR_STEP_RATE (instanced)
};

struct ProgramInput {
  const adreno_ir3::ChipInfo* isa = nullptr;
  const gpu::ShaderMetadata* vs = nullptr;
  uint64_t vs_code = 0;       // GPU address of the vertex shader object (128-byte aligned)
  const gpu::ShaderMetadata* fs = nullptr;
  uint64_t fs_code = 0;
  bool fs_color0_writes_all = false;   // TGSI FS_COLOR0_WRITES_ALL_CBUFS: every target takes COLOR[0]
  uint32_t color_targets = 1;
  ArrayView<const AttributeFetch> attributes;
};

struct ProgramInfo {
  uint32_t vs_constlen = 0, fs_constlen = 0;   // vec4
  uint32_t fs_textures = 0;                    // highest sampler used + 1
  uint32_t vs_textures = 0;
  bool fs_late_z = false;                      // the fragment shader may discard or writes depth (the Z mode must be LATE_Z)
  uint32_t vpc_stride = 0;                     // STRIDE_IN_VPC (components)
  uint32_t position_location = 0;
};

// The whole program state of a pipeline. The Z mode is emit_raster()'s (it depends on the depth test as well).
[[nodiscard]] StateStatus emit_program(const ProgramInput& input, adreno_cs::StreamWriter& out, ProgramInfo* info);

// ------------------------------------------------------------------------------------------------------------------- raster

struct StencilFace {
  uint8_t func = 7, fail = 0, zpass = 0, zfail = 0;   // adreno_compare_func, adreno_stencil_op
  uint8_t ref = 0, mask = 0xff, write_mask = 0xff;
};

struct RasterInput {
  bool cull_front = false, cull_back = false;
  bool front_cw = false;          // FRONT_CW: a clockwise triangle (as the window shows it) is a front face
  bool depth_test = false, depth_write = false;
  uint8_t depth_func = 3;         // adreno_compare_func (LEQUAL)
  bool stencil = false;
  bool separate_back = false;
  StencilFace front, back;
  bool late_z = false;            // the fragment shader may discard or writes depth
  bool depth_clip = true;         // clip against the near and far planes (else clamp)
};
[[nodiscard]] StateStatus emit_raster(const RasterInput& input, adreno_cs::StreamWriter& out);

// ------------------------------------------------------------------------------------------------------------------- blend

struct BlendTarget {
  bool enable = false;
  uint8_t src_rgb = 1, dst_rgb = 0, op_rgb = 0, src_alpha = 1, dst_alpha = 0, op_alpha = 0;   // adreno_rb_blend_factor, a3xx_rb_blend_opcode
  uint8_t write_mask = 0xf;
};
struct BlendInput {
  uint32_t targets = 1;
  BlendTarget target[kMaxColorTargets];
  bool independent = false;
  uint32_t constant[4] = {0, 0, 0, 0};   // binary32 bit patterns, red .. alpha
};
[[nodiscard]] StateStatus emit_blend(const BlendInput& input, adreno_cs::StreamWriter& out);

// ------------------------------------------------------------------------------------------------------------------- viewport

struct Rect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // inclusive corners
  bool empty = false;                        // nothing passes (x0 > x1 is written)
};
struct ViewportInput {
  uint32_t offset[3] = {}, scale[3] = {};   // GRAS_CL_VIEWPORT X/Y/Z OFFSET and SCALE (binary32 bits)
  uint32_t z_min = 0, z_max = 0x3f800000;   // GRAS_CL_VIEWPORT_ZCLAMP (binary32 bits)
  Rect viewport;                            // GRAS_SC_VIEWPORT_SCISSOR: the viewport's pixels inside the framebuffer
  Rect scissor;                             // GRAS_SC_SCREEN_SCISSOR
};
[[nodiscard]] StateStatus emit_viewport(const ViewportInput& input, adreno_cs::StreamWriter& out);

// ------------------------------------------------------------------------------------------------------------------- resources

struct VertexBuffer {
  uint64_t address = 0;
  uint32_t size = 0, stride = 0;
};
// VFD_VERTEX_BUFFER[0 .. n-1] and SIZE 0 for the rest of the 32 (a stale address is never fetched).
[[nodiscard]] StateStatus emit_vertex_buffers(ArrayView<const VertexBuffer> buffers, adreno_cs::StreamWriter& out);

// The fragment stage's non-bindless texture state: CP_LOAD_STATE6_FRAG of the sampler (ST6_SHADER) and texture (ST6_CONSTANTS) descriptor
// tables from memory (SS6_INDIRECT, block SB6_FS_TEX), SP_PS_SAMPLER_BASE, SP_PS_TEXMEMOBJ_BASE and SP_PS_TSIZE. `count` 1 .. 16; the texture
// table 64-byte aligned, the sampler table 16-byte aligned.
[[nodiscard]] StateStatus emit_textures(uint64_t textures, uint64_t samplers, uint32_t count, adreno_cs::StreamWriter& out);

// The push constants of a stage at c0 (CP_LOAD_STATE6_GEOM/FRAG, direct), cut at the stage's constlen.
[[nodiscard]] StateStatus emit_constants(const adreno_ir3::ChipInfo& isa, adreno_ir3::Stage stage, uint32_t constlen,
                                         ArrayView<const uint32_t> dwords, adreno_cs::StreamWriter& out);

// ------------------------------------------------------------------------------------------------------------------- draw

struct DrawInput {
  uint8_t primitive = 4;          // pc_di_primtype
  bool indexed = false;
  uint8_t index_size = 1;         // a4xx_index_size (16-bit 1, 32-bit 2)
  uint64_t index_address = 0;     // the first index read
  uint32_t max_indices = 0;       // indices readable from index_address
  uint32_t count = 0;             // vertices or indices
  uint32_t instances = 1;
  uint32_t first_vertex = 0;      // non-indexed: VFD_INDEX_OFFSET
  int32_t vertex_offset = 0;      // indexed: VFD_INDEX_OFFSET (the base vertex)
  uint32_t first_instance = 0;    // VFD_INSTANCE_START_OFFSET
};
// VFD_INDEX_OFFSET, VFD_INSTANCE_START_OFFSET and CP_DRAW_INDX_OFFSET (DI_SRC_SEL_AUTO_INDEX or DI_SRC_SEL_DMA, IGNORE_VISIBILITY).
[[nodiscard]] StateStatus emit_draw(const DrawInput& input, adreno_cs::StreamWriter& out);

}  // namespace hardware::adreno_a7xx
