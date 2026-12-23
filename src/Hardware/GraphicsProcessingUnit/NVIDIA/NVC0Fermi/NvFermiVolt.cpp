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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVolt.hpp"

namespace hardware::nv_fermi {

namespace vb = nv_vbios;

NvFermiVidLines nvf_volt_lines(ArrayView<const vb::NvVbiosGpioEntry> gpio_entries) {
  NvFermiVidLines lines;
  for (const vb::NvVbiosGpioEntry& e : gpio_entries) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      if (!lines.present[bit] && e.function == vb::kGpioVid[bit]) {
        lines.entry[bit] = e;
        lines.present[bit] = true;
      }
    }
  }
  return lines;
}

uint8_t nvf_volt_usable_mask(const vb::NvVbiosVoltageTable& table, const NvFermiVidLines& lines) {
  return vb::usable_vid_mask(table.vid_mask, lines.present);
}

NvFermiStatus nvf_volt_set_vid(vb::NvVbiosGpio& gpio, const vb::NvVbiosVoltageTable& table, const NvFermiVidLines& lines, uint8_t vid) {
  const uint8_t usable = nvf_volt_usable_mask(table, lines);
  if (table.pwm || usable == 0) [[unlikely]] return NvFermiStatus::Unsupported;
  if ((vid & ~usable) != 0) [[unlikely]] return NvFermiStatus::BadArgument;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    if ((usable & (1u << bit)) == 0) continue;
    if (gpio.set(lines.entry[bit], ((vid >> bit) & 1u) != 0) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
  }
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_volt_get_vid(vb::NvVbiosGpio& gpio, const vb::NvVbiosVoltageTable& table, const NvFermiVidLines& lines, uint8_t* vid) {
  *vid = 0;
  const uint8_t usable = nvf_volt_usable_mask(table, lines);
  if (table.pwm || usable == 0) [[unlikely]] return NvFermiStatus::Unsupported;
  uint8_t value = 0;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    if ((usable & (1u << bit)) == 0) continue;
    bool state = false;
    if (gpio.get(lines.entry[bit], &state) != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
    value = static_cast<uint8_t>(value | uint32_t{state} << bit);
  }
  *vid = value;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_volt_of_vid(const vb::NvVbiosRom& rom, const vb::NvVbiosVoltageTable& table, uint8_t vid, uint32_t* uv) {
  *uv = 0;
  if (table.pwm) [[unlikely]] return NvFermiStatus::Unsupported;
  if (table.ranged) {
    const int64_t volts = int64_t{table.base_uv} + int64_t{table.step_uv} * vid;
    if ((vid & ~uint32_t{table.vid_mask}) != 0 || volts < 0 || volts > UINT32_MAX) [[unlikely]] return NvFermiStatus::DeviceError;
    *uv = static_cast<uint32_t>(volts);
    return NvFermiStatus::Ok;
  }
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    uint32_t volts = 0;
    uint8_t id = 0;
    if (vb::read_voltage_entry(rom, table, i, &volts, &id) != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
    if (id == vid) {
      *uv = volts;
      return NvFermiStatus::Ok;
    }
  }
  return NvFermiStatus::DeviceError;   // the lines select a VID the table does not list
}

NvFermiStatus nvf_volt_set(const vb::NvVbiosRom& rom, const vb::NvVbiosVoltageTable& table, vb::NvVbiosGpio& gpio, const NvFermiVidLines& lines,
                           uint32_t request_uv, uint8_t* vid, uint32_t* uv) {
  *vid = 0;
  *uv = 0;
  const uint8_t usable = nvf_volt_usable_mask(table, lines);
  if (table.pwm || usable == 0) [[unlikely]] return NvFermiStatus::Unsupported;
  uint8_t chosen = 0;
  uint32_t volts = 0;
  const vb::NvVbiosTableStatus status = vb::choose_vid(rom, table, usable, request_uv, &chosen, &volts);
  if (status == vb::NvVbiosTableStatus::Absent) [[unlikely]] return NvFermiStatus::BadArgument;
  if (status != vb::NvVbiosTableStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
  const NvFermiStatus set = nvf_volt_set_vid(gpio, table, lines, chosen);
  if (set != NvFermiStatus::Ok) [[unlikely]] return set;
  *vid = chosen;
  *uv = volts;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_volt_get(const vb::NvVbiosRom& rom, const vb::NvVbiosVoltageTable& table, vb::NvVbiosGpio& gpio, const NvFermiVidLines& lines,
                           uint32_t* uv) {
  *uv = 0;
  uint8_t vid = 0;
  const NvFermiStatus status = nvf_volt_get_vid(gpio, table, lines, &vid);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  return nvf_volt_of_vid(rom, table, vid, uv);
}

}  // namespace hardware::nv_fermi
