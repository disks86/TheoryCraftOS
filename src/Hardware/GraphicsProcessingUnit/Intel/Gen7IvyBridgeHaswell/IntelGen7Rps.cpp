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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Rps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"

namespace hardware::intel_gen7 {

using intel_mem::IIntelMemSideband;
using intel_mem::MemStatus;
using intel_mem::PcodeStatus;

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr int32_t kStepLimit = 256;   // frequencies are 8-bit: a larger step only ever reaches a limit
}  // namespace

// ---------------------------------------------------------------- governor

void IntelGen7RpsGovernor::reset(const Gen7RpsLimits& limits) {
  limits_ = limits;
  min_ = limits.rpn;
  max_ = limits.max;
  boost_ = 0;
  adj_ = 0;
  cur_ = clamp(limits.rpe);
}

MemStatus IntelGen7RpsGovernor::set_limits(uint32_t min, uint32_t max) {
  if (min > max || min < limits_.rpn || max > limits_.max) [[unlikely]] return MemStatus::BadArgument;
  min_ = min;
  max_ = max;
  cur_ = clamp(cur_);
  return MemStatus::Ok;
}

uint32_t IntelGen7RpsGovernor::clamp(int64_t frequency) const {
  const int64_t lo = min_, hi = max_;
  const int64_t v = frequency < lo ? lo : frequency;
  return static_cast<uint32_t>(v > hi ? hi : v);
}

uint32_t IntelGen7RpsGovernor::on_events(uint16_t events) {
  int64_t base = cur_;
  if (events & intel_mem::kPmUpThreshold) {
    adj_ = adj_ > 0 ? (adj_ >= kStepLimit ? kStepLimit : adj_ * 2) : 1;
    if (cur_ >= max_) adj_ = 0;
  } else if (events & intel_mem::kPmDownTimeout) {
    if (cur_ > limits_.rpe) base = limits_.rpe;
    else if (cur_ > min_) base = min_;
    adj_ = 0;
  } else if (events & intel_mem::kPmDownThreshold) {
    adj_ = adj_ < 0 ? (adj_ <= -kStepLimit ? -kStepLimit : adj_ * 2) : -1;
    if (cur_ <= min_) adj_ = 0;
  } else {
    return cur_;
  }
  return clamp(base + adj_);
}

uint32_t IntelGen7RpsGovernor::boost() {
  adj_ = 0;
  return clamp(boost_ != 0 ? boost_ : max_);
}

uint32_t IntelGen7RpsGovernor::idle(bool at_efficient) const { return at_efficient ? clamp(limits_.rpe) : min_; }

Gen7PowerMode IntelGen7RpsGovernor::choose_mode(Gen7PowerMode mode, uint32_t f, uint32_t cur, bool interactive) const {
  const uint32_t rpe = limits_.rpe, rp0 = limits_.rp0, rp1 = limits_.rp1;
  switch (mode) {
    case Gen7PowerMode::Low:
      if (f > rpe + 1 && f > cur) mode = Gen7PowerMode::Between;
      break;
    case Gen7PowerMode::Between:
      if (f <= rpe && f < cur) mode = Gen7PowerMode::Low;
      else if (f >= rp0 && f > cur) mode = Gen7PowerMode::High;
      break;
    case Gen7PowerMode::High:
      if (f < (rp1 + rp0) / 2 && f < cur) mode = Gen7PowerMode::Between;
      break;
  }
  if (f <= min_) mode = Gen7PowerMode::Low;
  if (f >= max_) mode = Gen7PowerMode::High;
  if (interactive) mode = Gen7PowerMode::High;
  return mode;
}

// ---------------------------------------------------------------- registers

IntelGen7Rps::IntelGen7Rps(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant, IntelGen7Pcode* pcode,
                           IIntelMemSideband* sideband, const Gen7RpsConfig& config)
    : mmio_(mmio), time_(time), variant_(variant), pcode_(pcode), sideband_(sideband), config_(config) {}

MemStatus IntelGen7Rps::write(uint32_t offset, uint32_t value) {
  if (!mmio_.write32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::read(uint32_t offset, uint32_t* value) {
  if (!mmio_.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::sb_read(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t* value) {
  if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!sideband_->read(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::sb_write(IIntelMemSideband::Unit unit, uint32_t reg, uint32_t value) {
  if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
  if (!sideband_->write(unit, reg, value)) [[unlikely]] return MemStatus::Timeout;
  return MemStatus::Ok;
}

uint32_t IntelGen7Rps::request_value(uint32_t f) const {
  if (variant_.byt()) return f & 0xFFu;
  // Haswell: bits 31:24. Ivy Bridge: bits 31:25, the offset field and the aggressive-turbo bit 0.
  return variant_.hsw() ? (f & 0xFFu) << 24 : (f & 0x7Fu) << 25;
}

uint32_t IntelGen7Rps::interrupt_limits(uint32_t f) const {
  const uint32_t min = governor_.min_limit(), max = governor_.max_limit();
  return ((max & 0xFFu) << 24) | (f <= min ? (min & 0xFFu) << 16 : 0u);
}

uint32_t IntelGen7Rps::pmintrmsk(uint32_t f) const {
  uint32_t wanted = 0;
  if (f > governor_.min_limit()) wanted |= intel_mem::kPmDownThreshold | intel_mem::kPmDownTimeout | intel_mem::kPmUpEiExpired;
  if (f < governor_.max_limit()) wanted |= intel_mem::kPmUpThreshold | intel_mem::kPmUpEiExpired;
  wanted &= kIvbHswEvents;
  return ~(wanted | kPmIntrMskUnmaskedEi);
}

IntelGen7Rps::ModeRegisters IntelGen7Rps::mode_registers(Gen7PowerMode mode) {
  static constexpr uint32_t kUpUs[3] = {16000, 13000, 10000};
  const uint32_t up = kUpUs[static_cast<uint32_t>(mode)];
  return {to_gt_interval(up), to_gt_interval(uint64_t{up} * kUpPercent / 100), to_gt_interval(kDownIntervalUs),
          to_gt_interval(uint64_t{kDownIntervalUs} * kDownPercent / 100)};
}

uint16_t IntelGen7Rps::byt_decide(uint32_t render_delta, uint32_t media_delta, uint64_t elapsed_us, uint32_t cz_khz) {
  if (elapsed_us == 0 || cz_khz == 0) return 0;   // no interval to judge
  const uint32_t c0 = render_delta > media_delta ? render_delta : media_delta;
  const unsigned __int128 time = static_cast<unsigned __int128>(elapsed_us) * cz_khz;
  const unsigned __int128 busy = static_cast<unsigned __int128>(c0) * 1000u * 100u * 256u;
  if (busy > time * kUpPercent) return intel_mem::kPmUpThreshold;
  if (busy < time * kDownPercent) return intel_mem::kPmDownThreshold;
  return 0;
}

uint32_t IntelGen7Rps::to_mhz(uint32_t f) const {
  if (!variant_.byt()) return f * 50;
  if (f < kBytCodeOffset) return 0;
  const uint64_t gpll = __atomic_load_n(&clocks_.gpll_reference_khz, __ATOMIC_RELAXED);
  return static_cast<uint32_t>((gpll * (f - kBytCodeOffset) + 500) / 1000);
}

uint32_t IntelGen7Rps::from_mhz(uint32_t mhz) const {
  if (!variant_.byt()) return (mhz + 25) / 50;
  const uint64_t gpll = __atomic_load_n(&clocks_.gpll_reference_khz, __ATOMIC_RELAXED);
  if (gpll == 0) [[unlikely]] return 0;
  const uint64_t code = (uint64_t{mhz} * 1000 + gpll / 2) / gpll + kBytCodeOffset;
  return static_cast<uint32_t>(code > 0xFFu ? 0xFFu : code);
}

MemStatus IntelGen7Rps::read_limits_byt(const BytClocks& clocks) {
  if (clocks.gpll_reference_khz == 0 || clocks.cz_khz == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t fuse = 0, rpe_low = 0, rpe_high = 0, minimum = 0;
  MemStatus s = sb_read(IIntelMemSideband::Unit::Nc, kNcFuse, &fuse);
  if (s == MemStatus::Ok) s = sb_read(IIntelMemSideband::Unit::Nc, kNcRpeLow, &rpe_low);
  if (s == MemStatus::Ok) s = sb_read(IIntelMemSideband::Unit::Nc, kNcRpeHigh, &rpe_high);
  if (s == MemStatus::Ok) s = sb_read(IIntelMemSideband::Unit::Punit, kPunitMinimum, &minimum);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (fuse == kAllOnes) [[unlikely]] return MemStatus::Dead;
  Gen7RpsLimits l;
  const uint32_t max = (fuse >> 3) & 0xFFu;
  l.rp0 = static_cast<uint8_t>(max > kBytMaxCode ? kBytMaxCode : max);
  l.rp1 = static_cast<uint8_t>((fuse >> 11) & 0xFFu);
  l.rpe = static_cast<uint8_t>(((rpe_low >> 27) & 0x1Fu) | ((rpe_high & 0x7u) << 5));
  const uint32_t min = minimum & 0xFFu;
  l.rpn = static_cast<uint8_t>(min < kBytMinCode ? kBytMinCode : min);
  l.max = l.rp0;
  if (l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  {
    kernel::ScopedMutex lock(mutex_);
    __atomic_store_n(&clocks_.gpll_reference_khz, clocks.gpll_reference_khz, __ATOMIC_RELAXED);
    clocks_.cz_khz = clocks.cz_khz;
    clocks_.hpll_khz = clocks.hpll_khz;
    governor_.reset(l);
    have_limits_ = true;
    mode_valid_ = false;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::read_limits(const BytClocks* clocks) {
  if (variant_.byt()) {
    if (clocks == nullptr) [[unlikely]] return MemStatus::BadArgument;
    if (sideband_ == nullptr) [[unlikely]] return MemStatus::NotReady;
    return read_limits_byt(*clocks);
  }
  uint32_t cap = 0;
  const MemStatus s = read(reg::kGen6RpStateCap, &cap);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (cap == kAllOnes) [[unlikely]] return MemStatus::Dead;
  Gen7RpsLimits l;
  l.rp0 = static_cast<uint8_t>(cap);
  l.rp1 = static_cast<uint8_t>(cap >> 8);
  l.rpn = static_cast<uint8_t>(cap >> 16);
  if (l.rpn > l.rp0) [[unlikely]] return MemStatus::Invalid;
  l.rpe = l.rp1 < l.rpn ? l.rpn : (l.rp1 > l.rp0 ? l.rp0 : l.rp1);
  l.max = l.rp0;
  uint32_t failures = 0;
  if (pcode_ != nullptr) {
    if (variant_.hsw()) {
      uint8_t rpe = 0;
      if (pcode_->read_efficient(l.rpn, l.rp0, &rpe) == PcodeStatus::Ok) l.rpe = rpe;
      else ++failures;
    }
    bool supported = false;
    uint8_t oc = 0;
    if (pcode_->read_overclocking(&supported, &oc) != PcodeStatus::Ok) ++failures;
    else if (supported && oc >= l.rpn) l.max = oc;
  }
  kernel::ScopedMutex lock(mutex_);
  pcode_failures_ += failures;
  governor_.reset(l);
  have_limits_ = true;
  mode_valid_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::program_mode(Gen7PowerMode mode) {
  const ModeRegisters r = mode_registers(mode);
  MemStatus s = write(reg::kGen6RpUpEi, r.up_ei);
  if (s == MemStatus::Ok) s = write(reg::kGen6RpUpThreshold, r.up_threshold);
  if (s == MemStatus::Ok) s = write(reg::kGen6RpDownEi, r.down_ei);
  if (s == MemStatus::Ok) s = write(reg::kGen6RpDownThreshold, r.down_threshold);
  if (s == MemStatus::Ok) s = write(reg::kGen6RpControl, kRpControlIvbHsw);
  if (s != MemStatus::Ok) [[unlikely]] {
    mode_valid_ = false;   // partly written: program it again on the next request
    return s;
  }
  mode_ = mode;
  mode_valid_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::request_locked(uint32_t f, bool parked) {
  f = governor_.clamp(f);
  MemStatus s = MemStatus::Ok;
  if (variant_.byt()) {
    s = sb_write(IIntelMemSideband::Unit::Punit, kPunitRequest, request_value(f));
    if (s == MemStatus::Ok && parked) s = write(reg::kGen6Pmintrmsk, kParkedPmIntrMsk);
  } else if (parked) {
    s = write(reg::kGen6Rpnswreq, request_value(f));
    if (s == MemStatus::Ok) s = write(reg::kGen6Pmintrmsk, kParkedPmIntrMsk);
  } else {
    const Gen7PowerMode mode = governor_.choose_mode(mode_valid_ ? mode_ : Gen7PowerMode::Low, f, governor_.current(), interactive_);
    if (!mode_valid_ || mode != mode_) s = program_mode(mode);
    if (s == MemStatus::Ok) s = write(reg::kGen6Rpnswreq, request_value(f));
    if (s == MemStatus::Ok) s = write(reg::kGen6RpInterruptLimits, interrupt_limits(f));
    if (s == MemStatus::Ok) s = write(reg::kGen6Pmintrmsk, pmintrmsk(f));
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!parked) governor_.set_current(f);   // parking keeps the frequency to come back to
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::enable() {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  MemStatus s = MemStatus::Ok;
  mode_valid_ = false;
  parked_ = false;
  if (variant_.byt()) {
    const struct {
      uint32_t offset, value;
    } rows[] = {{reg::kGen6RpDownTimeout, kBytDownTimeout}, {reg::kGen6RpUpThreshold, kBytUpThreshold},
                {reg::kGen6RpDownThreshold, kBytDownThreshold}, {reg::kGen6RpUpEi, kBytUpEi}, {reg::kGen6RpDownEi, kBytDownEi},
                {reg::kGen6RpIdleHystersis, kIdleHysteresis}, {reg::kGen6RpControl, kRpControlByt},
                {reg::kGen6Pmintrmsk, kParkedPmIntrMsk}};
    for (const auto& row : rows) {
      if ((s = write(row.offset, row.value)) != MemStatus::Ok) [[unlikely]] break;
    }
    if (s == MemStatus::Ok) s = sb_write(IIntelMemSideband::Unit::Punit, kPunitTurboOverride, kPunitTurboOverrideValue);
    sampled_ = false;
  } else {
    s = write(reg::kGen6RpDownTimeout, kIvbHswDownTimeout);
    if (s == MemStatus::Ok) s = write(reg::kGen6RpIdleHystersis, kIdleHysteresis);
  }
  if (s == MemStatus::Ok) s = request_locked(governor_.limits().rpe, false);   // programs the power mode first (Ivy Bridge, Haswell)
  if (s != MemStatus::Ok) [[unlikely]] {
    (void)mmio_.write32(reg::kGen6RpControl, 0);   // leave the hardware assistance off after a partial enable
    mode_valid_ = false;
    return s;
  }
  enabled_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::disable() {
  kernel::ScopedMutex lock(mutex_);
  enabled_ = false;
  mode_valid_ = false;
  parked_ = false;
  MemStatus s = write(reg::kGen6RpControl, 0);
  if (s == MemStatus::Ok) s = write(reg::kGen6Pmintrmsk, kParkedPmIntrMsk);
  return s;
}

MemStatus IntelGen7Rps::request(uint32_t f) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (parked_) {
    governor_.set_current(governor_.clamp(f));   // applied at unpark
    return MemStatus::Ok;
  }
  return request_locked(f, false);
}

MemStatus IntelGen7Rps::byt_sample(uint16_t* events) {
  *events = 0;
  uint32_t render = 0, media = 0;
  MemStatus s = read(kRenderC0, &render);
  if (s == MemStatus::Ok) s = read(kMediaC0, &media);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  const uint64_t now = time_.now_us();
  if (sampled_) {
    *events = byt_decide(render - c0_render_, media - c0_media_, now - sample_us_, clocks_.cz_khz);   // 32-bit wrapping deltas
  }
  sampled_ = true;
  c0_render_ = render;
  c0_media_ = media;
  sample_us_ = now;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::on_events(uint16_t events) {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (parked_) return MemStatus::Ok;   // an event raised before the park took effect: the GT is idle now
  if (variant_.byt()) {
    uint16_t derived = 0;
    if (events & intel_mem::kPmUpEiExpired) {
      const MemStatus s = byt_sample(&derived);
      if (s != MemStatus::Ok) [[unlikely]] return s;
    }
    events = derived;
  }
  if ((events & kIvbHswEvents) == 0) return MemStatus::Ok;
  return request_locked(governor_.on_events(events), false);
}

MemStatus IntelGen7Rps::boost() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  const uint32_t f = governor_.boost();
  if (parked_) {
    governor_.set_current(f);
    return MemStatus::Ok;
  }
  return request_locked(f, false);
}

MemStatus IntelGen7Rps::park() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = request_locked(governor_.idle(config_.idle_at_efficient), true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  parked_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::unpark() {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) [[unlikely]] return MemStatus::NotReady;
  if (!parked_) return MemStatus::Ok;
  const MemStatus s = request_locked(governor_.current(), false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  parked_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen7Rps::set_interactive(bool interactive) {
  kernel::ScopedMutex lock(mutex_);
  if (interactive_ == interactive) return MemStatus::Ok;
  interactive_ = interactive;
  if (!enabled_ || parked_ || variant_.byt()) return MemStatus::Ok;   // applied by the next request (Bay Trail has no power modes)
  return request_locked(governor_.current(), false);
}

MemStatus IntelGen7Rps::set_limits(uint32_t min, uint32_t max) {
  kernel::ScopedMutex lock(mutex_);
  if (!have_limits_) [[unlikely]] return MemStatus::NotReady;
  const MemStatus s = governor_.set_limits(min, max);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!enabled_ || parked_) return MemStatus::Ok;
  return request_locked(governor_.current(), false);
}

MemStatus IntelGen7Rps::actual(uint32_t* f, bool* gpll_enabled) {
  uint32_t value = 0;
  if (variant_.byt()) {
    const MemStatus s = sb_read(IIntelMemSideband::Unit::Punit, kPunitStatus, &value);
    if (s != MemStatus::Ok) [[unlikely]] return s;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    *f = (value >> 8) & 0xFFu;
    if (gpll_enabled) *gpll_enabled = (value & kPunitGpllEnabled) != 0;
    return MemStatus::Ok;
  }
  const MemStatus s = read(reg::kGen6Rpstat1, &value);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *f = variant_.hsw() ? (value >> 7) & 0x7Fu : (value >> 8) & 0x7Fu;
  if (gpll_enabled) *gpll_enabled = true;
  return MemStatus::Ok;
}

uint16_t IntelGen7Rps::events() const {
  kernel::ScopedMutex lock(mutex_);
  if (!enabled_) return 0;
  return variant_.byt() ? kBytEvents : kIvbHswEvents;
}

Gen7PowerMode IntelGen7Rps::mode() const {
  kernel::ScopedMutex lock(mutex_);
  return mode_;
}

uint32_t IntelGen7Rps::current() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.current();
}

uint32_t IntelGen7Rps::min_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.min_limit();
}

uint32_t IntelGen7Rps::max_limit() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.max_limit();
}

Gen7RpsLimits IntelGen7Rps::limits() const {
  kernel::ScopedMutex lock(mutex_);
  return governor_.limits();
}

uint32_t IntelGen7Rps::pcode_failures() const {
  kernel::ScopedMutex lock(mutex_);
  return pcode_failures_;
}

bool IntelGen7Rps::enabled() const {
  kernel::ScopedMutex lock(mutex_);
  return enabled_;
}

}  // namespace hardware::intel_gen7
