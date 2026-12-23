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

// Register access to one GT with everything section 6 asks around it (docs/Hardware/Intel/MemoryAndSubmission.md 6.1 to 6.4):
//
//  - the power wells a register needs, looked up in the platform's table of the Forcewake companion (only offsets below 0x40000 and at or above
//    0x116000 are looked up; a platform with wells and no table wakes every well), taken around the access and held 1 ms after it;
//  - shadowed registers (gen 8 and later): a write needs no well, a read does;
//  - the GT write FIFO of gen 6, 7 and Valleyview: before a write to a register that needs a well, wait until more than 20 entries are free;
//  - Ironlake's dummy write to RING_MI_MODE of the render engine before every access;
//  - 64-bit counters read high, low, high;
//  - the media GT of Meteor Lake and later: offsets below 0x40000 (the GT-level registers) are moved by 0x380000, engine offsets are not.
//
// A caller that holds the wells itself for a long sequence (engine bring-up, reset) uses raw_read32/raw_write32 inside forcewake().get()/put().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"

namespace hardware::intel_mem {

class IntelMemUncore {
 public:
  static constexpr uint32_t kGtFifoDebug = 0x120000;     // GTFIFODBG, write one to clear
  static constexpr uint32_t kGtFifoControl = 0x120008;   // GTFIFOCTL: bits 6:0 free entries
  static constexpr uint32_t kGtFifoFreeMask = 0x7F;
  static constexpr uint32_t kGtFifoReserved = 20;        // the headroom: wait while free <= 20
  static constexpr uint64_t kGtFifoTimeoutUs = 10'000;
  static constexpr uint32_t kChvFifoStallOnPolicy = 1u << 12;
  static constexpr uint32_t kChvFifoStallDuringRc6 = 1u << 11;
  static constexpr uint32_t kIronlakeWake = 0x209c;      // RING_MI_MODE of the render engine
  static constexpr uint32_t kLookupLow = 0x40000, kLookupHigh = 0x116000;

  // `bar0` is the whole register BAR. `forcewake` is the wells of the same GT (the media GT has its own).
  IntelMemUncore(driver::IRegisterSpace& bar0, driver::ITimeSource& time, IntelMemForcewake& forcewake, const IntelMemDevice& device, bool media_gt = false);
  IntelMemUncore(const IntelMemUncore&) = delete;
  IntelMemUncore& operator=(const IntelMemUncore&) = delete;

  // At driver start and on resume, after forcewake().reset(): clears GTFIFODBG (gen 6, 7, Valleyview) and sets the Cherryview FIFO stall bits.
  // False if the device does not answer.
  [[nodiscard]] bool start();

  // The wells a read or a write of `offset` needs (offset as the caller names it: before the media GT adjustment).
  DomainMask read_domains(uint32_t offset) const;
  DomainMask write_domains(uint32_t offset) const;
  // Where `offset` really is in BAR 0 (the media GT adjustment).
  uint32_t bar_offset(uint32_t offset) const;

  // One access with its wells. False if a well could not be woken (nothing was accessed, `*value` untouched) or, for a write, the GT FIFO
  // did not drain in time (the write was made anyway, as the reference does, and may have been dropped: fifo_timeouts() counts it).
  [[nodiscard]] bool read32(uint32_t offset, uint32_t* value);
  [[nodiscard]] bool write32(uint32_t offset, uint32_t value);
  // A 64-bit quantity in two registers, low dword at `offset`: high, low, high, retried while the high half changes (at most 3 times).
  [[nodiscard]] bool read64_2x32(uint32_t offset, uint64_t* value);
  // A masked register (bits 31:16 enable bits 15:0): set or clear `bits` (15:0) without a read.
  [[nodiscard]] bool masked_set(uint32_t offset, uint16_t bits) { return write32(offset, (uint32_t{bits} << 16) | bits); }
  [[nodiscard]] bool masked_clear(uint32_t offset, uint16_t bits) { return write32(offset, uint32_t{bits} << 16); }

  // Accesses without wells, FIFO or dummy write, for a caller that holds what is needed (Ironlake's dummy write is still made).
  uint32_t raw_read32(uint32_t offset);
  void raw_write32(uint32_t offset, uint32_t value);

  IntelMemForcewake& forcewake() { return forcewake_; }
  driver::IRegisterSpace& bar0() { return bar0_; }
  driver::ITimeSource& time() { return time_; }
  const IntelMemDevice& device() const { return device_; }
  bool media_gt() const { return media_gt_; }
  uint32_t fifo_timeouts() const { return __atomic_load_n(&fifo_timeouts_, __ATOMIC_RELAXED); }

 private:
  DomainMask lookup(uint32_t bar_offset) const;
  bool shadowed(uint32_t bar_offset) const;
  bool wait_fifo();

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  IntelMemForcewake& forcewake_;
  IntelMemDevice device_;
  bool media_gt_;
  ForcewakeTable table_;
  ShadowTable shadow_;
  bool gt_fifo_;
  bool ironlake_;
  uint32_t fifo_timeouts_ = 0;
};

}  // namespace hardware::intel_mem
