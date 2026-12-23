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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Power.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
using Unit = intel_mem::IIntelMemSideband::Unit;

static_assert(hw::kRpnSwReq == reg::kGen6Rpnswreq && hw::kRpStat1 == reg::kGen6Rpstat1 && hw::kPmIntrMsk == reg::kGen6Pmintrmsk, "5.6");
static_assert(hw::kPmIntrMskRedirect == reg::kGen6Pmintrmsk_Gen8PmintrDisableRedirectToGuc, "5.3");
static_assert(hw::kRpControlPowerMode == ((1u << 11) | (2u << 9) | (1u << 8) | (1u << 7) | (2u << 3) | 2u), "15.2 RP_CONTROL");
static_assert(hw::kRpControlCherryview == hw::kRpControlPowerMode - (1u << 11), "15.2 Cherryview step 4");
static_assert(hw::kPunitBiasValue == (1u | 2u | (3u << 2)), "15.2 Cherryview step 4");

constexpr uint32_t div_round(uint64_t numerator, uint64_t denominator) {
  return static_cast<uint32_t>((numerator + denominator / 2) / denominator);
}

}  // namespace

IntelGen8Rps::IntelGen8Rps(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, intel_mem::IntelMemPcode* pcode,
                           intel_mem::IIntelMemSideband* sideband, IntelGen8Interrupts* interrupts, uint32_t eu_count)
    : uncore_(uncore),
      cherryview_(device.platform == Gen8Platform::Cherryview),
      pcode_(pcode),
      sideband_(sideband),
      interrupts_(interrupts),
      eu_count_(eu_count) {}

uint32_t IntelGen8Rps::interval_units(uint64_t ns) {
  const uint64_t units = ns / hw::kRpsUnitNs + (ns % hw::kRpsUnitNs != 0);
  return units > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(units);
}

Gen8PowerModeRegisters IntelGen8Rps::power_mode_registers(Gen8PowerMode mode) {
  const uint64_t up_us = mode == Gen8PowerMode::Low ? hw::kUpIntervalLowUs : mode == Gen8PowerMode::Mid ? hw::kUpIntervalMidUs : hw::kUpIntervalHighUs;
  const uint64_t down_us = hw::kDownIntervalUs;
  // ns = us x 1000; the thresholds are the interval times the percentage (x 10 = x 1000 / 100).
  return {interval_units(up_us * 1000), interval_units(up_us * 10 * hw::kUpThresholdPercent), interval_units(down_us * 1000),
          interval_units(down_us * 10 * hw::kDownThresholdPercent)};
}

// ---------------------------------------------------------------- access

MemStatus IntelGen8Rps::read(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::sb_read(Unit unit, uint32_t reg, uint32_t* value) {
  if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!sideband_->read(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::sb_write(Unit unit, uint32_t reg, uint32_t value) {
  if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!sideband_->write(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- limits

MemStatus IntelGen8Rps::read_limits_broadwell() {
  uint32_t cap = 0;
  const MemStatus s = read(hw::kRpStateCap, &cap);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  intel_mem::RpsLimits l;
  l.rp0 = cap & 0xffu;
  l.rp1 = (cap >> 8) & 0xffu;
  l.rpn = (cap >> 16) & 0xffu;
  if (l.rp0 == 0 || l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  l.efficient = l.rp1;
  pcode_failed_ = true;
  uint32_t data = 0;   // data 0 goes in as 0 (6.4)
  if (pcode_ != nullptr &&
      pcode_->read(intel_mem::IntelMemPcode::command(kPcodeReadEfficientFrequency), &data) == intel_mem::PcodeStatus::Ok) {
    const uint32_t rpe = (data >> 8) & 0xffu;
    l.efficient = rpe < l.rpn ? l.rpn : rpe > l.rp0 ? l.rp0 : rpe;
    pcode_failed_ = false;
  }
  l.overclock_max = l.rp0;
  limits_ = l;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::cck_divided(uint32_t reg, uint32_t reference_khz, uint32_t* khz) {
  uint32_t value = 0;
  const MemStatus s = sb_read(Unit::Cck, reg, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Bits 4:0 are the divider asked for (bits 12:8 the one in effect differ only while a change is in progress).
  *khz = div_round(uint64_t{reference_khz} * 2, (value & 0x1fu) + 1);
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::read_limits_cherryview() {
  uint32_t hpll = 0;
  MemStatus s = sb_read(Unit::Cck, hw::kCckHpll, &hpll);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t vco_khz = hw::kHpllVcoMhz[hpll & 0x3u] * 1000;
  uint32_t cz = 0, ref = 0;
  if ((s = cck_divided(hw::kCckCz, vco_khz, &cz)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = cck_divided(hw::kCckGpll, cz, &ref)) != MemStatus::Ok) [[unlikely]] return s;
  uint32_t fuse = 0, rpe = 0, min = 0;
  if ((s = sb_read(Unit::Punit, hw::kPunitFuse, &fuse)) != MemStatus::Ok || (s = sb_read(Unit::Punit, hw::kPunitRpe, &rpe)) != MemStatus::Ok ||
      (s = sb_read(Unit::Punit, hw::kPunitMin, &min)) != MemStatus::Ok) [[unlikely]] {
    return s;
  }
  intel_mem::RpsLimits l;
  const uint32_t shift = eu_count_ == 8 ? 24 : eu_count_ == 12 ? 16 : 8;   // 16 EUs or anything else: bits 15:8
  l.rp0 = (fuse >> shift) & 0xffu;
  l.rp1 = fuse & 0xffu;
  l.efficient = (rpe >> 8) & 0xffu;
  l.rpn = (min >> 8) & 0xffu;
  l.overclock_max = l.rp0;
  if (l.rp0 == 0 || l.rpn > l.rp0 || ref == 0) [[unlikely]] return MemStatus::Invalid;
  cz_khz_ = cz;
  ref_khz_ = ref;
  limits_ = l;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::read_limits() {
  kernel::ScopedMutex lock(mutex_);
  const MemStatus s = cherryview_ ? read_limits_cherryview() : read_limits_broadwell();
  if (s != MemStatus::Ok) [[unlikely]] return s;
  governor_.reset(limits_, cherryview_);
  before_idle_ = limits_.rpn;
  have_limits_ = true;
  return MemStatus::Ok;
}

uint32_t IntelGen8Rps::to_mhz(uint32_t f) const {
  if (!cherryview_) return f * 50;
  return ref_khz_ == 0 ? 0 : div_round(uint64_t{ref_khz_} * f, 4000);
}

uint32_t IntelGen8Rps::from_mhz(uint32_t mhz) const {
  if (!cherryview_) return div_round(mhz, 50);
  return ref_khz_ == 0 ? 0 : div_round(uint64_t{mhz} * 2000, ref_khz_) * 2;
}

// ---------------------------------------------------------------- request

uint16_t IntelGen8Rps::wanted_events() const {
  return static_cast<uint16_t>(hw::kPmUpThreshold | hw::kPmDownThreshold | (cherryview_ ? hw::kPmDownTimeout : 0u));
}

uint32_t IntelGen8Rps::interrupt_limits_value(uint32_t f) const {
  const uint32_t min = governor_.soft_min(), max = governor_.soft_max();
  return (max << 24) | (f <= min ? (min << 16) : 0u);
}

uint32_t IntelGen8Rps::pmintrmsk_value(uint32_t f) const {
  const uint32_t min = governor_.soft_min(), max = governor_.soft_max();
  uint32_t useful = f < max ? hw::kPmUpThreshold : 0u;
  if (f > min) useful |= hw::kPmDownThreshold | (cherryview_ ? hw::kPmDownTimeout : 0u);
  return ~useful & ~hw::kPmIntrMskRedirect;
}

MemStatus IntelGen8Rps::program_mode(Gen8PowerMode mode) {
  const Gen8PowerModeRegisters r = power_mode_registers(mode);
  const struct {
    uint32_t offset, value;
  } rows[] = {{hw::kRpUpEi, r.up_ei}, {hw::kRpUpThreshold, r.up_threshold}, {hw::kRpDownEi, r.down_ei},
              {hw::kRpDownThreshold, r.down_threshold}, {hw::kRpControl, hw::kRpControlPowerMode}};
  for (const auto& row : rows) {
    const MemStatus s = write(row.offset, row.value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
  }
  mode_ = mode;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::apply(uint32_t f, bool force_mode) {
  MemStatus s = cherryview_ ? sb_write(Unit::Punit, hw::kPunitRequest, f) : write(hw::kRpnSwReq, f << 24);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const Gen8PowerMode mode = governor_.band_of(f);
  if ((force_mode || mode != mode_) && (s = program_mode(mode)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = write(hw::kRpInterruptLimits, interrupt_limits_value(f))) != MemStatus::Ok) [[unlikely]] return s;
  return write(hw::kPmIntrMsk, pmintrmsk_value(f));
}

void IntelGen8Rps::disable_locked() {
  enabled_ = false;
  (void)uncore_.write32(hw::kRpControl, 0);
  (void)uncore_.write32(hw::kPmIntrMsk, ~hw::kPmIntrMskRedirect);
  if (interrupts_ != nullptr) (void)interrupts_->set_pm_events(0);
}

MemStatus IntelGen8Rps::enable_locked() {
  MemStatus s = MemStatus::Ok;
  if (!cherryview_) {
    // Step 2.
    if ((s = write(hw::kRcVideoFreq, limits_.rp1 << 24)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = write(hw::kRpIdleHysteresis, hw::kRpIdleHysteresisValue)) != MemStatus::Ok) [[unlikely]] return s;
    if ((s = program_mode(governor_.band_of(governor_.soft_min()))) != MemStatus::Ok) [[unlikely]] return s;
  } else {
    // Step 4.
    const struct {
      uint32_t offset, value;
    } rows[] = {{hw::kRpDownTimeout, hw::kChvRpDownTimeout}, {hw::kRpUpThreshold, hw::kChvRpUpThreshold},
                {hw::kRpDownThreshold, hw::kChvRpDownThreshold}, {hw::kRpUpEi, hw::kChvRpUpEi}, {hw::kRpDownEi, hw::kChvRpDownEi},
                {hw::kRpIdleHysteresis, hw::kRpIdleHysteresisValue}, {hw::kRpControl, hw::kRpControlCherryview}};
    for (const auto& row : rows) {
      if ((s = write(row.offset, row.value)) != MemStatus::Ok) [[unlikely]] return s;
    }
    if ((s = sb_write(Unit::Punit, hw::kPunitBias, hw::kPunitBiasValue)) != MemStatus::Ok) [[unlikely]] return s;
    uint32_t status = 0;
    if ((s = sb_read(Unit::Punit, hw::kPunitStatus, &status)) != MemStatus::Ok) [[unlikely]] return s;
    if ((status & hw::kPunitGpllEnabled) == 0) [[unlikely]] return MemStatus::NotReady;
  }
  // The minimum, with the power-mode table written whatever the mode (Cherryview step 6; Broadwell wrote it just before).
  const uint32_t f = governor_.soft_min();
  governor_.set_current(f);
  if ((s = apply(f, cherryview_)) != MemStatus::Ok) [[unlikely]] return s;
  if (interrupts_ != nullptr && (s = interrupts_->set_pm_events(wanted_events())) != MemStatus::Ok) [[unlikely]] return s;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const MemStatus s = enable_locked();
  if (s != MemStatus::Ok) [[unlikely]] {
    disable_locked();
    return s;
  }
  enabled_ = true;
  idle_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen8Rps::disable() {
  kernel::ScopedMutex lock(mutex_);
  intel_mem::IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] {
    enabled_ = false;
    return hold.status();
  }
  enabled_ = false;
  MemStatus s = write(hw::kRpControl, 0);
  if (s == MemStatus::Ok) s = write(hw::kPmIntrMsk, ~hw::kPmIntrMskRedirect);
  if (s == MemStatus::Ok && interrupts_ != nullptr) s = interrupts_->set_pm_events(0);
  return s;
}

bool IntelGen8Rps::enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

uint32_t IntelGen8Rps::current() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.current();
}

Gen8PowerMode IntelGen8Rps::mode() const {
  kernel::ScopedMutex lock(mutex_);
  return mode_;
}

MemStatus IntelGen8Rps::request(uint32_t f) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  governor_.set_current(f);
  return apply(governor_.current(), false);
}

MemStatus IntelGen8Rps::on_events(uint16_t events) {
  MemStatus s = MemStatus::Ok;
  {
    kernel::ScopedMutex lock(mutex_);
    if (!enabled_) [[unlikely]] return MemStatus::NotReady;
    const uint32_t before = governor_.current();
    const uint32_t target = governor_.on_events(static_cast<uint16_t>(events & wanted_events()));
    if (target != before) s = apply(target, false);
  }
  if (interrupts_ != nullptr) interrupts_->pm_events_done();
  return s;
}

MemStatus IntelGen8Rps::idle() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (!idle_) before_idle_ = governor_.current();
  idle_ = true;
  governor_.set_current(governor_.soft_min());
  return apply(governor_.current(), false);
}

MemStatus IntelGen8Rps::busy() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (!idle_) return MemStatus::Ok;
  idle_ = false;
  governor_.set_current(before_idle_);
  return apply(governor_.current(), false);
}

MemStatus IntelGen8Rps::boost() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  idle_ = false;
  governor_.set_current(governor_.boost_ratio());
  return apply(governor_.current(), false);
}

MemStatus IntelGen8Rps::set_soft_limits(uint32_t min, uint32_t max) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (cherryview_ && ((min | max) & 1u) != 0) [[unlikely]] return MemStatus::BadArgument;   // only even codes are valid
  const MemStatus s = governor_.set_soft_limits(min, max);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  before_idle_ = before_idle_ < min ? min : before_idle_ > max ? max : before_idle_;
  if (!enabled_) return MemStatus::Ok;
  return apply(governor_.current(), false);
}

MemStatus IntelGen8Rps::actual(uint32_t* f) {
  kernel::ScopedMutex lock(mutex_);
  uint32_t value = 0;
  if (cherryview_) {
    const MemStatus s = sb_read(Unit::Punit, hw::kPunitStatus, &value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    *f = (value >> 8) & 0xffu;
    return MemStatus::Ok;
  }
  const MemStatus s = read(hw::kRpStat1, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *f = (value >> 7) & 0x7fu;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
