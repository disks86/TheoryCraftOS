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

// Hardware semaphores between the Sandy Bridge engines (docs/Hardware/Intel/Gen6SandyBridge.md sections 5.1 and 10.6):
//
//  - the mailboxes: each engine owns two, written by the other two engines (RCS 0x2040 by VCS, 0x2044 by BCS; VCS 0x12040 by BCS,
//    0x12044 by RCS; BCS 0x22040 by RCS, 0x22044 by VCS), and the register select a waiter names its signaller with (0 for the
//    mailbox at base + 0x40, 2 for base + 0x44; 1 is reserved, 3 is the render engine's general sync registers, unused here);
//  - the signal: MI_NOOP then MI_LOAD_REGISTER_IMM of the waiter's mailbox with the signaller's sequence number (10.6 step 1: the PRM
//    names no command for the write; 10.4: an MI_NOOP goes before a register load in the ring), one pair per other engine in use. It goes
//    after the request's flush (step 4: the data must be flushed before the signal);
//  - the wait: MI_SEMAPHORE_MBOX with compare (bit 20) and compare-register (bit 18), the signaller's select, data = the awaited sequence
//    number minus 1, then MI_NOOP (4 dwords): the engine continues once the mailbox is strictly greater than the data, unsigned, with no
//    wrap handling (step 2). Sequence number 0 can therefore never be awaited, and numbers must not wrap between a signal and its wait:
//    the request tracker restarts every engine's numbers at 1 (idle engines, mailboxes cleared) before that can happen;
//  - the mailboxes cleared by MMIO when the numbers restart.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen6 {

namespace sem {
inline constexpr uint32_t kMboxHeader = 0x0B000001;
inline constexpr uint32_t kUseGgtt = 1u << 22;
inline constexpr uint32_t kUpdate = 1u << 21;
inline constexpr uint32_t kCompare = 1u << 20;
inline constexpr uint32_t kCompareRegister = 1u << 18;
inline constexpr uint32_t kSelectShift = 16;
inline constexpr uint32_t kMailbox0 = 0x40, kMailbox1 = 0x44;   // engine base + offset
inline constexpr uint32_t kWaitDwords = 4;                      // MI_SEMAPHORE_MBOX (3) + MI_NOOP
inline constexpr uint32_t kSignalDwordsPerWaiter = 4;           // MI_NOOP + MI_LOAD_REGISTER_IMM (3)
// The largest sequence number the tracker hands out before restarting at 1 (see the header comment).
inline constexpr uint32_t kLastSequence = 0xFFFFFFFEu;
}  // namespace sem

// The MMIO offset of `waiter`'s mailbox that `signaller` writes. False for the same engine.
[[nodiscard]] bool semaphore_mailbox(Engine waiter, Engine signaller, uint32_t* offset);
// MI_SEMAPHORE_MBOX's register select (bits 17:16) for `waiter` waiting on `signaller`. False for the same engine.
[[nodiscard]] bool semaphore_select(Engine waiter, Engine signaller, uint32_t* select);
// The comparison of 10.6 step 2: a wait for `sequence` passes once the mailbox holds `mailbox`.
constexpr bool semaphore_passes(uint32_t mailbox, uint32_t sequence) { return sequence != 0 && mailbox > sequence - 1u; }

// `engines_in_use`: bit n = Engine n. The signal of `signaller` to every other engine in use.
uint32_t semaphore_signal_dwords(Engine signaller, uint8_t engines_in_use);
[[nodiscard]] intel_mem::MemStatus emit_semaphore_signal(Engine signaller, uint32_t sequence, uint8_t engines_in_use,
                                                         intel_mem::IntelMemCommandWriter& w);
// `waiter` waits for `signaller`'s sequence number `sequence`. BadArgument for the same engine or sequence 0.
[[nodiscard]] intel_mem::MemStatus emit_semaphore_wait(Engine waiter, Engine signaller, uint32_t sequence, intel_mem::IntelMemCommandWriter& w);
// Both mailboxes of every engine in `engines_in_use` = 0 (with the render forcewake held). NoWake if a write failed.
[[nodiscard]] intel_mem::MemStatus reset_semaphore_mailboxes(intel_mem::IntelMemUncore& uncore, uint8_t engines_in_use);

}  // namespace hardware::intel_gen6
