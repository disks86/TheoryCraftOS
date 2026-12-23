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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Semaphores.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

static_assert(cmd::mi_semaphore_mbox::kHeader == sem::kMboxHeader, "MI_SEMAPHORE_MBOX header of 10.6");
static_assert(cmd::mi_semaphore_mbox::kRegisterSelect.place(2) == (2u << sem::kSelectShift), "register select field");

// kSlot[waiter][signaller]: which mailbox of the waiter the signaller writes (0: base + 0x40, 1: base + 0x44, 0xFF: none). From the
// register-select table of 10.6 (RCS: 0 = RVSYNC, 2 = RBSYNC; VCS: 0 = VBSYNC, 2 = VRSYNC; BCS: 0 = BRSYNC, 2 = BVSYNC).
constexpr uint8_t kNone = 0xFF;
constexpr uint8_t kSlot[kEngineCount][kEngineCount] = {
    //            by RCS  by VCS  by BCS
    /* RCS */ {kNone, 0, 1},
    /* VCS */ {1, kNone, 0},
    /* BCS */ {0, 1, kNone},
};

uint8_t slot_of(Engine waiter, Engine signaller) {
  return kSlot[static_cast<uint32_t>(waiter) % kEngineCount][static_cast<uint32_t>(signaller) % kEngineCount];
}

}  // namespace

bool semaphore_mailbox(Engine waiter, Engine signaller, uint32_t* offset) {
  const uint8_t slot = slot_of(waiter, signaller);
  if (slot == kNone) [[unlikely]] return false;
  *offset = engine_base(waiter) + (slot == 0 ? sem::kMailbox0 : sem::kMailbox1);
  return true;
}

bool semaphore_select(Engine waiter, Engine signaller, uint32_t* select) {
  const uint8_t slot = slot_of(waiter, signaller);
  if (slot == kNone) [[unlikely]] return false;
  *select = slot * 2u;   // mailbox 0 is select 0, mailbox 1 select 2
  return true;
}

uint32_t semaphore_signal_dwords(Engine signaller, uint8_t engines_in_use) {
  uint32_t n = 0;
  for (uint32_t e = 0; e < kEngineCount; ++e) n += (e != static_cast<uint32_t>(signaller) && ((engines_in_use >> e) & 1u)) ? 1u : 0u;
  return n * sem::kSignalDwordsPerWaiter;
}

MemStatus emit_semaphore_signal(Engine signaller, uint32_t sequence, uint8_t engines_in_use, IntelMemCommandWriter& w) {
  if (sequence == 0 || static_cast<uint32_t>(signaller) >= kEngineCount) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(semaphore_signal_dwords(signaller, engines_in_use))) [[unlikely]] return MemStatus::NoSpace;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    const Engine waiter = static_cast<Engine>(e);
    if (waiter == signaller || ((engines_in_use >> e) & 1u) == 0) continue;
    uint32_t offset = 0;
    if (!semaphore_mailbox(waiter, signaller, &offset)) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t dwords[4] = {mi::kNoop, mi::kLoadRegisterImm | 1u, offset, sequence};
    if (!w.emit(ArrayView<const uint32_t>(dwords, 4))) [[unlikely]] return MemStatus::NoSpace;
  }
  return MemStatus::Ok;
}

MemStatus emit_semaphore_wait(Engine waiter, Engine signaller, uint32_t sequence, IntelMemCommandWriter& w) {
  uint32_t select = 0;
  if (sequence == 0 || !semaphore_select(waiter, signaller, &select)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(sem::kWaitDwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t header = sem::kMboxHeader | sem::kCompare | sem::kCompareRegister | (select << sem::kSelectShift);
  const uint32_t dwords[4] = {header, sequence - 1u, 0u, mi::kNoop};
  return w.emit(ArrayView<const uint32_t>(dwords, 4)) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus reset_semaphore_mailboxes(intel_mem::IntelMemUncore& uncore, uint8_t engines_in_use) {
  intel_mem::IntelMemWellHold hold(uncore.forcewake());   // one wake for all six writes
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  bool ok = true;
  for (uint32_t e = 0; e < kEngineCount; ++e) {
    if (((engines_in_use >> e) & 1u) == 0) continue;
    const uint32_t base = engine_base(static_cast<Engine>(e));
    ok = uncore.write32(base + sem::kMailbox0, 0) && ok;
    ok = uncore.write32(base + sem::kMailbox1, 0) && ok;
  }
  return ok ? MemStatus::Ok : MemStatus::NoWake;
}

}  // namespace hardware::intel_gen6
