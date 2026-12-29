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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Drps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint16_t kAllOnes16 = 0xFFFF;
constexpr uint8_t clamp_level(uint8_t level, uint8_t slowest, uint8_t fastest) {
  return level < slowest ? slowest : (level > fastest ? fastest : level);
}
}  // namespace

IntelGen4Drps::IntelGen4Drps(IntelGen4Mmio& mmio, IntelGen4Interrupts& interrupts, IntelGen4Energy* energy, Group group, bool mobile)
    : mmio_(mmio), interrupts_(interrupts), energy_(energy), supported_(group == Group::Ironlake && mobile) {}

bool IntelGen4Drps::enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

MemStatus IntelGen4Drps::set_point_locked(uint8_t point, bool* accepted) {
  *accepted = false;
  // Step 1: a change in progress makes this one give up.
  const uint16_t swctl = mmio_.read16(reg::kMemswctl);
  if (swctl == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  if ((swctl & kSwctlStart) != 0) {
    ++refused_;
    return MemStatus::Ok;
  }
  // Steps 2 and 3.
  const uint16_t command = drps_change_command(point);
  mmio_.write16(reg::kMemswctl, command);
  (void)mmio_.read16(reg::kMemswctl);   // posting read
  mmio_.write16(reg::kMemswctl, static_cast<uint16_t>(command | kSwctlStart));
  *accepted = true;
  return MemStatus::Ok;
}

MemStatus IntelGen4Drps::read_current_level_locked(uint8_t* level) {
  const uint16_t memstat = mmio_.read16(reg::kMemstat);
  if (memstat == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  const uint32_t point = (memstat >> 3) & 0x1F;
  // The level of that point, inside the range (a point outside it is taken as the nearest end).
  const uint32_t lo = range_.fmax, hi = range_.fmin;
  const uint32_t p = point < lo ? lo : (point > hi ? hi : point);
  *level = static_cast<uint8_t>(lo + hi - p);
  return MemStatus::Ok;
}

MemStatus IntelGen4Drps::enable(bool* step9_timeout) {
  if (step9_timeout) *step9_timeout = false;
  if (!supported_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  if (enabled_) return MemStatus::Ok;
  // Steps 1 and 2. (TSC1 is the 8-bit register at 0x11001: its enable bit is set with an 8-bit access; see the status file.)
  const uint16_t pmmisc = mmio_.read16(reg::kPmmisc);
  if (pmmisc == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  mmio_.write16(reg::kPmmisc, static_cast<uint16_t>(pmmisc | 1u));
  mmio_.write8(reg::kTsc1, static_cast<uint8_t>(mmio_.read8(reg::kTsc1) | 1u));
  // Steps 3 to 5.
  mmio_.write32(reg::kRcupei, kEvaluationUs);
  mmio_.write32(reg::kRcdnei, kEvaluationUs);
  mmio_.write32(reg::kRcbmaxavg, kUpThreshold);
  mmio_.write32(reg::kRcbminavg, kDownThreshold);
  mmio_.write32(reg::kMemihyst, 1);
  // Step 6.
  const uint32_t modectl = mmio_.read32(reg::kMemmodectl);
  if (modectl == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const DrpsRange range = decode_memmodectl(modectl);
  if (range.fmax > range.fmin || range.fstart < range.fmax || range.fstart > range.fmin) [[unlikely]] return MemStatus::Invalid;
  range_ = range;
  if (!limits_set_ || slowest_ < range.fmax || fastest_ > range.fmin || slowest_ > fastest_) {
    slowest_ = range.fmax;
    fastest_ = range.fmin;
    limits_set_ = false;
  }
  // Step 7. What steps 7 and 8 change is put back if a later step fails, so that a failed enable leaves MEMMODECTL out of software
  // mode and the evaluation interrupts as they were (DRPS stays off).
  const uint16_t intren_before = mmio_.read16(reg::kMemintren);
  if (intren_before == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  const auto roll_back = [&](MemStatus failure) {
    mmio_.write32(reg::kMemmodectl, modectl);
    mmio_.write16(reg::kMemintren, intren_before);
    return failure;
  };
  mmio_.write16(reg::kMemintren, static_cast<uint16_t>(kIntCxSupervisor | kIntEvaluationChange));
  // Step 8.
  const uint32_t pxvfreq = mmio_.read32(reg::kPxvfreqBase + 4u * range.fstart);
  if (pxvfreq == kAllOnes) [[unlikely]] return roll_back(MemStatus::Dead);
  mmio_.write8(reg::kVidstart, pxvfreq_vid(pxvfreq));
  (void)mmio_.read8(reg::kVidstart);   // posting read
  mmio_.write32(reg::kMemmodectl, modectl | kModeSoftware);
  // Step 9.
  driver::ITimeSource& time = mmio_.time();
  const uint64_t deadline = time.now_us() + kIdleWaitUs;
  bool idle = false;
  for (;;) {
    const uint16_t swctl = mmio_.read16(reg::kMemswctl);
    if (swctl == kAllOnes16) [[unlikely]] return roll_back(MemStatus::Dead);
    if ((swctl & kSwctlStart) == 0) {
      idle = true;
      break;
    }
    if (time.now_us() >= deadline) break;
    time.delay_us(kPollUs);
  }
  if (!idle && step9_timeout) *step9_timeout = true;
  time.delay_us(kSettleUs);
  // Step 10: the start level.
  const uint8_t start = clamp_level(range.fstart, slowest_, fastest_);
  bool accepted = false;
  MemStatus status = set_point_locked(drps_point(range, start), &accepted);
  if (status != MemStatus::Ok) [[unlikely]] return roll_back(status);
  if (accepted) {
    level_ = start;
  } else {
    status = read_current_level_locked(&level_);
    if (status != MemStatus::Ok) [[unlikely]] return roll_back(status);
  }
  // Step 11.
  if (energy_ != nullptr && energy_->initialized()) {
    status = energy_->take_samples();
    if (status != MemStatus::Ok) [[unlikely]] return roll_back(status);
  }
  // Step 12. A failure masks the event again (set_pcu_event(false) leaves DEIMR bit 25 set) before the roll-back.
  status = interrupts_.set_pcu_event(true);
  if (status != MemStatus::Ok) [[unlikely]] {
    (void)interrupts_.set_pcu_event(false);
    return roll_back(status);
  }
  enabled_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen4Drps::disable() {
  if (!supported_) return MemStatus::Ok;
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return MemStatus::Ok;
  enabled_ = false;
  const MemStatus masked = interrupts_.set_pcu_event(false);
  const uint16_t kept = mmio_.read16(reg::kMemswctl);
  if (kept == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  const uint16_t intren = mmio_.read16(reg::kMemintren);
  mmio_.write16(reg::kMemintren, static_cast<uint16_t>(intren & ~kIntEvaluationChange));
  mmio_.write16(reg::kMemintrsts, kStsEvaluationChange);
  // The reference's idle level: the slowest, hardware point = the fmin field.
  bool accepted = false;
  const MemStatus status = set_point_locked(range_.fmin, &accepted);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  if (accepted) level_ = range_.fmax;
  driver::ITimeSource& time = mmio_.time();
  time.delay_us(kSettleUs);
  mmio_.write16(reg::kMemswctl, static_cast<uint16_t>(kept | kSwctlStart));
  time.delay_us(kSettleUs);
  return masked;
}

MemStatus IntelGen4Drps::set_level(uint8_t level, bool* accepted) {
  *accepted = false;
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (level < slowest_ || level > fastest_) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus status = set_point_locked(drps_point(range_, level), accepted);
  if (status == MemStatus::Ok && *accepted) level_ = level;
  return status;
}

MemStatus IntelGen4Drps::set_limits(uint8_t slowest, uint8_t fastest) {
  if (!supported_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (slowest > fastest || slowest < range_.fmax || fastest > range_.fmin) [[unlikely]] return MemStatus::BadArgument;
  slowest_ = slowest;
  fastest_ = fastest;
  limits_set_ = true;
  const uint8_t inside = clamp_level(level_, slowest_, fastest_);
  if (inside == level_) return MemStatus::Ok;
  bool accepted = false;
  const MemStatus status = set_point_locked(drps_point(range_, inside), &accepted);
  if (status == MemStatus::Ok && accepted) level_ = inside;
  return status;
}

MemStatus IntelGen4Drps::handle_event(DrpsEvent* event) {
  *event = DrpsEvent{};
  kernel::ScopedMutex lock(mutex_);
  // Step 1.
  const uint16_t sts = mmio_.read16(reg::kMemintrsts);
  if (sts == kAllOnes16) [[unlikely]] return MemStatus::Dead;
  mmio_.write16(reg::kMemintrsts, sts);
  mmio_.write16(reg::kMemintrsts, kStsEvaluationChange);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  // Step 2.
  event->busy_up = mmio_.read32(reg::kRcprevbsytupavg);
  event->busy_down = mmio_.read32(reg::kRcprevbsytdnavg);
  event->max_threshold = mmio_.read32(reg::kRcbmaxavg);
  event->min_threshold = mmio_.read32(reg::kRcbminavg);
  if (event->max_threshold == kAllOnes && event->min_threshold == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Step 3.
  uint8_t next = level_;
  if (event->busy_up > event->max_threshold) next = static_cast<uint8_t>(level_ + 1);
  else if (event->busy_down < event->min_threshold && level_ > 0) next = static_cast<uint8_t>(level_ - 1);
  next = clamp_level(next, slowest_, fastest_);
  event->from_level = level_;
  event->to_level = next;
  // Step 4.
  if (next == level_) return MemStatus::Ok;
  event->changed = true;
  const MemStatus status = set_point_locked(drps_point(range_, next), &event->accepted);
  if (status == MemStatus::Ok && event->accepted) level_ = next;
  return status;
}

DrpsRange IntelGen4Drps::range() const {
  kernel::ScopedMutex lock(mutex_);
  return range_;
}

uint8_t IntelGen4Drps::level() const {
  kernel::ScopedMutex lock(mutex_);
  return level_;
}

uint8_t IntelGen4Drps::slowest_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return slowest_;
}

uint8_t IntelGen4Drps::fastest_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return fastest_;
}

uint32_t IntelGen4Drps::refused_sets() const {
  kernel::ScopedMutex lock(mutex_);
  return refused_;
}

}  // namespace hardware::intel_gen4
