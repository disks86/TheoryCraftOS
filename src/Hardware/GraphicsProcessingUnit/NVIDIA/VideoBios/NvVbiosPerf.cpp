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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

const char* table_status_name(NvVbiosTableStatus status) {
  switch (status) {
    case NvVbiosTableStatus::Ok: return "ok";
    case NvVbiosTableStatus::Absent: return "absent";
    case NvVbiosTableStatus::Truncated: return "runs past the image";
    case NvVbiosTableStatus::UnknownVersion: return "unknown version";
    case NvVbiosTableStatus::Invalid: return "invalid";
  }
  return "unknown";
}

// --- BIT 'P' -----------------------------------------------------------------------------------------------------------------------------

namespace {

// A pointer field of the 'P' token: 0 when beyond the token's length or unreadable.
uint32_t pointer_at(const NvVbiosBit& bit, const NvVbiosBitToken& token, uint32_t field) {
  uint32_t value = 0;
  return bit.read32(token, field, &value) ? value : 0;
}

}  // namespace

bool read_perf_pointers(const NvVbiosBit* bit, const NvVbiosBmp* bmp, NvVbiosPerfPointers* out) {
  NvVbiosPerfPointers p;
  NvVbiosBitToken token;
  if (bit && bit->find('P', &token) && (token.version == 1 || token.version == 2)) {
    p.token_version = token.version;
    p.perf = pointer_at(*bit, token, 0x00);
    if (token.version == 1) {
      p.timing = pointer_at(*bit, token, 0x04);
      p.thermal = pointer_at(*bit, token, 0x0c);
      p.voltage = pointer_at(*bit, token, 0x10);
    } else {
      p.rammap = pointer_at(*bit, token, 0x04);
      p.timing = pointer_at(*bit, token, 0x08);
      p.voltage = pointer_at(*bit, token, 0x0c);
      p.thermal = pointer_at(*bit, token, 0x10);
      p.vmap = pointer_at(*bit, token, 0x20);
      p.iccsense = pointer_at(*bit, token, 0x28);
      p.power_budget = pointer_at(*bit, token, 0x2c);
      p.boost = pointer_at(*bit, token, 0x30);
      p.cstep = pointer_at(*bit, token, 0x34);
      p.vpstate = pointer_at(*bit, token, 0x38);
      p.fan = pointer_at(*bit, token, 0x58);
      p.p0260 = pointer_at(*bit, token, 0x60);
    }
    *out = p;
    return true;
  }
  if (bmp && bmp->offset() != 0 && bmp->info().perf_table.present && bmp->info().perf_table.value != 0) {
    p.perf = bmp->info().perf_table.value;
    p.perf_is_bmp = true;
    *out = p;
    return true;
  }
  return false;
}

// --- Performance table -------------------------------------------------------------------------------------------------------------------

namespace {

bool perf_version_known(uint8_t version) {
  switch (version) {
    case 0x21: case 0x23: case 0x24: case 0x25: case 0x30: case 0x35: case 0x40: return true;
    default: return false;
  }
}

}  // namespace

NvVbiosTableStatus parse_perf_header(const NvVbiosRom& rom, uint32_t table, bool bmp_form, NvVbiosPerfHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosPerfHeader h;
  h.table = table;
  h.bmp_form = bmp_form;
  if (bmp_form) {
    // BMP order: +0 header length, +1 version, +2 entry count, +3 entry length; no sub-entries.
    if (!t.u8(0, &h.header_length) || !t.u8(1, &h.version) || !t.u8(2, &h.entry_count) || !t.u8(3, &h.entry_length)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    if (h.version < 0x12 || h.version > 0x14) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  } else {
    if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (!perf_version_known(h.version)) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
    bool ok = t.u8(1, &h.header_length);
    if (h.version == 0x40) {
      ok = ok && t.u8(5, &h.entry_count) && t.u8(2, &h.entry_length) && t.u8(4, &h.sub_count) && t.u8(3, &h.sub_size);
    } else {
      ok = ok && t.u8(2, &h.entry_count) && t.u8(3, &h.entry_length) && t.u8(4, &h.sub_count) && t.u8(5, &h.sub_size);
      if (ok && h.header_length > 6) {
        h.has_pwm_divisor = t.u16(6, &h.pwm_divisor);
        ok = h.has_pwm_divisor;
      }
    }
    if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_perf_entry(const NvVbiosRom& rom, const NvVbiosPerfHeader& h, uint32_t index, uint32_t chipset, NvVbiosPerfEntry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  EntryReader e(rom, at, h.entry_length);
  NvVbiosPerfEntry entry;
  entry.at = static_cast<uint32_t>(at);
  if (!e.u8(0, &entry.pstate)) [[unlikely]] return e.status();
  if (entry.pstate == 0xff) return NvVbiosTableStatus::Absent;
  uint16_t mhz = 0;
  switch (h.bmp_form ? 0x12 : h.version) {
    case 0x12: {   // BMP 0x12 - 0x14
      uint32_t core = 0, memory = 0;
      if (e.u32(0x01, &core)) entry.core_khz = core * 10;
      if (e.u32(0x05, &memory)) entry.memory_khz = memory * 20;
      entry.has_fan = e.u8(0x37, &entry.fan_duty);
      entry.has_voltage = h.entry_length > 0x38 && e.u8(0x38, &entry.voltage_id);
      break;
    }
    case 0x21: case 0x23: case 0x24: {
      entry.has_fan = e.u8(0x04, &entry.fan_duty);
      entry.has_voltage = e.u8(0x05, &entry.voltage_id);
      if (e.u16(0x06, &mhz)) entry.shader_khz = uint32_t{mhz} * 1000;
      int8_t delta = 0;
      if (entry.shader_khz != 0 && e.s8(0x08, &delta)) {
        const int64_t core = int64_t{entry.shader_khz} + int64_t{delta} * 1000;
        entry.core_khz = core > 0 ? static_cast<uint32_t>(core) : 0;
      }
      const uint32_t scale = (chipset == 0x49 || chipset == 0x4b) ? 1000 : 2000;
      if (e.u16(0x0b, &mhz)) entry.memory_khz = uint32_t{mhz} * scale;
      break;
    }
    case 0x25:
      entry.has_fan = e.u8(0x04, &entry.fan_duty);
      entry.has_voltage = e.u8(0x05, &entry.voltage_id);
      if (e.u16(0x06, &mhz)) entry.core_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x0a, &mhz)) entry.shader_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x0c, &mhz)) entry.memory_khz = uint32_t{mhz} * 1000;
      break;
    case 0x30: case 0x35:
      if (h.version == 0x30) (void)e.u16(0x02, &entry.script);
      entry.has_fan = e.u8(0x06, &entry.fan_duty);
      entry.has_voltage = e.u8(0x07, &entry.voltage_id);
      if (e.u16(0x08, &mhz)) entry.core_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x0a, &mhz)) entry.shader_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x0c, &mhz)) entry.memory_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x10, &mhz)) entry.vdec_khz = uint32_t{mhz} * 1000;
      if (e.u16(0x14, &mhz)) entry.display_khz = uint32_t{mhz} * 1000;
      break;
    case 0x40: {
      entry.has_voltage = e.u8(0x02, &entry.voltage_id);
      uint8_t pcie = 0;
      if (e.u8(0x0b, &pcie)) {
        constexpr NvVbiosPcieSpeed kSpeed[4] = {NvVbiosPcieSpeed::Gen2, NvVbiosPcieSpeed::Gen1, NvVbiosPcieSpeed::Gen3, NvVbiosPcieSpeed::Gen1};
        entry.pcie = kSpeed[pcie & 3];
      }
      uint32_t domains = h.sub_count;
      if (domains > NvVbiosPerfEntry::kMaxDomains) {
        domains = NvVbiosPerfEntry::kMaxDomains;
        entry.domains_truncated = true;
      }
      if (domains != 0 && h.sub_size < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
      for (uint32_t d = 0; d < domains; ++d) {
        uint16_t raw = 0;
        if (!rom.rd16(at + h.entry_length + uint64_t{d} * h.sub_size, &raw)) [[unlikely]] return NvVbiosTableStatus::Truncated;
        entry.domain_khz[d] = uint32_t{raw & 0x3fffu} * 1000;
      }
      entry.domain_count = static_cast<uint8_t>(domains);
      break;
    }
    default:
      return NvVbiosTableStatus::UnknownVersion;
  }
  if (e.truncated()) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *out = entry;
  return NvVbiosTableStatus::Ok;
}

// --- Clock step --------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_cstep_header(const NvVbiosRom& rom, uint32_t table, NvVbiosCstepHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosCstepHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.entry_count) || !t.u8(4, &h.extra_size) ||
      !t.u8(5, &h.extra_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.entry_length < 4 || (h.extra_count != 0 && h.extra_size < 5)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_cstep_entry(const NvVbiosRom& rom, const NvVbiosCstepHeader& h, uint32_t index, NvVbiosCstepEntry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.entry_length;
  uint16_t word = 0;
  NvVbiosCstepEntry entry;
  if (!rom.rd16(at, &word) || !rom.rd8(at + 3, &entry.highest_extra)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  entry.pstate = static_cast<uint8_t>((word >> 5) & 0x0f);
  *out = entry;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_cstep_entry(const NvVbiosRom& rom, const NvVbiosCstepHeader& h, uint8_t pstate, uint32_t* index, NvVbiosCstepEntry* out) {
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    NvVbiosCstepEntry entry;
    const NvVbiosTableStatus status = read_cstep_entry(rom, h, i, &entry);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (entry.pstate == pstate) {
      *index = i;
      *out = entry;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus read_cstep_extra(const NvVbiosRom& rom, const NvVbiosCstepHeader& h, uint32_t index, NvVbiosCstepExtra* out) {
  if (index >= h.extra_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{h.entry_count} * h.entry_length + uint64_t{index} * h.extra_size;
  uint16_t mhz = 0;
  NvVbiosCstepExtra extra;
  if (!rom.rd16(at, &mhz) || !rom.rd8(at + 4, &extra.voltage_id)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  extra.khz = uint32_t{mhz} * 1000;
  *out = extra;
  return NvVbiosTableStatus::Ok;
}

// --- Boost -------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_boost_header(const NvVbiosRom& rom, uint32_t table, NvVbiosBoostHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosBoostHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x11) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_size) || !t.u8(4, &h.sub_count) || !t.u8(5, &h.entry_count))
      [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.entry_length < 6 || (h.sub_count != 0 && h.sub_size < 6)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_boost_entry(const NvVbiosRom& rom, const NvVbiosBoostHeader& h, uint8_t pstate, NvVbiosBoostEntry* out) {
  const uint64_t stride = uint64_t{h.entry_length} + uint64_t{h.sub_count} * h.sub_size;
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    const uint64_t at = uint64_t{h.table} + h.header_length + i * stride;
    uint16_t word = 0, min = 0, max = 0;
    if (!rom.rd16(at, &word) || !rom.rd16(at + 2, &min) || !rom.rd16(at + 4, &max)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (((word >> 5) & 0x0f) != pstate) continue;
    out->at = static_cast<uint32_t>(at);
    out->pstate = pstate;
    out->min_khz = uint32_t{min} * 1000;
    out->max_khz = uint32_t{max} * 1000;
    return NvVbiosTableStatus::Ok;
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus find_boost_sub(const NvVbiosRom& rom, const NvVbiosBoostHeader& h, const NvVbiosBoostEntry& entry, uint8_t domain,
                                  NvVbiosBoostSub* out) {
  for (uint32_t i = 0; i < h.sub_count; ++i) {
    const uint64_t at = uint64_t{entry.at} + h.entry_length + uint64_t{i} * h.sub_size;
    NvVbiosBoostSub sub;
    uint16_t min = 0, max = 0;
    if (!rom.rd8(at, &sub.domain) || !rom.rd8(at + 1, &sub.percent) || !rom.rd16(at + 2, &min) || !rom.rd16(at + 4, &max)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    if (sub.domain != domain) continue;
    sub.min_khz = uint32_t{min} * 1000;
    sub.max_khz = uint32_t{max} * 1000;
    *out = sub;
    return NvVbiosTableStatus::Ok;
  }
  return NvVbiosTableStatus::Absent;
}

namespace {
uint32_t clamp_khz(uint32_t value, uint32_t low, uint32_t high) {
  value = value < low ? low : value;
  return value > high ? high : value;
}
}  // namespace

NvVbiosTableStatus boost_clamp(const NvVbiosRom& rom, const NvVbiosBoostHeader& h, uint8_t pstate, uint8_t domain, uint32_t khz, bool adjust,
                               uint32_t* out) {
  *out = khz;
  NvVbiosBoostEntry entry;
  NvVbiosTableStatus status = find_boost_entry(rom, h, pstate, &entry);
  if (status != NvVbiosTableStatus::Ok) return status;
  uint32_t value = clamp_khz(khz, entry.min_khz, entry.max_khz);
  NvVbiosBoostSub sub;
  status = find_boost_sub(rom, h, entry, domain, &sub);
  if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
  if (status == NvVbiosTableStatus::Ok) {
    if (adjust) value = static_cast<uint32_t>(uint64_t{value} * sub.percent / 100);
    value = clamp_khz(value, sub.min_khz, sub.max_khz);
  }
  *out = value;
  return NvVbiosTableStatus::Ok;
}

// --- Virtual P-states --------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_vpstate_header(const NvVbiosRom& rom, uint32_t table, NvVbiosVpstateHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosVpstateHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_length) || !t.u8(4, &h.sub_count) || !t.u8(5, &h.entry_count))
      [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.header_length > 0x0f && !t.u8(0x0f, &h.nouveau_base_index)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.header_length > 0x10 && !t.u8(0x10, &h.boost_index)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.header_length > 0x11 && !t.u8(0x11, &h.base_index)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.entry_count != 0 && h.stride() < 7) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_vpstate_entry(const NvVbiosRom& rom, const NvVbiosVpstateHeader& h, uint32_t index, NvVbiosVpstateEntry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  NvVbiosVpstateEntry entry;
  uint16_t mhz = 0;
  if (!rom.rd8(at, &entry.pstate) || !rom.rd16(at + 5, &mhz)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (entry.pstate == 0xff) return NvVbiosTableStatus::Absent;
  entry.graphics_khz = uint32_t{mhz} * 1000;
  *out = entry;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus vpstate_clock(const NvVbiosRom& rom, const NvVbiosVpstateHeader& h, uint8_t index, uint32_t* khz) {
  if (index == 0xff) return NvVbiosTableStatus::Absent;
  if (index >= h.entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosVpstateEntry entry;
  const NvVbiosTableStatus status = read_vpstate_entry(rom, h, index, &entry);
  if (status != NvVbiosTableStatus::Ok) return status;
  *khz = entry.graphics_khz;
  return NvVbiosTableStatus::Ok;
}

// --- Power budget ------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_power_budget(const NvVbiosRom& rom, uint32_t table, NvVbiosPowerBudgetHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosPowerBudgetHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x20 && h.version != 0x30) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.entry_count) ||
      !t.u8(h.version == 0x20 ? 0x09 : 0x0a, &h.cap_index)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.entry_length < 0x0e) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_power_budget_entry(const NvVbiosRom& rom, const NvVbiosPowerBudgetHeader& h, uint32_t index, NvVbiosPowerBudgetEntry* out) {
  if (index >= h.entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.entry_length;
  NvVbiosPowerBudgetEntry entry;
  if (!rom.rd32(at + 0x02, &entry.min_uw) || !rom.rd32(at + 0x06, &entry.average_uw) || !rom.rd32(at + 0x0a, &entry.max_uw)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  *out = entry;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus power_budget_cap(const NvVbiosRom& rom, const NvVbiosPowerBudgetHeader& h, NvVbiosPowerBudgetEntry* out) {
  if (h.cap_index == 0xff) return NvVbiosTableStatus::Absent;
  return read_power_budget_entry(rom, h, h.cap_index, out);
}

// --- Current sensors ---------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_iccsense_header(const NvVbiosRom& rom, uint32_t table, NvVbiosIccsenseHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosIccsenseHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10 && h.version != 0x20) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.entry_count)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version == 0x20 && h.header_length >= 8) {
    if (!t.u32(4, &h.init_script)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    h.has_init_script = h.init_script != 0;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_iccsense_rail(const NvVbiosRom& rom, const NvVbiosIccsenseHeader& h, uint32_t index, NvVbiosIccsenseRail* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.entry_length;
  EntryReader e(rom, at, h.entry_length);
  NvVbiosIccsenseRail rail;
  rail.at = static_cast<uint32_t>(at);
  if (h.version == 0x10) {
    uint8_t flags = 0;
    if (!e.u8(1, &flags) || !e.u8(2, &rail.extdev)) [[unlikely]] return e.status();
    rail.mode = (flags & 0xf8) == 0xf8 ? 1 : 0;
    rail.resistors = static_cast<uint32_t>(at + 3);
  } else {
    if (!e.u8(0, &rail.mode) || !e.u8(1, &rail.extdev)) [[unlikely]] return e.status();
    rail.resistors = static_cast<uint32_t>(at + 5);
  }
  *out = rail;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus decode_iccsense_shunts(const NvVbiosRom& rom, const NvVbiosIccsenseHeader& h, uint8_t extdev_type, NvVbiosIccsenseRail* rail) {
  uint32_t shunts = 0;
  switch (extdev_type) {
    case kExtdevIna209: case kExtdevIna219: shunts = 1; break;
    case kExtdevIna3221: shunts = 3; break;
    default: return NvVbiosTableStatus::UnknownVersion;
  }
  // The shunts and the configuration word must lie within the entry.
  const uint64_t used = uint64_t{rail->resistors} - rail->at + 2 * shunts + 2;
  if (used > h.entry_length) [[unlikely]] return NvVbiosTableStatus::Invalid;
  for (uint32_t s = 0; s < shunts; ++s) {
    uint8_t mohm = 0, flags = 0;
    if (!rom.rd8(uint64_t{rail->resistors} + 2 * s, &mohm) || !rom.rd8(uint64_t{rail->resistors} + 2 * s + 1, &flags)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    rail->shunt[s].milliohm = mohm;
    rail->shunt[s].enabled = (flags & 0x40) == 0;
  }
  if (!rom.rd16(uint64_t{rail->resistors} + 2 * shunts, &rail->config)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  rail->shunt_count = static_cast<uint8_t>(shunts);
  return NvVbiosTableStatus::Ok;
}

bool current_sensor_registers(uint8_t extdev_type, uint32_t channel, NvVbiosCurrentSensorRegisters* out) {
  switch (extdev_type) {
    case kExtdevIna209:
      if (channel != 0) [[unlikely]] return false;
      *out = {3, 0, 4, 3, 40};
      return true;
    case kExtdevIna219:
      if (channel != 0) [[unlikely]] return false;
      *out = {1, 0, 2, 3, 40};
      return true;
    case kExtdevIna3221:
      if (channel > 2) [[unlikely]] return false;
      *out = {static_cast<uint8_t>(1 + 2 * channel), 3, static_cast<uint8_t>(2 + 2 * channel), 3, 320};
      return true;
    default:
      return false;
  }
}

bool current_sensor_power_uw(const NvVbiosCurrentSensorRegisters& r, uint16_t shunt_value, uint16_t bus_value, uint8_t milliohm, uint64_t* microwatts) {
  if (milliohm == 0) [[unlikely]] return false;
  const uint64_t vshunt = uint64_t{shunt_value} >> r.shunt_shift;
  const uint64_t vbus = uint64_t{bus_value} >> r.bus_shift;
  *microwatts = vbus * vshunt * r.lsb / milliohm;   // at most 2^16 * 2^16 * 320: no overflow
  return true;
}

// --- P0260 -------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_p0260(const NvVbiosRom& rom, uint32_t table, NvVbiosP0260Header* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosP0260Header h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_count) || !t.u8(3, &h.extra_count)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus apply_p0260(const NvVbiosRom& rom, const NvVbiosP0260Header& h, driver::IRegisterSpace& registers) {
  constexpr uint32_t kPairs = 5;
  constexpr uint32_t kControl[kPairs] = {0x419ed8, 0x419ad0, 0x419ae0, 0x419af0, 0x419af8};
  constexpr uint32_t kData[kPairs] = {0x419ee0, 0x419ad4, 0x419ae4, 0x419af4, 0x419afc};
  const uint32_t pairs = h.entry_count < kPairs ? h.entry_count : kPairs;
  const uint64_t entries = uint64_t{h.table} + h.header_length;
  const uint64_t extras = entries + uint64_t{h.entry_count} * 4;
  // Validate every value before the first write.
  uint32_t value = 0;
  for (uint32_t i = 0; i < pairs; ++i)
    if (!rom.rd32(entries + 4 * i, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  for (uint32_t x = 0; x < h.extra_count; ++x)
    if (!rom.rd32(extras + 4 * x, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  for (uint32_t i = 0; i < pairs; ++i) {
    (void)rom.rd32(entries + 4 * i, &value);
    registers.write32(kControl[i], value);
    for (uint32_t x = 0; x < h.extra_count; ++x) {
      (void)rom.rd32(extras + 4 * x, &value);
      registers.write32(kData[i], value);
    }
  }
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
