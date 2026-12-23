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

// The command sequences the render engine's contexts need on Gen9 (docs/Hardware/Intel/Gen9Skylake.md):
//
//  - the context workaround list of 16.2 as one MI_LOAD_REGISTER_IMM between two flushes, with an MI_NOOP after it (10.5 step 2, run
//    once in the golden context);
//  - the indirect-context batch of 10.4, which the hardware runs in the middle of every render context restore (dword 0x26 of the
//    restore). It lives in one GGTT page shared by all render contexts and has no MI_BATCH_BUFFER_END: it ends at the size the
//    INDIRECT_CTX slot gives, in 64-byte units.
//  - the MEDIA_POOL_STATE sequence of 7.4 for parts with pooled EUs.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_skl {

// The flush used around the context workaround list (the render flush of 10.5 step 5 without the TLB invalidate; see the status file).
inline constexpr uint32_t kContextWaFlush = intel_mem::cmd::kPipeControlCsStall | intel_mem::cmd::kPipeControlRenderTargetCacheFlush |
                                            intel_mem::cmd::kPipeControlDepthCacheFlush | intel_mem::cmd::kPipeControlDcFlushEnable;

// The flush, one MI_LOAD_REGISTER_IMM of every entry (masked values), an MI_NOOP, the flush. BadArgument for a list that is not ok() or
// holds anything but masked entries; NoSpace when the writer is full (nothing of the sequence is then usable: the writer has failed).
[[nodiscard]] intel_mem::MemStatus emit_context_workarounds(const intel_mem::IntelMemCommands& commands, intel_mem::IntelMemCommandWriter& w,
                                                            const IntelSklWaList& list);

// MEDIA_POOL_STATE (7.4): the six dwords the reference writes (pool enable, configuration 0x00777000).
inline constexpr uint32_t kMediaPoolState[6] = {0x70050004u, 0x80000000u, 0x00777000u, 0u, 0u, 0u};

// Registers and values of the indirect-context batch (10.4).
inline constexpr uint32_t kL3sqcreg4FlushValue = 0x40400000u | (1u << 21);
inline constexpr uint32_t kFfSliceChicken = 0x2088, k3dChicken3 = 0x2090;
inline constexpr uint32_t kIndirectScratchIndex = 0xD0;   // byte offset of the scratch slot in the per-process status page
inline constexpr uint32_t kIndirectContextOffset = 0x26;  // INDIRECT_CTX_OFFSET, in dwords (slot value 0x26 << 6)

struct IndirectBatchConfig {
  uint64_t l3sqcreg4_scratch = 0;   // GGTT address of a dword where L3SQCREG4 is saved during the flush (dword aligned)
  bool pooled_eu = false;           // add MEDIA_POOL_STATE (3.2)
};

// Writes the indirect-context batch into `page` (a GGTT page, dword view). `*bytes` gets its size, a multiple of 64; the INDIRECT_CTX
// slot value is then ggtt_address | (bytes / 64). BadArgument for an unaligned scratch address; NoSpace when it does not fit.
[[nodiscard]] intel_mem::MemStatus build_indirect_batch(const intel_mem::IntelMemCommands& commands, ArrayView<uint32_t> page,
                                                        const IndirectBatchConfig& config, uint32_t* bytes);
// The INDIRECT_CTX slot value for a batch at `ggtt_address` (64-byte aligned, below 4 GiB) of `bytes` (a multiple of 64, at most 63
// cache lines); 0 if those rules are broken.
uint32_t indirect_ctx_slot(uint64_t ggtt_address, uint32_t bytes);
// The INDIRECT_CTX_OFFSET slot value (10.4).
constexpr uint32_t indirect_ctx_offset_slot() { return kIndirectContextOffset << 6; }

}  // namespace hardware::intel_skl
