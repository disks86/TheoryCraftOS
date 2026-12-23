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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBacklight.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint64_t kSptClockHz = 24'000'000, kBroxtonClockHz = 19'200'000;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
// round(a / b) for b > 0
constexpr uint64_t div_round(uint64_t a, uint64_t b) { return (a + b / 2) / b; }
}  // namespace

BacklightKind IntelDisplaySklBacklight::kind_of(const DisplayInfo& info, PchType pch) {
  if (info.platform == Platform::Broxton || info.platform == Platform::GeminiLake) return BacklightKind::Broxton;
  if (pch == PchType::Spt) return BacklightKind::SunrisePoint;
  if (pch == PchType::None) return BacklightKind::None;
  return BacklightKind::CannonPoint;
}

uint8_t IntelDisplaySklBacklight::controller_count(const DisplayInfo& info, PchType pch, bool second_pps_io) {
  switch (kind_of(info, pch)) {
    case BacklightKind::None: return 0;
    case BacklightKind::Broxton: return 2;
    case BacklightKind::SunrisePoint: return 1;
    case BacklightKind::CannonPoint: break;
  }
  switch (pch) {
    case PchType::Icp:
    case PchType::Mcc:
    case PchType::Tgp:
    case PchType::Adp: return second_pps_io ? 2 : 1;
    case PchType::Mtl:
    case PchType::Lnl: return 2;
    default: return 1;
  }
}

uint32_t IntelDisplaySklBacklight::period_for(uint32_t hz) const {
  if (hz == 0) [[unlikely]] return 0;
  uint64_t period = 0;
  switch (kind_) {
    case BacklightKind::SunrisePoint: {
      const uint64_t increment = alternate_increment_ ? 128 : 16;
      period = div_round(kSptClockHz, uint64_t(hz) * increment);
      return period <= 0xFFFFu ? uint32_t(period) : 0u;   // CTL2 [31:16]
    }
    case BacklightKind::Broxton: period = div_round(kBroxtonClockHz, hz); break;
    case BacklightKind::CannonPoint: period = div_round(uint64_t(rawclk_khz_) * 1000u, hz); break;
    case BacklightKind::None: return 0;
  }
  return period <= 0xFFFFFFFFu ? uint32_t(period) : 0u;
}

bool IntelDisplaySklBacklight::setup() {
  kind_ = kind_of(info_, pch_);
  if (kind_ == BacklightKind::None) [[unlikely]] return false;
  const uint32_t chicken = r_.read32(kSouthChicken1);
  if (chicken == kAllOnes) [[unlikely]] return false;
  if (config_.controller >= controller_count(info_, pch_, (chicken & kSecondPpsIo) != 0)) [[unlikely]] return false;
  alternate_increment_ = kind_ == BacklightKind::SunrisePoint && (chicken & kSptPwmGranularity);
  // The firmware's period when it set one; else from the VBT frequency (200 Hz when it gives none).
  max_ = kind_ == BacklightKind::SunrisePoint ? r_.read32(kSptCtl2) >> 16 : r_.read32(freq(config_.controller));
  if (max_ == 0) max_ = period_for(config_.pwm_hz ? config_.pwm_hz : kDefaultHz);
  if (max_ == 0) [[unlikely]] return false;
  // The VBT minimum (0-255, at most 64) scaled into the period.
  const uint32_t vbt_min = config_.min_brightness < kMinBrightnessCap ? config_.min_brightness : kMinBrightnessCap;
  min_ = uint32_t(div_round(uint64_t(vbt_min) * max_, 255));
  firmware_enabled_ = (r_.read32(ctl_reg()) & kEnable) != 0;
  return true;
}

uint32_t IntelDisplaySklBacklight::duty_for(uint32_t level, uint32_t user_max) const {
  if (user_max == 0) [[unlikely]] return config_.invert_quirk ? max_ : 0u;
  const uint32_t clamped = level < user_max ? level : user_max;
  const uint32_t duty = min_ + uint32_t(div_round(uint64_t(clamped) * (max_ - min_), user_max));
  return config_.invert_quirk ? max_ - duty : duty;
}

void IntelDisplaySklBacklight::write_duty(uint32_t value) {
  if (kind_ == BacklightKind::SunrisePoint) r_.write32(kSptCtl2, max_ << 16 | (value & 0xFFFFu));
  else r_.write32(duty(config_.controller), value);
}

void IntelDisplaySklBacklight::enable(uint8_t pipe, uint32_t level, uint32_t user_max) {
  if (kind_ == BacklightKind::Broxton && config_.controller == 1) {
    // The utility pin carries controller 1's PWM: off first if the firmware left it on, then PWM mode on the pipe.
    const uint32_t util = r_.read32(kUtilPinCtl);
    if (util & kUtilPinEnable) r_.write32(kUtilPinCtl, util & ~kUtilPinEnable);
    r_.write32(kUtilPinCtl, (config_.active_low ? kUtilPinPolarity : 0u) | uint32_t(pipe & 3u) << kUtilPinPipeShift | kUtilPinModePwm | kUtilPinEnable);
  }
  const uint32_t control = r_.read32(ctl_reg());
  if (control & kEnable) r_.write32(ctl_reg(), control & ~kEnable);   // step 1
  // Step 2: the period, then the duty.
  if (kind_ == BacklightKind::SunrisePoint) {
    write_duty(duty_for(level, user_max));
  } else {
    r_.write32(freq(config_.controller), max_);
    write_duty(duty_for(level, user_max));
  }
  // Step 3: the polarity alone, then with enable.
  const uint32_t polarity = config_.active_low ? kPolarity : 0u;
  r_.write32(ctl_reg(), polarity);
  r_.write32(ctl_reg(), polarity | kEnable);
}

void IntelDisplaySklBacklight::set_level(uint32_t level, uint32_t user_max) { write_duty(duty_for(level, user_max)); }

void IntelDisplaySklBacklight::disable() {
  write_duty(0);
  r_.clear_bits32(ctl_reg(), kEnable);
  if (kind_ == BacklightKind::Broxton && config_.controller == 1) r_.clear_bits32(kUtilPinCtl, kUtilPinEnable);
}

uint32_t IntelDisplaySklBacklight::hardware_duty() {
  return kind_ == BacklightKind::SunrisePoint ? r_.read32(kSptCtl2) & 0xFFFFu : r_.read32(duty(config_.controller));
}

}  // namespace hardware::intel_display_skl
