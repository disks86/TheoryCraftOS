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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVolt.hpp"

namespace hardware::nv_maxwell {

namespace vb = nv_vbios;

NvMaxwellStatus nvmaxwell_read_speedo(driver::IRegisterSpace& bar0, int32_t* speedo) {
  if (!speedo) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bar0.write32(kNvMaxwellSpeedoControl, 0);
  const uint32_t value = bar0.read32(kNvMaxwellSpeedoFuse);
  bar0.write32(kNvMaxwellSpeedoControl, 0x41);
  const NvMaxwellStatus s = nvmaxwell_check_read(value);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  *speedo = static_cast<int32_t>(value);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_volt_config(const vb::NvVbiosRom& rom, uint32_t voltage_table, const vb::NvVbiosDcbHeader* dcb,
                                      const vb::NvVbiosGpioTable* gpio, const vb::NvVbiosPciIds& ids, NvMaxwellVoltConfig* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  *out = NvMaxwellVoltConfig{};
  out->rom = &rom;
  const vb::NvVbiosTableStatus t = vb::parse_voltage_table(rom, voltage_table, &out->table);
  if (t == vb::NvVbiosTableStatus::Absent) return NvMaxwellStatus::NoFirmware;
  if (t != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  out->has_table = true;
  if (!dcb || !gpio) return NvMaxwellStatus::Ok;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    vb::NvVbiosGpioEntry entry;
    if (vb::find_gpio(rom, *dcb, *gpio, ids, vb::kGpioVid[bit], 0xff, &entry) != vb::NvVbiosTableStatus::Ok) continue;
    out->vid_present[bit] = true;
    out->vid[bit] = entry;
  }
  vb::NvVbiosGpioEntry pwm;
  out->pwm_gpio = vb::find_gpio(rom, *dcb, *gpio, ids, vb::kGpioVidPwm, 0xff, &pwm) == vb::NvVbiosTableStatus::Ok;
  return NvMaxwellStatus::Ok;
}

NvMaxwellVolt::NvMaxwellVolt(driver::IRegisterSpace& bar0, uint16_t chipset, const NvMaxwellVoltConfig& config)
    : bar0_(bar0), config_(config), gpio_(bar0, vb::gpio_generation(chipset)) {
  if (!config_.has_table || !config_.rom) return;
  if (vb::voltage_uses_pwm(config_.table, config_.pwm_gpio)) {
    mode_ = NvMaxwellVoltMode::Pwm;
    return;
  }
  mode_ = NvMaxwellVoltMode::Gpio;
  if (config_.table.pwm) {
    mismatch_ = true;   // a PWM table has no VID entries: GPIO mode can neither read nor set
    return;
  }
  // A VID GPIO on a line the GPIO block does not have cannot be driven: that bit is dropped like a missing GPIO, so that set() never
  // stops halfway through the lines.
  bool drivable[8] = {};
  for (uint32_t bit = 0; bit < 8; ++bit) drivable[bit] = config_.vid_present[bit] && config_.vid[bit].line < gpio_.line_count();
  usable_ = vb::usable_vid_mask(config_.table.vid_mask, drivable);
}

uint32_t NvMaxwellVolt::max_uv() const { return mode_ == NvMaxwellVoltMode::None ? 0 : config_.table.max_uv; }

NvMaxwellStatus NvMaxwellVolt::vid_voltage(uint8_t vid, uint32_t* uv) const {
  const vb::NvVbiosVoltageTable& t = config_.table;
  if (t.ranged) {
    if ((vid & ~t.vid_mask) != 0) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    const int64_t volts = int64_t{t.base_uv} + int64_t{t.step_uv} * vid;
    if (volts < 0 || volts > UINT32_MAX) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    *uv = static_cast<uint32_t>(volts);
    return NvMaxwellStatus::Ok;
  }
  for (uint32_t i = 0; i < t.entry_count; ++i) {
    uint32_t volts = 0;
    uint8_t id = 0;
    if (vb::read_voltage_entry(*config_.rom, t, i, &volts, &id) != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    if (id == vid) {
      *uv = volts;
      return NvMaxwellStatus::Ok;
    }
  }
  return NvMaxwellStatus::BadFirmware;
}

NvMaxwellStatus NvMaxwellVolt::get(uint32_t* uv) {
  if (!uv) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (mode_ == NvMaxwellVoltMode::Pwm) {
    const uint32_t period = bar0_.read32(vb::kPwmPeriodRegister);
    NvMaxwellStatus s = nvmaxwell_check_read(period);
    if (s == NvMaxwellStatus::Ok) s = nvmaxwell_check_read(bar0_.read32(vb::kPwmDutyRegister));
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
    if (!vb::pwm_get_voltage(bar0_, config_.table, uv)) [[unlikely]] return NvMaxwellStatus::Unsupported;
    return NvMaxwellStatus::Ok;
  }
  if (mode_ != NvMaxwellVoltMode::Gpio || usable_ == 0) [[unlikely]] return NvMaxwellStatus::Unsupported;
  uint8_t vid = 0;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    if ((usable_ & (1u << bit)) == 0) continue;
    bool state = false;
    if (gpio_.get(config_.vid[bit], &state) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    vid = static_cast<uint8_t>(vid | (state ? 1u << bit : 0u));
  }
  // The GPIO block answering all-ones (a lost device) senses every line high: check that the GPU still answers.
  if (nvmaxwell_is_dead(bar0_.read32(0x000000))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  return vid_voltage(vid, uv);
}

NvMaxwellStatus NvMaxwellVolt::set(uint32_t uv, uint32_t* actual) {
  if (!can_set()) [[unlikely]] return NvMaxwellStatus::Unsupported;
  const vb::NvVbiosVoltageTable& t = config_.table;
  if (mode_ == NvMaxwellVoltMode::Pwm) {
    uint32_t period = 0, duty = 0;
    const int64_t top = int64_t{t.base_uv} + t.range_uv;
    if (int64_t{uv} < t.base_uv || int64_t{uv} > top) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if (uv < t.min_uv || (t.max_uv != 0 && uv > t.max_uv)) [[unlikely]] return NvMaxwellStatus::BadArgument;
    if (!vb::pwm_period(t.pwm_hz, &period) || !vb::pwm_duty(t, period, uv, &duty)) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    if (!vb::pwm_set_voltage(bar0_, t, uv)) [[unlikely]] return NvMaxwellStatus::BadFirmware;
    if (actual) *actual = static_cast<uint32_t>(int64_t{t.base_uv} + static_cast<int64_t>(uint64_t{t.range_uv} * duty / period));
    if (nvmaxwell_is_dead(bar0_.read32(0x000000))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
    return NvMaxwellStatus::Ok;
  }
  uint8_t vid = 0;
  uint32_t chosen = 0;
  const vb::NvVbiosTableStatus c = vb::choose_vid(*config_.rom, t, usable_, uv, &vid, &chosen);
  if (c == vb::NvVbiosTableStatus::Absent) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (c != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    if ((usable_ & (1u << bit)) == 0) continue;
    if (gpio_.set(config_.vid[bit], (vid >> bit) & 1) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return NvMaxwellStatus::BadFirmware;
  }
  if (nvmaxwell_is_dead(bar0_.read32(0x000000))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  if (actual) *actual = chosen;
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
