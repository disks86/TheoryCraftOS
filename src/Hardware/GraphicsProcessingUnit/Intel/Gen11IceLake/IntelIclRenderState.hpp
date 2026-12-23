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

// The rules of docs/Hardware/Intel/Gen11IceLake.md section 11 that a user-mode driver (or the system's own 3D and compute stacks) must
// follow on Gen11, as emitters over the generated command tables:
//  - 11.4: the render (and compute) context initialisation batch, in the document's order;
//  - 11.5: the per-draw and per-state rules (Wa_1604061319, Wa_1306463417, Wa_1606682166, the flushes that must follow some packets,
//    Wa_18022508906, Wa_14014097488, Wa_1207137018, no CCS_E for R11G11B10_FLOAT, the PIPE_CONTROL general rules, the MOCS choices);
//  - 11.7 and 11.1: the compute limits (MEDIA_VFE_STATE maximum threads and scratch sizing, threads per group, GPGPU_WALKER,
//    indirect dispatch through the GPGPU_DISPATCHDIM registers).
// Every emitter checks its arguments and the room first: on failure nothing is written.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

// 11.5: MOCS values for state and buffers (index << 1; kMocsUncached is IntelIclWorkarounds.hpp's).
inline constexpr uint32_t kMocsDriverOwned = kMocsInternal;
inline constexpr uint32_t kMocsShared = kMocsExternal;   // shared and scan-out buffers

// 11.4 step 3: the general state buffer size (pages) the document gives, with general state base 0.
inline constexpr uint32_t kGeneralStateSizePages = 0xFFFFF;

// The 11.4 registers and their masked values.
inline constexpr uint32_t kSamplerModeHeaderless = (1u << 21) | (1u << 5);     // SAMPLER_MODE bit 5
inline constexpr uint32_t kHalfSliceChicken7TexelOffset = (1u << 17) | (1u << 1);   // HALF_SLICE_CHICKEN7 bit 1
inline constexpr uint32_t kGtModeBindingTable256 = (1u << 26) | (1u << 10);   // GT_MODE bit 10
inline constexpr uint32_t kCsDebugMode2AbsoluteConstants = (1u << 20) | (1u << 4);   // CS_DEBUG_MODE2 bit 4
inline constexpr uint32_t kTccntlregValue = 0xF;   // URB, colour/Z and L3 data partial write merging, TC disable
inline constexpr uint32_t kCacheMode0DisableRepacking = (1u << 31) | (1u << 15);   // CACHE_MODE_0 bit 15 (Elkhart/Jasper Lake)
// CS_CHICKEN1: bit 0 = 0 (mid-command-buffer preemption) and bit 10 = 1, with their masks; bits 2:1 stay the kernel's.
inline constexpr uint32_t kCsChicken1UserValue = (1u << 16) | (1u << 26) | (1u << 10);

// The state bases of 11.4 step 3. Addresses are 4 KiB aligned; sizes in 4 KiB pages; the bindless sizes are the raw field values
// (the document does not give their unit). Every MOCS field is set to `mocs` (11.4: the hardware uses them even without the modify
// enable).
struct StateBases {
  uint64_t surface_state = 0;
  uint64_t dynamic_state = 0;
  uint32_t dynamic_state_pages = 0;
  uint64_t indirect_object = 0;
  uint32_t indirect_object_pages = 0;
  uint64_t instruction = 0;
  uint32_t instruction_pages = 0;
  uint64_t bindless_surface = 0;
  uint32_t bindless_surface_size = 0;
  uint64_t bindless_sampler = 0;
  uint32_t bindless_sampler_size = 0;
  uint32_t mocs = kMocsDriverOwned;
};

// 11.4 step 11: the sample positions of each count, in 1/16 pixel (u0.4: 0 to 15).
struct SamplePositions {
  uint8_t x1[1], y1[1];
  uint8_t x2[2], y2[2];
  uint8_t x4[4], y4[4];
  uint8_t x8[8], y8[8];
  uint8_t x16[16], y16[16];
};

struct RenderInitConfig {
  bool compute = false;                  // PIPELINE_SELECT GPGPU and no 3D-only packets
  bool platform_repacking = false;   // IclPlatformFacts::disable_repacking (Elkhart/Jasper Lake)
  StateBases bases;
  uint64_t scratch_address = 0;          // 8-byte aligned PPGTT address for the end-of-pipe post-sync write
  bool binding_table_256 = false;        // GT_MODE bit 10: binding table pointers hold bits 18:8
  // Step 12: a separate binder buffer (OpenGL) or none (Vulkan).
  bool binder = false;
  uint64_t binder_address = 0;
  uint32_t binder_pages = 0;
  // Step 11 (3D only): pixel hashing from the topology, with the table written into `hash_table` (the CPU view of 32 dwords of dynamic
  // state at `hash_table_offset`, 64-byte aligned); sample positions; drawing rectangle (exclusive maximum).
  const IclTopology* topology = nullptr;
  ArrayView<uint32_t> hash_table;
  uint32_t hash_table_offset = 0;
  const SamplePositions* samples = nullptr;
  uint32_t drawing_width = 16384;
  uint32_t drawing_height = 16384;
};

// 11.4: the whole initialisation in the document's order. BadArgument for a misaligned base or scratch address, a MOCS of 0, a binder
// without pages, a sample position above 15, a drawing rectangle outside 1..16384, hashing needed without a table.
[[nodiscard]] intel_mem::MemStatus emit_context_init(intel_mem::IntelMemCommandWriter& w, const RenderInitConfig& config);

// --- 11.5 PIPE_CONTROL general rules. Returns the flags made valid: TLB invalidate gets a CS stall; a CS stall without one of render
// target flush, depth flush, post-sync write, depth stall, stall at scoreboard or DC flush gets stall at scoreboard. BadArgument for
// "global snapshot count reset" (bit 19), which must never be used.
[[nodiscard]] intel_mem::MemStatus pipe_control_rules(uint32_t flags, uint32_t* out);
// PIPE_CONTROL after pipe_control_rules().
[[nodiscard]] intel_mem::MemStatus emit_pipe_control(intel_mem::IntelMemCommandWriter& w, uint32_t flags, uint64_t address = 0,
                                                     uint64_t value = 0);

enum class Stage : uint8_t { Vs = 0, Hs = 1, Ds = 2, Gs = 3, Ps = 4 };
inline constexpr uint32_t kStageCount = 5;

// The 11.5 rules that follow the packets a driver emits. Each emitter takes the packet the caller built (its dword image) and
// writes what the rule needs around it.
class IntelIclDrawRules {
 public:
  // Wa_1604061319: the 3DSTATE_CONSTANT_* of all five stages, then the binding table pointers packet. `constants[s]` is stage s's
  // 3DSTATE_CONSTANT_* (11 dwords), `pointers` a 3DSTATE_BINDING_TABLE_POINTERS_* (2 dwords).
  [[nodiscard]] static intel_mem::MemStatus emit_binding_table_pointers(intel_mem::IntelMemCommandWriter& w,
                                                                        ArrayView<const uint32_t> const (&constants)[kStageCount],
                                                                        ArrayView<const uint32_t> pointers);
  // Wa_1306463417: with tessellation active, 3DSTATE_HS before every 3DPRIMITIVE (`hs` 9 dwords, `primitive` a 3DPRIMITIVE or
  // 3DPRIMITIVE_EXTENDED).
  [[nodiscard]] static intel_mem::MemStatus emit_primitive(intel_mem::IntelMemCommandWriter& w, bool tessellation,
                                                           ArrayView<const uint32_t> hs, ArrayView<const uint32_t> primitive);
  // Wa_1606682166: the sampler count of a 3DSTATE_VS/HS/DS/GS/PS image set to 0. BadArgument for a packet of another command.
  [[nodiscard]] static intel_mem::MemStatus clear_sampler_count(ArrayView<uint32_t> packet, Stage stage);
  // A render target's binding table entry now points at another surface state: render target flush + stall at pixel scoreboard.
  [[nodiscard]] static intel_mem::MemStatus emit_render_target_rebind(intel_mem::IntelMemCommandWriter& w);
  // 3DSTATE_SO_DECL_LIST and 3DSTATE_LINE_STIPPLE are followed by a PIPE_CONTROL with CS stall. The packet's header must be one of the
  // two.
  [[nodiscard]] static intel_mem::MemStatus emit_with_cs_stall(intel_mem::IntelMemCommandWriter& w, ArrayView<const uint32_t> packet);
  // Wa_18022508906: in a 3DSTATE_STREAMOUT image, "force rendering = on" when a depth/occlusion query is active and rasterisation is
  // not discarded (otherwise left as the caller set it).
  [[nodiscard]] static intel_mem::MemStatus apply_streamout_query_rule(ArrayView<uint32_t> streamout, bool occlusion_query_active,
                                                                       bool rasterizer_discard);
  // Wa_14014097488: after a 3DSTATE_WM_DEPTH_STENCIL change in a depth clear/resolve sequence, PIPE_CONTROL with a post-sync write
  // immediate to `scratch` (8-byte aligned).
  [[nodiscard]] static intel_mem::MemStatus emit_depth_stencil_change_in_hiz(intel_mem::IntelMemCommandWriter& w, uint64_t scratch);
  // The scissor array must be 64-byte aligned.
  static bool scissor_offset_ok(uint32_t offset) { return (offset & 63u) == 0; }
  // Wa_1207137018: the largest "mip tail start LOD" for a 3D surface with CCS and Yf tiling is 2; other surfaces keep 15.
  static constexpr uint32_t max_miptail_start_lod(bool yf_tiled_3d_with_ccs) { return yf_tiled_3d_with_ccs ? 2u : 15u; }
  // No lossless compression (CCS_E) for R11G11B10_FLOAT. The surface format number is that of the Gen8 format table
  // (docs/Hardware/Intel/Gen8Broadwell.Formats.md, 0x0D3), which the Gen11 document names without a number.
  static constexpr uint32_t kFormatR11G11B10Float = 0x0D3;
  static constexpr bool ccs_e_allowed(uint32_t surface_format) { return surface_format != kFormatR11G11B10Float; }
  // The HDC flush of later generations is the DC flush (bit 5) on Gen11.
  static constexpr uint32_t kHdcFlush = intel_mem::cmd::kPipeControlDcFlushEnable;
};

// --- 11.1 and 11.7: compute.
// MEDIA_VFE_STATE per-thread scratch space encoding: 1 KiB << n, n 0 to 11 (ExecutionUnitIsa.Opcodes.md "Per-thread scratch space size
// encoding"). BadArgument for a size that is not a power of two from 1 KiB to 2 MiB.
[[nodiscard]] intel_mem::MemStatus scratch_space_encoding(uint32_t per_thread_bytes, uint32_t* out);
// The scratch buffer: 64 thread IDs per subslice (11.1), so subslices x 64 x per-thread bytes.
uint64_t scratch_buffer_bytes(const IclTopology& topology, uint32_t per_thread_bytes);
// The largest thread group: the compute threads of one subslice (11.1: 7 threads x 8 EUs = 56).
uint32_t max_threads_per_group(const IclTopology& topology);

struct VfeState {
  uint64_t scratch_address = 0;     // 1 KiB aligned (bits 47:10); 0 with no scratch
  uint32_t per_thread_scratch = 0;  // bytes; 0: no scratch
  uint32_t urb_entries = 0;         // Number of URB Entries (0 to 255)
  uint32_t urb_entry_size = 0;      // URB Entry Allocation Size (256-bit units)
  uint32_t curbe_size = 0;          // CURBE Allocation Size (256-bit units)
};
// MEDIA_VFE_STATE with "maximum number of threads" = subslices x 8 EUs x 8, programmed as that value - 1 (the convention of the 11.1
// limits table), and no dual subslices (Gen11 has none).
[[nodiscard]] intel_mem::MemStatus emit_vfe_state(intel_mem::IntelMemCommandWriter& w, const IclTopology& topology, const VfeState& vfe);
// The programmed "maximum number of threads" value.
uint32_t vfe_max_threads_field(const IclTopology& topology);
// INTERFACE_DESCRIPTOR_DATA: the thread count of a group within max_threads_per_group(). False otherwise.
bool interface_descriptor_threads_ok(const IclTopology& topology, ArrayView<const uint32_t> descriptor);

struct GpgpuWalk {
  uint32_t interface_descriptor_offset = 0;
  uint32_t simd = 16;               // 8, 16 or 32
  uint32_t threads_per_group = 1;   // 1 .. max_threads_per_group()
  uint32_t group_size = 16;         // invocations per group (for the execution masks)
  uint32_t groups_x = 1, groups_y = 1, groups_z = 1;
  bool indirect = false;            // dimensions from GPGPU_DISPATCHDIMX/Y/Z
};
// GPGPU_WALKER followed by MEDIA_STATE_FLUSH (11.7).
[[nodiscard]] intel_mem::MemStatus emit_gpgpu_walker(intel_mem::IntelMemCommandWriter& w, const IclTopology& topology, const GpgpuWalk& walk);
// Indirect dispatch: MI_LOAD_REGISTER_MEM of the three dimensions (three dwords at `address`, 4-byte aligned) into 0x2500/0x2504/0x2508.
[[nodiscard]] intel_mem::MemStatus emit_indirect_dispatch_load(intel_mem::IntelMemCommandWriter& w, uint64_t address);

}  // namespace hardware::intel_icl
