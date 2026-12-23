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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Flush.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

namespace hardware::intel_xe2 {

const char* flush_status_name(FlushStatus status) {
  switch (status) {
    case FlushStatus::Ok: return "ok";
    case FlushStatus::Timeout: return "flush timed out";
    case FlushStatus::Forcewake: return "forcewake failed";
  }
  return "unknown";
}

FlushKind display_flush_kind(const Xe2Identity& identity) {
  if (!identity.valid()) [[unlikely]] return FlushKind::None;
  const uint16_t g = identity.graphics_version();
  if (!identity.properties().discrete || g >= 3500) return FlushKind::None;
  if (gt_workarounds(identity, Gt::Primary).l2_ways_16023588340) return FlushKind::GlobalL2;
  return FlushKind::TransientDisplay;
}

IntelXe2Flush::IntelXe2Flush(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time, const Xe2Identity& identity,
                             IXe2FrequencyCap* cap, uint32_t rp0_mhz)
    : mmio_(mmio),
      forcewake_(forcewake),
      time_(time),
      cap_(cap),
      discrete_(identity.valid() && identity.properties().discrete),
      frequency_cap_wa_(identity.valid() && gt_workarounds(identity, Gt::Primary).ggtt_dummy_writes_22019338487),
      kind_(display_flush_kind(identity)),
      l2_after_tables_(identity.valid() && gt_workarounds(identity, Gt::Primary).l2_ways_16023588340),
      rp0_mhz_(rp0_mhz) {}

bool IntelXe2Flush::serialize_local_memory_writes() {
  if (!discrete_) return false;
  mmio_.write32(reg::kVfCapReg, 0);
  return true;
}

FlushStatus IntelXe2Flush::flush_for_display() {
  switch (kind_) {
    case FlushKind::None: return FlushStatus::Ok;
    case FlushKind::TransientDisplay: return td_flush();
    case FlushKind::GlobalL2: return l2_flush();
  }
  return FlushStatus::Ok;
}

FlushStatus IntelXe2Flush::flush_after_display_tables() {
  if (!l2_after_tables_) return FlushStatus::Ok;   // a no-op without workaround 16023588340
  return l2_flush();
}

FlushStatus IntelXe2Flush::td_flush() {
  const bool want_cap = frequency_cap_wa_ && __atomic_load_n(&rp0_mhz_, __ATOMIC_RELAXED) > kFlushFrequencyCapMhz;
  bool capped = false;
  if (want_cap) {
    capped = cap_ != nullptr && cap_->cap_max(kFlushFrequencyCapMhz);
    if (!capped) [[unlikely]] __atomic_fetch_add(&cap_failures_, 1u, __ATOMIC_RELAXED);
  }
  if (forcewake_.get_gt(Gt::Primary) != ForcewakeStatus::Ok) [[unlikely]] {
    if (capped) cap_->restore_max();
    return FlushStatus::Forcewake;
  }
  mmio_.write32(reg::kXe2TdfCtrl, reg::kTransientFlushRequest);
  const bool done = mmio_.wait_for(reg::kXe2TdfCtrl, reg::kTransientFlushRequest, 0, time_, kTdFlushTimeoutUs);
  forcewake_.put_gt(Gt::Primary);
  if (capped) cap_->restore_max();
  if (!done) [[unlikely]] {
    __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
    return FlushStatus::Timeout;
  }
  return FlushStatus::Ok;
}

FlushStatus IntelXe2Flush::l2_flush() {
  if (forcewake_.get_gt(Gt::Primary) != ForcewakeStatus::Ok) [[unlikely]] return FlushStatus::Forcewake;
  bool done = false;
  {
    kernel::ScopedMutex lock(l2_lock_);
    mmio_.write32(reg::kXe2GlobalInval, 1u);
    done = mmio_.wait_for_atomic(reg::kXe2GlobalInval, 1u, 0, time_, kL2FlushTimeoutUs);
  }
  forcewake_.put_gt(Gt::Primary);
  if (!done) [[unlikely]] {
    __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
    return FlushStatus::Timeout;
  }
  return FlushStatus::Ok;
}

}  // namespace hardware::intel_xe2
