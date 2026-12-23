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

// Multicast and replicated registers of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 6.3): which offsets are replicated and by
// what unit, the steering protocol with the hardware semaphore, steered reads, multicast and single-instance writes, and the multicast
// resting state of the steering register.
//
// The range tables are those of the wave 1 unit MemoryAndSubmission (IntelMemSteeringTables.hpp, generated from its Steering
// companion). Its Xe2 primary, Xe3P LPG (35.10), Xe3P XPC (35.11) and both media tables hold exactly the ranges of 6.3; the host test
// checks every range of 6.3 against them. The protocol is this unit's own: 6.3 takes the semaphore for at most 10 us and proceeds on
// a timeout, where IntelMemMcr waits 100 ms, and it needs the targets of 6.3 (IntelXe2Topology) rather than IntelMemMcr's.
//
// Offsets are GT-relative (the primary GT's numbering): a media GT register below 0x40000 is reached at + 0x380000 (6.1), which this
// class adds. The caller holds the GT's forcewake GT well for every access (6.3: "with the GT forcewake domain held").
//
// Threading: one mutex per GT is the driver lock of 6.3; every protocol step of one access runs under it. Not for interrupt context
// (the lock may sleep and the semaphore wait goes through ITimeSource).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Topology.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint32_t kSteerSemaphoreOffset = 0xFD0;   // STEER_SEMAPHORE (media 0x380FD0)
inline constexpr uint32_t kSteerSelectorOffset = 0xFD4;    // MTL_MCR_SELECTOR (media 0x380FD4)
inline constexpr uint64_t kSteerSemaphoreTimeoutUs = 10;

// Which table of 6.3 a GT uses.
enum class SteerTable : uint8_t { Xe2Primary, Xe3pLpg, Xe3pXpc, MediaXe2, MediaXe3, None };
SteerTable steer_table(Gt gt, uint16_t graphics_version, uint16_t media_version);

// Where a replicated register is steered: `replicated` false when no range of the GT's table holds `offset` (GT-relative).
struct SteerLookup {
  bool replicated = false;
  SteerUnit unit = SteerUnit::Instance0;
};
SteerLookup steer_lookup(SteerTable table, Gt gt, uint32_t offset);

class IntelXe2Steering final : public IXe2SteeredRead {
 public:
  IntelXe2Steering(IntelXe2Mmio& mmio, driver::ITimeSource& time, uint16_t graphics_version, uint16_t media_version);
  IntelXe2Steering(const IntelXe2Steering&) = delete;
  IntelXe2Steering& operator=(const IntelXe2Steering&) = delete;

  // The targets of one GT, computed once the fuses are read (7.4). Until then every read is steered to group 0, instance 0.
  void set_targets(Gt gt, const Xe2SteerTargets& targets);
  const Xe2SteerTargets& targets(Gt gt) const { return targets_[index(gt)]; }
  SteerTable table(Gt gt) const { return tables_[index(gt)]; }

  // 6.3: "At initialisation, set bit 31 of the steering register once". Again after a reset or a resume that lost the register.
  void init(Gt gt);

  // A read of any register: steered when the GT's table lists the offset, a plain read otherwise.
  uint32_t read(Gt gt, uint32_t offset);
  // A read of a register known to be replicated: steered by its range, or to group 0, instance 0 outside every range (6.3).
  uint32_t read_steered(Gt gt, uint32_t offset) override;
  // A read of one instance.
  uint32_t read_instance(Gt gt, uint32_t offset, SteerTarget target);
  // A write that reaches every instance (6.3 step 3).
  void write_multicast(Gt gt, uint32_t offset, uint32_t value);
  // A write to one instance (6.3 step 4).
  void write_instance(Gt gt, uint32_t offset, SteerTarget target, uint32_t value);
  // Read-modify-write of a replicated register: the steered read, then a multicast write (6.4). Returns the value read.
  uint32_t update_multicast(Gt gt, uint32_t offset, uint32_t clear, uint32_t set);

  // Whether the GT's table lists `offset` as replicated.
  bool replicated(Gt gt, uint32_t offset) const { return steer_lookup(tables_[index(gt)], gt, offset).replicated; }
  // Where a read of `offset` on `gt` goes.
  SteerTarget read_target(Gt gt, uint32_t offset) const;
  // How often the semaphore was not taken within 10 us (the access went ahead).
  uint32_t semaphore_timeouts() const { return __atomic_load_n(&semaphore_timeouts_, __ATOMIC_RELAXED); }

 private:
  static uint32_t index(Gt gt) { return gt == Gt::Media ? 1u : 0u; }
  void acquire(Gt gt);
  void release(Gt gt);
  uint32_t steered_read_locked(Gt gt, uint32_t offset, SteerTarget target);

  IntelXe2Mmio& mmio_;
  driver::ITimeSource& time_;
  SteerTable tables_[2];
  Xe2SteerTargets targets_[2];
  kernel::Mutex mutex_[2];
  uint32_t semaphore_timeouts_ = 0;
};

}  // namespace hardware::intel_xe2
