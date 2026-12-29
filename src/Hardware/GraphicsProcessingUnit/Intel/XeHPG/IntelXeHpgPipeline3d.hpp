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

// The 3D notes of docs/Hardware/Intel/XeHPG.md section 11.7 and the user-space workarounds of XeHPG.Workarounds.md section 4 that act on
// them:
//  - the mesh pipeline: 3DSTATE_MESH_CONTROL / TASK_CONTROL, MESH_SHADER / TASK_SHADER with their _DATA commands, MESH_DISTRIB,
//    TASK_REDISTRIB, SBE_MESH, CLIP_MESH, and the draws 3DMESH_1D / 3DMESH_3D;
//  - 3DSTATE_URB_ALLOC_VS/HS/DS/GS/TASK/MESH with the entry limits of 1.4 and the URB size per slice (hwconfig key 68, 768 KiB without
//    it), and the URB reset after a task shader (Wa_16014390852);
//  - TBIMR: 3DSTATE_TBIMR_TILE_PASS_INFO for a render target size, and the null pixel-shader push constants every part of the family
//    needs when nothing is bound;
//  - 3DSTATE_VFG (distribution mode, granularity: Wa_14014851047, Wa_14019166699) and 3DSTATE_TE (distribution: Wa_22012699309,
//    Wa_14015055625);
//  - coarse pixel shading: 3DSTATE_CPSIZE_CONTROL_BUFFER and the size of its 8 bpp surface (one byte per 8x8 pixels);
//  - 3DPRIMITIVE, and indirect draws: EXECUTE_INDIRECT_DRAW on Arrow Lake H, MI_LOAD_REGISTER_MEM of the 3DPRIM registers elsewhere;
//  - XeHpgDrawState: the rule that the geometry stages (VS to GS) and the mesh stages are never enabled together, and the draw-time
//    workarounds (Wa_16014538804: a PIPE_CONTROL after every third 3DPRIMITIVE; Wa_22018402687: 3DSTATE_DS sent again before each
//    tessellated draw).
//
// Like IntelXeHpgRenderState, every encoder checks each value against its field and the document's rules and writes a whole command or
// nothing; a sequence that fails part-way marks the writer failed so that a half-built batch is never submitted. Field positions come
// from the generated tables (generate_commands.py). Values the document gives only as a field (no unit), such as URB entry sizes and
// starting addresses, the TBIMR batch size, the mesh data pitches and the CPS surface geometry, are taken in the field's own encoding.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

// --- Mesh and task shaders (11.7).

enum class XeHpgShaderSimd : uint8_t { Simd8 = 0, Simd16 = 1, Simd32 = 2 };
enum class XeHpgRounding : uint8_t { Rtne = 0, Up = 1, Down = 2, Rtz = 3 };

// The fields 3DSTATE_TASK_SHADER and 3DSTATE_MESH_SHADER share (dwords 1 to 6).
struct XeHpgMeshStageShader {
  uint64_t kernel_start = 0;             // offset from the instruction base, 64-byte aligned, below 2^48
  uint32_t local_x = 1;                  // threads of a group in X, 1 to 1024 (written as Local X Maximum = local_x - 1)
  XeHpgShaderSimd simd = XeHpgShaderSimd::Simd16;
  XeHpgShaderSimd message_simd = XeHpgShaderSimd::Simd16;
  uint32_t slm_bytes = 0;                // at most 64 KiB (slm_size_code)
  uint32_t preferred_slm_bytes = 0;      // per DSS, at most 256 KiB (preferred_slm_code)
  uint32_t barriers = 0;                 // 0 to 7
  uint32_t indirect_data_length = 0;     // bytes, below 128 KiB
  XeHpgRounding rounding = XeHpgRounding::Rtne;
  bool alternate_floating_point = false; // Floating Point Mode 1
  bool denorm_set_by_kernel = false;     // Denorm Mode 1 (0: flush to zero)
  bool single_program_flow = false;
  bool software_exception = false;
  bool mask_stack_exception = false;
  bool l3_prefetch_disable = false;
  bool emit_local_id_x = false;
  bool emit_inline = false;
  bool systolic = false;                 // DPAS: DG2, ATS-M, Arrow Lake H only (as for COMPUTE_WALKER, 11.3)
  bool accesses_uav = false;
  bool xp0_required = false;
};

enum class XeHpgMeshIndexFormat : uint8_t { U888X = 0, U101010X = 1, U32 = 3, U8 = 4, U16 = 5 };
enum class XeHpgMeshTopology : uint8_t { Point = 0, Line = 1, Triangle = 2 };
struct XeHpgMeshOutput {
  uint32_t max_primitives = 1;           // 1 to 1024 (written as Maximum Primitive Count = n - 1)
  uint32_t per_primitive_pitch = 0;      // Per-Primitive Data Pitch, in the field's encoding (5 bits)
  uint32_t per_vertex_pitch = 0;         // Per-Vertex Data Pitch, likewise
  XeHpgMeshIndexFormat index_format = XeHpgMeshIndexFormat::U32;
  XeHpgMeshTopology topology = XeHpgMeshTopology::Triangle;
  bool per_primitive_data = false;
};

// Threads per group and the execution mask the two shader commands carry: ceil(local_x / simd) and the channels of the last thread.
uint32_t mesh_stage_threads(uint32_t local_x, XeHpgShaderSimd simd);

// 3DSTATE_TASK_SHADER (7 dwords) and 3DSTATE_MESH_SHADER (8 dwords). BadArgument for a value against its field or the rules above;
// Unsupported for systolic mode where there is none; NoSpace.
[[nodiscard]] XeHpgStatus emit_task_shader(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageShader& shader);
[[nodiscard]] XeHpgStatus emit_mesh_shader(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageShader& shader,
                                           const XeHpgMeshOutput& output);

// 3DSTATE_TASK_SHADER_DATA / 3DSTATE_MESH_SHADER_DATA: the indirect data (an offset from the indirect-object base, 64-byte aligned,
// below 4 GiB) and the eight inline dwords.
struct XeHpgMeshStageData {
  uint32_t indirect_data_start = 0;
  uint32_t inline_data[8] = {};
};
[[nodiscard]] XeHpgStatus emit_task_shader_data(intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageData& data);
[[nodiscard]] XeHpgStatus emit_mesh_shader_data(intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageData& data);

// 3DSTATE_TASK_CONTROL / 3DSTATE_MESH_CONTROL: the stage on or off. A disabled stage is written with every other field zero.
struct XeHpgMeshStageControl {
  bool enable = false;
  uint32_t max_threadgroups = 0;         // 0 to 511
  bool high_priority = false;            // Thread Dispatch Priority 1
  bool fused_eu_dispatch = false;
  bool statistics = false;
  uint32_t scratch_space_buffer = 0;     // surface-state offset of the scratch surface, 64-byte aligned (written as offset >> 6, 22 bits)
};
[[nodiscard]] XeHpgStatus emit_task_control(intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageControl& control);
[[nodiscard]] XeHpgStatus emit_mesh_control(intel_mem::IntelMemCommandWriter& w, const XeHpgMeshStageControl& control);

// 3DSTATE_MESH_DISTRIB.
struct XeHpgMeshDistribution {
  bool mesh_distribution_disable = false;
  bool task_distribution_disable = false;
  bool round_robin_free = false;         // Distribution Mode 1 RR_FREE, 0 RR_STRICT
  uint32_t mesh_batch_size = 0;          // 4 bits
  uint32_t task_batch_size = 0;          // 4 bits
};
[[nodiscard]] XeHpgStatus emit_mesh_distribution(intel_mem::IntelMemCommandWriter& w, const XeHpgMeshDistribution& distribution);

// 3DSTATE_TASK_REDISTRIB.
enum class XeHpgTaskRedistributionMode : uint8_t { Off = 0, RoundRobinStrict = 1, RoundRobinFree = 2 };
enum class XeHpgTaskRedistributionLevel : uint8_t { Task = 0, Bom = 1 };
struct XeHpgTaskRedistribution {
  XeHpgTaskRedistributionMode mode = XeHpgTaskRedistributionMode::Off;
  XeHpgTaskRedistributionLevel level = XeHpgTaskRedistributionLevel::Task;
  uint32_t target_mesh_batch_size = 0;   // 4 bits
  uint32_t small_task_threshold = 0;     // 3 bits
  uint32_t local_bot_accumulator_threshold = 0;   // 0 to 3 (multipliers 0, 1, 2, 4)
};
[[nodiscard]] XeHpgStatus emit_task_redistribution(intel_mem::IntelMemCommandWriter& w, const XeHpgTaskRedistribution& redistribution);

// 3DSTATE_SBE_MESH: where the setup engine reads the mesh outputs (lengths 5 bits, offsets 6 bits, in the field's 256-bit units).
struct XeHpgSbeMesh {
  uint32_t per_vertex_read_length = 0, per_vertex_read_offset = 0;
  uint32_t per_primitive_read_length = 0, per_primitive_read_offset = 0;
};
[[nodiscard]] XeHpgStatus emit_sbe_mesh(intel_mem::IntelMemCommandWriter& w, const XeHpgSbeMesh& sbe);

// 3DSTATE_CLIP_MESH: the user clip distances to cull and to clip by (a bit per distance) and whether a primitive header is present.
struct XeHpgClipMesh {
  uint8_t cull_distance_mask = 0;
  uint8_t clip_distance_mask = 0;
  bool primitive_header = false;
};
[[nodiscard]] XeHpgStatus emit_clip_mesh(intel_mem::IntelMemCommandWriter& w, const XeHpgClipMesh& clip);

// --- URB (11.7, limits of 1.4).

enum class XeHpgUrbStage : uint8_t { Vs, Hs, Ds, Gs, Task, Mesh };
inline constexpr uint32_t kUrbStageCount = 6;
struct XeHpgUrbLimits {
  uint32_t min_entries;                  // a stage that is on (entries > 0) needs at least this many (0: no minimum)
  uint32_t max_entries;
};
// Mesa's limits of 1.4: minimum VS 64, DS 34, GS 2; maximum VS 3832, HS 1548, DS 3576, GS 1548, task 1548, mesh 1548.
XeHpgUrbLimits urb_limits(XeHpgUrbStage stage);
// The URB space per slice in KiB: hwconfig key 68 when the table gives it (non-zero), else the 768 KiB of 1.4.
constexpr uint32_t urb_kib_per_slice(uint32_t hwconfig_key68) { return hwconfig_key68 != 0 ? hwconfig_key68 : 768u; }

struct XeHpgUrbAllocation {
  uint32_t entry_size = 0;               // URB Entry Allocation Size (10 bits, the field's encoding)
  uint32_t start_slice0 = 0;             // URB Starting Address Slice0 (8 bits)
  uint32_t start_slice_n = 0;            // URB Starting Address SliceN (8 bits)
  uint32_t entries_slice0 = 0;           // Number of URB Entries Slice0 (16 bits)
  uint32_t entries_slice_n = 0;          // Number of URB Entries SliceN (16 bits)
};
// 3DSTATE_URB_ALLOC_<stage>. BadArgument for a value out of its field, a count above the stage's maximum, or a non-zero count below
// its minimum (in either slice part); NoSpace.
[[nodiscard]] XeHpgStatus emit_urb_allocation(intel_mem::IntelMemCommandWriter& w, XeHpgUrbStage stage, const XeHpgUrbAllocation& allocation);

// Wa_16014390852 (DG2, ATS-M): after a task shader was used, every 3DSTATE_URB_ALLOC (VS, HS, DS, GS, MESH, TASK) written as zero, then a
// PIPE_CONTROL with a post-sync immediate write to `address` (a PPGTT address, 8-byte aligned, non-zero, below 2^48): the null
// primitive flush. Nothing is written (Ok) where the workaround does not apply.
bool needs_task_urb_reset(const XeHpgIdentity& identity);
[[nodiscard]] XeHpgStatus emit_task_urb_reset(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, uint64_t address);
inline constexpr uint32_t kTaskUrbResetDwords = 6 * 3 + 6;

// --- TBIMR (11.7).

struct XeHpgTbimrTiling {
  uint32_t tile_width = 0;               // pixels, 1 to 16383
  uint32_t tile_height = 0;              // pixels, 1 to 16383
  uint32_t batch_size = 0;               // TBIMR Batch Size (3 bits, the field's encoding)
  bool walk_pattern = false;
  bool tile_box_check = false;
};
// The tile counts that cover a render target: ceil(width / tile_width) across, ceil(height / tile_height) down. False for a zero size or
// tile, or a count that does not fit its 16-bit field.
[[nodiscard]] bool tbimr_tile_counts(uint32_t width, uint32_t height, const XeHpgTbimrTiling& tiling, uint32_t* horizontal, uint32_t* vertical);
// 3DSTATE_TBIMR_TILE_PASS_INFO for a render target of `width` x `height` pixels (sent for every render target size). BadArgument as for
// tbimr_tile_counts or a field out of range; NoSpace.
[[nodiscard]] XeHpgStatus emit_tbimr_tile_pass_info(intel_mem::IntelMemCommandWriter& w, uint32_t width, uint32_t height, const XeHpgTbimrTiling& tiling);
// Mesa's "needs null push constant TBIMR workaround": true for every part of this family.
bool needs_null_push_constant_tbimr(const XeHpgIdentity& identity);
// The null pixel-shader push constants: 3DSTATE_CONSTANT_ALL with the pixel-shader update bit, no buffers and the MOCS index (0 to 63).
[[nodiscard]] XeHpgStatus emit_null_ps_push_constants(intel_mem::IntelMemCommandWriter& w, uint32_t mocs_index);

// --- 3DSTATE_VFG and 3DSTATE_TE (11.7).

struct XeHpgVfgState {
  bool tessellation = false;             // the draw uses tessellation: round-robin strict, else free
  bool primitive_id = false;             // the primitive ID is read downstream (Wa_14019166699: instance-level granularity)
  bool list_cut_index = false;
  uint32_t list1_scale = 0, list2_scale = 0, list3_scale = 0, listn_scale = 0, strip_scale = 0, patch_scale = 0;   // 3 bits each
  uint32_t patch_multiplier = 0;         // 5 bits
};
// Distribution granularity: 1 (instance level) where Wa_14019166699 applies and the primitive ID is used, else 0 (batch level).
uint32_t vfg_granularity(const XeHpgIdentity& identity, bool primitive_id);
// Distribution mode: 0 RR_STRICT with tessellation, 1 RR_FREE without.
constexpr uint32_t vfg_distribution_mode(bool tessellation) { return tessellation ? 0u : 1u; }
// Granularity Threshold Disable: set where Wa_14014851047 applies.
bool vfg_threshold_disable(const XeHpgIdentity& identity);
[[nodiscard]] XeHpgStatus emit_vfg(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgVfgState& state);

enum class XeHpgTeDomain : uint8_t { Quad = 0, Tri = 1, Isoline = 2 };
enum class XeHpgTeTopology : uint8_t { Point = 0, Line = 1, TriCw = 2, TriCcw = 3 };
enum class XeHpgTePartitioning : uint8_t { Integer = 0, OddFractional = 1, EvenFractional = 2 };
enum class XeHpgTeDistribution : uint8_t { Off = 0, RoundRobinStrict = 1, RoundRobinFree = 2 };
enum class XeHpgPatchHeaderLayout : uint8_t { Legacy = 0, Reversed = 2, ReversedTriInsideSeparate = 3 };
struct XeHpgTessellation {
  bool enable = false;                   // false: 3DSTATE_TE with every field zero
  XeHpgTeDomain domain = XeHpgTeDomain::Quad;
  XeHpgTeTopology topology = XeHpgTeTopology::TriCw;
  XeHpgTePartitioning partitioning = XeHpgTePartitioning::Integer;
  XeHpgPatchHeaderLayout header_layout = XeHpgPatchHeaderLayout::Legacy;
  bool float16_factors = false;          // Tessellation Factor Format 1
  bool scale_factor_enable = false;
  // The three float fields as IEEE-754 single-precision bits (the kernel is built without floating point): non-negative and finite.
  uint32_t scale_factor_bits = 0;               // 0.0
  uint32_t max_factor_odd_bits = 0x427C0000u;   // 63.0
  uint32_t max_factor_even_bits = 0x42800000u;  // 64.0
  uint32_t small_patch_threshold = 0;    // 0 to 3 (8, 16, 32, 64 triangles)
  uint32_t target_block_size = 0;        // 0 to 15 (64 to 12K triangles)
  uint32_t local_bop_accumulator_threshold = 0;   // 0 to 3
  bool primitive_id = false;             // the primitive ID is read downstream (Wa_14015055625)
};
// The TE distribution mode: Off when tessellation is off or Wa_14015055625 applies with the primitive ID used; RR_STRICT where
// Wa_22012699309 applies; RR_FREE otherwise.
XeHpgTeDistribution te_distribution(const XeHpgIdentity& identity, bool enable, bool primitive_id);
// BadArgument for a value out of its field, a reserved patch header layout or a negative / non-finite factor; NoSpace.
[[nodiscard]] XeHpgStatus emit_te(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgTessellation& tessellation);

// --- Coarse pixel shading (11.7).

// The control buffer of a render target: an 8 bpp surface with one byte per 8x8 pixels. False for a zero size.
[[nodiscard]] bool cps_control_extent(uint32_t width, uint32_t height, uint32_t* columns, uint32_t* rows);
enum class XeHpgCpsTiling : uint8_t { Tile64 = 1, Tile4 = 3 };
struct XeHpgCpsBuffer {
  uint64_t address = 0;                  // canonical 48-bit; 0 with surface_type for a null buffer
  uint32_t surface_type = 0;             // Surface Type (3 bits)
  uint32_t pitch = 0;                    // Surface Pitch (17 bits, the field's encoding)
  uint32_t width = 0, height = 0;        // Width / Height (14 bits each, the field's encoding)
  uint32_t depth = 0;                    // 11 bits
  uint32_t minimum_array_element = 0;    // 11 bits
  uint32_t render_target_view_extent = 0;// 11 bits
  uint32_t qpitch = 0;                   // 15 bits
  uint32_t lod = 0;                      // 4 bits
  uint32_t mip_tail_start_lod = 0;       // 4 bits
  XeHpgCpsTiling tiling = XeHpgCpsTiling::Tile4;
  bool compressed = false;
  uint32_t mocs_index = 0;               // 0 to 63
};
[[nodiscard]] XeHpgStatus emit_cps_control_buffer(intel_mem::IntelMemCommandWriter& w, const XeHpgCpsBuffer& buffer);

// --- Draws (11.7).

// The 3DPRIM registers an indirect draw loads (0x2430 and up, in the order of 3DPRIMITIVE's dwords 2 to 6).
inline constexpr uint32_t k3dPrimVertexCount = 0x2430, k3dPrimStartVertex = 0x2434, k3dPrimInstanceCount = 0x2438,
                          k3dPrimStartInstance = 0x243C, k3dPrimBaseVertex = 0x2440;

struct XeHpgDraw {
  uint32_t topology = 0;                 // 3D_Prim_Topo_Type (6 bits)
  bool indexed = false;                  // Vertex Access Type RANDOM
  uint32_t vertex_count = 0;             // per instance (index count when indexed)
  uint32_t start_vertex = 0;             // first vertex (first index when indexed)
  uint32_t instance_count = 1;
  uint32_t start_instance = 0;
  int32_t base_vertex = 0;               // indexed draws only (0 otherwise)
  bool predicate = false;
  bool uav_coherency = false;
  bool tbimr = false;
};

// An indirect draw's arguments in memory. Non-indexed: vertex count, instance count, first vertex, first instance (16 bytes); indexed:
// index count, instance count, first index, vertex offset (signed), first instance (20 bytes). Mesh: x, y, z group counts.
enum class XeHpgIndirectFormat : uint8_t { Draw = 0, DrawIndexed = 1, Mesh3d = 2, Mesh1d = 3 };
struct XeHpgIndirectDraw {
  XeHpgIndirectFormat format = XeHpgIndirectFormat::Draw;
  uint64_t arguments = 0;                // PPGTT address, dword aligned, below 2^48
  uint32_t topology = 0;                 // for 3DPRIMITIVE
  uint32_t max_count = 1;                // draws (EXECUTE_INDIRECT_DRAW); 1 where the hardware does not unroll
  uint64_t count_buffer = 0;             // 0: none; else a dword-aligned PPGTT address of the draw count (EXECUTE_INDIRECT_DRAW only)
  uint32_t mocs_index = 0;               // EXECUTE_INDIRECT_DRAW's MOCS Index (4 bits)
  bool predicate = false;
  bool tbimr = false;
};
// Arrow Lake H unrolls indirect draws in hardware (EXECUTE_INDIRECT_DRAW); DG2, ATS-M and Meteor Lake load the 3DPRIM registers.
bool hardware_indirect_draw(const XeHpgIdentity& identity);

// --- The draw-time state.

struct XeHpgStages {
  bool vs = false, hs = false, ds = false, gs = false;
  bool task = false, mesh = false;
};

// What the batch has enabled, checked at every draw. Not thread-safe: one per command buffer being built.
class XeHpgDrawState {
 public:
  explicit XeHpgDrawState(const XeHpgIdentity& identity) : identity_(identity) {}

  // The stages the next draws use. BadArgument (state unchanged) when a geometry stage and a mesh stage are both on, or a task shader
  // without a mesh shader. A draw is tessellated when the domain shader is on. When a task shader was on and is now off, the Wa_16014390852
  // reset (emit_task_urb_reset with `flush_address`) is written first where it applies.
  [[nodiscard]] XeHpgStatus set_stages(intel_mem::IntelMemCommandWriter& w, const XeHpgStages& stages, uint64_t flush_address);
  // The last 3DSTATE_DS the batch sent (11 dwords starting with its header), kept for Wa_22018402687. BadArgument for anything else.
  [[nodiscard]] XeHpgStatus remember_ds(ArrayView<const uint32_t> ds);

  // 3DPRIMITIVE: NotReady while a mesh stage is on, NotReady for a tessellated draw on a part with Wa_22018402687 before
  // remember_ds; BadArgument for a value out of its field or a base vertex on a non-indexed draw; NoSpace.
  [[nodiscard]] XeHpgStatus draw(intel_mem::IntelMemCommandWriter& w, const XeHpgDraw& draw);
  // An indirect draw: EXECUTE_INDIRECT_DRAW where the hardware unrolls, else MI_LOAD_REGISTER_MEM of the 3DPRIM registers (base vertex
  // set to 0 by MI_LOAD_REGISTER_IMM for a non-indexed draw) and 3DPRIMITIVE with Indirect Parameter Enable. Mesh formats need the mesh
  // stage on (and draw formats the geometry stages, as draw()). Unsupported for a count buffer, more than one draw or a mesh format
  // where the hardware does not unroll: the 3DMESH registers are not given by the document.
  [[nodiscard]] XeHpgStatus draw_indirect(intel_mem::IntelMemCommandWriter& w, const XeHpgIndirectDraw& draw);
  // 3DMESH_3D (y or z above 1) or 3DMESH_1D. NotReady unless the mesh stage is on and no geometry stage is. Zero groups: BadArgument.
  [[nodiscard]] XeHpgStatus draw_mesh(intel_mem::IntelMemCommandWriter& w, const uint32_t groups[3], const uint32_t start[3], bool predicate,
                                      bool tbimr, bool uav_coherency);

  const XeHpgStages& stages() const { return stages_; }
  uint32_t primitives_since_flush() const { return primitives_; }

 private:
  [[nodiscard]] XeHpgStatus before_primitive(intel_mem::IntelMemCommandWriter& w);
  [[nodiscard]] XeHpgStatus after_primitive(intel_mem::IntelMemCommandWriter& w);

  const XeHpgIdentity& identity_;
  XeHpgStages stages_{};
  uint32_t ds_[11] = {};
  bool have_ds_ = false;
  uint32_t primitives_ = 0;              // 3DPRIMITIVEs since the last Wa_16014538804 flush
};

}  // namespace hardware::intel_xehpg
