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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;
using intel_mem::PcodeStatus;
using intel_mem::RpsBand;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

MemStatus from_pcode(PcodeStatus status) {
  return status == PcodeStatus::Timeout || status == PcodeStatus::Busy ? MemStatus::Timeout : MemStatus::Invalid;
}
}  // namespace

IntelSklRps::IntelSklRps(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, intel_mem::IntelMemInterrupts* interrupts,
                         const IntelSklIdentity& identity, const intel_mem::GtClock& clock)
    : uncore_(uncore), pcode_(pcode), interrupts_(interrupts), identity_(identity), clock_(clock) {}

MemStatus IntelSklRps::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

bool IntelSklRps::enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

uint32_t IntelSklRps::current() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.current();
}

RpsBand IntelSklRps::band() const {
  kernel::ScopedMutex lock(mutex_);
  return band_;
}

MemStatus IntelSklRps::read_limits() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t cap = 0;
  const uint32_t offset = identity_.lp() ? rps::kLpRpStateCap : rps::kRpStateCap;
  if (!uncore_.read32(offset, &cap)) [[unlikely]] return MemStatus::NoWake;
  if (cap == kAllOnes) [[unlikely]] return MemStatus::Dead;
  IntelSklRpsLimits l;
  if (identity_.lp()) {
    l.rp0 = (cap >> 16) & 0xFFu;
    l.rp1 = (cap >> 8) & 0xFFu;
    l.rpn = cap & 0xFFu;
  } else {
    l.rp0 = units_from_50mhz(cap & 0xFFu);
    l.rp1 = units_from_50mhz((cap >> 8) & 0xFFu);
    l.rpn = units_from_50mhz((cap >> 16) & 0xFFu);
  }
  if (l.rp0 == 0 || l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  l.efficient = l.rp1;
  if (identity_.big_core()) {
    uint32_t rpe = 0;
    if (pcode_ && read_efficient_frequency(*pcode_, identity_, l.rpn, l.rp0, &rpe) == PcodeStatus::Ok) l.efficient = rpe;
    else ++pcode_failures_;
  }
  limits_ = l;
  intel_mem::RpsLimits g;
  g.rp0 = l.rp0;
  g.rp1 = l.rp1;
  g.rpn = l.rpn;
  g.efficient = l.efficient;
  g.overclock_max = l.rp0;
  governor_.reset(g, false);
  have_limits_ = true;
  return MemStatus::Ok;
}

IntelSklRps::Thresholds IntelSklRps::thresholds(RpsBand band) const {
  const uint32_t up_us = band == RpsBand::Low ? rps::kLowUpEiUs : band == RpsBand::Mid ? rps::kMidUpEiUs : rps::kHighUpEiUs;
  const uint32_t up = clock_.us_to_rps_units(up_us), down = clock_.us_to_rps_units(rps::kDownEiUs);
  return Thresholds{up, static_cast<uint32_t>(uint64_t{up} * rps::kUpPercent / 100), down,
                    static_cast<uint32_t>(uint64_t{down} * rps::kDownPercent / 100)};
}

MemStatus IntelSklRps::program_band(RpsBand band) {
  const Thresholds t = thresholds(band);
  MemStatus s = write(rps::kRpUpEi, t.up_ei);
  if (s == MemStatus::Ok) s = write(rps::kRpUpThreshold, t.up_threshold);
  if (s == MemStatus::Ok) s = write(rps::kRpDownEi, t.down_ei);
  if (s == MemStatus::Ok) s = write(rps::kRpDownThreshold, t.down_threshold);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  band_ = band;
  band_programmed_ = true;
  return MemStatus::Ok;
}

MemStatus IntelSklRps::apply_locked(uint32_t units) {
  governor_.set_current(units);   // (clamped to the soft limits; the step state restarts)
  return write_frequency_locked(governor_.current());
}

MemStatus IntelSklRps::write_frequency_locked(uint32_t f) {
  MemStatus s = MemStatus::Ok;
  if (enabled_) {
    const RpsBand band = governor_.band_of(f);
    if ((band != band_ || !band_programmed_) && (s = program_band(band)) != MemStatus::Ok) [[unlikely]] return s;
  }
  if ((s = write(rps::kRpnSwReq, f << rps::kFrequencyShift)) != MemStatus::Ok) [[unlikely]] return s;
  if (!enabled_) return MemStatus::Ok;
  const uint32_t min = governor_.soft_min(), max = governor_.soft_max();
  const uint32_t limits = (max << rps::kFrequencyShift) | (f <= min ? (min << rps::kLimitsMinShift) : 0u);
  return write(rps::kRpInterruptLimits, limits);
}

MemStatus IntelSklRps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (!clock_.valid()) [[unlikely]] return MemStatus::BadArgument;
  if (enabled_) [[unlikely]] return MemStatus::Busy;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  // Steps 1 and 2.
  MemStatus s = write(rps::kRcVideoFreq, limits_.rp1 << rps::kFrequencyShift);
  if (s == MemStatus::Ok) s = write(rps::kRpIdleHysteresis, rps::kIdleHysteresis);
  // Step 4: the power mode of the first frequency (the minimum: the GT is idle at bring-up), RP_CONTROL, then the request.
  const uint32_t first = governor_.soft_min();
  if (s == MemStatus::Ok) s = program_band(governor_.band_of(first));
  if (s == MemStatus::Ok) s = write(rps::kRpControl, rps::kControlValue);
  if (s == MemStatus::Ok) {
    enabled_ = true;
    s = apply_locked(first);
  }
  // Step 5.
  if (s == MemStatus::Ok) s = write(rps::kPmIntrMsk, pmintrmsk_enabled());
  if (s == MemStatus::Ok && interrupts_) s = interrupts_->set_pm_events(rps::kEvents);
  if (s != MemStatus::Ok) [[unlikely]] {
    enabled_ = false;
    (void)uncore_.write32(rps::kRpControl, 0);   // (best effort: hardware assistance off again)
    (void)uncore_.write32(rps::kPmIntrMsk, pmintrmsk_disabled());
    return s;
  }
  return MemStatus::Ok;
}

MemStatus IntelSklRps::disable() {
  kernel::ScopedMutex lock(mutex_);
  enabled_ = false;
  band_programmed_ = false;
  MemStatus s = write(rps::kRpControl, 0);
  if (s == MemStatus::Ok) s = write(rps::kPmIntrMsk, pmintrmsk_disabled());
  if (s == MemStatus::Ok && interrupts_) s = interrupts_->set_pm_events(0);
  return s;
}

MemStatus IntelSklRps::request(uint32_t units) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return apply_locked(units);
}

MemStatus IntelSklRps::on_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_ || !enabled_) [[unlikely]] return MemStatus::NotReady;
  const uint32_t before = governor_.current();
  const uint32_t next = governor_.on_events(events);
  if (next == before) return MemStatus::Ok;
  // The governor keeps its step (the next event in the same direction doubles it): written without restarting it.
  return write_frequency_locked(next);
}

MemStatus IntelSklRps::submitted_after_idle() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (governor_.current() >= limits_.efficient) return MemStatus::Ok;
  return apply_locked(limits_.efficient);
}

MemStatus IntelSklRps::waitboost() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return apply_locked(governor_.boost_ratio());
}

MemStatus IntelSklRps::park() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return apply_locked(governor_.idle_ratio(false));
}

MemStatus IntelSklRps::set_soft_limits(uint32_t min_units, uint32_t max_units) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = governor_.set_soft_limits(min_units, max_units);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return apply_locked(governor_.current());
}

MemStatus IntelSklRps::actual(uint32_t* units) {
  *units = 0;
  uint32_t value = 0;
  if (!uncore_.read32(rps::kRpStat1, &value)) [[unlikely]] return MemStatus::NoWake;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *units = (value >> rps::kFrequencyShift) & 0x1FFu;
  return MemStatus::Ok;
}

MemStatus IntelSklRps::ring_frequencies(uint32_t* written) {
  if (written) *written = 0;
  kernel::ScopedMutex lock(mutex_);
  if (identity_.lp() || pcode_ == nullptr) [[unlikely]] return MemStatus::Unsupported;
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  const PcodeStatus p = write_ring_frequency_table(*pcode_, identity_, limits_.rpn, limits_.rp0, written);
  if (p != PcodeStatus::Ok) [[unlikely]] return from_pcode(p);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
