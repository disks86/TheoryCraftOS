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

// The firmware cache flush before firmware-cached memory is unmapped (Agx.md 9.1.4 steps 2 to 5).
//
// The coprocessor's data cache is not coherent for mappings with the cached attribute that the firmware can access, so before such a range
// is unmapped (after it was remapped uncached, step 1) the firmware is asked to flush it: the flush slot of the context (64 for the
// firmware's own context) receives the range and state 1, a FwCtl message names the slot, the FWCTL doorbell goes out on endpoint 0x21,
// and once the channel's read pointer has advanced the slot must reach state 2 (flush done), after which the driver writes 0.
//
// For a user context the flush is needed only while the firmware is running that VM: under the handoff lock cur_slot must be the context
// and its TTB0 still the VM's; otherwise the firmware cannot hold lines of it and nothing is sent.
//
// The page count field is 16 bits: a range of 0x10000 pages or more (the reference driver logs it as too big) is flushed in parts.
// m1n1 waits while the state is 1 before it checks for 2; this unit does both: after the read pointer moved it waits (at most 1000 ms) for
// the state to leave 1, then requires 2. Anything else is Io and the caller must keep the range mapped (uncached): unmapping memory the
// firmware may still write back is worse than leaking it.
//
// Thread-safe: one driver-side mutex per flush slot; the FwCtl channel serializes its own senders.
#pragma once
#include <stdint.h>
#include "AgxChannel.hpp"
#include "AgxStatus.hpp"
#include "AgxUat.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::agx {

// Sends one message to an application endpoint of the GPU firmware (the device's RTKit instance).
class IAgxFirmwareSender {
 public:
  [[nodiscard]] virtual Status send(uint8_t endpoint, uint64_t payload) = 0;

 protected:
  constexpr IAgxFirmwareSender() = default;
  ~IAgxFirmwareSender() = default;
};

// A FwCtl message (Agx.Firmware.md 6.4, Agx.md 10.9).
struct AgxFwCtlMessage {
  uint64_t address = 0;
  uint32_t slot = 0;
  uint16_t page_count = 0;
  static constexpr uint16_t kUnk12 = 2;
  void encode(ByteView out) const;   // kFwCtlMessageBytes
};

// What a user-context flush requires of the hardware state (step 2).
class IAgxCacheFlush {
 public:
  // Flushes [va, va + bytes) of `context` (0: the firmware's own; else 1..63 holding a VM whose TTB0 table is `vm_root`).
  [[nodiscard]] virtual Status flush(uint32_t context, uint64_t vm_root, uint64_t va, uint64_t bytes) = 0;

 protected:
  constexpr IAgxCacheFlush() = default;
  ~IAgxCacheFlush() = default;
};

class AgxCacheFlush final : public IAgxCacheFlush {
 public:
  static constexpr uint64_t kStateIdle = 0, kStateRequested = 1, kStateDone = 2;
  static constexpr uint64_t kMaxPages = 0xFFFF;
  static constexpr uint64_t kDoneTimeoutUs = 1'000'000, kDonePollUs = 1'000;

  AgxCacheFlush(AgxHandoff& handoff, AgxTtbs& ttbs, AgxTxChannel& fwctl, IAgxFirmwareSender& firmware, driver::ITimeSource& time)
      : handoff_(handoff), ttbs_(ttbs), fwctl_(fwctl), firmware_(firmware), time_(time) {}

  [[nodiscard]] Status flush(uint32_t context, uint64_t vm_root, uint64_t va, uint64_t bytes) override;

  uint64_t flushes() const { return __atomic_load_n(&flushes_, __ATOMIC_RELAXED); }        // FwCtl messages sent
  uint64_t not_needed() const { return __atomic_load_n(&not_needed_, __ATOMIC_RELAXED); }  // user flushes the firmware could not need

 private:
  [[nodiscard]] Status flush_part(uint32_t slot, uint64_t va, uint64_t pages);

  AgxHandoff& handoff_;
  AgxTtbs& ttbs_;
  AgxTxChannel& fwctl_;
  IAgxFirmwareSender& firmware_;
  driver::ITimeSource& time_;
  kernel::Mutex slot_locks_[AgxHandoff::kFlushSlots];
  uint64_t flushes_ = 0, not_needed_ = 0;
};

}  // namespace hardware::agx
