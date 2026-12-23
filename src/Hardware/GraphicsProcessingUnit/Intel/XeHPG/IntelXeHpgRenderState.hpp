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

// The rendering and compute state of docs/Hardware/Intel/XeHPG.md section 11 that a driver programs before its first draw or dispatch:
//  - 11.2: the context initialization batch of each engine class (render, compute, copy, video), in the document's order;
//  - 11.3: CFE_STATE, COMPUTE_WALKER with its embedded INTERFACE_DESCRIPTOR_DATA and POSTSYNC_DATA, the indirect group counts, the shared
//    local memory codes, and the flushes around a pipeline switch;
//  - 11.4: STATE_BASE_ADDRESS with 3DSTATE_BINDING_TABLE_POOL_ALLOC and the cache invalidation after a base change;
//  - 3DSTATE_BTD of 11.5 (the per-context bindless thread dispatch state the initialization batch carries when ray tracing is used).
//
// Every encoder checks every value against its field and against the rules of the document before it writes, and writes a whole command
// or nothing (XeHpgPacket); a batch builder that fails part-way leaves the writer failed (IntelMemCommandWriter::ok() false) so that a
// half-built batch is never submitted. The field positions come from the generated tables (generate_commands.py).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"

namespace hardware::intel_xehpg {

// --- 11.3: shared local memory, the execution mask, threads per group.

// SLM size code of INTERFACE_DESCRIPTOR_DATA: 0 for none, else the requirement rounded up to a power of two of at least 1 KiB, code =
// log2(KiB) + 1 (1 KiB = 1 ... 64 KiB = 7). False above 64 KiB.
[[nodiscard]] bool slm_size_code(uint32_t bytes, uint32_t* code);
// Preferred SLM allocation size per DSS: the smallest of 0, 16, 32, 64, 96, 128, 192, 256 KiB that holds `bytes` (codes 8 to 15). False
// above 256 KiB.
[[nodiscard]] bool preferred_slm_code(uint32_t bytes, uint32_t* code);
// The channels of the last thread of a group: (1 << (group_size mod simd)) - 1, or all ones of the SIMD width. `simd` 8, 16 or 32.
constexpr uint32_t walker_execution_mask(uint32_t group_size, uint32_t simd) {
  const uint32_t rest = group_size % simd;
  return rest != 0 ? (1u << rest) - 1u : 0xFFFFFFFFu >> (32u - simd);
}
// CFE_STATE's maximum number of threads (11.2 step 10): 112 compute threads per DSS times the DSS of the GT.
inline constexpr uint32_t kComputeThreadsPerDss = 112;
constexpr uint32_t cfe_maximum_threads(const XeHpgTopology& topology) { return kComputeThreadsPerDss * topology.dss_count; }

// --- 11.3: CFE_STATE.

struct XeHpgCfeState {
  uint32_t maximum_threads = 0;          // 1 to 65535
  uint32_t scratch_surface_offset = 0;   // surface-state offset of the scratch surface, 64-byte aligned (0: none); written as offset >> 6
  uint8_t walkers = 0;                   // Number of Walkers (3 bits)
  uint8_t over_dispatch = 0;             // 0 none, 1 low, 2 normal, 3 high
  bool fused_eu_dispatch = false;
  bool single_slice_dispatch_ccs_mode = false;
};
// BadArgument for a zero thread count or a value outside its field (nothing written); NoSpace when the writer is full.
[[nodiscard]] XeHpgStatus emit_cfe_state(intel_mem::IntelMemCommandWriter& w, const XeHpgCfeState& state);

// --- 11.3: COMPUTE_WALKER.

struct XeHpgKernel {
  uint32_t kernel_start = 0;             // offset from the instruction base, 64-byte aligned
  uint32_t sampler_state_pointer = 0;    // offset from the dynamic state base, 32-byte aligned
  uint32_t samplers = 0;                 // 0 to 16 (written as the count code: ceil(n / 4))
  uint32_t binding_table_pointer = 0;    // offset from the binding table pool base, 32-byte aligned, below 2 MiB
  uint32_t binding_table_entries = 0;    // at most 31
  uint32_t slm_bytes = 0;                // at most 64 KiB
  uint32_t preferred_slm_bytes = 0;      // per DSS, at most 256 KiB (the hint of 11.3)
  bool barriers = false;                 // Number Of Barriers = 1
  bool thread_preemption_disable = false;
  bool denorm_set_by_kernel = false;     // Denorm Mode 1
};
enum class XeHpgPostSyncOp : uint8_t { None = 0, WriteImmediate = 1, WriteTimestamp = 3 };
struct XeHpgPostSync {
  XeHpgPostSyncOp operation = XeHpgPostSyncOp::None;
  uint64_t address = 0;                  // 8-byte aligned, below 2^48 (required unless None)
  uint32_t mocs_index = 0;               // 0 to 63 (the field holds index << 1)
  uint64_t immediate = 0;
  bool hdc_pipeline_flush = false;
  bool l3_flush = false;
};
struct XeHpgDispatch {
  XeHpgKernel kernel;
  uint32_t simd = 16;                    // 8, 16 or 32
  uint32_t local_size[3] = {1, 1, 1};    // each 1 to 1024, product 1 to 1024
  uint32_t group_start[3] = {0, 0, 0};
  uint32_t group_count[3] = {1, 1, 1};   // ignored when `indirect` (the GPGPU_DISPATCHDIM registers give them)
  bool indirect = false;
  bool predicate = false;
  bool systolic = false;                 // DPAS: DG2, ATS-M, Arrow Lake H only
  bool generate_local_id = false;
  uint8_t emit_local = 0;                // 0, 1 (X), 3 (XY) or 7 (XYZ)
  uint8_t walk_order = 0;                // 0 to 5
  uint8_t tile_layout = 0;               // 0 to 3
  bool emit_inline = false;
  uint32_t inline_data[8] = {};
  uint32_t indirect_data_offset = 0;     // from the indirect-object (general state) base, 64-byte aligned
  uint32_t indirect_data_length = 0;     // bytes, below 128 KiB
  XeHpgPostSync post_sync;
};
// The 39 dwords of COMPUTE_WALKER. BadArgument for anything against 11.3 (nothing written); Unsupported for systolic mode on a part
// without it; NoSpace when it does not fit.
[[nodiscard]] XeHpgStatus emit_compute_walker(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgDispatch& dispatch);
inline constexpr uint32_t kComputeWalkerDwords = 39;
// An indirect dispatch's group counts (11.3): MI_LOAD_REGISTER_MEM of GPGPU_DISPATCHDIMX/Y/Z from three dwords at `address` (dword
// aligned; `ggtt` false for a PPGTT address of a user batch). Emitted before the walker with `indirect` set.
[[nodiscard]] XeHpgStatus emit_indirect_dispatch_dims(intel_mem::IntelMemCommandWriter& w, uint64_t address, bool ggtt);
inline constexpr uint32_t kIndirectDispatchDimsDwords = 3 * 4;

// --- 11.4: STATE_BASE_ADDRESS.

struct XeHpgHeap {
  uint64_t address = 0;                  // 4 KiB aligned, 48-bit canonical
  uint32_t pages = 0;                    // size in 4 KiB pages (heaps that have a size field), below 2^20
  uint32_t mocs_index = 0;               // 0 to 63
};
struct XeHpgStateBase {
  XeHpgHeap general, surface, dynamic, indirect_object, instruction, bindless_sampler;
  XeHpgHeap bindless_surface;            // `pages` unused: the size is bindless_surface_entries
  uint32_t bindless_surface_entries = 0; // 64-byte entries (written minus one; 0 writes 0)
  uint32_t stateless_mocs_index = 0;
  uint8_t l1_cache_control = 2;          // 0 WBP, 1 uncached, 2 write-back (Mesa), 3 write-through, 4 write-streaming
  // The binding table pool (must be programmed on this family). An address of 0 points it at the surface-state heap (as Mesa does).
  XeHpgHeap binding_table_pool;
};
// PIPE_CONTROL (CS stall, render-target cache flush) before, STATE_BASE_ADDRESS with every modify-enable bit, the binding table pool,
// then PIPE_CONTROL with texture, constant and state cache invalidation (plus instruction cache invalidation on DG2-G11, Wa_16013000631).
// BadArgument for a misaligned or non-canonical address, a size or MOCS index outside its field, an L1 control above 4; NoSpace.
[[nodiscard]] XeHpgStatus emit_state_base_address(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgStateBase& state);
inline constexpr uint32_t kStateBaseAddressSequenceDwords = 6 + 22 + 4 + 6;

// --- 11.5: 3DSTATE_BTD.

struct XeHpgBtdState {
  uint64_t buffer_address = 0;           // the BTD FIFO: 1 KiB aligned, below 2^48, size per_dss_bytes * dss_id_bound
  uint32_t per_dss_bytes = 128 * 1024;   // 2 KiB to 128 KiB, a power of two (Mesa and the compute runtime use 128 KiB)
  uint32_t dispatch_timeout_clocks = 128;// 128 to 2048: v = ceil(clocks / 128) - 1 split into the counter (low 2 bits) and the extension
  uint32_t scratch_surface_offset = 0;   // surface-state offset of the bindless threads' scratch surface, 64-byte aligned
};
// The FIFO size a context needs: per_dss_bytes times (highest DSS number + 1) of the topology. 0 for an empty topology.
uint64_t btd_buffer_bytes(const XeHpgTopology& topology, uint32_t per_dss_bytes);
[[nodiscard]] XeHpgStatus emit_btd_state(intel_mem::IntelMemCommandWriter& w, const XeHpgBtdState& state);

// --- 11.3: switching a context between 3D and GPGPU.

enum class XeHpgPipeline : uint8_t { ThreeD = 0, Gpgpu = 2 };
// PIPE_CONTROL that flushes the render-target, depth, HDC and untyped data-port caches with a CS stall, on DG2 / ATS-M a PIPE_CONTROL
// with state cache invalidation (Wa_16013063087), then PIPELINE_SELECT with its mask bits (selection, media sampler DOP clock gating,
// systolic mode). `systolic` is Unsupported where 11.3 has no systolic mode. Render and compute engines only.
[[nodiscard]] XeHpgStatus emit_pipeline_select(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, XeHpgPipeline pipeline,
                                               bool systolic, bool flush_first);

// --- 11.2: the context initialization batch.

struct XeHpgContextInit {
  intel_mem::EngineClass engine_class = intel_mem::EngineClass::Render;
  uint32_t instance = 0;                 // which engine of the class (the CS_CHICKEN1 write goes to its base)
  uint32_t dss_count = 0;                // for CFE_STATE's thread count (cfe_maximum_threads); render and compute: at least 1
  uint32_t cfe_scratch_surface_offset = 0;
  XeHpgStateBase state_base;
  bool shared_border_colors = false;     // COMMON_SLICE_CHICKEN3 state-cache performance fix disabled (border colours shared by heaps)
  uint64_t aux_table_root = 0;           // Meteor Lake / Arrow Lake: the aux table's L3 table (required there for every class)
  bool ray_tracing = false;              // emit 3DSTATE_BTD with `btd`
  XeHpgBtdState btd;
};
// The batch of 11.2 for the engine class, ending with MI_BATCH_BUFFER_END. Copy and video engines get the aux table base on Meteor Lake /
// Arrow Lake and nothing else (on DG2 / ATS-M their batch is MI_BATCH_BUFFER_END alone). BadArgument for a missing DSS count or aux root
// or an argument an encoder refuses; Unsupported for the OTHER class; NoSpace. On failure the writer is marked failed.
[[nodiscard]] XeHpgStatus build_context_init_batch(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const XeHpgContextInit& init);
inline constexpr uint32_t kContextInitBatchMaxDwords = 512;

// The register values the batch loads (exposed for the tests and for user space that builds its own batch).
struct XeHpgInitRegisters {
  uint32_t cs_chicken1;          // replay mode mid-command-buffer, GPGPU preemption thread group, both masks
  uint32_t ff_mode2;             // GS 224, TDS 4, HS 224, VS 0
  uint32_t chicken_raster1;      // AA line quality fix and mask
  uint32_t chicken_raster2;      // TBIMR batch size override, open batch, fast clip, and masks
  uint32_t common_slice_chicken3;// state cache performance fix disabled and mask
  uint32_t l3sqcreg5;            // partial-write merge timer 0x7f, compressible, coherent and cross-tile merge
};
XeHpgInitRegisters init_register_values();

}  // namespace hardware::intel_xehpg
