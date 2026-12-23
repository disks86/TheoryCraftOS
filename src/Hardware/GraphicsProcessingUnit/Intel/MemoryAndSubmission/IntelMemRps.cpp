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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemWellHold.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// HPLL VCO for CCK register 0x8 bits 1:0, in kHz.
constexpr uint32_t kHpllVcoKhz[] = {800'000, 1'600'000, 2'000'000, 2'400'000};

uint32_t round_up_25(uint32_t value) { return value > UINT32_MAX - 24 ? UINT32_MAX : (value + 24) / 25 * 25; }

}  // namespace

// ---------------------------------------------------------------- governor

void IntelMemRpsGovernor::reset(const RpsLimits& limits, bool even_codes) {
  limits_ = limits;
  even_ = even_codes;
  soft_min_ = limits.rpn;
  soft_max_ = limits.rp0;
  current_ = limits.rpn;
  last_step_ = 0;
}

MemStatus IntelMemRpsGovernor::set_soft_limits(uint32_t min, uint32_t max) {
  const uint32_t ceiling = limits_.overclock_max > limits_.rp0 ? limits_.overclock_max : limits_.rp0;
  if (min > max || min < limits_.rpn || max > ceiling) [[unlikely]] return MemStatus::BadArgument;
  soft_min_ = min;
  soft_max_ = max;
  current_ = clamp(current_);
  last_step_ = 0;
  return MemStatus::Ok;
}

uint32_t IntelMemRpsGovernor::clamp(int64_t ratio) const {
  int64_t r = ratio < soft_min_ ? soft_min_ : ratio > soft_max_ ? soft_max_ : ratio;
  if (even_ && (r & 1)) r = (r - 1 >= soft_min_) ? r - 1 : (r + 1 <= soft_max_ ? r + 1 : r);   // Cherryview codes are even
  return static_cast<uint32_t>(r);
}

RpsBand IntelMemRpsGovernor::band_of(uint32_t ratio) const {
  if (ratio <= limits_.efficient) return RpsBand::Low;
  return ratio >= soft_max_ ? RpsBand::High : RpsBand::Mid;
}

uint32_t IntelMemRpsGovernor::idle_ratio(bool at_efficient) const { return at_efficient ? clamp(limits_.efficient) : soft_min_; }

void IntelMemRpsGovernor::set_current(uint32_t ratio) {
  current_ = clamp(ratio);
  last_step_ = 0;
}

uint32_t IntelMemRpsGovernor::on_events(uint16_t events) {
  const int32_t span = static_cast<int32_t>(soft_max_ - soft_min_) + 2;   // (no step needs to be larger than the whole range)
  if (events & kPmUpThreshold) {
    if (current_ >= soft_max_) {
      last_step_ = 0;
      return current_;
    }
    int32_t step = last_step_ > 0 ? last_step_ * 2 : (even_ ? 2 : 1);
    step = step > span ? span : step;
    current_ = clamp(int64_t{current_} + step);
    last_step_ = step;
    return current_;
  }
  if (events & kPmDownTimeout) {
    if (current_ > limits_.efficient && clamp(limits_.efficient) < current_) current_ = clamp(limits_.efficient);
    else if (current_ > soft_min_) current_ = soft_min_;
    last_step_ = 0;
    return current_;
  }
  if (events & kPmDownThreshold) {
    if (current_ <= soft_min_) {
      last_step_ = 0;
      return current_;
    }
    int32_t step = last_step_ < 0 ? last_step_ * 2 : (even_ ? -2 : -1);
    step = step < -span ? -span : step;
    current_ = clamp(int64_t{current_} + step);
    last_step_ = step;
    return current_;
  }
  return current_;
}

// ---------------------------------------------------------------- registers

IntelMemRps::IntelMemRps(IntelMemUncore& uncore, IntelMemPcode* pcode, IntelMemInterrupts* interrupts, const RpsConfig& config)
    : uncore_(uncore), pcode_(pcode), interrupts_(interrupts), config_(config) {}

const IntelMemDevice& IntelMemRps::uncore_device() const { return uncore_.device(); }

bool IntelMemRps::scaled_caps() const {
  const IntelMemDevice& d = uncore_.device();
  switch (d.platform) {
    case Platform::Skylake:
    case Platform::KabyLake:
    case Platform::CoffeeLake:
    case Platform::CometLake: return true;
    default: return d.graphics_version >= 1100 && d.graphics_version < 1270;
  }
}

MemStatus IntelMemRps::read(uint32_t offset, uint32_t* value) {
  if (!uncore_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  if (*value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  return MemStatus::Ok;
}

MemStatus IntelMemRps::write(uint32_t offset, uint32_t value) {
  if (!uncore_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelMemRps::sb_read(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t* value) {
  if (config_.sideband == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!config_.sideband->read(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

MemStatus IntelMemRps::sb_write(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t value) {
  if (config_.sideband == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!config_.sideband->write(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

uint32_t IntelMemRps::to_mhz(uint32_t ratio) const {
  if (sideband_platform()) {
    if (gpll_khz_ == 0) return 0;
    if (is_vlv()) return ratio < kVlvCodeOffset ? 0 : static_cast<uint32_t>(uint64_t{ratio - kVlvCodeOffset} * gpll_khz_ / 1000);
    return static_cast<uint32_t>(uint64_t{ratio} * gpll_khz_ / 4000);
  }
  return uncore_.device().graphics_version >= 900 ? ratio * 50 / 3 : ratio * 50;
}

uint32_t IntelMemRps::from_mhz(uint32_t mhz) const {
  if (sideband_platform()) {
    if (gpll_khz_ == 0) return 0;
    if (is_vlv()) return static_cast<uint32_t>((uint64_t{mhz} * 1000 + gpll_khz_ / 2) / gpll_khz_) + kVlvCodeOffset;
    return static_cast<uint32_t>((uint64_t{mhz} * 2000 + gpll_khz_ / 2) / gpll_khz_) * 2;
  }
  return uncore_.device().graphics_version >= 900 ? mhz * 3 / 50 : mhz / 50;
}

uint32_t IntelMemRps::request_value(uint32_t ratio) const {
  const IntelMemDevice& d = uncore_.device();
  if (d.graphics_version >= 900) return ratio << 23;
  if (d.platform == Platform::Haswell || d.platform == Platform::Broadwell) return ratio << 24;
  return ratio << 25;   // Sandy Bridge, Ivy Bridge: the offset field (24:19) and the policy bit (15, aggressive) written 0
}

uint32_t IntelMemRps::decode_status(uint32_t value) const {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  if (v >= 1270) return value & 0x1FFu;
  if (v >= 1200) return (value >> 11) & 0x1FFu;
  if (v >= 900) return (value >> 23) & 0x1FFu;
  if (d.platform == Platform::Haswell || d.platform == Platform::Broadwell) return (value >> 7) & 0x7Fu;
  return (value >> 8) & 0x7Fu;
}

uint16_t IntelMemRps::wanted_events() const {
  const uint32_t v = uncore_.device().graphics_version;
  if (v >= 1200) return 0;   // gen 12: no usable RPS interrupts (the timer emulates them)
  if (is_vlv()) return kPmUpEiExpired;
  if (v < 800 || is_chv()) return kPmUpThreshold | kPmDownThreshold | kPmDownTimeout;
  return kPmUpThreshold | kPmDownThreshold;
}

uint32_t IntelMemRps::pmintrmsk_value() const {
  const uint32_t v = uncore_.device().graphics_version;
  uint32_t unmasked = wanted_events();
  if (v < 800) unmasked |= kPmUpEiExpired;                       // gen 6 and 7: a looping batch can hang the GT while bit 2 is masked
  if (v >= 800 && v < 1100) unmasked |= kPmIntrRedirectToGuc;    // gen 8 to 10: "disable redirect to GuC" stays 0
  if (config_.guc_submission) unmasked |= kPmIntrAratExpired;
  return ~unmasked;
}

IntelMemRps::Thresholds IntelMemRps::thresholds(RpsBand band) const {
  const uint32_t ei = band == RpsBand::Low ? kLowEiUs : band == RpsBand::Mid ? kMidEiUs : kHighEiUs;
  const GtClock& c = config_.clock;
  Thresholds t{c.us_to_rps_units(ei), c.us_to_rps_units(uint64_t{ei} * config_.up_percent / 100), c.us_to_rps_units(kDownEiUs),
               c.us_to_rps_units(uint64_t{kDownEiUs} * config_.down_percent / 100)};
  if (uncore_.device().platform == Platform::SandyBridge) {
    t.up_ei = round_up_25(t.up_ei);
    t.up_threshold = round_up_25(t.up_threshold);
    t.down_ei = round_up_25(t.down_ei);
    t.down_threshold = round_up_25(t.down_threshold);
  }
  return t;
}

// ---------------------------------------------------------------- limits

MemStatus IntelMemRps::read_limits() {
  kernel::ScopedMutex lock(mutex_);
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  if (v < 600) [[unlikely]] return MemStatus::Unsupported;
  if (sideband_platform()) {
    const MemStatus s = read_limits_sideband();
    if (s != MemStatus::Ok) [[unlikely]] return s;
    governor_.reset(limits_, is_chv());
    have_limits_ = true;
    return MemStatus::Ok;
  }
  RpsLimits l;
  uint32_t cap = 0;
  MemStatus s = MemStatus::Ok;
  if (v >= 1270) {
    const uint32_t cap_reg = config_.media_gt ? kMtlMediaStateCap : kMtlRpStateCap;
    const uint32_t rpe_reg = config_.media_gt ? kMtlMediaRpe : kMtlRpe;
    uint32_t rpe = 0;
    if ((s = read(cap_reg, &cap)) != MemStatus::Ok || (s = read(rpe_reg, &rpe)) != MemStatus::Ok) [[unlikely]] return s;
    l.rp0 = cap & 0x1FFu;
    l.rpn = (cap >> 16) & 0x1FFu;
    l.efficient = rpe & 0x1FFu;
    l.rp1 = l.efficient;   // (no separate RP1 on these parts in 15.2)
  } else if (d.platform == Platform::Broxton || d.platform == Platform::Geminilake) {
    if ((s = read(kBxtRpStateCap, &cap)) != MemStatus::Ok) [[unlikely]] return s;
    l.rp0 = (cap >> 16) & 0xFFu;
    l.rp1 = (cap >> 8) & 0xFFu;
    l.rpn = cap & 0xFFu;
    l.efficient = l.rp1;
  } else {
    if ((s = read(kRpStateCap, &cap)) != MemStatus::Ok) [[unlikely]] return s;
    const uint32_t scale = scaled_caps() ? 3 : 1;
    l.rp0 = (cap & 0xFFu) * scale;
    l.rp1 = ((cap >> 8) & 0xFFu) * scale;
    l.rpn = ((cap >> 16) & 0xFFu) * scale;
    if (v >= 1000) {
      uint32_t info = 0;
      if ((s = read(kGen10FreqInfoRec, &info)) != MemStatus::Ok) [[unlikely]] return s;
      l.rp1 = ((info >> 8) & 0xFFu) * scale;
    }
    l.efficient = l.rp1;
    // The efficient frequency refined by pcode (Haswell, Broadwell, Skylake-class gen 9, gen 11 and later).
    const bool refine = d.platform == Platform::Haswell || d.platform == Platform::Broadwell || scaled_caps();
    if (refine) {
      uint32_t data = 0;
      if (pcode_ && pcode_->read(IntelMemPcode::command(IntelMemPcode::kDynamicDutyCycleControl), &data) == PcodeStatus::Ok) {
        uint32_t rpe = ((data >> 8) & 0xFFu) * scale;
        rpe = rpe < l.rpn ? l.rpn : rpe > l.rp0 ? l.rp0 : rpe;
        l.efficient = rpe;
      } else {
        ++pcode_failures_;
      }
    }
  }
  l.overclock_max = l.rp0;
  if (v < 1270 && d.platform != Platform::Broxton && d.platform != Platform::Geminilake) {
    uint32_t data = 0;
    if (pcode_ && pcode_->read(IntelMemPcode::command(IntelMemPcode::kReadOverclockParams), &data) == PcodeStatus::Ok) {
      if (data & (1u << 31)) {
        const uint32_t oc = (data & 0xFFu) * (scaled_caps() ? 3 : 1);
        l.overclock_max = oc > l.rp0 ? oc : l.rp0;
      }
    } else {
      ++pcode_failures_;
    }
  }
  if (l.rp0 == 0 || l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  limits_ = l;
  governor_.reset(limits_, false);
  have_limits_ = true;
  return MemStatus::Ok;
}

MemStatus IntelMemRps::cck_clock(uint32_t reg, uint32_t reference_khz, uint32_t* khz) {
  uint32_t value = 0;
  const MemStatus s = sb_read(IIntelMemSideband::Unit::Cck, reg, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t divider = value & 0x1Fu;
  if (((value >> 8) & 0x1Fu) != divider) [[unlikely]] return MemStatus::Busy;   // a divider change is in progress
  *khz = static_cast<uint32_t>(uint64_t{reference_khz} * 2 / (divider + 1));
  return MemStatus::Ok;
}

MemStatus IntelMemRps::read_vlv_clocks(uint32_t* cz_khz, uint32_t* gpll_khz) {
  uint32_t hpll = 0;
  MemStatus s = sb_read(IIntelMemSideband::Unit::Cck, kCckHpll, &hpll);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint32_t vco = kHpllVcoKhz[hpll & 0x3u];
  uint32_t cz = 0, g = 0;
  if ((s = cck_clock(kCckCz, vco, &cz)) != MemStatus::Ok) [[unlikely]] return s;
  if ((s = cck_clock(kCckGpll, cz, &g)) != MemStatus::Ok) [[unlikely]] return s;
  *cz_khz = cz;
  *gpll_khz = g;
  return MemStatus::Ok;
}

MemStatus IntelMemRps::read_limits_sideband() {
  using Unit = IIntelMemSideband::Unit;
  MemStatus s = read_vlv_clocks(&cz_khz_, &gpll_khz_);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (gpll_khz_ == 0) [[unlikely]] return MemStatus::NotReady;
  RpsLimits l;
  if (is_vlv()) {
    uint32_t fuse = 0, rpe_low = 0, rpe_high = 0, min = 0;
    if ((s = sb_read(Unit::Nc, kNcVlvFuse, &fuse)) != MemStatus::Ok || (s = sb_read(Unit::Nc, kNcVlvRpeLow, &rpe_low)) != MemStatus::Ok ||
        (s = sb_read(Unit::Nc, kNcVlvRpeHigh, &rpe_high)) != MemStatus::Ok || (s = sb_read(Unit::Punit, kPunitVlvMin, &min)) != MemStatus::Ok)
        [[unlikely]] {
      return s;
    }
    const uint32_t rp0 = (fuse >> 3) & 0xFFu;
    l.rp0 = rp0 > kVlvMaxCode ? kVlvMaxCode : rp0;
    l.rp1 = (fuse >> 11) & 0xFFu;
    l.efficient = ((rpe_low >> 27) & 0x1Fu) | ((rpe_high & 0x7u) << 5);
    l.rpn = (min & 0xFFu) < kVlvMinCode ? kVlvMinCode : (min & 0xFFu);   // the Punit rejects codes below 0xc0
  } else {
    uint32_t fuse = 0, rpe = 0, min = 0;
    if ((s = sb_read(Unit::Punit, kPunitChvFuse, &fuse)) != MemStatus::Ok || (s = sb_read(Unit::Punit, kPunitChvRpe, &rpe)) != MemStatus::Ok ||
        (s = sb_read(Unit::Punit, kPunitChvMin, &min)) != MemStatus::Ok) [[unlikely]] {
      return s;
    }
    const uint32_t shift = config_.eu_count == 8 ? 24 : config_.eu_count == 12 ? 16 : 8;
    l.rp0 = (fuse >> shift) & 0xFFu;
    l.rp1 = fuse & 0xFFu;
    l.efficient = (rpe >> 8) & 0xFFu;
    l.rpn = (min >> 8) & 0xFFu;
  }
  l.overclock_max = l.rp0;
  if (l.rp0 == 0 || l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  limits_ = l;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- enable, request

MemStatus IntelMemRps::program_band(RpsBand band) {
  const Thresholds t = thresholds(band);
  MemStatus s = write(kRpUpEi, t.up_ei);
  if (s == MemStatus::Ok) s = write(kRpUpThreshold, t.up_threshold);
  if (s == MemStatus::Ok) s = write(kRpDownEi, t.down_ei);
  if (s == MemStatus::Ok) s = write(kRpDownThreshold, t.down_threshold);
  if (s == MemStatus::Ok) band_ = band;
  return s;
}

MemStatus IntelMemRps::write_interrupt_limits(uint32_t ratio) {
  const uint32_t min = governor_.soft_min(), max = governor_.soft_max();
  uint32_t value = 0;
  if (uncore_.device().graphics_version >= 900) value = (max << 23) | (ratio <= min ? (min << 14) : 0u);
  else value = (max << 24) | (min << 16);
  return write(kRpInterruptLimits, value);
}

MemStatus IntelMemRps::request_locked(uint32_t ratio) {
  governor_.set_current(ratio);   // (clamped to the soft limits; the step state restarts)
  return apply_locked(governor_.current());
}

MemStatus IntelMemRps::apply_locked(uint32_t target) {
  const IntelMemDevice& d = uncore_.device();
  if (sideband_platform()) {
    uint32_t status = 0;
    MemStatus s = sb_read(IIntelMemSideband::Unit::Punit, kPunitStatus, &status);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if ((status & kPunitGpllEnabled) == 0) [[unlikely]] return MemStatus::NotReady;
    if (is_chv() && enabled_) {   // (Valleyview keeps the values of its enable sequence)
      const RpsBand band = governor_.band_of(target);
      if (band != band_ && (s = program_band(band)) != MemStatus::Ok) [[unlikely]] return s;
    }
    return sb_write(IIntelMemSideband::Unit::Punit, kPunitRequest, target);
  }
  const bool hardware_assist = d.graphics_version < 1200;
  if (hardware_assist && enabled_) {
    const RpsBand band = governor_.band_of(target);
    if (band != band_) {
      const MemStatus s = program_band(band);
      if (s != MemStatus::Ok) [[unlikely]] return s;
    }
  }
  MemStatus s = write(kRpnSwReq, request_value(target));
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (hardware_assist && enabled_) s = write_interrupt_limits(target);
  return s;
}

MemStatus IntelMemRps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  const IntelMemDevice& d = uncore_.device();
  const uint32_t v = d.graphics_version;
  IntelMemWellHold hold(uncore_.forcewake());
  if (hold.status() != MemStatus::Ok) [[unlikely]] return hold.status();
  const uint32_t idle_ratio = governor_.idle_ratio(config_.idle_at_efficient);
  MemStatus s = MemStatus::Ok;
  if (v >= 1200) {
    enabled_ = true;
    timer_period_us_ = kLowEiUs;
    band_ = governor_.band_of(idle_ratio);
    return request_locked(idle_ratio);
  }
  if (sideband_platform()) {
    const uint32_t down = is_vlv() ? kRpDownIdleCont : kRpDownIdleAvg;
    const uint32_t turbo = is_vlv() ? kRpMediaTurbo : 0u;
    const struct {
      uint32_t offset, value;
    } rows[] = {{kRpDownTimeout, 1000000}, {kRpUpThreshold, 59400}, {kRpDownThreshold, 245000}, {kRpUpEi, 66000}, {kRpDownEi, 350000},
                {kRpIdleHysteresis, 10}, {kRpControl, kRpEnable | kRpMediaIsGfx | kRpHwNormalMode | kRpUpBusyAvg | turbo | down}};
    for (const auto& row : rows) {
      if ((s = write(row.offset, row.value)) != MemStatus::Ok) [[unlikely]] return s;
    }
    const uint32_t bias = is_vlv() ? (1u | 2u | (6u << 2)) : (1u | 2u | (3u << 2));
    if ((s = sb_write(IIntelMemSideband::Unit::Punit, kPunitBias, bias)) != MemStatus::Ok) [[unlikely]] return s;
    band_ = governor_.band_of(limits_.rpn);
  } else {
    if (!config_.clock.valid()) [[unlikely]] return MemStatus::BadArgument;
    // Step 1.
    if (v < 800) {
      if ((s = write(kRpDownTimeout, 50000)) != MemStatus::Ok) [[unlikely]] return s;
    } else {
      const uint32_t shift = v < 900 ? 24 : 23;
      if ((s = write(kRcVideoFreq, limits_.rp1 << shift)) != MemStatus::Ok) [[unlikely]] return s;
    }
    if ((s = write(kRpIdleHysteresis, 10)) != MemStatus::Ok) [[unlikely]] return s;
    // Step 2: the band of the ratio about to be requested.
    if ((s = program_band(governor_.band_of(idle_ratio))) != MemStatus::Ok) [[unlikely]] return s;
    // Step 3.
    const uint32_t control = kRpEnable | kRpMediaIsGfx | kRpHwNormalMode | kRpUpBusyAvg | kRpDownIdleAvg | (v < 1000 ? kRpMediaTurbo : 0u);
    if ((s = write(kRpControl, control)) != MemStatus::Ok) [[unlikely]] return s;
    // Step 4.
    if ((s = write_interrupt_limits(idle_ratio)) != MemStatus::Ok) [[unlikely]] return s;
  }
  // Step 5: PMINTRMSK and the same events in the PM interrupt registers.
  if ((s = write(kPmIntrMsk, pmintrmsk_value())) != MemStatus::Ok) [[unlikely]] return s;
  if (interrupts_ && (s = interrupts_->set_pm_events(wanted_events())) != MemStatus::Ok) [[unlikely]] return s;
  enabled_ = true;
  s = request_locked(sideband_platform() ? limits_.rpn : idle_ratio);
  if (s != MemStatus::Ok) [[unlikely]] enabled_ = false;
  return s;
}

MemStatus IntelMemRps::disable() {
  kernel::ScopedMutex lock(mutex_);
  enabled_ = false;
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 600) [[unlikely]] return MemStatus::Unsupported;
  if (v >= 1200) return MemStatus::Ok;   // (the timer is the caller's; nothing in hardware to stop)
  MemStatus s = write(kRpControl, 0);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  // Masked except the bits that must always stay 0.
  const uint32_t always = pmintrmsk_value() | wanted_events();
  if ((s = write(kPmIntrMsk, always)) != MemStatus::Ok) [[unlikely]] return s;
  if (interrupts_) s = interrupts_->set_pm_events(0);
  return s;
}

MemStatus IntelMemRps::request(uint32_t ratio) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return request_locked(ratio);
}

MemStatus IntelMemRps::actual(uint32_t* ratio, bool* change_in_progress) {
  if (change_in_progress) *change_in_progress = false;
  const uint32_t v = uncore_.device().graphics_version;
  if (v < 600) [[unlikely]] return MemStatus::Unsupported;
  uint32_t value = 0;
  if (sideband_platform()) {
    const MemStatus s = sb_read(IIntelMemSideband::Unit::Punit, kPunitStatus, &value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    *ratio = (value >> 8) & 0xFFu;
    if (change_in_progress) *change_in_progress = (value & kPunitChangeInProgress) != 0;
    return MemStatus::Ok;
  }
  const uint32_t offset = v >= 1270 ? kMtlMirrorTargetWp1 : v >= 1200 ? kGen12RpStat1 : kRpStat1;
  const MemStatus s = read(offset, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  *ratio = decode_status(value);
  return MemStatus::Ok;
}

MemStatus IntelMemRps::limit_reasons(uint32_t* value) {
  if (uncore_.device().graphics_version < 900) [[unlikely]] return MemStatus::Unsupported;
  return read(config_.media_gt ? kMtlMediaPerfLimitReasons : kPerfLimitReasons, value);
}

MemStatus IntelMemRps::vlv_c0_sample(uint16_t* events) {
  *events = 0;
  uint32_t render = 0, media = 0;
  MemStatus s = read(kVlvRenderC0, &render);
  if (s == MemStatus::Ok) s = read(kVlvMediaC0, &media);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t now = uncore_.time().now_us();
  if (c0_started_) *events = vlv_decide(render - c0_render_, media - c0_media_, now - c0_time_us_);
  c0_started_ = true;
  c0_render_ = render;
  c0_media_ = media;
  c0_time_us_ = now;
  return MemStatus::Ok;
}

uint16_t IntelMemRps::vlv_decide(uint64_t render_delta, uint64_t media_delta, uint64_t elapsed_us) const {
  // dt = elapsed microseconds x CZ clock in kHz; c0 = max(render, media) x 25600000 (15.2, Valleyview).
  const unsigned __int128 dt = static_cast<unsigned __int128>(elapsed_us) * cz_khz_;
  const unsigned __int128 c0 = static_cast<unsigned __int128>(render_delta > media_delta ? render_delta : media_delta) * 25600000u;
  if (c0 * 100 > dt * config_.up_percent) return kPmUpThreshold;
  if (c0 * 100 < dt * config_.down_percent) return kPmDownThreshold;
  return 0;
}

MemStatus IntelMemRps::on_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (is_vlv() && (events & kPmUpEiExpired)) {
    uint16_t decided = 0;
    const MemStatus s = vlv_c0_sample(&decided);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    events = static_cast<uint16_t>((events & ~kPmUpEiExpired) | decided);
  }
  const uint32_t before = governor_.current();
  const uint32_t next = governor_.on_events(events);
  if (next == before) return MemStatus::Ok;
  return apply_locked(next);   // (the governor keeps its step, so the next event in the same direction doubles it)
}

MemStatus IntelMemRps::idle() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return request_locked(governor_.idle_ratio(config_.idle_at_efficient));
}

MemStatus IntelMemRps::boost() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  return request_locked(governor_.boost_ratio());
}

MemStatus IntelMemRps::set_soft_limits(uint32_t min, uint32_t max) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = governor_.set_soft_limits(min, max);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  return request_locked(governor_.current());
}

MemStatus IntelMemRps::timer_sample(uint64_t busy_us, uint64_t elapsed_us, uint64_t* next_period_us) {
  if (uncore_.device().graphics_version < 1200) [[unlikely]] return MemStatus::Unsupported;
  uint16_t events = 0;
  const unsigned __int128 busy = static_cast<unsigned __int128>(busy_us) * 100;
  const unsigned __int128 span = static_cast<unsigned __int128>(elapsed_us);
  if (busy > span * config_.up_percent) events = kPmUpThreshold;
  else if (busy < span * config_.down_percent) events = kPmDownThreshold;
  const uint32_t before = governor_.current();
  MemStatus s = on_events(events);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  kernel::ScopedMutex lock(mutex_);
  if (governor_.current() != before) {
    const RpsBand band = governor_.band_of(governor_.current());
    timer_period_us_ = band == RpsBand::Low ? kLowEiUs : band == RpsBand::Mid ? kMidEiUs : kHighEiUs;
  } else {
    const uint64_t base = timer_period_us_ ? timer_period_us_ : kLowEiUs;
    timer_period_us_ = base * 2 > kTimerPeriodCapUs ? kTimerPeriodCapUs : base * 2;
  }
  *next_period_us = timer_period_us_;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- ring frequency table

bool IntelMemRps::has_shared_llc(const IntelMemDevice& device) {
  switch (device.platform) {
    case Platform::SandyBridge:
    case Platform::IvyBridge:
    case Platform::Haswell:
    case Platform::Broadwell:
    case Platform::Skylake:
    case Platform::KabyLake:
    case Platform::CoffeeLake:
    case Platform::CometLake:
    case Platform::IceLake:
    case Platform::TigerLake:
    case Platform::RocketLake:
    case Platform::AlderLake:
    case Platform::RaptorLake: return true;
    default: return false;
  }
}

uint32_t IntelMemRps::ring_frequency_entry(uint32_t g, uint32_t max_g, uint32_t m, uint32_t cpu_max_mhz) const {
  const IntelMemDevice& d = uncore_.device();
  uint32_t ring = 0, ia = 0;
  if (d.graphics_version >= 900) {
    ring = g;
  } else if (d.platform == Platform::Broadwell) {
    ring = m > g ? m : g;
  } else if (d.platform == Platform::Haswell) {
    const uint32_t scaled = g * 5 / 4;
    ring = m > scaled ? m : scaled;
  } else {
    // Sandy Bridge, Ivy Bridge: no separate ring clock; the CPU frequency floor follows the GT ratio.
    if (g < 15) {
      ia = 8;
    } else {
      const int64_t mhz = int64_t{cpu_max_mhz} - int64_t{max_g - g} * 90;
      ia = mhz <= 0 ? 0u : static_cast<uint32_t>((mhz + 50) / 100);
    }
  }
  return (ia << 8) | (ring << 16) | g;
}

MemStatus IntelMemRps::program_ring_frequencies(uint32_t cpu_max_mhz) {
  kernel::ScopedMutex lock(mutex_);
  const IntelMemDevice& d = uncore_.device();
  if (!has_shared_llc(d)) [[unlikely]] return MemStatus::Unsupported;
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  if (pcode_ == nullptr) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t divisor = d.graphics_version >= 900 ? 3 : 1;
  const uint32_t max_g = limits_.overclock_max / divisor, min_g = limits_.rpn / divisor;
  if (max_g <= min_g) return MemStatus::Ok;   // (15.2: nothing to send)
  uint32_t m = 0;
  if (d.platform == Platform::Haswell || d.platform == Platform::Broadwell) {
    uint32_t dclk = 0;
    const MemStatus s = read(kDclk, &dclk);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    m = (dclk & 0xFu) * 8 / 3;   // DDR frequency in 266.67 MHz units to 100 MHz units
  }
  for (uint32_t g = max_g; g >= min_g && g != 0; --g) {
    const PcodeStatus p = pcode_->write(IntelMemPcode::command(IntelMemPcode::kWriteMinFrequencyTable), ring_frequency_entry(g, max_g, m, cpu_max_mhz));
    if (p != PcodeStatus::Ok) [[unlikely]] return p == PcodeStatus::Timeout || p == PcodeStatus::Busy ? MemStatus::Timeout : MemStatus::Invalid;
    if (g == min_g) break;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_mem
