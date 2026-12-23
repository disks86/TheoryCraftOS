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

// The command streams the Gen8 kernel driver writes itself (docs/Hardware/Intel/Gen8Broadwell.md):
//
//  - the render engine's indirect-context workaround batch (10.7) and the INDIRECT_CTX / INDIRECT_CTX_OFFSET values that point at it;
//  - the commands around each request (10.8): the Cherryview page-directory reload, the invalidate, the initial breadcrumb, the batch
//    start, the final breadcrumb with the user interrupt, the busy-wait and the two padding dwords past the tail;
//  - the render context workarounds (16.1): the register list per device and the barrier / LRI / barrier sequence of a context's first
//    request.
//
// Every emitter writes whole commands into an IntelMemCommandWriter and returns NoSpace (nothing usable written) when it is too small.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

// ------------------------------------------------------------------------------------------------ 10.7
// The batch is padded to 64 bytes; Broadwell's is 32 dwords (two cache lines), Cherryview's 16.
inline constexpr uint32_t kIndirectCtxMaxDwords = 32;

class IntelGen8IndirectCtx {
 public:
  // Writes the batch at the writer's position, which must be on a cache line (a multiple of 16 dwords): BadArgument otherwise.
  // `scratch_ggtt`: a GGTT dword the Broadwell L3SQCREG4 save uses (4-byte aligned; ignored on Cherryview). The length written is a
  // multiple of 16 dwords (the writer's count() tells it).
  [[nodiscard]] static MemStatus build(IntelMemCommandWriter& w, Gen8Platform platform, uint32_t scratch_ggtt);
  // INDIRECT_CTX (RCS + 0x1c4): the batch's GGTT address (64-byte aligned) | its length in cache lines (1 to 63). BadArgument otherwise.
  [[nodiscard]] static MemStatus ctx_register(uint32_t ggtt_address, uint32_t bytes, uint32_t* value);
  // INDIRECT_CTX_OFFSET (RCS + 0x1c8): 0x17 in bits 15:6.
  static constexpr uint32_t offset_register() { return 0x17u << 6; }
};

// ------------------------------------------------------------------------------------------------ 10.8
struct Gen8RequestParams {
  Gen8Engine engine = Gen8Engine::Rcs;
  Gen8Platform platform = Gen8Platform::Broadwell;
  uint32_t seqno = 0;
  uint32_t seqno_ggtt = 0;         // the timeline's sequence dword (8-byte aligned, bit 5 clear for MI_FLUSH_DW)
  bool initial_breadcrumb = true;  // the context's sequence numbers live in a page of their own
  uint64_t batch_address = 0;      // 4-byte aligned; below 2^48 (PPGTT) or 4 GiB (GGTT)
  bool batch_ppgtt = true;         // non-privileged, from the PPGTT; false: privileged, from the GGTT
  bool busy_wait = true;           // step 6 (a new driver may leave it out)
  uint32_t engine_hwsp_ggtt = 0;   // the engine status page (4 KiB aligned), for step 6
  uint64_t pdp[4] = {};            // Cherryview: the four page directory addresses of the context's 3-level PPGTT
};

struct Gen8RequestLayout {
  uint32_t head = 0;      // dword index of the first command
  uint32_t batch = 0;     // dword index of MI_BATCH_BUFFER_START
  uint32_t tail = 0;      // dword index of the tail (8-byte aligned), where the two padding dwords begin
  uint32_t end = 0;       // dword index past the padding
};

class IntelGen8Requests {
 public:
  // The flush or invalidate of step 2 for an engine.
  [[nodiscard]] static MemStatus emit_flush(IntelMemCommandWriter& w, Gen8Engine engine, bool invalidate);
  // Step 1: the Cherryview page-directory reload (BadArgument on Broadwell, which uses a 4-level table).
  [[nodiscard]] static MemStatus emit_pdp_reload(IntelMemCommandWriter& w, Gen8Engine engine, const uint64_t (&pdp)[4]);
  // Steps 1 to 7. The writer must start on an 8-byte boundary (an even dword count). BadArgument for a misaligned address, an engine
  // the platform lacks (VCS1 on Cherryview), a GGTT batch above 4 GiB.
  [[nodiscard]] static MemStatus emit_request(IntelMemCommandWriter& w, const Gen8RequestParams& params, Gen8RequestLayout* layout);
  // The dwords emit_request() writes for these parameters (to reserve ring space first).
  static uint32_t request_dwords(const Gen8RequestParams& params);
};

// ------------------------------------------------------------------------------------------------ 16.1
struct Gen8RegisterValue {
  uint32_t offset;
  uint32_t value;
};
inline constexpr uint32_t kMaxContextWorkarounds = 10;

class IntelGen8ContextWorkarounds {
 public:
  // The registers of 16.1 for this device, one write per register (rows of the same register merged), in the table's order.
  static uint32_t list(const Gen8DeviceInfo& device, Gen8RegisterValue (&out)[kMaxContextWorkarounds]);
  // Barrier, one MI_LOAD_REGISTER_IMM of the list, MI_NOOP, barrier (render engine, the first request of a new context).
  [[nodiscard]] static MemStatus emit(IntelMemCommandWriter& w, const Gen8DeviceInfo& device);
  // After the first context ran: the bits each register must show when read back (`mask` of the bits 16.1 sets or clears).
  // True if `read_value` of the register at `offset` holds them; false for a register not in the list.
  static bool verify(const Gen8DeviceInfo& device, uint32_t offset, uint32_t read_value);
};

}  // namespace hardware::intel_gen8
