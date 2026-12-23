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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiPll.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kNsPerSecond = 1000000000;
constexpr uint8_t kCrcOutputEnable = 1u << 7;
constexpr uint64_t kCrcBaseClockHz = 6000000;

constexpr uint64_t div_round(uint64_t value, uint64_t divisor) { return (value + divisor / 2) / divisor; }

}  // namespace

// ---- Crystal Cove

Optional<uint8_t> crc_pwm_divider(uint64_t period_ns) {
  if (period_ns == 0 || period_ns > kCrcPwmMaxPeriodNs) [[unlikely]] return {};
  // divider = 6 * period_ns / 256000 (the 6 MHz clock in cycles per ns, times 1000, over 256 steps), minus 1.
  const uint64_t clocks = kCrcBaseClockHz / 1000000 * period_ns / 256000;
  const uint64_t divider = clocks > 0 ? clocks - 1 : 0;
  return static_cast<uint8_t>(divider > 0x7F ? 0x7F : divider);
}

uint8_t crc_pwm_duty(uint64_t duty_ns, uint64_t period_ns) {
  if (period_ns == 0) [[unlikely]] return 0;
  const uint64_t duty = (duty_ns > period_ns ? period_ns : duty_ns) * 255 / period_ns;
  return static_cast<uint8_t>(duty);
}

DisplayStatus DsiPmicPwm::apply(uint64_t period_ns, uint64_t duty_ns) {
  if (pmic_.kind() != PmicKind::CrystalCove) [[unlikely]] return DisplayStatus::NotAvailable;
  const Optional<uint8_t> divider = crc_pwm_divider(period_ns);
  if (!divider.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  DisplayStatus status = pmic_.write(crystal_cove::kPwm0DutyCycle, crc_pwm_duty(duty_ns, period_ns));
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!enabled_) {
    status = pmic_.write(crystal_cove::kPwm0ClockDivider, static_cast<uint8_t>(divider.value() | kCrcOutputEnable));
    if (status == DisplayStatus::Ok) status = pmic_.write(crystal_cove::kBacklightEnable, 1);
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
  } else if (divider.value() != divider_) {
    // A new period while the output runs: the divider goes to 0 first.
    status = pmic_.write(crystal_cove::kPwm0ClockDivider, 0);
    if (status == DisplayStatus::Ok) status = pmic_.write(crystal_cove::kPwm0ClockDivider, static_cast<uint8_t>(divider.value() | kCrcOutputEnable));
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
  }
  enabled_ = true;
  divider_ = divider.value();
  return DisplayStatus::Ok;
}

DisplayStatus DsiPmicPwm::disable() {
  if (pmic_.kind() != PmicKind::CrystalCove) [[unlikely]] return DisplayStatus::NotAvailable;
  DisplayStatus status = pmic_.write(crystal_cove::kBacklightEnable, 0);
  if (status == DisplayStatus::Ok) status = pmic_.write(crystal_cove::kPwm0ClockDivider, divider_);
  enabled_ = false;
  return status;
}

// ---- LPSS PWM

uint32_t lpss_pwm_base_unit(uint64_t freq_hz, uint64_t clock_hz) {
  if (clock_hz == 0) [[unlikely]] return 1;
  const uint64_t unit = div_round(freq_hz * 65536, clock_hz);
  return static_cast<uint32_t>(unit < 1 ? 1 : (unit > 65535 ? 65535 : unit));
}

uint8_t lpss_pwm_on_time_divider(uint64_t duty_ns, uint64_t period_ns) {
  if (period_ns == 0) [[unlikely]] return 255;
  const uint64_t on = (duty_ns > period_ns ? period_ns : duty_ns) * 255 / period_ns;
  return static_cast<uint8_t>(255 - on);
}

DisplayStatus DsiLpssPwm::apply(uint64_t period_ns, uint64_t duty_ns) {
  if (period_ns == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint64_t clock = platform_ == Platform::Valleyview   ? lpss_pwm::kValleyviewClockHz
                         : platform_ == Platform::Cherryview ? lpss_pwm::kCherryviewClockHz
                                                             : 0;
  if (clock == 0) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint32_t current = pwm_.read32(0);
  if (current & lpss_pwm::kSoftwareUpdate) [[unlikely]] return DisplayStatus::WrongState;
  const uint32_t base = lpss_pwm_base_unit(kNsPerSecond / period_ns, clock);
  const uint32_t value = (current & ~(lpss_pwm::kBaseUnitMask | lpss_pwm::kOnTimeDividerMask | lpss_pwm::kSoftwareUpdate)) |
                         base << lpss_pwm::kBaseUnitShift | lpss_pwm_on_time_divider(duty_ns, period_ns);
  pwm_.write32(0, value);
  pwm_.write32(0, value | lpss_pwm::kSoftwareUpdate);
  pwm_.write32(0, pwm_.read32(0) | lpss_pwm::kEnable);
  return pwm_.poll32(0, lpss_pwm::kSoftwareUpdate, 0, time_, lpss_pwm::kUpdateTimeoutUs, lpss_pwm::kUpdatePollUs) ? DisplayStatus::Ok
                                                                                                                  : DisplayStatus::Timeout;
}

void DsiLpssPwm::disable() { pwm_.write32(0, pwm_.read32(0) & ~lpss_pwm::kEnable); }

// ---- DCS

DsiDcsBacklight::DsiDcsBacklight(DsiPacketFifo& fifo, uint8_t backlight_ports, uint8_t cabc_ports, uint8_t precision_bits)
    : fifo_(fifo), backlight_ports_(backlight_ports), cabc_ports_(cabc_ports) {
  max_ = precision_bits > 8 && precision_bits <= 16 ? (1u << precision_bits) - 1 : 255;
}

DisplayStatus DsiDcsBacklight::dcs_write(uint8_t port, DsiTransfer transfer, uint8_t command, ConstByteView parameters) {
  uint8_t bytes[3] = {command, 0, 0};
  if (parameters.size() > 2) [[unlikely]] return DisplayStatus::InvalidArgument;
  const ByteView packet(bytes, 1 + parameters.size());
  if (!packet.subview(1).copy_from(parameters)) [[unlikely]] return DisplayStatus::InvalidArgument;
  // One parameter or none: a DCS short write; two: a DCS long write (three bytes).
  const uint8_t type = parameters.empty() ? dsi_type::kDcsShortWrite0
                       : parameters.size() == 1 ? dsi_type::kDcsShortWrite1
                                                : dsi_type::kDcsLongWrite;
  return fifo_.send(port, transfer, type, 0, packet);
}

DisplayStatus DsiDcsBacklight::write_control(bool on) {
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t port = 0; port < 2; ++port) {
    if ((backlight_ports_ & (1u << port)) == 0) continue;
    uint8_t control = 0;
    const uint8_t get = dcs::kGetControlDisplay;
    DisplayStatus status = fifo_.read(port, DsiTransfer::LowPower, dsi_type::kDcsRead, 0, ConstByteView(&get, 1), ByteView(&control, 1));
    if (status == DisplayStatus::Ok) {
      constexpr uint8_t kBits = dcs::kControlBrightness | dcs::kControlDimming | dcs::kControlBacklight;
      control = on ? static_cast<uint8_t>(control | kBits) : static_cast<uint8_t>(control & ~kBits);
      status = dcs_write(port, DsiTransfer::LowPower, dcs::kWriteControlDisplay, ConstByteView(&control, 1));
    }
    if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) first = status;
  }
  return first;
}

DisplayStatus DsiDcsBacklight::enable(uint32_t level) {
  DisplayStatus first = write_control(true);
  for (uint8_t port = 0; port < 2; ++port) {
    if ((cabc_ports_ & (1u << port)) == 0) continue;
    const uint8_t mode = dcs::kPowerSaveMedium;
    const DisplayStatus status = dcs_write(port, DsiTransfer::LowPower, dcs::kWritePowerSave, ConstByteView(&mode, 1));
    if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) first = status;
  }
  const DisplayStatus status = set_level(level);
  return first != DisplayStatus::Ok ? first : status;
}

DisplayStatus DsiDcsBacklight::set_level(uint32_t level) {
  if (level > max_) level = max_;
  uint8_t bytes[2];
  ConstByteView value;
  if (max_ > 255) {
    bytes[0] = static_cast<uint8_t>(level >> 8);
    bytes[1] = static_cast<uint8_t>(level);
    value = ConstByteView(bytes, 2);
  } else {
    bytes[0] = static_cast<uint8_t>(level);
    value = ConstByteView(bytes, 1);
  }
  DisplayStatus first = DisplayStatus::Ok;
  for (uint8_t port = 0; port < 2; ++port) {
    if ((backlight_ports_ & (1u << port)) == 0) continue;
    const DisplayStatus status = dcs_write(port, DsiTransfer::HighSpeed, dcs::kSetDisplayBrightness, value);
    if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) first = status;
  }
  return first;
}

DisplayStatus DsiDcsBacklight::disable() {
  DisplayStatus first = set_level(0);
  for (uint8_t port = 0; port < 2; ++port) {
    if ((cabc_ports_ & (1u << port)) == 0) continue;
    const uint8_t off = 0;
    const DisplayStatus status = dcs_write(port, DsiTransfer::LowPower, dcs::kWritePowerSave, ConstByteView(&off, 1));
    if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) first = status;
  }
  const DisplayStatus control = write_control(false);
  return first != DisplayStatus::Ok ? first : control;
}

DisplayStatus DsiDcsBacklight::read_level(uint32_t* level) {
  const uint8_t port = (backlight_ports_ & kDsiPortA) ? 0 : 1;
  uint8_t bytes[2] = {0, 0};
  const uint8_t get = dcs::kGetDisplayBrightness;
  const uint64_t length = max_ > 255 ? 2 : 1;
  const DisplayStatus status = fifo_.read(port, DsiTransfer::HighSpeed, dsi_type::kDcsRead, 0, ConstByteView(&get, 1), ByteView(bytes, length));
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  *level = length == 2 ? (uint32_t{bytes[0]} << 8 | bytes[1]) : bytes[0];
  return DisplayStatus::Ok;
}

// ---- The panel's backlight

DsiBacklightKind dsi_backlight_kind(uint16_t bdb_version, uint8_t control_type) {
  if (bdb_version < 191) return DsiBacklightKind::DisplayPwm;
  switch (control_type) {
    case 0: return DsiBacklightKind::PmicPwm;
    case 1: return DsiBacklightKind::LpssPwm;
    case 3: return DsiBacklightKind::Dcs;
    default: return DsiBacklightKind::DisplayPwm;
  }
}

DsiPanelBacklight::DsiPanelBacklight(const DsiPanelBacklightSetup& setup) : setup_(setup) {
  switch (setup.kind) {
    case DsiBacklightKind::PmicPwm:
    case DsiBacklightKind::LpssPwm:
      min_ = static_cast<uint32_t>(div_round(uint64_t{setup.min_level_255} * 100, 255));
      max_ = 100;
      break;
    case DsiBacklightKind::Dcs:
      min_ = 0;
      max_ = setup.dcs ? setup.dcs->max_level() : 255;
      break;
    case DsiBacklightKind::DisplayPwm:
      min_ = 0;
      max_ = setup.display ? setup.display->max_level() : 0;
      break;
  }
  level_ = max_;
}

DisplayStatus DsiPanelBacklight::apply_pwm() {
  const uint64_t hz = setup_.pwm_hz != 0 ? setup_.pwm_hz : kDefaultPwmHz;
  const uint64_t period = kNsPerSecond / hz;
  const uint32_t percent = setup_.active_low ? 100 - level_ : level_;
  const uint64_t duty = div_round(period * percent, 100);
  if (setup_.kind == DsiBacklightKind::PmicPwm) {
    if (setup_.pmic == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
    return setup_.pmic->apply(period, duty);
  }
  if (setup_.lpss == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
  return setup_.lpss->apply(period, duty);
}

DisplayStatus DsiPanelBacklight::set_level(uint32_t level) {
  level_ = level < min_ ? min_ : (level > max_ ? max_ : level);
  if (!on_) return DisplayStatus::Ok;
  switch (setup_.kind) {
    case DsiBacklightKind::PmicPwm:
    case DsiBacklightKind::LpssPwm: return apply_pwm();
    case DsiBacklightKind::Dcs:
      if (setup_.dcs == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
      return setup_.dcs->set_level(level_);
    case DsiBacklightKind::DisplayPwm:
      if (setup_.display == nullptr) [[unlikely]] return DisplayStatus::NotAvailable;
      return setup_.display->set_level(level_);
  }
  return DisplayStatus::InvalidArgument;
}

DisplayStatus DsiPanelBacklight::on() {
  DisplayStatus status = DisplayStatus::InvalidArgument;
  switch (setup_.kind) {
    case DsiBacklightKind::PmicPwm:
    case DsiBacklightKind::LpssPwm: status = apply_pwm(); break;
    case DsiBacklightKind::Dcs: status = setup_.dcs ? setup_.dcs->enable(level_) : DisplayStatus::NotAvailable; break;
    case DsiBacklightKind::DisplayPwm: status = setup_.display ? setup_.display->enable(level_) : DisplayStatus::NotAvailable; break;
  }
  on_ = status == DisplayStatus::Ok;
  return status;
}

DisplayStatus DsiPanelBacklight::off() {
  DisplayStatus status = DisplayStatus::Ok;
  switch (setup_.kind) {
    case DsiBacklightKind::PmicPwm: status = setup_.pmic ? setup_.pmic->disable() : DisplayStatus::NotAvailable; break;
    case DsiBacklightKind::LpssPwm:
      if (setup_.lpss) setup_.lpss->disable();
      else status = DisplayStatus::NotAvailable;
      break;
    case DsiBacklightKind::Dcs: status = setup_.dcs ? setup_.dcs->disable() : DisplayStatus::NotAvailable; break;
    case DsiBacklightKind::DisplayPwm:
      if (setup_.display) setup_.display->disable();
      else status = DisplayStatus::NotAvailable;
      break;
  }
  on_ = false;
  return status;
}

}  // namespace hardware::intel_display_legacy
