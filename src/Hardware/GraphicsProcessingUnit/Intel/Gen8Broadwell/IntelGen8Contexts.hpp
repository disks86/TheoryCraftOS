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

// Context IDs and descriptors of docs/Hardware/Intel/Gen8Broadwell.md 10.3:
//
//  - IntelGen8ContextIdPool: the 63-tag pool per engine. A context about to go on the hardware takes the lowest free tag (0 to 62) and
//    is known by the ID (tag + 1) << 5 (0x20, 0x40, ...) in the descriptor's upper dword; the tag returns when it is switched out. The
//    pool is one 64-bit word changed with compare-and-swap, so the submitting thread and the context-switch work may use it at once.
//  - gen8_context_descriptor: valid, addressing mode 3 (Broadwell, 4 levels) or 1 (Cherryview, 3 levels), L3/LLC coherency (bit 5, set
//    on Gen8), privileged (bit 8, set for every context as Linux does), the LRCA, the ID, and the two force bits.
//  - Gen8ContextSubmitState / gen8_force_restore: the force-restore rules: the first submission after the CPU changed the image
//    (creation, a reset fix-up, changed register slots), and a resubmission of a context that is on the hardware with the tail the
//    hardware last saw (an identical-tail lite restore hangs the engine: WaIdleLiteRestore).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

class IntelGen8ContextIdPool {
 public:
  static constexpr uint32_t kTags = 63;
  static constexpr uint64_t kAllFree = (1ull << kTags) - 1;   // bit n set: tag n is free

  // The lowest free tag, taken; empty when all 63 are in use (an ordinary outcome: wait for a switch-out).
  Optional<uint32_t> acquire();
  // Gives a tag back. False (nothing changed) for a tag out of range or one that is not taken.
  [[nodiscard]] bool release(uint32_t tag);
  uint32_t in_use() const;
  bool taken(uint32_t tag) const;

  // The context ID of a tag: (tag + 1) << 5, the descriptor's upper dword.
  static constexpr uint32_t context_id(uint32_t tag) { return (tag + 1) << 5; }
  // The tag of an ID read back from a status event; false if the ID is not one this pool hands out.
  [[nodiscard]] static constexpr bool tag_of(uint32_t id, uint32_t* tag) {
    if ((id & 0x1Fu) != 0 || id == 0 || (id >> 5) > kTags) return false;
    *tag = (id >> 5) - 1;
    return true;
  }

 private:
  uint64_t free_ = kAllFree;
};

struct Gen8DescriptorRequest {
  uint64_t lrca = 0;              // GGTT address of the context image's page 0: page aligned, below 4 GiB
  uint32_t context_id = 0;        // non-zero, 21 bits (IntelGen8ContextIdPool::context_id)
  bool legacy_32bit = false;      // Cherryview (3-level PPGTT): addressing mode 1; otherwise 3
  bool force_restore = false;
  bool force_pd_restore = false;
};
// BadArgument for an LRCA that is 0, unaligned or above 4 GiB, an ID of 0 or wider than 21 bits.
[[nodiscard]] MemStatus gen8_context_descriptor(const intel_mem::IntelMemDevice& device, const Gen8DescriptorRequest& request, uint64_t* descriptor);

struct Gen8ContextSubmitState {
  bool image_dirty = true;        // created, fixed up after a reset, or a register slot changed by the CPU
  bool tail_known = false;
  uint32_t last_tail = 0;         // the tail of the last submission
};
// Whether this submission of a context with ring tail `tail` needs the force-restore bit. `on_hardware`: the context is in an ELSP port
// right now (running or pending), so the submission is a lite restore unless forced. Records the submission in `state`.
bool gen8_force_restore(Gen8ContextSubmitState& state, uint32_t tail, bool on_hardware);

// ---------------------------------------------------------------- 10.2, 14.3 step 5
inline constexpr uint32_t kGen8EngineUserInterrupt = 1u << 0;
inline constexpr uint32_t kGen8EngineCsError = 1u << 3;
inline constexpr uint32_t kGen8EngineContextSwitch = 1u << 8;
inline constexpr uint32_t kGen8EngineSemaphoreWait = 1u << 11;
inline constexpr uint32_t kGen8EngineAlways = kGen8EngineCsError | kGen8EngineContextSwitch | kGen8EngineSemaphoreWait;
inline constexpr uint32_t kGen8RingImr = 0xa8;   // engine base + 0xa8

// The engine's own IMR: the complement of the unmasked events at the engine's shift (RCS 0xfffff6f7, 0xfffff6f6 with a waiter; BCS with
// a waiter 0xf6f6ffff).
constexpr uint32_t gen8_engine_imr(const Gen8EngineInfo& engine, bool waiter) {
  return ~((kGen8EngineAlways | (waiter ? kGen8EngineUserInterrupt : 0u)) << engine.interrupt_shift);
}

// The execlist configuration of a Gen8 engine (i915 conventions) with its engine status page.
intel_mem::ExeclistConfig gen8_execlist_config(Gen8Engine engine, ArrayView<uint32_t> status_page, uint64_t status_page_ggtt);

struct Gen8EngineEnable {
  uint32_t esr = 0;            // RING_ESR read during the enable
  bool needs_reset = false;    // ESR was not 0: the engine carries an error from before (10.2 step 6) and must be reset
};
// 10.2 for one engine. NoWake / Dead / BadArgument from the enable; the IMR is written only after a successful enable.
[[nodiscard]] MemStatus gen8_enable_execlists(intel_mem::IntelMemExeclistEngine& execlists, intel_mem::IntelMemUncore& uncore, Gen8Engine engine,
                                              Gen8EngineEnable* out);

}  // namespace hardware::intel_gen8
