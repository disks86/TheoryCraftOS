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
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen6 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

struct ModeRow {
  uint32_t up_us, down_us;
};
constexpr ModeRow kModes[3] = {{16000, 32000}, {13000, 32000}, {10000, 32000}};

}  // namespace

const char* rps_mode_name(RpsMode mode) {
  switch (mode) {
    case RpsMode::Low: return "LOW";
    case RpsMode::Between: return "BETWEEN";
    case RpsMode::High: return "HIGH";
  }
  return "?";
}

RpsModeValues rps_mode_values(RpsMode mode) {
  const ModeRow& row = kModes[static_cast<uint32_t>(mode) % 3];
  RpsModeValues v;
  v.up_ei_us = row.up_us;
  v.down_ei_us = row.down_us;
  v.up_ei = rp_units(row.up_us);
  v.up_threshold = rp_units(row.up_us * IntelGen6Rps::kUpPercent / 100u);
  v.down_ei = rp_units(row.down_us);
  v.down_threshold = rp_units(row.down_us * IntelGen6Rps::kDownPercent / 100u);
  return v;
}

RpsMode choose_rps_mode(RpsMode from, uint32_t current, uint32_t target, uint32_t rp1, uint32_t rp0, uint32_t min_limit,
                        uint32_t max_limit, bool interactive) {
  RpsMode mode = from;
  switch (from) {
    case RpsMode::Low:
      if (target > rp1 + 1 && target > current) mode = RpsMode::Between;
      break;
    case RpsMode::Between:
      if (target <= rp1 && target < current) mode = RpsMode::Low;
      else if (target >= rp0 && target > current) mode = RpsMode::High;
      break;
    case RpsMode::High:
      if (target < (rp1 + rp0) / 2 && target < current) mode = RpsMode::Between;
      break;
  }
  if (target <= min_limit) mode = RpsMode::Low;
  if (target >= max_limit) mode = RpsMode::High;
  if (interactive) mode = RpsMode::High;
  return mode;
}

IntelGen6Rps::IntelGen6Rps(intel_mem::IntelMemUncore& uncore, IntelGen6Pcode* pcode, IntelGen6Interrupts& interrupts)
    : uncore_(uncore), pcode_(pcode), interrupts_(interrupts) {}

MemStatus IntelGen6Rps::write(uint32_t offset, uint32_t value) {
  return uncore_.write32(offset, value) ? MemStatus::Ok : MemStatus::NoWake;
}

MemStatus IntelGen6Rps::read_capabilities() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t cap = 0;
  if (!uncore_.read32(reg::kGen6RpStateCap, &cap)) [[unlikely]] return MemStatus::NoWake;
  if (cap == kAllOnes) [[unlikely]] return MemStatus::Dead;
  RpsCapabilities c;
  c.rp0 = cap & 0xFFu;
  c.rp1 = (cap >> 8) & 0xFFu;
  c.rpn = (cap >> 16) & 0xFFu;
  if (c.rp0 == 0 || c.rp0 > kMaxRatio || c.rpn > c.rp1 || c.rp1 > c.rp0) [[unlikely]] return MemStatus::Invalid;
  c.hardware_max = c.rp0;
  if (pcode_) {
    Overclock oc;
    if (pcode_->read_overclock(&oc) != intel_mem::PcodeStatus::Ok) [[unlikely]] {
      ++ignored_overclock_;
    } else if (oc.supported) {
      c.overclock = true;
      c.overclock_max = oc.max_ratio;
      if (oc.max_ratio >= c.rp0 && oc.max_ratio <= kMaxRatio) c.hardware_max = oc.max_ratio;
      else ++ignored_overclock_;
    }
  }
  caps_ = c;
  min_ = c.rpn;
  max_ = c.hardware_max;
  current_ = c.rpn;
  adj_ = 0;
  have_caps_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6Rps::program_mode(RpsMode mode) {
  const RpsModeValues v = rps_mode_values(mode);
  MemStatus st = write(reg::kGen6RpUpEi, v.up_ei);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpUpThreshold, v.up_threshold);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpDownEi, v.down_ei);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpDownThreshold, v.down_threshold);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpControl, kControl);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  mode_ = mode;
  mode_valid_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6Rps::program_frequency(uint32_t f) {
  MemStatus st = write(reg::kGen6Rpnswreq, f << 25);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpInterruptLimits, (max_ << 24) | (f <= min_ ? (min_ << 16) : 0u));
  if (st == MemStatus::Ok) st = write(reg::kGen6Pmintrmsk, rps_pmintrmsk(f, min_, max_));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  current_ = f;
  return MemStatus::Ok;
}

MemStatus IntelGen6Rps::apply(uint32_t f) {
  const RpsMode from = mode_valid_ ? mode_ : RpsMode::Low;
  const RpsMode next = choose_rps_mode(from, current_, f, caps_.rp1, caps_.rp0, min_, max_, interactive_);
  if (!mode_valid_ || next != mode_) {
    const MemStatus st = program_mode(next);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return program_frequency(f);
}

uint32_t IntelGen6Rps::clamp_max() const { return boosts_ != 0 ? caps_.hardware_max : max_; }

MemStatus IntelGen6Rps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_caps_) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  // Step 1.
  MemStatus st = write(reg::kGen6RpDownTimeout, kDownTimeout);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpIdleHystersis, kIdleHysteresis);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Steps 2 and 3: idle at the minimum, its mode from scratch.
  mode_valid_ = false;
  adj_ = 0;
  current_ = min_;
  st = apply(min_);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // Step 4.
  st = interrupts_.enable_pm_events(kEvents);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  enabled_ = true;
  parked_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen6Rps::disable() {
  kernel::ScopedMutex lock(mutex_);
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  enabled_ = false;
  parked_ = false;
  mode_valid_ = false;
  MemStatus st = write(reg::kGen6RpControl, 0);
  if (st == MemStatus::Ok) st = write(reg::kGen6Pmintrmsk, kDisabledPmintrmsk);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  return interrupts_.disable_pm_events(kEvents);
}

bool IntelGen6Rps::enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

MemStatus IntelGen6Rps::request(uint32_t f) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (f < min_ || f > clamp_max()) [[unlikely]] return MemStatus::BadArgument;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  adj_ = 0;
  return apply(f);
}

// "Reacting to PM interrupts": the first case that applies.
MemStatus IntelGen6Rps::react(uint32_t events) {
  const bool boost = boosts_ != 0;
  const uint32_t boost_frequency = caps_.hardware_max;
  int64_t target = current_;
  int32_t adj = adj_;
  if (boost && current_ < boost_frequency) {
    target = boost_frequency;
    adj = 0;
  } else if ((events & pm_irq::kUpThreshold) != 0) {
    adj = adj > 0 ? adj * 2 : 1;
    if (current_ >= clamp_max()) adj = 0;
  } else if (boost) {
    adj = 0;   // already at or above the boost frequency
  } else if ((events & pm_irq::kDownTimeout) != 0) {
    if (current_ > caps_.rp1) target = caps_.rp1;
    else if (current_ > min_) target = min_;
    adj = 0;
  } else if ((events & pm_irq::kDownThreshold) != 0) {
    adj = adj < 0 ? adj * 2 : -1;
    if (current_ <= min_) adj = 0;
  } else {
    adj = 0;
  }
  target += adj;
  const int64_t low = min_, high = clamp_max();
  target = target < low ? low : (target > high ? high : target);
  adj_ = adj;
  return apply(static_cast<uint32_t>(target));
}

MemStatus IntelGen6Rps::on_events(uint32_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_ || parked_) {
    interrupts_.pm_events_done();
    return MemStatus::Ok;
  }
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus st = react(events);
  interrupts_.pm_events_done();
  return st;
}

MemStatus IntelGen6Rps::add_boost() {
  kernel::ScopedMutex lock(mutex_);
  if (boosts_++ != 0 || !enabled_ || parked_) return MemStatus::Ok;
  if (current_ >= caps_.hardware_max) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  return react(0);
}

MemStatus IntelGen6Rps::remove_boost() {
  kernel::ScopedMutex lock(mutex_);
  if (boosts_ == 0) [[unlikely]] return MemStatus::BadArgument;
  if (--boosts_ != 0 || !enabled_ || parked_ || current_ <= max_) return MemStatus::Ok;
  // Above the user's maximum only while boosting: back inside the limit.
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  adj_ = 0;
  return apply(max_);
}

MemStatus IntelGen6Rps::set_interactive(bool interactive) {
  kernel::ScopedMutex lock(mutex_);
  if (interactive_ == interactive) return MemStatus::Ok;
  interactive_ = interactive;
  if (!enabled_) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  return apply(current_);
}

MemStatus IntelGen6Rps::set_limits(uint32_t min, uint32_t max) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_caps_) [[unlikely]] return MemStatus::NotReady;
  if (min > max || min < caps_.rpn || max > caps_.hardware_max) [[unlikely]] return MemStatus::BadArgument;
  min_ = min;
  max_ = max;
  if (!enabled_) {
    current_ = current_ < min ? min : (current_ > max ? max : current_);
    return MemStatus::Ok;
  }
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const uint32_t high = clamp_max();
  const uint32_t f = current_ < min ? min : (current_ > high ? high : current_);
  adj_ = 0;
  return apply(f);
}

MemStatus IntelGen6Rps::park() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (parked_) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  MemStatus st = interrupts_.disable_pm_events(kEvents);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  last_before_park_ = current_;
  adj_ = 0;
  st = apply(min_);
  if (st == MemStatus::Ok) st = write(reg::kGen6RpControl, kControl);   // "write GEN6_RP_CONTROL unchanged"
  if (st != MemStatus::Ok) [[unlikely]] return st;
  parked_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6Rps::unpark() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (!parked_) return MemStatus::Ok;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  uint32_t f = last_before_park_ < caps_.rp1 ? caps_.rp1 : last_before_park_;
  const uint32_t high = clamp_max();
  f = f < min_ ? min_ : (f > high ? high : f);
  adj_ = 0;
  MemStatus st = apply(f);
  if (st == MemStatus::Ok) st = interrupts_.enable_pm_events(kEvents);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  parked_ = false;
  return MemStatus::Ok;
}

bool IntelGen6Rps::parked() const {
  kernel::ScopedMutex lock(mutex_);
  return parked_;
}

MemStatus IntelGen6Rps::actual(uint32_t* ratio) {
  uint32_t value = 0;
  if (!uncore_.read32(reg::kGen6Rpstat1, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *ratio = (value >> 8) & 0x7Fu;
  return MemStatus::Ok;
}

uint32_t IntelGen6Rps::current() const {
  kernel::ScopedMutex lock(mutex_);
  return current_;
}
int32_t IntelGen6Rps::last_step() const {
  kernel::ScopedMutex lock(mutex_);
  return adj_;
}
RpsMode IntelGen6Rps::mode() const {
  kernel::ScopedMutex lock(mutex_);
  return mode_;
}
uint32_t IntelGen6Rps::min_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return min_;
}
uint32_t IntelGen6Rps::max_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return max_;
}

}  // namespace hardware::intel_gen6
