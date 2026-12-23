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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

using G = NvEvoGpioImpl;

uint32_t line_register(G impl, uint32_t line) { return impl == G::Ga102 ? gpio::ga102_line(line) : gpio::gf119_line(line); }

// NV10 (12.13.1): where line `line` lives, its shift, and whether it is a 16-bit field (lines 0 and 1) or a 4-bit one.
struct Nv10Field {
  uint32_t reg;
  uint32_t shift;
  bool wide;
};
Nv10Field nv10_field(uint32_t line) {
  if (line < 2) return {gpio::kNv10Lines01, line * 16u, true};
  if (line < 10) return {gpio::kNv10Lines2to9, (line - 2u) * 4u, false};
  return {gpio::kNv10Lines10to13, (line - 10u) * 4u, false};
}

}  // namespace

NvEvoGpio::NvEvoGpio(driver::IRegisterSpace& bar0, const NvEvoChip& chip, bool gsp_rm) : bar0_(bar0), impl_(chip.gpio), gsp_rm_(gsp_rm) {}

uint32_t NvEvoGpio::lines() const {
  switch (impl_) {
    case G::None: return 0;
    case G::Nv10: return 14;
    case G::Nv50: return 16;
    default: return 32;
  }
}

uint32_t NvEvoGpio::interrupt_lines() const {
  switch (impl_) {
    case G::None: return 0;
    case G::Nv10:
    case G::Nv50: return 16;
    default: return 32;
  }
}

NvEvoStatus NvEvoGpio::usable() const {
  if (impl_ == G::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_ && (impl_ == G::Gk104 || impl_ == G::Ga102)) [[unlikely]] return NvEvoStatus::GspOwned;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::drive(uint32_t line, bool input, bool value) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (line >= lines()) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t d = input ? 1u : 0u, out = value ? 1u : 0u;
  if (impl_ == G::Nv10) {
    // D is written as given (bit 4 or bit 1), out in bit 0 (12.13.1; the direction sense is an open question of VideoBios.md).
    const Nv10Field f = nv10_field(line);
    const uint32_t mask = f.wide ? 0x11u : 0x3u;
    const uint32_t field = f.wide ? (d << 4 | out) : (d << 1 | out);
    bar0_.update32(f.reg, mask << f.shift, field << f.shift);
    return NvEvoStatus::Ok;
  }
  if (impl_ == G::Nv50 || impl_ == G::G94) {
    const uint32_t shift = (line & 7u) * 4u;
    bar0_.update32(gpio::nv50_line_register(line), 0x3u << shift, ((d ^ 1u) << 1 | out) << shift);   // bit 1 = output enable = !D
    return NvEvoStatus::Ok;
  }
  bar0_.update32(line_register(impl_, line), 0x3000u, (d ^ 1u) << 13 | out << 12);
  bar0_.update32(gpio::kGf119Trigger, 1u, 1u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::sense(uint32_t line, bool& level) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (line >= lines()) [[unlikely]] return NvEvoStatus::BadArgument;
  uint32_t reg, bit;
  if (impl_ == G::Nv10) {
    const Nv10Field f = nv10_field(line);
    reg = f.reg;
    bit = f.shift + (f.wide ? 8u : 2u);
  } else if (impl_ == G::Nv50 || impl_ == G::G94) {
    reg = gpio::nv50_line_register(line);
    bit = (line & 7u) * 4u + 2u;
  } else {
    reg = line_register(impl_, line);
    bit = 14;
  }
  const uint32_t value = bar0_.read32(reg);
  if (value == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  level = (value >> bit) & 1u;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::find(const INvEvoBios& bios, uint8_t function, uint8_t line, NvEvoGpioEntry& out) {
  if (function == gpio_function::kUnused) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t count = bios.gpio_count();
  for (uint32_t i = 0; i < count; ++i) {
    NvEvoGpioEntry e;
    if (!bios.gpio_entry(i, e)) [[unlikely]] break;
    if (e.function == function && (line == kAnyLine || e.line == line)) {
      out = e;
      return NvEvoStatus::Ok;
    }
  }
  return NvEvoStatus::NotFound;
}

NvEvoStatus NvEvoGpio::set(const INvEvoBios& bios, uint8_t function, uint8_t line, bool on) {
  NvEvoGpioEntry e;
  if (const NvEvoStatus s = find(bios, function, line, e); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint8_t log = e.log[on ? 1 : 0];
  return drive(e.line, (log & 2u) != 0, (log & 1u) != 0);
}

NvEvoStatus NvEvoGpio::get(const INvEvoBios& bios, uint8_t function, uint8_t line, bool& on) {
  NvEvoGpioEntry e;
  if (const NvEvoStatus s = find(bios, function, line, e); s != NvEvoStatus::Ok) [[unlikely]] return s;
  bool level = false;
  if (const NvEvoStatus s = sense(e.line, level); s != NvEvoStatus::Ok) [[unlikely]] return s;
  on = level == ((e.log[1] & 1u) != 0);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::reset(const INvEvoBios& bios) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (impl_ == G::Nv10) [[unlikely]] return NvEvoStatus::Unsupported;   // no reset form is documented before NV50 (12.13.1)
  NvEvoStatus result = NvEvoStatus::Ok;
  const uint32_t count = bios.gpio_count();
  for (uint32_t i = 0; i < count; ++i) {
    NvEvoGpioEntry e;
    if (!bios.gpio_entry(i, e)) [[unlikely]] break;
    if (e.function == gpio_function::kUnused) continue;
    if (e.line >= lines()) [[unlikely]] {
      result = NvEvoStatus::BadArgument;
      continue;
    }
    const uint8_t log = e.log[e.default_on ? 1 : 0];
    if (const NvEvoStatus s = drive(e.line, (log & 2u) != 0, (log & 1u) != 0); s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (impl_ == G::Nv50 || impl_ == G::G94) {
      const uint32_t shift = e.line & 15u;
      const uint32_t value = (uint32_t(e.unk1 & 1u) << 16 | (e.unk0 & 1u)) << shift;
      bar0_.update32(e.line < 16 ? gpio::kNv50Special0 : gpio::kNv50Special1, 0x00010001u << shift, value);
      continue;
    }
    bar0_.update32(line_register(impl_, e.line), 0xffu, e.unk0);
    if (e.unk1 != 0) {
      const uint32_t k = e.unk1 - 1u;
      if (k >= gpio::kGf119SpecialInputs) [[unlikely]] {
        result = NvEvoStatus::BadArgument;   // a special input the block does not have (0xd740 has 24 entries)
        continue;
      }
      bar0_.update32(gpio::gf119_special_in(k), 0xffu, e.line);
    }
  }
  return result;
}

NvEvoStatus NvEvoGpio::power_missing(const INvEvoBios& bios, bool& missing) {
  missing = false;
  constexpr uint8_t kFunctions[3] = {gpio_function::kPowerEvent, gpio_function::kPowerAlert, gpio_function::kExternalPowerLow};
  for (const uint8_t function : kFunctions) {
    bool on = false;
    const NvEvoStatus s = get(bios, function, kAnyLine, on);
    if (s == NvEvoStatus::NotFound) continue;   // the board has no such sense line
    if (s != NvEvoStatus::Ok) [[unlikely]] return s;
    missing |= on;
  }
  return NvEvoStatus::Ok;
}

bool NvEvoGpio::bank(uint32_t index, Bank& out) const {
  switch (impl_) {
    case G::Nv10:
      if (index != 0) return false;
      out = {gpio::kNv10IntrStatus, gpio::kNv10IntrEnable};
      return true;
    case G::Nv50:
      if (index != 0) return false;
      out = {gpio::kNv50IntrStatus0, gpio::kNv50IntrEnable0};
      return true;
    case G::G94:
    case G::Gf119:   // "GF119: as G94" (VideoBios.md GPIO registers)
      if (index > 1) return false;
      out = index == 0 ? Bank{gpio::kNv50IntrStatus0, gpio::kNv50IntrEnable0} : Bank{gpio::kG94IntrStatus1, gpio::kG94IntrEnable1};
      return true;
    case G::Gk104:
      if (index > 1) return false;
      out = index == 0 ? Bank{gpio::kGk104IntrStatus0, gpio::kGk104IntrEnable0} : Bank{gpio::kGk104IntrStatus1, gpio::kGk104IntrEnable1};
      return true;
    case G::Ga102:
      if (index > 1) return false;
      out = index == 0 ? Bank{gpio::kGa102IntrStatus0, gpio::kGa102IntrEnable0} : Bank{gpio::kGa102IntrStatus1, gpio::kGa102IntrEnable1};
      return true;
    case G::None: return false;
  }
  return false;
}

NvEvoStatus NvEvoGpio::init_interrupts() {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  Bank b;
  for (uint32_t i = 0; bank(i, b); ++i) {
    bar0_.write32(b.enable, 0);
    const uint32_t status = bar0_.read32(b.status);
    if (status == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
    if (status != 0) bar0_.write32(b.status, status);
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::set_interrupt(uint32_t line, bool rising, bool falling, bool enable) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  Bank b;
  if (line >= interrupt_lines() || !bank(line / 16u, b)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t bit = line & 15u;
  const uint32_t mask = (rising ? 1u << bit : 0u) | (falling ? 0x10000u << bit : 0u);
  bar0_.update32(b.enable, mask, enable ? mask : 0u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoGpio::service_interrupt(NvEvoGpioEvents& out) {
  out = {};
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  Bank b;
  for (uint32_t i = 0; bank(i, b); ++i) {
    const uint32_t status = bar0_.read32(b.status);
    if (status == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
    if (status == 0) continue;
    const uint32_t pending = status & bar0_.read32(b.enable);
    bar0_.write32(b.status, status);
    out.rising |= (pending & 0xffffu) << (i * 16u);
    out.falling |= (pending >> 16) << (i * 16u);
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
