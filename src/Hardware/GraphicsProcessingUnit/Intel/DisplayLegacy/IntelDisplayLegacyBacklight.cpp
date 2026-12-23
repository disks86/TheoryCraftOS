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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyBacklight.hpp"

namespace hardware::intel_display_legacy {

namespace {

enum class Group : uint8_t { Gen2Gen3, Gen4, IlkIvb, HswBdw, VlvChv };

Group group_of(Platform p) {
  if (is_vlv_or_chv(p)) return Group::VlvChv;
  if (is_ddi(p)) return Group::HswBdw;
  if (is_pch_split(p)) return Group::IlkIvb;
  if (is_gen4(p)) return Group::Gen4;
  return Group::Gen2Gen3;   // Gen2, Gen3 and Pineview
}

constexpr uint32_t kDuty16 = 0xFFFFu;          // BACKLIGHT_DUTY_CYCLE_MASK (15:0)
constexpr uint32_t kDutyGen3 = 0xFFFEu;        // 15:1 on Gen2, Gen3 and Pineview

}  // namespace

PwmClock backlight_pwm_clock(const Chip& chip, const BacklightClocks& clocks, bool granularity_16, bool mux_rawclk) {
  const Platform p = chip.platform;
  switch (group_of(p)) {
    case Group::Gen2Gen3: return {p == Platform::Pineview ? clocks.rawclk_khz : clocks.cdclk_khz, 32};
    case Group::Gen4: return {is_g4x(p) ? clocks.rawclk_khz : clocks.cdclk_khz, 128};
    case Group::IlkIvb: return {clocks.rawclk_khz, 128};
    case Group::HswBdw: return {chip.pch == Pch::LynxPointLp ? 24000u : 135000u, granularity_16 ? 16u : 128u};
    case Group::VlvChv:
      if (mux_rawclk) return {clocks.rawclk_khz, 128};
      return {p == Platform::Cherryview ? 19200u : 25000u, 16};
  }
  return {};
}

Optional<uint32_t> backlight_period(const Chip& chip, const PwmClock& clock, uint32_t hz) {
  if (hz == 0 || clock.clock_khz == 0 || clock.divider == 0) [[unlikely]] return {};
  const uint64_t period = static_cast<uint64_t>(clock.clock_khz) * 1000u / (static_cast<uint64_t>(hz) * clock.divider);
  const uint64_t limit = group_of(chip.platform) == Group::Gen2Gen3 ? 0x7FFFu : 0xFFFFu;
  if (period == 0 || period > limit) [[unlikely]] return {};
  return static_cast<uint32_t>(period);
}

CombinedDuty combination_duty(uint32_t level, uint32_t max) {
  CombinedDuty d;
  if (max == 0) [[unlikely]] return d;
  level = level > max ? max : level;
  const uint32_t lbpc = static_cast<uint32_t>(static_cast<uint64_t>(level) * 254u / max + 1u);
  d.lbpc = static_cast<uint8_t>(lbpc);
  d.duty = level / lbpc;
  return d;
}

IntelDisplayLegacyBacklight::IntelDisplayLegacyBacklight(const DisplayIo& io, const IPciBus* pci, PciAddress device)
    : io_(io), pci_(pci), device_(device) {}

bool IntelDisplayLegacyBacklight::combination_left_on() const {
  switch (group_of(io_.platform())) {
    case Group::Gen2Gen3: return (io_.read(reg::kBlcPwmCtl) & reg::kBlmLegacyMode) != 0;
    case Group::Gen4: return (io_.read(reg::kBlcPwmCtl2) & reg::kBlmCombinationMode) != 0;
    default: return false;
  }
}

DisplayStatus IntelDisplayLegacyBacklight::setup(const BacklightSetup& s) {
  const Platform p = io_.platform();
  const Group g = group_of(p);
  const uint8_t pipes = capabilities(io_.chip()).pipes;
  if (s.pipe >= pipes) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (g == Group::IlkIvb || g == Group::HswBdw) {
    const bool edp = s.transcoder == kTranscoderEdp && g == Group::HswBdw;
    if (s.transcoder >= pipes && !edp) [[unlikely]] return DisplayStatus::InvalidArgument;
  }
  const bool combination_platform = g == Group::Gen2Gen3 || g == Group::Gen4;
  if (s.combination && (!combination_platform || pci_ == nullptr)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const bool granularity = g == Group::HswBdw && (io_.read(reg::kSouthChicken2) & reg::kLptPwmGranularity) != 0;
  const bool mux = g == Group::VlvChv && (io_.read(reg::kCbr1Vlv) & reg::kCbrPwmClockMuxSelect) != 0;
  const PwmClock clock = backlight_pwm_clock(io_.chip(), s.clocks, granularity, mux);
  const Optional<uint32_t> period = backlight_period(io_.chip(), clock, s.pwm_hz);
  if (!period) [[unlikely]] return DisplayStatus::InvalidArgument;
  setup_ = s;
  granularity16_ = granularity;
  period_ = *period;
  // In combination mode the period field holds max / 255.
  max_ = s.combination ? period_ * 255u : period_;
  ready_ = true;
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyBacklight::write_lbpc(uint8_t value) {
  const uint32_t word = pci_->read32(device_, kLbpcOffset);
  pci_->write32(device_, kLbpcOffset, (word & ~0xFFu) | value);
}

void IntelDisplayLegacyBacklight::write_duty(uint32_t duty) {
  switch (group_of(io_.platform())) {
    case Group::Gen2Gen3:
      (void)io_.modify(reg::kBlcPwmCtl, kDutyGen3, (duty << 1) & kDutyGen3);
      break;
    case Group::Gen4:
      (void)io_.modify(reg::kBlcPwmCtl, kDuty16, duty & kDuty16);
      break;
    case Group::IlkIvb:
      (void)io_.modify(reg::kBlcPwmCpuCtl, kDuty16, duty & kDuty16);
      break;
    case Group::HswBdw:
      (void)io_.modify(reg::kBlcPwmPchCtl2, kDuty16, duty & kDuty16);
      break;
    case Group::VlvChv:
      (void)io_.modify(reg::kVlvBlcPwmCtl, kDuty16, duty & kDuty16, setup_.pipe);
      break;
  }
}

DisplayStatus IntelDisplayLegacyBacklight::set_level(uint32_t level) {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  level = level > max_ ? max_ : level;
  const Platform p = io_.platform();
  // Gen2/Gen3 other than Pineview have no polarity bit: an active-low panel gets the inverted duty.
  if (setup_.active_low && group_of(p) == Group::Gen2Gen3 && p != Platform::Pineview) level = max_ - level;
  if (setup_.combination) {
    const CombinedDuty d = combination_duty(level, max_);
    write_lbpc(d.lbpc);
    write_duty(d.duty);
    return DisplayStatus::Ok;
  }
  write_duty(level);
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyBacklight::disable_if_enabled() {
  switch (group_of(io_.platform())) {
    case Group::Gen4:
      if (io_.read(reg::kBlcPwmCtl2) & reg::kBlmPwmEnable) (void)io_.modify(reg::kBlcPwmCtl2, reg::kBlmPwmEnable, 0);
      break;
    case Group::IlkIvb:
      if (io_.read(reg::kBlcPwmCpuCtl2) & reg::kBlmPwmEnable) (void)io_.modify(reg::kBlcPwmCpuCtl2, reg::kBlmPwmEnable, 0);
      if (io_.read(reg::kBlcPwmPchCtl1) & reg::kBlmPchPwmEnable) (void)io_.modify(reg::kBlcPwmPchCtl1, reg::kBlmPchPwmEnable, 0);
      break;
    case Group::HswBdw:
      if (io_.read(reg::kBlcPwmPchCtl1) & reg::kBlmPchPwmEnable) (void)io_.modify(reg::kBlcPwmPchCtl1, reg::kBlmPchPwmEnable, 0);
      break;
    case Group::VlvChv:
      if (io_.read(reg::kVlvBlcPwmCtl2, setup_.pipe) & reg::kBlmPwmEnable) (void)io_.modify(reg::kVlvBlcPwmCtl2, reg::kBlmPwmEnable, 0, setup_.pipe);
      break;
    case Group::Gen2Gen3:
      break;   // no enable bit
  }
}

DisplayStatus IntelDisplayLegacyBacklight::enable(uint32_t level) {
  if (!ready_) [[unlikely]] return DisplayStatus::WrongState;
  const Platform p = io_.platform();
  disable_if_enabled();
  switch (group_of(p)) {
    case Group::Gen2Gen3: {
      uint32_t ctl = reg::kBacklightModulationFreqMask.place(period_);
      if (setup_.combination) ctl |= reg::kBlmLegacyMode;
      if (setup_.active_low && p == Platform::Pineview) ctl |= reg::kBlmPolarityPnv;
      io_.write(reg::kBlcPwmCtl, ctl);
      io_.post(reg::kBlcPwmCtl);
      if (is_gen2(p)) (void)io_.modify(reg::kBlcHistCtl, 0, reg::kBlmHistogramEnable);
      break;
    }
    case Group::Gen4: {
      io_.write(reg::kBlcPwmCtl, period_ << 16);
      uint32_t ctl2 = setup_.pipe == kPipeB ? reg::kBlmPipeB : reg::kBlmPipeA;
      if (setup_.combination) ctl2 |= reg::kBlmCombinationMode;
      if (setup_.active_low) ctl2 |= reg::kBlmPolarityI965;
      io_.write(reg::kBlcPwmCtl2, ctl2);
      io_.post(reg::kBlcPwmCtl2);
      io_.write(reg::kBlcPwmCtl2, ctl2 | reg::kBlmPwmEnable);
      break;
    }
    case Group::IlkIvb: {
      io_.write(reg::kBlcPwmPchCtl2, period_ << 16);
      const uint32_t pch1 = setup_.active_low ? reg::kBlmPchPolarity : 0u;
      io_.write(reg::kBlcPwmPchCtl1, pch1);
      const uint32_t cpu2 = static_cast<uint32_t>(setup_.transcoder) << 29;   // BLM_TRANSCODER (30:29)
      io_.write(reg::kBlcPwmCpuCtl2, cpu2);
      io_.post(reg::kBlcPwmCpuCtl2);
      io_.write(reg::kBlcPwmCpuCtl2, cpu2 | reg::kBlmPwmEnable);
      io_.write(reg::kBlcPwmPchCtl1, pch1 | reg::kBlmPchPwmEnable);
      break;
    }
    case Group::HswBdw: {
      // The period was computed with the SOUTH_CHICKEN2 granularity read at setup(); a register loss (S3, reset) puts the bit back
      // to its reset value, so it is written again before the period (only when it differs: no needless write).
      const uint32_t chicken = io_.read(reg::kSouthChicken2);
      const uint32_t wanted = granularity16_ ? (chicken | reg::kLptPwmGranularity) : (chicken & ~reg::kLptPwmGranularity);
      if (wanted != chicken) io_.write(reg::kSouthChicken2, wanted);
      io_.write(reg::kBlcPwmPchCtl2, period_ << 16);
      const uint32_t pch1 = reg::kBlmPchOverrideEnable | (setup_.active_low ? reg::kBlmPchPolarity : 0u);
      io_.write(reg::kBlcPwmPchCtl1, pch1);
      io_.post(reg::kBlcPwmPchCtl1);
      io_.write(reg::kBlcPwmPchCtl1, pch1 | reg::kBlmPchPwmEnable);
      break;
    }
    case Group::VlvChv: {
      io_.write(reg::kVlvBlcPwmCtl, period_ << 16, setup_.pipe);
      const uint32_t ctl2 = setup_.active_low ? reg::kBlmPolarityI965 : 0u;
      io_.write(reg::kVlvBlcPwmCtl2, ctl2, setup_.pipe);
      io_.post(reg::kVlvBlcPwmCtl2, setup_.pipe);
      io_.write(reg::kVlvBlcPwmCtl2, ctl2 | reg::kBlmPwmEnable, setup_.pipe);
      break;
    }
  }
  return set_level(level);
}

void IntelDisplayLegacyBacklight::disable() {
  if (!ready_) return;
  write_duty(setup_.active_low && group_of(io_.platform()) == Group::Gen2Gen3 && io_.platform() != Platform::Pineview ? max_ : 0u);
  if (setup_.combination) write_lbpc(combination_duty(0, max_).lbpc);   // level 0: LBPC 1, PWM duty 0
  switch (group_of(io_.platform())) {
    case Group::Gen4: (void)io_.modify(reg::kBlcPwmCtl2, reg::kBlmPwmEnable, 0); break;
    case Group::IlkIvb:
      (void)io_.modify(reg::kBlcPwmCpuCtl2, reg::kBlmPwmEnable, 0);
      (void)io_.modify(reg::kBlcPwmPchCtl1, reg::kBlmPchPwmEnable, 0);
      break;
    case Group::HswBdw: (void)io_.modify(reg::kBlcPwmPchCtl1, reg::kBlmPchPwmEnable, 0); break;
    case Group::VlvChv: (void)io_.modify(reg::kVlvBlcPwmCtl2, reg::kBlmPwmEnable, 0, setup_.pipe); break;
    case Group::Gen2Gen3: break;
  }
}

}  // namespace hardware::intel_display_legacy
