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

// Render-engine pipeline state of Xe-LP (docs/Hardware/Intel/Gen12XeLP.md 11.1 and 11.5), on the packet layouts generated from the
// Commands, Structures and Registers companions (IntelXeLpPackets.hpp):
//
//  - the context start-up sequence of 11.1 for a 3D context (steps 1 to 12) and its compute variant (steps 1 GPGPU, 2, 3, the common
//    register writes 4 to 8, 12), as one emission that writes nothing unless all of it fits;
//  - its parts for later use: the flush and PIPELINE_SELECT of step 1, STATE_BASE_ADDRESS between its two end-of-pipe syncs (step 3),
//    3DSTATE_SAMPLE_PATTERN with the standard positions, the push-constant allocation, Wa_1508744258's RHWO toggle around CCS resolves;
//  - the 11.5 rules: the PIPE_CONTROL corrections (Wa_1409600907, Wa_14010840176, Wa_1607156449), 3DSTATE_CONSTANT_ALL with its buffers,
//    the new packets (3DSTATE_DEPTH_BOUNDS, 3DSTATE_PRIMITIVE_REPLICATION, 3DSTATE_SO_BUFFER_INDEX_0..3, 3DSTATE_VF_SGVS_2),
//    VERTEX_BUFFER_STATE with L3 bypass disable, the CS_CHICKEN1 preemption toggles (object-level replay, Wa_16013994831 around
//    stream-out draws), the protected-content PIPE_CONTROLs around MI_SET_APPID, and the hull-shader re-emission rule (Wa_16011107343).
//
// Everything is pure: dwords into a command writer; an emitter writes all of its sequence or nothing (NoSpace, BadArgument).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRender.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xelp {

enum class XeLpPipeline : uint8_t { Render3d = 0, Gpgpu = 2 };

// A MOCS field value: (index << 1) | protected (9.5). Index 0 to 63.
constexpr uint32_t mocs_field(uint32_t index, bool protected_content = false) { return ((index & 0x3fu) << 1) | (protected_content ? 1u : 0u); }

// ---------------------------------------------------------------- 11.5 PIPE_CONTROL rules

struct XeLpPipeControl {
  uint32_t dword0 = 0;        // xcmd::kPc0HdcPipelineFlush and/or kPc0L3ReadOnlyInvalidate
  uint32_t flags = 0;         // dword 1 (xcmd::kPc*)
  uint64_t address = 0;       // post-sync destination (PPGTT unless `ggtt`), 8-byte aligned
  uint64_t value = 0;
  bool ggtt = false;
};
inline constexpr uint32_t kPc0L3ReadOnlyInvalidate = 1u << 10;   // dword 0 bit 10 (Commands companion)
inline constexpr uint32_t kPcProtectedMemoryEnable = 1u << 22, kPcProtectedMemoryDisable = 1u << 27;
inline constexpr uint32_t kPcPostSyncImmediate = 1u << 14;

// The corrections of 11.5 applied to one PIPE_CONTROL: a depth-cache flush gets depth stall (Wa_1409600907); a constant-cache invalidate
// gets the HDC pipeline flush (Wa_14010840176: the HDC flush is what invalidates on 12.0, the invalidate bit is kept); an L3 read-only
// invalidate gets the state-cache invalidate (Wa_14010840176).
XeLpPipeControl corrected_pipe_control(const XeLpPipeControl& pc);
// Whether Wa_1607156449 applies: Alder Lake and Raptor Lake (the ADL-S and ADL-P families), compute pipeline, a post-sync operation.
bool needs_cs_stall_before_post_sync(const XeLpFeatures& features, XeLpPipeline pipeline, const XeLpPipeControl& pc);
// The corrected PIPE_CONTROL, preceded by a CS-stall PIPE_CONTROL where Wa_1607156449 asks for one. BadArgument for bits outside the
// 12.0 dword-0 fields, a post-sync address that is not 8-byte aligned or above 48 bits, GGTT with store-data-index.
[[nodiscard]] intel_mem::MemStatus emit_pipe_control_rules(IntelMemCommandWriter& w, const XeLpFeatures& features, XeLpPipeline pipeline,
                                                           const XeLpPipeControl& pc);

// ---------------------------------------------------------------- 11.1 context start-up

// The bases and sizes of STATE_BASE_ADDRESS (11.1 step 3). The defaults are Mesa's layout of 11.1: instruction 0, surface state 4 GiB,
// dynamic state 8 GiB, general state 0; the bindless bases default to the surface-state and dynamic-state bases (status file).
struct XeLpStateBases {
  uint64_t general = 0;
  uint64_t surface = uint64_t{4} << 30;
  uint64_t dynamic = uint64_t{8} << 30;
  uint64_t indirect = 0;
  uint64_t instruction = 0;
  uint64_t bindless_surface = uint64_t{4} << 30;
  uint64_t bindless_sampler = uint64_t{8} << 30;
  uint32_t mocs = 0;   // the MOCS field (mocs_field(index)): every MOCS field of the packet gets it; must not be 0
};
inline constexpr uint32_t kStateBufferSizePages = 0xfffff;

// Push-constant space: 32 KiB split among VS, HS, DS, GS, PS, offset and size in KiB (3DSTATE_PUSH_CONSTANT_ALLOC_*).
inline constexpr uint32_t kPushConstantKib = 32;
struct XeLpPushConstants {
  uint8_t offset_kib[5] = {0, 6, 12, 18, 24};   // VS, HS, DS, GS, PS (the Gen8/Gen9 split: 6 KiB each, PS the last 8)
  uint8_t size_kib[5] = {6, 6, 6, 6, 8};
};
// The five packets in stage order. BadArgument when a buffer passes the end of the 32 KiB, a size exceeds 32 or an offset 31, or two
// stages' buffers overlap.
[[nodiscard]] intel_mem::MemStatus emit_push_constant_alloc(IntelMemCommandWriter& w, const XeLpPushConstants& alloc);

struct XeLpStartup {
  XeLpPipeline pipeline = XeLpPipeline::Render3d;
  uint32_t l3_config = 0;            // index into the validated configurations (l3_config); DG1 has only 0 (full way)
  XeLpStateBases bases;
  uint64_t scratch_address = 0;      // PPGTT address of a qword the end-of-pipe syncs write (8-byte aligned, not 0)
  XeLpPixelHash hash;                // 3D only: pixel_hash() of the part's topology (step 9)
  XeLpPushConstants push_constants;  // 3D only (step 11)
  uint64_t aux_table = 0;            // the aux table's L3 address (32 KiB aligned); 0: no aux table, step 12 is left out
};

// Step 1: the flush (CS stall + HDC pipeline flush; with `after_render` and GPGPU also render-target and depth-cache flush with depth
// stall), then PIPELINE_SELECT with mask 0x13 and media-sampler DOP clock gate enable.
[[nodiscard]] intel_mem::MemStatus emit_pipeline_select(IntelMemCommandWriter& w, XeLpPipeline pipeline, bool after_render);
// Step 3: an end-of-pipe sync with render-target, depth and DC flush (CS stall, depth stall, post-sync immediate write of 0 to
// `scratch_address`), STATE_BASE_ADDRESS, an end-of-pipe sync with texture, constant and state cache invalidation. `pipeline` decides
// Wa_1607156449's extra CS stall before each post-sync write.
[[nodiscard]] intel_mem::MemStatus emit_state_base_address(IntelMemCommandWriter& w, const XeLpFeatures& features, XeLpPipeline pipeline,
                                                           const XeLpStateBases& bases, uint64_t scratch_address);
// 3DSTATE_SAMPLE_PATTERN with the standard positions (1x, 2x, 4x, 8x and 16x).
[[nodiscard]] intel_mem::MemStatus emit_sample_pattern(IntelMemCommandWriter& w);
// The whole sequence of 11.1 for `startup.pipeline`. BadArgument for a bad L3 index, base, MOCS, scratch or aux-table address, or
// push-constant split; NoSpace (nothing written) without room for all of it.
[[nodiscard]] intel_mem::MemStatus emit_context_startup(IntelMemCommandWriter& w, const XeLpFeatures& features, const XeLpStartup& startup);

// The register values of steps 4 to 8 (masked registers with their mask bits; FF_MODE2 a plain value).
struct XeLpStartupRegisters {
  static constexpr uint32_t kGtModeValue = 0x04000400;           // binding-table alignment 18:8
  static constexpr uint32_t kCsDebugMode2Value = 0x00100010;     // CONSTANT_BUFFER address-offset disable
  static constexpr uint32_t kFfMode2Value = 0xe004e000;          // GS 224, TDS 4, HS 224, VS 0
  static constexpr uint32_t kCommonSliceChicken1Value = 0x40004000;   // RCC RHWO optimisation disable (Wa_1508744258)
  static constexpr uint32_t kHizChickenValue = 0x20002000;       // HiZ depth-test LE/GE optimisation disable (Wa_1806527549)
};
// Wa_1508744258: the RHWO optimisation is enabled only around CCS resolves; `disabled` = false before a resolve, true after it.
[[nodiscard]] intel_mem::MemStatus emit_rhwo_optimization(IntelMemCommandWriter& w, bool disabled);

// ---------------------------------------------------------------- 11.5 constants, new packets

struct XeLpConstantBuffer {
  uint64_t address = 0;      // 32-byte aligned, below 2^64
  uint32_t read_length = 0;  // in 32-byte units, 1 to 31
};
// 3DSTATE_CONSTANT_ALL for the stages of `stage_mask` (bit 0 VS, 1 HS, 2 DS, 3 GS, 4 PS) with 0 to 4 buffers (pointer buffer mask = the
// first n). The packet must come before the binding-table pointers when any binding table is dirty (Wa_1604061319). BadArgument for a
// stage mask of 0 or above 0x1f, more than 4 buffers, a MOCS of 0, a misaligned address or a read length of 0 or above 31.
[[nodiscard]] intel_mem::MemStatus emit_constant_all(IntelMemCommandWriter& w, uint32_t stage_mask, uint32_t mocs,
                                                     ArrayView<const XeLpConstantBuffer> buffers);

// 3DSTATE_DEPTH_BOUNDS: the test and its range (IEEE single precision bit patterns).
[[nodiscard]] intel_mem::MemStatus emit_depth_bounds(IntelMemCommandWriter& w, bool enable, uint32_t min_bits, uint32_t max_bits);

struct XeLpReplication {
  uint32_t count = 1;              // replicas, 1 to 16 (the field holds count - 1)
  uint16_t mask = 1;               // replica mask
  uint8_t viewport_offset[16] = {};   // 0 to 15 each
  uint8_t rtai_offset[16] = {};       // render-target array index offsets, 0 to 15
};
// 3DSTATE_PRIMITIVE_REPLICATION. BadArgument for a count of 0 or above 16, an offset above 15, or a mask with fewer bits than `count`.
[[nodiscard]] intel_mem::MemStatus emit_primitive_replication(IntelMemCommandWriter& w, const XeLpReplication& replication);

struct XeLpSoBuffer {
  bool enable = false;
  uint32_t mocs = 0;
  uint64_t base = 0;            // 4-byte aligned, below 2^48
  uint32_t surface_size = 0;    // the Surface Size field as the user-mode driver computes it (30 bits)
  uint64_t offset_address = 0;  // where the write offset is kept (4-byte aligned); 0: none
  bool write_offset = false;    // load `offset` into the buffer's write offset
  uint32_t offset = 0;
};
// 3DSTATE_SO_BUFFER_INDEX_n (n 0 to 3). BadArgument for an index above 3, an enabled buffer with MOCS 0, a misaligned or too large
// address, or a surface size beyond 30 bits.
[[nodiscard]] intel_mem::MemStatus emit_so_buffer_index(IntelMemCommandWriter& w, uint32_t index, const XeLpSoBuffer& buffer);

struct XeLpSgvs2 {
  bool xp0 = false, xp1 = false, xp2 = false;   // enables
  uint8_t xp0_element = 0, xp1_element = 0, xp2_element = 0;      // vertex element 0 to 33 (6 bits)
  uint8_t xp0_component = 0, xp1_component = 0, xp2_component = 0;   // 0 to 3
  bool xp0_vertex_location = false;           // XP0 source: the vertex location instead of the XP0 parameter
  bool xp1_starting_instance = false;         // XP1 source: the starting instance location instead of the XP1 parameter
};
// 3DSTATE_VF_SGVS_2, to be emitted with the vertex-element state (11.5). BadArgument for an element above 63 or a component above 3.
[[nodiscard]] intel_mem::MemStatus emit_vf_sgvs_2(IntelMemCommandWriter& w, const XeLpSgvs2& sgvs);

struct XeLpVertexBuffer {
  uint32_t index = 0;         // 0 to 32
  uint32_t pitch = 0;         // bytes (12-bit field)
  uint32_t mocs = 0;
  uint64_t address = 0;       // 0 with `null`
  uint32_t size = 0;          // bytes
  bool null = false;
};
// One VERTEX_BUFFER_STATE (4 dwords) with address modify enable and, always, L3 bypass disable (11.5). False for an index above 32, a
// pitch beyond its 12 bits, MOCS 0, an address above 48 bits, a non-null buffer at address 0, or fewer than 4 dwords of room.
[[nodiscard]] bool encode_vertex_buffer(const XeLpVertexBuffer& buffer, ArrayView<uint32_t> out);
// 3DSTATE_VERTEX_BUFFERS with 1 to 33 buffers.
[[nodiscard]] intel_mem::MemStatus emit_vertex_buffers(IntelMemCommandWriter& w, ArrayView<const XeLpVertexBuffer> buffers);

// ---------------------------------------------------------------- 11.5 preemption, protected content, tessellation

// CS_CHICKEN1 replay mode (bit 0, masked): object-level 3D preemption on or off (the user-mode driver's toggle around draws that are not
// safe to replay).
[[nodiscard]] intel_mem::MemStatus emit_object_level_preemption(IntelMemCommandWriter& w, bool enable);
// Wa_16013994831: CS_CHICKEN1 bit 10 (masked) "disable preemption due to 3DPRIMITIVE", set before a stream-out draw and cleared after.
[[nodiscard]] intel_mem::MemStatus emit_3dprimitive_preemption_disable(IntelMemCommandWriter& w, bool disable);
// Thread-group level for GPGPU (CS_CHICKEN1 bits 2:1 = 1, masked), as the kernel fixes it.
[[nodiscard]] intel_mem::MemStatus emit_gpgpu_thread_group_preemption(IntelMemCommandWriter& w);

enum class XeLpAppType : uint8_t { Display = 0, Transcode = 1 };
// Entering a protected session: PIPE_CONTROL (protected memory disable, CS stall, render-target flush), MI_SET_APPID, PIPE_CONTROL
// (protected memory enable, CS stall, render-target flush). BadArgument for an application ID above 127.
[[nodiscard]] intel_mem::MemStatus emit_protected_enter(IntelMemCommandWriter& w, uint32_t app_id, XeLpAppType type);
// Leaving it: PIPE_CONTROL (protected memory disable, CS stall, render-target flush).
[[nodiscard]] intel_mem::MemStatus emit_protected_leave(IntelMemCommandWriter& w);

// Wa_16011107343: with tessellation active, the hull-shader state is emitted for every draw.
constexpr bool hs_state_every_draw(bool tessellation) { return tessellation; }

}  // namespace hardware::intel_xelp
