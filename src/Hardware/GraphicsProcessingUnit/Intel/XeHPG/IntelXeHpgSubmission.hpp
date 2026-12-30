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

// Command submission of this family (docs/Hardware/Intel/XeHPG.md section 10) on top of the memory-and-submission unit:
//
//  - 10.1: the context images. IntelMemLogicalContext builds them from its generated layouts; this unit picks the layout family (the xe
//    lists: 10.1 recommends xe for the copy engine and allows either for compute), fills the setup of a new context, checks the register
//    state it built against the table of 10.1 at bring-up (check_context_image), and makes the descriptor with a 16-bit software ID;
//  - 10.3: the direct execlist port (IntelMemExeclistEngine, xe flavour), the idle context's ring and the software-ID allocator;
//  - 10.4: the commands of one job in the ring, in this family's form (the generic framing of the memory-and-submission unit lacks the
//    aux-table invalidation, the HDC / tile-cache flushes, Wa_14016712196 and the compute-engine bit sets);
//  - 10.5: the indirect-context and per-context batches the hardware runs at each context restore, and the DG2 compute-context tail under
//    the GuC.
//
// Every emitter checks its arguments and the room first: on failure nothing is written (NoSpace for a full writer).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"

namespace hardware::intel_xehpg {

// ---------------------------------------------------------------- 10.1 context images

// The layout family this unit writes for every engine class (10.1: xe for the copy engine; either for compute, and xe keeps one rule).
inline constexpr intel_mem::DriverFlavour kContextFlavour = intel_mem::DriverFlavour::Xe;
// The image size of 10.1 including the PPHWSP: 14 pages for render and compute, 2 for the others.
uint32_t context_image_pages(intel_mem::EngineClass engine_class);
// The default indirect-context offset of this family (10.1): 0xd, written as 0xd << 6.
inline constexpr uint32_t kIndirectContextOffset = 0xd;

struct XeHpgContextParams {
  uint64_t image_ggtt = 0;              // the context object (PPHWSP first): page aligned, below 4 GiB
  uint64_t ring_ggtt = 0;
  uint32_t ring_size = 0;               // a power of two number of pages (10.1), 4 KiB to 2 MiB
  uint64_t pml4 = 0;                    // DMA address of the PML4 table (4-level PPGTT)
  uint64_t per_context_batch = 0;       // GGTT address of the per-context batch (10.5), 0: none
  uint64_t indirect_context_batch = 0;  // GGTT address of the indirect-context batch, 0: none
  uint32_t indirect_context_bytes = 0;  // its length, a multiple of 64
  bool pxp = false;                     // protected content (Meteor Lake, 13.2)
  bool run_alone = false;
};
// The setup IntelMemLogicalContext::create / create_from_golden take for one engine. BadArgument for a ring size that is not a power of
// two number of pages, for protected content on a family without PXP (1.4), or an engine the identity has no context layout for.
[[nodiscard]] XeHpgStatus context_setup(const XeHpgIdentity& identity, const XeHpgEngine& engine, const XeHpgContextParams& params,
                                        intel_mem::ContextSetup* out);

// Checks the register-state page of a context against the table of 10.1 (the offsets of every LRI pair, the LRI headers with bit 19 and
// bit 12, the NOOPs, the render tail of DG2 / Meteor Lake, MI_BATCH_BUFFER_END with bit 0) and, for a fresh image, the initial values
// (restore inhibit, ring, PDP0, the batch pointers and the indirect offset). Invalid with the first differing dword in `*bad_dword`.
[[nodiscard]] XeHpgStatus check_context_image(const XeHpgIdentity& identity, const XeHpgEngine& engine, const XeHpgContextParams& params,
                                              ArrayView<const uint32_t> register_state, bool fresh, uint32_t* bad_dword);

// The 64-bit descriptor of 10.1: valid, legacy 64-bit addressing, privilege (PPGTT), the image address and the 16-bit software ID
// (1 to 65535; 0 is the idle context's). BadArgument otherwise.
[[nodiscard]] XeHpgStatus context_descriptor(const XeHpgIdentity& identity, uint64_t image_ggtt, uint32_t software_id, bool force_restore,
                                             uint64_t* out);

// ---------------------------------------------------------------- 10.3 the direct execlist port

// A fresh software context ID each time another context is submitted (10.3): 1 to 65535 in turn, never 0 (the idle context). Thread-safe.
class XeHpgSoftwareIds {
 public:
  static constexpr uint32_t kIdle = 0, kFirst = 1, kLast = 0xFFFF;
  uint32_t next();

 private:
  uint32_t last_ = 0;
};

// The IntelMemExeclistEngine configuration of one engine of this family (xe flavour, 10.3). BadArgument for a status page that is not a
// 1024-dword view with a page-aligned GGTT address below 4 GiB.
[[nodiscard]] XeHpgStatus execlist_config(const XeHpgEngine& engine, ArrayView<uint32_t> status_page, uint64_t status_page_ggtt,
                                          intel_mem::ExeclistConfig* out);
// The idle context's ring (10.3): two MI_NOOPs. Its tail is 8.
[[nodiscard]] XeHpgStatus emit_idle_ring(intel_mem::IntelMemCommandWriter& w);
inline constexpr uint32_t kIdleRingTail = 8;

// ---------------------------------------------------------------- 10.4 ring command sequences

// Offsets in the context's PPHWSP (10.4): the completed sequence number, the started one, the post-sync scratch.
inline constexpr uint32_t kHwspCompleted = 0x0, kHwspStarted = 0x8, kHwspScratch = 0xd0;
// 10.5: the DG2 compute-context handshake with the GuC.
inline constexpr uint32_t kHwspGucSwitchOut = 0x540;

// The most dwords a job's own commands may have in place of step 6 (XeHpgJob::payload).
inline constexpr uint32_t kMaxJobPayloadDwords = 32;

struct XeHpgJob {
  const XeHpgEngine* engine = nullptr;
  uint64_t batch = 0;              // the batch's address: PPGTT (`ppgtt`) or GGTT; dword aligned, below 2^48
  bool ppgtt = true;
  uint32_t sequence = 0;
  uint64_t status_page = 0;        // GGTT address of the context's PPHWSP: page aligned, below 4 GiB
  bool tlb_invalidate = false;     // the address space changed since the last job of this context
  bool user_fence = false;         // store `user_fence_value` at `user_fence_address` (PPGTT, 8-byte aligned) after the batch
  uint64_t user_fence_address = 0;
  uint64_t user_fence_value = 0;
  bool guc_submission = false;     // the context is submitted through the GuC (the DG2 compute tail of 10.5)
  // Not empty: these commands (at most kMaxJobPayloadDwords; the i915 execbuffer's MI_BATCH_BUFFER_START, IoctlSemantics 1.15 step 5)
  // stand in for step 6, and `batch` / `ppgtt` are not used.
  ArrayView<const uint32_t> payload;
};

// The commands of 10.4 for one job: steps 1 to 14 on render and compute engines (with the aux-table invalidation on Meteor Lake /
// Arrow Lake and, on a DG2 compute engine under the GuC, the switch-out handshake of 10.5 after the arbitration enable), the MI_FLUSH_DW
// form on copy and video engines, padded with MI_NOOP to an even count. BadArgument for a missing engine, an engine of class OTHER, or
// an address against the rules above; NoSpace.
[[nodiscard]] XeHpgStatus emit_job(const XeHpgIdentity& identity, const XeHpgJob& job, intel_mem::IntelMemCommandWriter& w);
// The dwords emit_job writes for the job (padding included).
uint32_t job_dwords(const XeHpgIdentity& identity, const XeHpgJob& job);

// Header bits of the commands of 10.4 and 10.5 (XeHPG.Commands.md).
inline constexpr uint32_t kArbCheckPreParserDisable = 0x02800101, kArbCheckPreParserEnable = 0x02800100;

// ---------------------------------------------------------------- 10.5 restore-time batches

// The indirect-context batch of 10.5 for one engine of a context (i915's list): the timestamp restore (CTX_TIMESTAMP from the image into
// CS_GPR0, then twice into RING_CTX_TIMESTAMP), on render the RING_CMD_BUF_CCTL reload through GPR0, GPR0 restored from the image, on
// DG2-G11 render (and compute) Wa_16013000631, the aux-table invalidation on Meteor Lake / Arrow Lake, and on render of DG2 and of
// 12.70 / 12.71 before B0 the DRAW_WATERMARK value (Wa_16014892111). `context` is the context the batch belongs to (its image addresses).
// Then MI_BATCH_BUFFER_END and the padding to 64 bytes; `*bytes` gets the length for XeHpgContextParams::indirect_context_bytes.
[[nodiscard]] XeHpgStatus build_indirect_context_batch(const XeHpgIdentity& identity, const XeHpgEngine& engine,
                                                       const intel_mem::IntelMemLogicalContext& context, ArrayView<uint32_t> page,
                                                       uint32_t* bytes);
// The per-context batch of 10.5: on the copy engine of 12.55 to 12.71 (Wa_16018031267, Wa_16018063123) the dummy XY_FAST_COLOR_BLT to a
// scratch page of the context's address space (`scratch`: 4 KiB aligned PPGTT address below 2^48); nothing on other engines. Then
// MI_BATCH_BUFFER_END. `*needed` says whether the context needs the batch at all (false: leave the pointer 0).
[[nodiscard]] XeHpgStatus build_per_context_batch(const XeHpgIdentity& identity, const XeHpgEngine& engine, uint64_t scratch,
                                                  ArrayView<uint32_t> page, uint32_t* bytes, bool* needed);
// Whether the copy engine's restore needs the dummy blit (12.55 to 12.71).
bool needs_copy_restore_blit(const XeHpgIdentity& identity, const XeHpgEngine& engine);
// The 16 dwords of that blit.
[[nodiscard]] XeHpgStatus emit_copy_restore_blit(const XeHpgIdentity& identity, uint64_t scratch, intel_mem::IntelMemCommandWriter& w);
inline constexpr uint32_t kCopyRestoreBlitDwords = 16;
// Whether a job of this engine needs the DG2 GuC switch-out handshake (DG2 / ATS-M compute engines under the GuC).
bool needs_guc_switch_out_tail(const XeHpgIdentity& identity, const XeHpgEngine& engine, bool guc_submission);

}  // namespace hardware::intel_xehpg
