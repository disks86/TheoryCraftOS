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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVolt.hpp"

namespace hardware::nv_kepler {

namespace vb = nv_vbios;

namespace {

using S = NvKeplerStatus;
using T = vb::NvVbiosTableStatus;

}  // namespace

NvKeplerStatus nvk_volt_config(const NvKeplerVbios& vbios, const vb::NvVbiosPciIds& ids, NvKeplerVoltConfig* out) {
  *out = NvKeplerVoltConfig{};
  if (!vbios.loaded()) [[unlikely]] return S::NoFirmware;
  out->rom = &vbios.rom();
  const T parsed = vb::parse_voltage_table(vbios.rom(), vbios.perf_pointers().voltage, &out->table);
  if (parsed == T::Absent) [[unlikely]] return S::NoFirmware;
  if (parsed != T::Ok) [[unlikely]] return S::BadFirmware;
  // The VID and VID_PWM functions of the DCB GPIO table (none without one: GPIO mode then has no usable bit).
  const vb::NvVbiosDcb* dcb = vbios.dcb();
  const vb::NvVbiosGpioTable* gpio = vbios.gpio_table();
  if (dcb == nullptr || gpio == nullptr) return S::Ok;
  for (uint32_t i = 0; i < 8; ++i) {
    const T found = vb::find_gpio(vbios.rom(), dcb->header(), *gpio, ids, vb::kGpioVid[i], 0xff, &out->vid[i]);
    if (found != T::Ok && found != T::Absent) [[unlikely]] return S::BadFirmware;
    out->vid_present[i] = found == T::Ok;
  }
  vb::NvVbiosGpioEntry pwm;
  const T found = vb::find_gpio(vbios.rom(), dcb->header(), *gpio, ids, vb::kGpioVidPwm, 0xff, &pwm);
  if (found != T::Ok && found != T::Absent) [[unlikely]] return S::BadFirmware;
  out->pwm_gpio = found == T::Ok;
  return S::Ok;
}

NvKeplerVolt::NvKeplerVolt(driver::IRegisterSpace& bar0, const NvKeplerVoltConfig& config)
    : bar0_(bar0), config_(config), gpio_(bar0, vb::NvVbiosGpioGeneration::Gk104) {
  if (config_.rom == nullptr || config_.table.version == 0) return;
  // 15.2: PWM only with a PWM table and the VID_PWM line; a PWM table without it is a mismatch and falls back to GPIO mode.
  if (vb::voltage_uses_pwm(config_.table, config_.pwm_gpio)) {
    mode_ = NvKeplerVoltMode::Pwm;
    return;
  }
  mismatch_ = config_.table.pwm;
  mode_ = NvKeplerVoltMode::Gpio;
  // A PWM table has no VID map, so its fall-back GPIO mode can express nothing.
  usable_ = config_.table.pwm ? 0 : vb::usable_vid_mask(config_.table.vid_mask, config_.vid_present);
}

NvKeplerStatus NvKeplerVolt::get(uint32_t* uv) {
  if (mode_ == NvKeplerVoltMode::Pwm) {
    if (bar0_.read32(vb::kPwmPeriodRegister) == 0xffffffffu || bar0_.read32(vb::kPwmDutyRegister) == 0xffffffffu) [[unlikely]] {
      return S::DeviceLost;
    }
    return vb::pwm_get_voltage(bar0_, config_.table, uv) ? S::Ok : S::BadState;
  }
  if (mode_ != NvKeplerVoltMode::Gpio || usable_ == 0) [[unlikely]] return S::Unsupported;
  uint8_t vid = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if ((usable_ & (1u << i)) == 0) continue;
    bool state = false;
    if (gpio_.get(config_.vid[i], &state) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return S::BadState;
    if (bar0_.read32(vb::kGpioGf119Line + 4u * config_.vid[i].line) == 0xffffffffu) [[unlikely]] return S::DeviceLost;
    vid |= static_cast<uint8_t>(uint32_t{state} << i);
  }
  if (config_.table.ranged) {
    const int64_t volts = int64_t{config_.table.base_uv} + int64_t{config_.table.step_uv} * vid;
    if (volts < 0 || volts > 0xffffffffll) [[unlikely]] return S::BadState;
    *uv = static_cast<uint32_t>(volts);
    return S::Ok;
  }
  for (uint32_t i = 0; i < config_.table.entry_count; ++i) {
    uint32_t volts = 0;
    uint8_t id = 0;
    if (vb::read_voltage_entry(*config_.rom, config_.table, i, &volts, &id) != T::Ok) [[unlikely]] return S::BadFirmware;
    if (id == vid) {
      *uv = volts;
      return S::Ok;
    }
  }
  return S::BadState;   // a VID the map does not list
}

NvKeplerStatus NvKeplerVolt::set(uint32_t uv, uint32_t* actual) {
  if (mode_ == NvKeplerVoltMode::Pwm) {
    const vb::NvVbiosVoltageTable& t = config_.table;
    const uint64_t base = t.base_uv < 0 ? 0 : static_cast<uint64_t>(t.base_uv);
    if (uv < base || uv > base + t.range_uv) [[unlikely]] return S::BadArgument;
    if (!vb::pwm_set_voltage(bar0_, t, uv)) [[unlikely]] return S::BadArgument;
    if (actual) *actual = uv;
    return S::Ok;
  }
  if (mode_ != NvKeplerVoltMode::Gpio || usable_ == 0) [[unlikely]] return S::Unsupported;
  uint8_t vid = 0;
  uint32_t volts = 0;
  const T chosen = vb::choose_vid(*config_.rom, config_.table, usable_, uv, &vid, &volts);
  if (chosen == T::Absent) [[unlikely]] return S::BadArgument;
  if (chosen != T::Ok) [[unlikely]] return S::BadFirmware;
  // Every line checked before the first is driven, so a bad entry leaves the VID as it was.
  for (uint32_t i = 0; i < 8; ++i) {
    if ((usable_ & (1u << i)) != 0 && config_.vid[i].line >= gpio_.line_count()) [[unlikely]] return S::BadState;
  }
  for (uint32_t i = 0; i < 8; ++i) {
    if ((usable_ & (1u << i)) == 0) continue;
    if (gpio_.set(config_.vid[i], ((vid >> i) & 1u) != 0) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return S::BadState;
  }
  if (actual) *actual = volts;
  return S::Ok;
}

}  // namespace hardware::nv_kepler
