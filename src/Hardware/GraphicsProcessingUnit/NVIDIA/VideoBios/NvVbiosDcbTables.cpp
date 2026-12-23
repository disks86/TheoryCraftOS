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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

inline uint32_t bits(uint32_t value, uint32_t low, uint32_t count) { return (value >> low) & ((1u << count) - 1); }

// The common four-byte header: version, header length, entry count, entry length.
[[nodiscard]] NvVbiosTableStatus read_simple_header(const NvVbiosRom& rom, uint32_t address, NvVbiosSimpleTable* out) {
  NvVbiosSimpleTable t;
  t.address = address;
  if (!rom.rd8(address, &t.version) || !rom.rd8(address + 1, &t.header_length) || !rom.rd8(address + 2, &t.entry_count) ||
      !rom.rd8(address + 3, &t.entry_length)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.header_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

uint64_t entry_address(uint32_t table, uint8_t header_length, uint8_t entry_length, uint8_t index) {
  return uint64_t{table} + header_length + uint64_t{index} * entry_length;
}

}  // namespace

// --- GPIO table --------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_gpio_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosGpioTable* out) {
  *out = NvVbiosGpioTable{};
  if (dcb.gpio_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosGpioTable t;
  t.address = dcb.gpio_table;
  if (!rom.rd8(t.address, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (t.version > 0x41) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (t.version < 0x30) {
    t.header_length = 3;
    if (!rom.rd8(t.address + 2, &t.entry_count) || !rom.rd8(t.address + 1, &t.entry_length)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
  } else if (!rom.rd8(t.address + 1, &t.header_length) || !rom.rd8(t.address + 2, &t.entry_count) ||
             !rom.rd8(t.address + 3, &t.entry_length)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  const uint8_t width = t.version < 0x40 ? 2 : (t.version == 0x40 ? 4 : 5);
  if (t.entry_length < width || (t.version >= 0x30 && t.header_length < 4)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (t.version >= 0x40 && t.header_length >= 6 && !rom.rd16(t.address + 4, &t.xpio_master)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

void decode_gpio_entry(uint8_t version, uint32_t raw, uint8_t extra, NvVbiosGpioEntry* out) {
  NvVbiosGpioEntry e;
  e.index = out->index;
  e.raw = raw;
  e.extra = extra;
  if (version < 0x40) {
    e.line = static_cast<uint8_t>(bits(raw, 0, 5));
    e.function = static_cast<uint8_t>(bits(raw, 5, 6));
    e.log[0] = static_cast<uint8_t>(bits(raw, 11, 2));
    e.log[1] = static_cast<uint8_t>(bits(raw, 13, 2));
    e.param = bits(raw, 15, 1) != 0;
  } else if (version == 0x40) {
    e.line = static_cast<uint8_t>(bits(raw, 0, 5));
    e.function = static_cast<uint8_t>(bits(raw, 8, 8));
    e.log[0] = static_cast<uint8_t>(bits(raw, 27, 2));
    e.log[1] = static_cast<uint8_t>(bits(raw, 29, 2));
    e.param = bits(raw, 31, 1) != 0;
    e.default_state = bits(raw, 24, 1) != 0;
    e.unk0 = static_cast<uint8_t>(bits(raw, 25, 1));
    e.unk1 = static_cast<uint8_t>(bits(raw, 26, 1));
  } else {
    e.line = static_cast<uint8_t>(bits(raw, 0, 6));
    e.lock_pin_io = bits(raw, 6, 1) != 0;
    e.default_state = bits(raw, 7, 1) != 0;
    e.function = static_cast<uint8_t>(bits(raw, 8, 8));
    e.unk0 = static_cast<uint8_t>(bits(raw, 16, 8));
    e.unk1 = static_cast<uint8_t>(bits(raw, 24, 5));
    e.gsync = bits(raw, 29, 1) != 0;
    e.param = bits(raw, 31, 1) != 0;
    e.lock_pin = static_cast<uint8_t>(bits(extra, 0, 4));
    e.log[0] = static_cast<uint8_t>(bits(extra, 4, 2));
    e.log[1] = static_cast<uint8_t>(bits(extra, 6, 2));
  }
  *out = e;
}

NvVbiosTableStatus read_gpio_entry(const NvVbiosRom& rom, const NvVbiosGpioTable& table, uint8_t index, NvVbiosGpioEntry* out) {
  *out = NvVbiosGpioEntry{};
  if (table.address == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = entry_address(table.address, table.header_length, table.entry_length, index);
  uint32_t raw = 0;
  uint8_t extra = 0;
  if (table.version < 0x40) {
    uint16_t word = 0;
    if (!rom.rd16(at, &word)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    raw = word;
  } else if (!rom.rd32(at, &raw) || (table.version >= 0x41 && !rom.rd8(at + 4, &extra))) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  out->index = index;
  decode_gpio_entry(table.version, raw, extra, out);
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_gpio(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, const NvVbiosGpioTable& table, const NvVbiosPciIds& ids,
                             uint8_t function, uint8_t line, NvVbiosGpioEntry* out) {
  *out = NvVbiosGpioEntry{};
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosGpioEntry e;
    const NvVbiosTableStatus s = read_gpio_entry(rom, table, static_cast<uint8_t>(i), &e);
    if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
    if (e.function == function && function != kGpioUnused && (line == 0xff || e.line == line)) {
      *out = e;
      return NvVbiosTableStatus::Ok;
    }
  }
  if (function != kGpioTvDac0) return NvVbiosTableStatus::Absent;
  NvVbiosGpioEntry e;
  e.function = kGpioTvDac0;
  bool active_low = false;
  if (dcb.version >= 0x22 && dcb.version < 0x30 && dcb.tv_dac_gpio_present) {
    e.line = dcb.tv_dac_gpio_line;
    active_low = dcb.tv_dac_gpio_active_low;
  } else if (ids.is(0x0189, 0x10de, 0x0010)) {
    e.line = 4;
  } else {
    return NvVbiosTableStatus::Absent;
  }
  if (line != 0xff && line != e.line) return NvVbiosTableStatus::Absent;
  e.index = 0xff;
  e.log[0] = active_low ? 1 : 0;
  e.log[1] = active_low ? 0 : 1;
  *out = e;
  return NvVbiosTableStatus::Ok;
}

// --- External GPIO (XPIO) tables ---------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_xpio_master(const NvVbiosRom& rom, const NvVbiosGpioTable& gpio, NvVbiosXpioMaster* out) {
  *out = NvVbiosXpioMaster{};
  if (gpio.version < 0x40 || gpio.xpio_master == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable h;
  const NvVbiosTableStatus s = read_simple_header(rom, gpio.xpio_master, &h);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (h.version != 0x40) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (h.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = {h.address, h.version, h.header_length, h.entry_count, h.entry_length};
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_xpio_table(const NvVbiosRom& rom, const NvVbiosXpioMaster& master, uint8_t index, NvVbiosXpioTable* out) {
  *out = NvVbiosXpioTable{};
  if (master.address == 0 || index >= master.entry_count) return NvVbiosTableStatus::Absent;
  uint16_t pointer = 0;
  if (!rom.rd16(entry_address(master.address, master.header_length, master.entry_length, index), &pointer)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (pointer == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable h;
  const NvVbiosTableStatus s = read_simple_header(rom, pointer, &h);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (h.version != 0x40) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (h.header_length < 7 || h.entry_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosXpioTable t;
  t.address = h.address;
  t.version = h.version;
  t.header_length = h.header_length;
  t.entry_count = h.entry_count;
  t.entry_length = h.entry_length;
  uint8_t flags = 0;
  if (!rom.rd8(t.address + 4, &t.type) || !rom.rd8(t.address + 5, &t.address8) || !rom.rd8(t.address + 6, &flags)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  t.interrupt = flags & 0x03;
  t.secondary_bus = (flags & 0x10) != 0;
  *out = t;
  return t.type == 0 ? NvVbiosTableStatus::Absent : NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_xpio_entry(const NvVbiosRom& rom, const NvVbiosXpioTable& table, uint8_t index, NvVbiosGpioEntry* out) {
  *out = NvVbiosGpioEntry{};
  if (table.address == 0 || table.type == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  uint32_t raw = 0;
  if (!rom.rd32(entry_address(table.address, table.header_length, table.entry_length, index), &raw)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  out->index = index;
  decode_gpio_entry(0x40, raw, 0, out);
  return out->function == 0 ? NvVbiosTableStatus::Absent : NvVbiosTableStatus::Ok;
}

// --- I2C (CCB) table ---------------------------------------------------------------------------------------------------------------------

uint32_t ccb_speed_khz(uint8_t code) {
  constexpr uint32_t kKhz[9] = {0, 100, 200, 400, 800, 1600, 3400, 60, 300};
  return code < 9 ? kKhz[code] : 0;
}

NvVbiosTableStatus parse_ccb_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosCcbTable* out) {
  *out = NvVbiosCcbTable{};
  out->dcb_version = dcb.version;
  if (dcb.i2c_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosCcbTable t;
  t.dcb_version = dcb.version;
  t.address = dcb.i2c_table;
  if (dcb.version < 0x30) {
    t.header_length = 0;
    t.entry_count = 16;
    t.entry_length = 4;
    *out = t;
    return NvVbiosTableStatus::Ok;
  }
  if (!rom.rd8(t.address, &t.version) || !rom.rd8(t.address + 1, &t.header_length) || !rom.rd8(t.address + 2, &t.entry_count) ||
      !rom.rd8(t.address + 3, &t.entry_length)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.entry_length < 4 || t.header_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (t.version >= 0x41) {
    if (t.header_length >= 6) {
      if (!rom.rd8(t.address + 4, &t.primary) || !rom.rd8(t.address + 5, &t.secondary)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    }
  } else if (t.header_length >= 5) {
    uint8_t defaults = 0;
    if (!rom.rd8(t.address + 4, &defaults)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    t.primary = defaults & 0x0f;
    t.secondary = defaults >> 4;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_ccb_entry(const NvVbiosRom& rom, const NvVbiosCcbTable& table, const NvVbiosBmp* bmp, uint8_t index,
                                  NvVbiosCcbEntry* out) {
  *out = NvVbiosCcbEntry{};
  NvVbiosCcbEntry e;
  e.index = index;
  if (table.address != 0 && index < table.entry_count) {
    if (!rom.rd32(entry_address(table.address, table.header_length, table.entry_length, index), &e.raw)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    const uint8_t b0 = static_cast<uint8_t>(e.raw), b1 = static_cast<uint8_t>(e.raw >> 8);
    if (table.version >= 0x41) {
      e.port = static_cast<uint8_t>(bits(e.raw, 0, 5));
      e.aux_port = static_cast<uint8_t>(bits(e.raw, 5, 5));
      e.speed = static_cast<uint8_t>(bits(e.raw, 28, 4));
      e.type = e.port == 0x1f && e.aux_port == 0x1f ? NvVbiosCcbType::Unused : NvVbiosCcbType::Pmgr;
      e.shared = e.port != 0x1f && e.aux_port != 0x1f;
    } else {
      uint8_t type = static_cast<uint8_t>(e.raw >> 24);
      if (table.version < 0x30) type &= 7;
      e.access_method = static_cast<uint8_t>(e.raw >> 24);
      e.speed = static_cast<uint8_t>(bits(e.raw, 4, 4));
      switch (type) {
        case 0:
          e.type = NvVbiosCcbType::Nv04BitBang;
          e.drive = b0;
          e.sense = b1;
          break;
        case 4:
          e.type = NvVbiosCcbType::Nv4eBitBang;
          e.nv4e_offset = b1;
          break;
        case 5:
        case 6:
          e.type = type == 5 ? NvVbiosCcbType::NvioBitBang : NvVbiosCcbType::NvioAux;
          e.port = b0 & 0x0f;
          e.shared = (b1 & 0x01) != 0;
          e.shared_port = (b1 >> 1) & 0x0f;
          break;
        default:
          e.type = NvVbiosCcbType::Unused;
          break;
      }
    }
  }
  if (e.type == NvVbiosCcbType::Unused && bmp != nullptr && index < 2) {
    const NvVbiosBmpInfo& info = bmp->info();
    const NvVbiosBmpField<uint8_t>& write = info.i2c_pair_write[index];
    const NvVbiosBmpField<uint8_t>& read = info.i2c_pair_read[index];
    e = NvVbiosCcbEntry{};
    e.index = index;
    e.type = NvVbiosCcbType::Nv04BitBang;
    e.from_bmp = true;
    e.drive = write.present ? write.value : (index == 0 ? 0x3f : 0x37);
    e.sense = read.present ? read.value : (index == 0 ? 0x3e : 0x36);
  }
  *out = e;
  return e.type == NvVbiosCcbType::Unused ? NvVbiosTableStatus::Absent : NvVbiosTableStatus::Ok;
}

// --- External device table ---------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_extdev_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosExtdevTable* out) {
  *out = NvVbiosExtdevTable{};
  if ((dcb.version != 0x30 && dcb.version != 0x40 && dcb.version != 0x41) || dcb.extdev_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable h;
  const NvVbiosTableStatus s = read_simple_header(rom, dcb.extdev_table, &h);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (h.entry_length < 3) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosExtdevTable t;
  t.address = h.address;
  t.version = h.version;
  t.header_length = h.header_length;
  t.entry_count = h.entry_count;
  t.entry_length = h.entry_length;
  if (t.version == 0x40 && t.header_length >= 5) {
    uint8_t flags = 0;
    if (!rom.rd8(t.address + 4, &flags)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    t.no_probe = (flags & 1) != 0;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_extdev_entry(const NvVbiosRom& rom, const NvVbiosExtdevTable& table, uint8_t index, NvVbiosExtdevEntry* out) {
  *out = NvVbiosExtdevEntry{};
  if (table.address == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = entry_address(table.address, table.header_length, table.entry_length, index);
  NvVbiosExtdevEntry e;
  e.index = index;
  uint8_t flags = 0;
  if (!rom.rd8(at, &e.type) || !rom.rd8(at + 1, &e.address8) || !rom.rd8(at + 2, &flags)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  e.secondary_bus = (flags & 0x10) != 0;
  if (table.entry_length >= 4) {
    uint32_t word = 0;
    if (!rom.rd32(at, &word)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    e.write_privilege = static_cast<uint8_t>(bits(word, 21, 3));
    e.read_privilege = static_cast<uint8_t>(bits(word, 24, 3));
  }
  *out = e;
  return e.type == kExtdevUnused ? NvVbiosTableStatus::Absent : NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_extdev(const NvVbiosRom& rom, const NvVbiosExtdevTable& table, uint8_t type, NvVbiosExtdevEntry* out) {
  *out = NvVbiosExtdevEntry{};
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosExtdevEntry e;
    const NvVbiosTableStatus s = read_extdev_entry(rom, table, static_cast<uint8_t>(i), &e);
    if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return s;
    if (s == NvVbiosTableStatus::Ok && e.type == type) {
      *out = e;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

// --- Spread spectrum ---------------------------------------------------------------------------------------------------------------------

uint32_t NvVbiosSpreadSpectrum::span_hundredths_percent() const {
  if (!valid || source != 3) return 0;
  const uint32_t one = uint32_t{deviation} * 5;   // 0.05 % = 5 hundredths of a percent
  return down_spread ? one : 2 * one;
}

NvVbiosTableStatus parse_spread_spectrum_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out) {
  *out = NvVbiosSimpleTable{};
  if (dcb.spread_spectrum_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable t;
  const NvVbiosTableStatus s = read_simple_header(rom, dcb.spread_spectrum_table, &t);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (t.version != 0x41) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (t.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_spread_spectrum(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t index, NvVbiosSpreadSpectrum* out) {
  *out = NvVbiosSpreadSpectrum{};
  if (table.address == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  uint16_t raw = 0;
  if (!rom.rd16(entry_address(table.address, table.header_length, table.entry_length, index), &raw)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  NvVbiosSpreadSpectrum e;
  e.index = index;
  e.valid = (raw & 1) != 0;
  e.source = static_cast<uint8_t>(bits(raw, 1, 2));
  e.dcb_index = static_cast<uint8_t>(bits(raw, 4, 4));
  e.deviation = static_cast<uint8_t>(bits(raw, 8, 6));
  e.down_spread = bits(raw, 14, 1) != 0;
  *out = e;
  return e.valid ? NvVbiosTableStatus::Ok : NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus find_spread_spectrum(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t dcb_index, NvVbiosSpreadSpectrum* out) {
  *out = NvVbiosSpreadSpectrum{};
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosSpreadSpectrum e;
    const NvVbiosTableStatus s = read_spread_spectrum(rom, table, static_cast<uint8_t>(i), &e);
    if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return s;
    if (s == NvVbiosTableStatus::Ok && e.dcb_index == dcb_index) {
      *out = e;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

// --- HDTV translation --------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_hdtv_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out) {
  *out = NvVbiosSimpleTable{};
  if (dcb.hdtv_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable t;
  const NvVbiosTableStatus s = read_simple_header(rom, dcb.hdtv_table, &t);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (t.version != 0) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (t.entry_length < 1) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus hdtv_standard(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t strap_state, uint8_t* out) {
  *out = 0;
  if (table.address == 0 || strap_state >= table.entry_count) return NvVbiosTableStatus::Absent;
  uint8_t raw = 0;
  if (!rom.rd8(entry_address(table.address, table.header_length, table.entry_length, strap_state), &raw)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  const uint8_t standard = raw & 0x0f;
  if (standard > 8) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = standard;
  return NvVbiosTableStatus::Ok;
}

// --- Switched outputs --------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_switched_outputs_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosSimpleTable* out) {
  *out = NvVbiosSimpleTable{};
  if (dcb.switched_outputs_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosSimpleTable t;
  const NvVbiosTableStatus s = read_simple_header(rom, dcb.switched_outputs_table, &t);
  if (s != NvVbiosTableStatus::Ok) [[unlikely]] return s;
  if (t.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (t.entry_length < 5) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_switched_output(const NvVbiosRom& rom, const NvVbiosSimpleTable& table, uint8_t index, NvVbiosSwitchedOutput* out) {
  *out = NvVbiosSwitchedOutput{};
  if (table.address == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = entry_address(table.address, table.header_length, table.entry_length, index);
  uint8_t b[5] = {};
  for (uint32_t i = 0; i < 5; ++i) {
    if (!rom.rd8(at + i, &b[i])) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  auto group = [](uint8_t v) {
    NvVbiosSwitchGpio g;
    g.external = (v & 0x01) != 0;
    g.gpio = static_cast<uint8_t>((v >> 1) & 0x1f);
    g.state = (v & 0x40) != 0;
    g.used = g.gpio != 0x1f;
    return g;
  };
  NvVbiosSwitchedOutput e;
  e.index = index;
  e.dcb_index = b[0] & 0x1f;
  e.select = group(b[1]);
  e.detect_switch = group(b[2]);
  e.detect_load = group(b[3]);
  e.ddc_switch = group(b[4]);
  *out = e;
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
