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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"

namespace hardware {
namespace nv_vbios {

NvVbiosGpioGeneration gpio_generation(uint16_t chipset) {
  if (chipset < 0x10) return NvVbiosGpioGeneration::None;
  if (chipset < 0x50) return NvVbiosGpioGeneration::Nv10;
  if (chipset >= 0x60 && chipset < 0x70) return NvVbiosGpioGeneration::Nv10;   // C61, C67, C68, C73 IGPs (NV4x family)
  if (chipset < 0x94) return NvVbiosGpioGeneration::Nv50;
  if (chipset < 0xd9) return NvVbiosGpioGeneration::G94;
  if (chipset < 0xe0) return NvVbiosGpioGeneration::Gf119;
  if (chipset < 0x172) return NvVbiosGpioGeneration::Gk104;
  return NvVbiosGpioGeneration::Ga102;
}

uint32_t NvVbiosGpio::line_count() const {
  switch (generation_) {
    case NvVbiosGpioGeneration::None: return 0;
    case NvVbiosGpioGeneration::Nv10: return 14;
    default: return 32;
  }
}

uint32_t NvVbiosGpio::interrupt_line_count() const {
  switch (generation_) {
    case NvVbiosGpioGeneration::None: return 0;
    case NvVbiosGpioGeneration::Nv10:
    case NvVbiosGpioGeneration::Nv50: return 16;
    default: return 32;
  }
}

NvVbiosGpioStatus NvVbiosGpio::drive(uint8_t line, bool input, bool out) {
  if (!line_valid(line)) [[unlikely]] return generation_ == NvVbiosGpioGeneration::None ? NvVbiosGpioStatus::Unsupported
                                                                                        : NvVbiosGpioStatus::BadLine;
  const uint32_t d = input ? 1 : 0, o = out ? 1 : 0;
  switch (generation_) {
    case NvVbiosGpioGeneration::Nv10: {
      if (line < 2) {
        const uint32_t shift = 16u * line;
        bar0_.update32(kGpioNv10Lines01, 0x11u << shift, (d << 4 | o) << shift);
      } else {
        const bool low = line < 10;
        const uint32_t shift = 4u * (line - (low ? 2u : 10u));
        bar0_.update32(low ? kGpioNv10Lines29 : kGpioNv10Lines1013, 0x3u << shift, (d << 1 | o) << shift);
      }
      return NvVbiosGpioStatus::Ok;
    }
    case NvVbiosGpioGeneration::Nv50:
    case NvVbiosGpioGeneration::G94: {
      const uint32_t shift = 4u * (line & 7);
      bar0_.update32(kGpioNv50Drive[line >> 3], 0x3u << shift, ((d ^ 1) << 1 | o) << shift);
      return NvVbiosGpioStatus::Ok;
    }
    default:
      bar0_.update32(line_register(line), 0x3000, (d ^ 1) << 13 | o << 12);
      bar0_.set_bits32(kGpioGf119Latch, 0x1);
      return NvVbiosGpioStatus::Ok;
  }
}

NvVbiosGpioStatus NvVbiosGpio::sense(uint8_t line, bool* level) {
  *level = false;
  if (!line_valid(line)) [[unlikely]] return generation_ == NvVbiosGpioGeneration::None ? NvVbiosGpioStatus::Unsupported
                                                                                        : NvVbiosGpioStatus::BadLine;
  switch (generation_) {
    case NvVbiosGpioGeneration::Nv10:
      if (line < 2) {
        *level = ((bar0_.read32(kGpioNv10Lines01) >> (16u * line)) & 0x100) != 0;
      } else {
        const bool low = line < 10;
        const uint32_t shift = 4u * (line - (low ? 2u : 10u));
        *level = ((bar0_.read32(low ? kGpioNv10Lines29 : kGpioNv10Lines1013) >> shift) & 0x4) != 0;
      }
      return NvVbiosGpioStatus::Ok;
    case NvVbiosGpioGeneration::Nv50:
    case NvVbiosGpioGeneration::G94:
      *level = ((bar0_.read32(kGpioNv50Drive[line >> 3]) >> (4u * (line & 7))) & 0x4) != 0;
      return NvVbiosGpioStatus::Ok;
    default:
      *level = (bar0_.read32(line_register(line)) & 0x4000) != 0;
      return NvVbiosGpioStatus::Ok;
  }
}

NvVbiosGpioStatus NvVbiosGpio::set(const NvVbiosGpioEntry& entry, bool state) {
  const uint8_t log = entry.log[state ? 1 : 0];
  return drive(entry.line, (log & 0x02) != 0, (log & 0x01) != 0);
}

NvVbiosGpioStatus NvVbiosGpio::get(const NvVbiosGpioEntry& entry, bool* state) {
  *state = false;
  bool level = false;
  const NvVbiosGpioStatus s = sense(entry.line, &level);
  if (s != NvVbiosGpioStatus::Ok) [[unlikely]] return s;
  *state = level == ((entry.log[1] & 1) != 0);
  return NvVbiosGpioStatus::Ok;
}

bool NvVbiosGpio::interrupt_bank(uint32_t bank, uint32_t* status, uint32_t* enable) const {
  switch (generation_) {
    case NvVbiosGpioGeneration::Nv10:
      if (bank != 0) return false;
      *status = kGpioNv10IrqStatus;
      *enable = kGpioNv10IrqEnable;
      return true;
    case NvVbiosGpioGeneration::Nv50:
      if (bank != 0) return false;
      *status = kGpioNv50IrqStatus;
      *enable = kGpioNv50IrqEnable;
      return true;
    case NvVbiosGpioGeneration::G94:
    case NvVbiosGpioGeneration::Gf119:
      if (bank > 1) return false;
      *status = bank == 0 ? kGpioNv50IrqStatus : kGpioG94IrqStatusHigh;
      *enable = bank == 0 ? kGpioNv50IrqEnable : kGpioG94IrqEnableHigh;
      return true;
    case NvVbiosGpioGeneration::Gk104:
      if (bank > 1) return false;
      *status = kGpioGk104IrqStatus[bank];
      *enable = kGpioGk104IrqEnable[bank];
      return true;
    case NvVbiosGpioGeneration::Ga102:
      if (bank > 1) return false;
      *status = kGpioGa102IrqStatus[bank];
      *enable = kGpioGa102IrqEnable[bank];
      return true;
    case NvVbiosGpioGeneration::None:
      return false;
  }
  return false;
}

NvVbiosGpioStatus NvVbiosGpio::set_interrupt(uint8_t line, bool went_high, bool went_low) {
  if (generation_ == NvVbiosGpioGeneration::None) [[unlikely]] return NvVbiosGpioStatus::Unsupported;
  uint32_t status = 0, enable = 0;
  if (line >= interrupt_line_count() || !interrupt_bank(line >> 4, &status, &enable)) [[unlikely]] return NvVbiosGpioStatus::BadLine;
  const uint32_t high = 1u << (line & 15), low = 1u << (16 + (line & 15));
  bar0_.update32(enable, high | low, (went_high ? high : 0) | (went_low ? low : 0));
  return NvVbiosGpioStatus::Ok;
}

void NvVbiosGpio::acknowledge(uint32_t* went_high, uint32_t* went_low) {
  *went_high = 0;
  *went_low = 0;
  for (uint32_t bank = 0; bank < 2; ++bank) {
    uint32_t status_reg = 0, enable_reg = 0;
    if (!interrupt_bank(bank, &status_reg, &enable_reg)) break;
    const uint32_t status = bar0_.read32(status_reg);
    const uint32_t pending = status & bar0_.read32(enable_reg);
    bar0_.write32(status_reg, status);
    *went_high |= (pending & 0xffff) << (16 * bank);
    *went_low |= (pending >> 16) << (16 * bank);
  }
}

NvVbiosGpioStatus NvVbiosGpio::reset_entry(uint8_t table_version, const NvVbiosGpioEntry& entry) {
  if (entry.unused()) return NvVbiosGpioStatus::Ok;
  const bool nv50_form = table_version == 0x40 &&
                         (generation_ == NvVbiosGpioGeneration::Nv50 || generation_ == NvVbiosGpioGeneration::G94);
  const bool gf119_form = table_version == 0x41 && generation_ >= NvVbiosGpioGeneration::Gf119;
  if (!nv50_form && !gf119_form) [[unlikely]] return NvVbiosGpioStatus::Unsupported;
  const NvVbiosGpioStatus s = set(entry, entry.default_state);
  if (s != NvVbiosGpioStatus::Ok) [[unlikely]] return s;
  if (nv50_form) {
    const uint32_t shift = entry.line & 15u;
    const uint32_t value = (uint32_t{entry.unk1 & 1u} << 16 | (entry.unk0 & 1u)) << shift;
    bar0_.update32(kGpioNv50Reset[entry.line >> 4], 0x00010001u << shift, value);
    return NvVbiosGpioStatus::Ok;
  }
  bar0_.update32(line_register(entry.line), 0xff, entry.unk0);
  if (entry.unk1 != 0) bar0_.update32(kGpioGf119Input + 4u * (entry.unk1 - 1u), 0xff, entry.line);
  return NvVbiosGpioStatus::Ok;
}

NvVbiosGpioStatus NvVbiosGpio::reset(const NvVbiosRom& rom, const NvVbiosGpioTable& table) {
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosGpioEntry entry;
    const NvVbiosTableStatus t = read_gpio_entry(rom, table, static_cast<uint8_t>(i), &entry);
    if (t == NvVbiosTableStatus::Truncated) [[unlikely]] return NvVbiosGpioStatus::Truncated;
    if (t != NvVbiosTableStatus::Ok) continue;
    const NvVbiosGpioStatus s = reset_entry(table.version, entry);
    if (s != NvVbiosGpioStatus::Ok) [[unlikely]] return s;
  }
  return NvVbiosGpioStatus::Ok;
}

NvVbiosGpioStatus connector_hotplug_line(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table,
                                         const NvVbiosPciIds& ids, const NvVbiosConnector& connector, NvVbiosGpioEntry* out) {
  *out = NvVbiosGpioEntry{};
  if (connector.hotplug_function == 0) return NvVbiosGpioStatus::Absent;
  const NvVbiosTableStatus s = find_gpio(rom, dcb, table, ids, connector.hotplug_function, 0xff, out);
  if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return NvVbiosGpioStatus::Truncated;
  return s == NvVbiosTableStatus::Ok ? NvVbiosGpioStatus::Ok : NvVbiosGpioStatus::Absent;
}

NvVbiosGpioStatus check_auxiliary_power(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table,
                                        const NvVbiosPciIds& ids, NvVbiosGpio& gpio, bool* missing) {
  *missing = false;
  bool any = false;
  constexpr uint8_t kFunctions[3] = {kGpioPowerEvent, kGpioPowerAlert, kGpioExternalPowerLow};
  for (uint8_t function : kFunctions) {
    NvVbiosGpioEntry entry;
    const NvVbiosTableStatus t = find_gpio(rom, dcb, table, ids, function, 0xff, &entry);
    if (t == NvVbiosTableStatus::Truncated) [[unlikely]] return NvVbiosGpioStatus::Truncated;
    if (t != NvVbiosTableStatus::Ok) continue;
    any = true;
    bool asserted = false;
    const NvVbiosGpioStatus s = gpio.get(entry, &asserted);
    if (s != NvVbiosGpioStatus::Ok) [[unlikely]] return s;
    *missing = *missing || asserted;
  }
  return any ? NvVbiosGpioStatus::Ok : NvVbiosGpioStatus::Absent;
}

}  // namespace nv_vbios
}  // namespace hardware
