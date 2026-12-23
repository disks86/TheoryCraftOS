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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSteeringTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

namespace {

namespace steer = intel_mem::steer;

ArrayView<const steer::Range> ranges_of(SteerTable table) {
  switch (table) {
    case SteerTable::Xe2Primary: return ArrayView<const steer::Range>(steer::kXe2Primary);
    case SteerTable::Xe3pLpg: return ArrayView<const steer::Range>(steer::kXe3pLpg);
    case SteerTable::Xe3pXpc: return ArrayView<const steer::Range>(steer::kXe3pXpc);
    case SteerTable::MediaXe2: return ArrayView<const steer::Range>(steer::kMediaXe2);
    case SteerTable::MediaXe3: return ArrayView<const steer::Range>(steer::kMediaXe3);
    case SteerTable::None: break;
  }
  return {};
}

// The wave 1 tables name the units of every generation; the five tables used here hold only the kinds below (checked by the test).
SteerUnit unit_of(steer::Kind kind) {
  switch (kind) {
    case steer::Kind::Dss: return SteerUnit::Dss;
    case steer::Kind::L3Bank: return SteerUnit::L3Bank;
    case steer::Kind::Node: return SteerUnit::Node;
    case steer::Kind::SqidiPsmi: return SteerUnit::SqidiPsmi;
    case steer::Kind::Oaddrm: return SteerUnit::Gpmxmt;   // the media GT's GPMXMT ranges (6.3)
    case steer::Kind::GamGroup1: return SteerUnit::Gam1;
    default: return SteerUnit::Instance0;
  }
}

}  // namespace

SteerTable steer_table(Gt gt, uint16_t graphics_version, uint16_t media_version) {
  if (gt == Gt::Media) {
    if (media_version == 0) [[unlikely]] return SteerTable::None;
    return media_version >= 3000 ? SteerTable::MediaXe3 : SteerTable::MediaXe2;
  }
  if (graphics_version == 3511) return SteerTable::Xe3pXpc;
  if (graphics_version >= 3500) return SteerTable::Xe3pLpg;
  if (graphics_version >= 2000) return SteerTable::Xe2Primary;
  return SteerTable::None;
}

SteerLookup steer_lookup(SteerTable table, Gt gt, uint32_t offset) {
  SteerLookup result;
  const uint64_t bar = gt_offset(gt, offset);
  for (const steer::Range& range : ranges_of(table)) {
    if (bar >= range.first && bar <= range.last) {
      result.replicated = true;
      result.unit = unit_of(range.kind);
      return result;
    }
  }
  return result;
}

IntelXe2Steering::IntelXe2Steering(IntelXe2Mmio& mmio, driver::ITimeSource& time, uint16_t graphics_version, uint16_t media_version)
    : mmio_(mmio), time_(time) {
  tables_[0] = steer_table(Gt::Primary, graphics_version, media_version);
  tables_[1] = steer_table(Gt::Media, graphics_version, media_version);
}

void IntelXe2Steering::set_targets(Gt gt, const Xe2SteerTargets& targets) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  targets_[index(gt)] = targets;
}

void IntelXe2Steering::init(Gt gt) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  acquire(gt);   // the selector is shared with the firmware: written under the semaphore like every other access
  mmio_.write_gt(gt, kSteerSelectorOffset, kSteerMulticast);
  release(gt);
}

SteerTarget IntelXe2Steering::read_target(Gt gt, uint32_t offset) const {
  const SteerLookup lookup = steer_lookup(tables_[index(gt)], gt, offset);
  if (!lookup.replicated) return {};
  return targets_[index(gt)].of(lookup.unit);
}

void IntelXe2Steering::acquire(Gt gt) {
  // 6.3 step 1: reading the semaphore as 1 takes it. Proceed on a timeout (the firmware is then taken to be dead).
  if (!mmio_.wait_for(gt_offset(gt, kSteerSemaphoreOffset), 1u, 1u, time_, kSteerSemaphoreTimeoutUs)) [[unlikely]] {
    __atomic_fetch_add(&semaphore_timeouts_, 1u, __ATOMIC_RELAXED);
  }
}

void IntelXe2Steering::release(Gt gt) { mmio_.write_gt(gt, kSteerSemaphoreOffset, 1u); }

uint32_t IntelXe2Steering::steered_read_locked(Gt gt, uint32_t offset, SteerTarget target) {
  acquire(gt);
  mmio_.write_gt(gt, kSteerSelectorOffset, steer_value(target, true));   // step 2: reads ignore multicast, bit 31 stays set
  const uint32_t value = mmio_.read_gt(gt, offset);
  release(gt);
  return value;
}

uint32_t IntelXe2Steering::read(Gt gt, uint32_t offset) {
  const SteerLookup lookup = steer_lookup(tables_[index(gt)], gt, offset);
  if (!lookup.replicated) return mmio_.read_gt(gt, offset);
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  return steered_read_locked(gt, offset, targets_[index(gt)].of(lookup.unit));
}

uint32_t IntelXe2Steering::read_steered(Gt gt, uint32_t offset) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  return steered_read_locked(gt, offset, read_target(gt, offset));
}

uint32_t IntelXe2Steering::read_instance(Gt gt, uint32_t offset, SteerTarget target) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  return steered_read_locked(gt, offset, target);
}

void IntelXe2Steering::write_multicast(Gt gt, uint32_t offset, uint32_t value) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  acquire(gt);
  mmio_.write_gt(gt, offset, value);   // step 3: the steering register rests at multicast
  release(gt);
}

void IntelXe2Steering::write_instance(Gt gt, uint32_t offset, SteerTarget target, uint32_t value) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  acquire(gt);
  mmio_.write_gt(gt, kSteerSelectorOffset, steer_value(target, false));
  mmio_.write_gt(gt, offset, value);
  mmio_.write_gt(gt, kSteerSelectorOffset, kSteerMulticast);   // step 4: back to multicast
  release(gt);
}

uint32_t IntelXe2Steering::update_multicast(Gt gt, uint32_t offset, uint32_t clear, uint32_t set) {
  kernel::ScopedMutex lock(mutex_[index(gt)]);
  acquire(gt);
  mmio_.write_gt(gt, kSteerSelectorOffset, steer_value(read_target(gt, offset), true));
  const uint32_t old = mmio_.read_gt(gt, offset);
  mmio_.write_gt(gt, offset, (old & ~clear) | set);
  release(gt);
  return old;
}

}  // namespace hardware::intel_xe2
