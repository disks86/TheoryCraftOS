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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2GtFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Quirks.hpp"

namespace hardware::intel_xe2 {

namespace {
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
}  // namespace

const char* frequency_status_name(FrequencyStatus status) {
  switch (status) {
    case FrequencyStatus::Ok: return "ok";
    case FrequencyStatus::Deferred: return "deferred";
    case FrequencyStatus::NotRunning: return "SLPC not running";
    case FrequencyStatus::OutOfRange: return "out of range";
    case FrequencyStatus::Refused: return "refused by SLPC";
    case FrequencyStatus::Timeout: return "frequency did not drop";
    case FrequencyStatus::Dead: return "device dead";
    case FrequencyStatus::WrongState: return "wrong state";
  }
  return "?";
}

IntelXe2GtFrequency::IntelXe2GtFrequency(IntelXe2Mmio& mmio, IntelXe2Forcewake& forcewake, driver::ITimeSource& time,
                                         const Xe2Identity& identity, Gt gt)
    : mmio_(mmio),
      forcewake_(forcewake),
      time_(time),
      gt_(gt),
      ggtt_wa_(identity.valid() && gt_workarounds(identity, gt).ggtt_dummy_writes_22019338487),
      floor_rule_mhz_(identity.valid() ? minimum_frequency_floor_mhz(identity, gt) : 0) {}

FrequencyStatus IntelXe2GtFrequency::start(IXe2Slpc* slpc, IntelXe2Pcode* pcode) {
  kernel::ScopedMutex guard(mutex_);
  slpc_ = nullptr;
  caps_ = read_frequency_caps(mmio_, gt_);
  if (caps_.dead) [[unlikely]] return FrequencyStatus::Dead;
  // The ring-frequency table once per start of the primary GT (pcode is the device's); an error is reported and not fatal.
  if (gt_ == Gt::Primary && pcode != nullptr) {
    ring_table_ = send_ring_frequency_table(*pcode, caps_);
    ring_table_sent_ = true;
  }
  if (slpc == nullptr || !slpc->running()) return FrequencyStatus::NotRunning;
  slpc_ = slpc;
  // A user limit that no longer fits the capabilities (they are fused, so only a different part would do that) is dropped.
  const uint32_t floor = min_u32(floor_rule_mhz_, caps_.rp0_mhz);
  if (user_.min_mhz != 0 && (user_.min_mhz < max_u32(caps_.rpn_mhz, floor) || user_.min_mhz > caps_.rp0_mhz)) [[unlikely]] user_.min_mhz = 0;
  if (user_.max_mhz != 0 && (user_.max_mhz < caps_.rpn_mhz || user_.max_mhz > caps_.rp0_mhz)) [[unlikely]] user_.max_mhz = 0;
  // The start-up rules of 15.1 on what SLPC holds (UcSlpc applies them itself; this corrects whatever it left).
  applied_ = Xe2FrequencyLimits{slpc->min_mhz(), slpc->max_mhz()};
  Xe2FrequencyLimits requested = applied_;
  if (requested.max_mhz == 0) requested.max_mhz = caps_.rp0_mhz;   // SLPC reports none: the capability
  base_ = start_limits(caps_, requested, floor_rule_mhz_);
  if (base_.min_mhz > base_.max_mhz) base_.min_mhz = base_.max_mhz;
  return push();
}

void IntelXe2GtFrequency::stop() {
  kernel::ScopedMutex guard(mutex_);
  slpc_ = nullptr;
  // A cap does not survive the GuC: the restore or flush that set it ends with the GuC gone, and a new start begins uncapped.
  ggtt_restore_ = false;
  flush_cap_mhz_ = 0;
}

Xe2FrequencyLimits IntelXe2GtFrequency::wanted() const {
  Xe2FrequencyLimits w{user_.min_mhz != 0 ? user_.min_mhz : base_.min_mhz, user_.max_mhz != 0 ? user_.max_mhz : base_.max_mhz};
  // A user maximum below the base minimum (or a minimum above the base maximum) moves the other limit with it.
  if (user_.min_mhz == 0 && w.min_mhz > w.max_mhz) w.min_mhz = w.max_mhz;
  if (user_.max_mhz == 0 && w.max_mhz < w.min_mhz) w.max_mhz = w.min_mhz;
  if (ggtt_restore_) w = ggtt_restore_limits(caps_, gt_, true, w);
  if (flush_cap_mhz_ != 0) w.max_mhz = min_u32(w.max_mhz, flush_cap_mhz_);
  w.min_mhz = min_u32(w.min_mhz, w.max_mhz);
  return w;
}

FrequencyStatus IntelXe2GtFrequency::push() {
  if (slpc_ == nullptr) [[unlikely]] return FrequencyStatus::NotRunning;
  const Xe2FrequencyLimits w = wanted();
  // Raising the minimum above the maximum in force (or lowering the maximum below the minimum) would be refused: move the limit that
  // makes room first.
  const bool max_first = w.min_mhz > applied_.max_mhz;
  auto set_max = [&]() {
    if (w.max_mhz == applied_.max_mhz) return true;
    if (!slpc_->set_max(w.max_mhz)) [[unlikely]] return false;
    applied_.max_mhz = w.max_mhz;
    return true;
  };
  auto set_min = [&]() {
    if (w.min_mhz == applied_.min_mhz) return true;
    if (!slpc_->set_min(w.min_mhz)) [[unlikely]] return false;
    applied_.min_mhz = w.min_mhz;
    return true;
  };
  const bool ok = max_first ? (set_max() && set_min()) : (set_min() && set_max());
  return ok ? FrequencyStatus::Ok : FrequencyStatus::Refused;
}

FrequencyStatus IntelXe2GtFrequency::set_limits(uint32_t min_mhz, uint32_t max_mhz) {
  kernel::ScopedMutex guard(mutex_);
  if (slpc_ == nullptr) [[unlikely]] return FrequencyStatus::NotRunning;
  const uint32_t floor = min_u32(floor_rule_mhz_, caps_.rp0_mhz);
  if (min_mhz != 0 && (min_mhz < max_u32(caps_.rpn_mhz, floor) || min_mhz > caps_.rp0_mhz)) [[unlikely]] return FrequencyStatus::OutOfRange;
  if (max_mhz != 0 && (max_mhz < caps_.rpn_mhz || max_mhz > caps_.rp0_mhz)) [[unlikely]] return FrequencyStatus::OutOfRange;
  Xe2FrequencyLimits next{min_mhz != 0 ? min_mhz : user_.min_mhz, max_mhz != 0 ? max_mhz : user_.max_mhz};
  const uint32_t effective_min = next.min_mhz != 0 ? next.min_mhz : base_.min_mhz;
  const uint32_t effective_max = next.max_mhz != 0 ? next.max_mhz : base_.max_mhz;
  // Both limits given (or one given against the other the user set): the minimum must not be above the maximum. Against SLPC's own
  // base the other limit follows (wanted()).
  if ((next.min_mhz != 0 && next.max_mhz != 0) && effective_min > effective_max) [[unlikely]] return FrequencyStatus::OutOfRange;
  const Xe2FrequencyLimits previous = user_;
  user_ = next;
  const FrequencyStatus status = push();
  if (status != FrequencyStatus::Ok) [[unlikely]] {
    user_ = previous;
    // Whatever SLPC did take is brought back to the previous limits (best effort: the first refusal is what is reported).
    (void)push();
    return status;
  }
  return (ggtt_restore_ || flush_cap_mhz_ != 0) ? FrequencyStatus::Deferred : FrequencyStatus::Ok;
}

FrequencyStatus IntelXe2GtFrequency::begin_ggtt_restore() {
  if (!ggtt_wa_) return FrequencyStatus::Ok;
  kernel::ScopedMutex guard(mutex_);
  if (ggtt_restore_) [[unlikely]] return FrequencyStatus::WrongState;
  if (slpc_ == nullptr) [[unlikely]] return FrequencyStatus::NotRunning;
  ggtt_restore_ = true;
  const FrequencyStatus status = push();
  if (status != FrequencyStatus::Ok) [[unlikely]] {
    ggtt_restore_ = false;
    (void)push();
  }
  return status;
}

FrequencyStatus IntelXe2GtFrequency::end_ggtt_restore() {
  if (!ggtt_wa_) return FrequencyStatus::Ok;
  kernel::ScopedMutex guard(mutex_);
  if (!ggtt_restore_) [[unlikely]] return FrequencyStatus::WrongState;
  ggtt_restore_ = false;
  return push();
}

bool IntelXe2GtFrequency::wait_below(uint32_t mhz) {
  if (forcewake_.get_gt(gt_) != ForcewakeStatus::Ok) [[unlikely]] return false;
  const uint64_t start = time_.now_us();
  bool reached = false;
  for (;;) {
    if (read_actual_frequency_mhz(mmio_, gt_) <= mhz) {
      reached = true;
      break;
    }
    if (time_.now_us() - start >= kFrequencyDropWaitUs) [[unlikely]] break;
    time_.delay_us(kFrequencyDropPollUs);
  }
  forcewake_.put_gt(gt_);
  return reached;
}

bool IntelXe2GtFrequency::cap_max(uint32_t mhz) {
  kernel::ScopedMutex guard(mutex_);
  if (slpc_ == nullptr || flush_cap_mhz_ != 0 || mhz < caps_.rpn_mhz) [[unlikely]] return false;
  flush_cap_mhz_ = mhz;
  if (push() != FrequencyStatus::Ok) [[unlikely]] {
    flush_cap_mhz_ = 0;
    (void)push();
    return false;
  }
  if (!wait_below(mhz)) [[unlikely]] {
    // The caller flushes uncapped and does not call restore_max(): take the cap back now.
    flush_cap_mhz_ = 0;
    (void)push();
    return false;
  }
  return true;
}

void IntelXe2GtFrequency::restore_max() {
  kernel::ScopedMutex guard(mutex_);
  if (flush_cap_mhz_ == 0) [[unlikely]] return;
  flush_cap_mhz_ = 0;
  (void)push();   // SLPC gone meanwhile: start() begins uncapped anyway
}

uint32_t IntelXe2GtFrequency::actual_mhz() {
  if (forcewake_.get_gt(gt_) != ForcewakeStatus::Ok) [[unlikely]] return 0;
  const uint32_t mhz = read_actual_frequency_mhz(mmio_, gt_);
  forcewake_.put_gt(gt_);
  return mhz;
}

GtFrequencyState IntelXe2GtFrequency::state() {
  kernel::ScopedMutex guard(mutex_);
  GtFrequencyState s;
  s.caps = caps_;
  s.user = user_;
  s.applied = applied_;
  s.floor_mhz = min_u32(floor_rule_mhz_, caps_.rp0_mhz);
  s.running = slpc_ != nullptr;
  s.ggtt_restore = ggtt_restore_;
  s.flush_cap_mhz = flush_cap_mhz_;
  s.ring_table = ring_table_;
  s.ring_table_sent = ring_table_sent_;
  return s;
}

}  // namespace hardware::intel_xe2
