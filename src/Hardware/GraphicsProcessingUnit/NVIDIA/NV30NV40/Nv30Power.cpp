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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Power.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"

namespace hardware::nv_nv30 {

using nv_vbios::NvVbiosGpioEntry;
using nv_vbios::NvVbiosTableStatus;

namespace {

// Section 15, "Fan": the two PWM lines.
constexpr uint8_t kPwmLine0 = 2, kPwmLine1 = 9;
constexpr uint32_t kPwmEnable = 0x80000000u;
constexpr uint32_t kPwm0PeriodMask = 0x00007fffu, kPwm0DutyShift = 16, kPwm0DutyMask = 0x7fff0000u;
constexpr uint32_t kPwm1Mask = 0x7fffffffu;

}  // namespace

// ---- Fan ----

Nv30Status Nv30Fan::attach(const NvVbiosGpioEntry* fan, const nv_vbios::NvVbiosFanSettings& settings, uint32_t perf_pwm_divisor) {
  mode_ = Nv30FanMode::None;
  deadline_us_ = 0;
  if (fan == nullptr || fan->unused() || fan->line >= kNv30GpioLines) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (!nv_vbios::fan_gpio_usable(fan->line, fan->log[1])) [[unlikely]] {
    return Nv30Status::Unsupported;   // the fan line is marked as an input: no fan
  }
  entry_ = *fan;
  min_duty_ = settings.min_duty;
  max_duty_ = settings.max_duty < settings.min_duty ? settings.min_duty : settings.max_duty;
  const bool pwm_line = fan->line == kPwmLine0 || fan->line == kPwmLine1;
  if (pwm_line && !settings.toggle()) {
    uint32_t period = fan->line == kPwmLine0 ? bar0_.read32(reg::kPbusPwm0) & kPwm0PeriodMask : bar0_.read32(reg::kPbusPwm1Period) & kPwm1Mask;
    if (period == 0) period = perf_pwm_divisor;
    const uint32_t limit = fan->line == kPwmLine0 ? kPwm0PeriodMask : kPwm1Mask;
    if (period > limit) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    if (period != 0) {
      period_ = period;
      inverted_ = nv_vbios::fan_pwm_inverted(true, fan->log[0]);   // every chip of this family is "NV40 or earlier"
      mode_ = Nv30FanMode::Pwm;
      return Nv30Status::Ok;
    }
    // No period anywhere: the line can still be toggled.
  }
  // Software PWM. The PWM output of the pin is switched off first where the chip has one.
  if (fan->line == kPwmLine0) bar0_.update32(reg::kPbusPwm0, kPwmEnable, 0);
  if (fan->line == kPwmLine1) bar0_.update32(reg::kPbusPwm1Duty, kPwmEnable, 0);
  period_ = 0;
  mode_ = Nv30FanMode::Toggle;
  toggle_percent_ = 100;   // the starting duty
  toggle_line(true);
  deadline_us_ = 0;
  return Nv30Status::Ok;
}

void Nv30Fan::write_pwm(uint32_t duty) {
  if (entry_.line == kPwmLine0) {
    bar0_.write32(reg::kPbusPwm0, kPwmEnable | ((duty << kPwm0DutyShift) & kPwm0DutyMask) | (period_ & kPwm0PeriodMask));
  } else {
    bar0_.write32(reg::kPbusPwm1Period, period_ & kPwm1Mask);
    bar0_.write32(reg::kPbusPwm1Duty, kPwmEnable | (duty & kPwm1Mask));
  }
}

bool Nv30Fan::read_pwm(uint32_t* duty) const {
  const uint32_t value = bar0_.read32(entry_.line == kPwmLine0 ? reg::kPbusPwm0 : reg::kPbusPwm1Duty);
  if (value == 0xffffffffu || (value & kPwmEnable) == 0) return false;
  *duty = entry_.line == kPwmLine0 ? (value & kPwm0DutyMask) >> kPwm0DutyShift : value & kPwm1Mask;
  return true;
}

void Nv30Fan::toggle_line(bool on) {
  toggle_on_ = on;
  // set() only fails for a line outside the block, which attach() refused.
  (void)gpio_.set(entry_, on);
}

Nv30Status Nv30Fan::set_percent(uint32_t percent) {
  if (mode_ == Nv30FanMode::None) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (percent > 100) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  percent = percent < min_duty_ ? min_duty_ : (percent > max_duty_ ? max_duty_ : percent);
  if (mode_ == Nv30FanMode::Pwm) {
    uint32_t duty = 0;
    if (!nv_vbios::fan_pwm_duty(period_, percent, inverted_, &duty)) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    write_pwm(duty);
    return Nv30Status::Ok;
  }
  toggle_percent_ = percent;
  if (percent == 0 || percent == 100) {
    toggle_line(percent == 100);
    deadline_us_ = 0;
    return Nv30Status::Ok;
  }
  toggle_line(true);
  deadline_us_ = time_.now_us() + kNv30FanTogglePeriodUs * percent / 100;
  return Nv30Status::Ok;
}

Nv30Status Nv30Fan::get_percent(uint32_t* percent) {
  if (mode_ == Nv30FanMode::None) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (mode_ == Nv30FanMode::Toggle) {
    *percent = toggle_percent_;
    return Nv30Status::Ok;
  }
  uint32_t duty = 0;
  if (!read_pwm(&duty)) [[unlikely]] {
    return Nv30Status::Unsupported;   // the PWM output is off (or BAR0 is gone): no speed to report
  }
  if (!nv_vbios::fan_pwm_percent(period_, duty, inverted_, percent)) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  return Nv30Status::Ok;
}

uint64_t Nv30Fan::tick() {
  if (mode_ != Nv30FanMode::Toggle || toggle_percent_ == 0 || toggle_percent_ == 100) {
    deadline_us_ = 0;
    return 0;
  }
  // Invert the line; after switching it on wait percent x period, after switching it off the rest of the period.
  toggle_line(!toggle_on_);
  const uint64_t on_us = kNv30FanTogglePeriodUs * toggle_percent_ / 100;
  deadline_us_ = time_.now_us() + (toggle_on_ ? on_us : kNv30FanTogglePeriodUs - on_us);
  return deadline_us_;
}

Nv30Status Nv30Fan::read_rpm(const NvVbiosGpioEntry* sense, uint32_t* rpm) {
  if (sense == nullptr || sense->unused()) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  Nv30Status status = gpio_.prepare_input(*sense);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  const Optional<uint64_t> start = nv30_timer_read(bar0_);
  if (!start.has_value() || start.value() == ~uint64_t{0}) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  bool previous = false;
  status = gpio_.sense(*sense, &previous);
  if (status != Nv30Status::Ok) [[unlikely]] {
    return status;
  }
  uint32_t edges = 0;
  uint64_t first_edge = 0;
  // The window is measured with PTIMER; the poll count bounds the loop as well, in case PTIMER stops counting.
  constexpr uint32_t kMaxPolls = 2 * static_cast<uint32_t>(kNv30TachWindowUs / kNv30TachPollUs);
  for (uint32_t polls = 0;; ++polls) {
    if (polls == kMaxPolls) [[unlikely]] {
      return Nv30Status::Timeout;
    }
    time_.delay_us(kNv30TachPollUs);
    bool level = false;
    status = gpio_.sense(*sense, &level);
    if (status != Nv30Status::Ok) [[unlikely]] {
      return status;
    }
    const Optional<uint64_t> now = nv30_timer_read(bar0_);
    if (!now.has_value() || now.value() == ~uint64_t{0} || now.value() < start.value()) [[unlikely]] {
      return Nv30Status::NoDevice;
    }
    if (level != previous) {
      previous = level;
      if (++edges == 1) first_edge = now.value();
      if (edges == kNv30TachEdges) {
        const uint64_t elapsed_ns = now.value() - first_edge;
        *rpm = elapsed_ns == 0 ? 0 : static_cast<uint32_t>(60'000'000'000ull / elapsed_ns);
        return Nv30Status::Ok;
      }
    }
    if (now.value() - start.value() >= kNv30TachWindowUs * 1000) {
      *rpm = 0;   // stopped, or slower than the window
      return Nv30Status::Ok;
    }
  }
}

// ---- Voltage ----

Nv30Status Nv30Voltage::attach(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosVoltageTable& table) {
  rom_ = nullptr;
  usable_mask_ = 0;
  if (table.pwm) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  bool present[8] = {};
  for (uint32_t i = 0; i < 8; ++i) {
    vid_[i] = NvVbiosGpioEntry{};
    if ((table.vid_mask & (1u << i)) == 0) continue;
    present[i] = gpio_.find(nv_vbios::kGpioVid[i], &vid_[i]) == Nv30Status::Ok && vid_[i].line < kNv30GpioLines;
  }
  const uint8_t usable = nv_vbios::usable_vid_mask(table.vid_mask, present);
  if (usable == 0) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  rom_ = &rom;
  table_ = table;
  usable_mask_ = usable;
  return Nv30Status::Ok;
}

Nv30Status Nv30Voltage::set(uint32_t request_uv, uint32_t* chosen_uv) {
  if (rom_ == nullptr) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  uint8_t vid = 0;
  uint32_t uv = 0;
  const NvVbiosTableStatus s = nv_vbios::choose_vid(*rom_, table_, usable_mask_, request_uv, &vid, &uv);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] {
    return s == NvVbiosTableStatus::Truncated ? Nv30Status::NoDevice : Nv30Status::BadArgument;
  }
  for (uint32_t i = 0; i < 8; ++i) {
    if ((usable_mask_ & (1u << i)) == 0) continue;
    const Nv30Status g = gpio_.set(vid_[i], ((vid >> i) & 1u) != 0);
    if (g != Nv30Status::Ok) [[unlikely]] {
      return g;
    }
  }
  *chosen_uv = uv;
  return Nv30Status::Ok;
}

Nv30Status Nv30Voltage::get(uint32_t* uv) {
  if (rom_ == nullptr) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  uint32_t vid = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if ((usable_mask_ & (1u << i)) == 0) continue;
    bool bit = false;
    const Nv30Status g = gpio_.get(vid_[i], &bit);
    if (g != Nv30Status::Ok) [[unlikely]] {
      return g;
    }
    vid |= uint32_t{bit} << i;
  }
  if (table_.ranged) {
    const int64_t volts = int64_t{table_.base_uv} + int64_t{table_.step_uv} * vid;
    if (volts < 0 || volts > UINT32_MAX) [[unlikely]] {
      return Nv30Status::BadArgument;
    }
    *uv = static_cast<uint32_t>(volts);
    return Nv30Status::Ok;
  }
  for (uint32_t i = 0; i < table_.entry_count; ++i) {
    uint32_t entry_uv = 0;
    uint8_t entry_vid = 0;
    const NvVbiosTableStatus s = nv_vbios::read_voltage_entry(*rom_, table_, i, &entry_uv, &entry_vid);
    if (s == NvVbiosTableStatus::Truncated) [[unlikely]] {
      return Nv30Status::NoDevice;
    }
    if (s == NvVbiosTableStatus::Ok && entry_vid == vid) {
      *uv = entry_uv;
      return Nv30Status::Ok;
    }
  }
  return Nv30Status::BadArgument;
}

}  // namespace hardware::nv_nv30
