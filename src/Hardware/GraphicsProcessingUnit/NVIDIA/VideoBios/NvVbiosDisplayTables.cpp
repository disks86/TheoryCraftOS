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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint32_t kMaxClockEntries = 256;   // a clock-compare list ends at clock 0; the bound only stops a broken image
constexpr uint32_t kMaxLinkEntries = 4;      // one entry per DP link rate, no terminator

// The masks of the key's three fields: OR (3:0), link (7:6), heads (11:8).
constexpr uint16_t kKeyOr = 0x000f, kKeyLink = 0x00c0, kKeyHeads = 0x0f00;

bool shares(uint16_t mask, uint16_t hashm, uint16_t field) {
  const uint16_t want = hashm & field;
  return want == 0 || (mask & want) != 0;
}

NvVbiosTableStatus read_status(bool ok) { return ok ? NvVbiosTableStatus::Ok : NvVbiosTableStatus::Truncated; }

}  // namespace

bool display_key_matches(uint16_t type, uint16_t mask, uint16_t hasht, uint16_t hashm, NvVbiosKeyMatch rule) {
  if (type != hasht) return false;
  if (rule == NvVbiosKeyMatch::ModeSet) return (mask & hashm) == hashm;
  // Three cheap tests joined without branches (each is safe to evaluate whatever the others give).
  const bool or_ok = shares(mask, hashm, kKeyOr), link_ok = shares(mask, hashm, kKeyLink), heads_ok = shares(mask, hashm, kKeyHeads);
  return static_cast<bool>(static_cast<unsigned>(or_ok) & static_cast<unsigned>(link_ok) & static_cast<unsigned>(heads_ok));
}

// --- IED ---------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_ied_table(const NvVbiosRom& rom, uint32_t address, NvVbiosIedTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  NvVbiosIedTable t;
  t.address = address;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (t.version < 0x20 || t.version > 0x22) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!r.u8(1, &t.header_length) || !r.u8(2, &t.entry_length) || !r.u8(3, &t.entry_count) || !r.u8(4, &t.output_header_length))
      [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.header_length < 5 || t.entry_length < 2 || t.output_header_length < 0x0a) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_ied_output(const NvVbiosRom& rom, const NvVbiosIedTable& table, uint8_t index, NvVbiosIedOutput* out) {
  if (index >= table.entry_count) return NvVbiosTableStatus::Absent;
  uint16_t pointer = 0;
  if (!rom.rd16(uint64_t{table.address} + table.header_length + uint64_t{index} * table.entry_length, &pointer)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (pointer == 0) return NvVbiosTableStatus::Absent;   // a null entry is allowed
  NvVbiosIedOutput o;
  o.index = index;
  o.address = pointer;
  EntryReader e(rom, pointer, table.output_header_length);
  if (!e.u16(0, &o.type) || !e.u16(2, &o.mask) || !e.u8(4, &o.flags) || !e.u8(5, &o.config_count) || !e.u16(6, &o.script[0]) ||
      !e.u16(8, &o.script[1])) [[unlikely]] {
    return e.status();
  }
  if (table.output_header_length >= 0x0c && !e.u16(0x0a, &o.script[2])) [[unlikely]] return e.status();
  if (table.version == 0x20) o.mask |= kKeyLink;   // version 0x20 outputs match any link
  *out = o;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_ied_output(const NvVbiosRom& rom, const NvVbiosIedTable& table, uint16_t hasht, uint16_t hashm,
                                   NvVbiosKeyMatch rule, NvVbiosIedOutput* out) {
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosIedOutput o;
    const NvVbiosTableStatus status = read_ied_output(rom, table, static_cast<uint8_t>(i), &o);
    if (status == NvVbiosTableStatus::Absent) continue;
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (display_key_matches(o.type, o.mask, hasht, hashm, rule)) {
      *out = o;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus read_ied_config(const NvVbiosRom& rom, const NvVbiosIedTable& table, const NvVbiosIedOutput& output, uint8_t index,
                                   NvVbiosIedConfig* out) {
  if (index >= output.config_count) return NvVbiosTableStatus::Absent;
  NvVbiosIedConfig c;
  c.index = index;
  const TableReader r(rom, uint64_t{output.address} + table.output_header_length + uint64_t{index} * 6);
  if (!r.u8(0, &c.protocol) || !r.u8(1, &c.flags) || !r.u16(2, &c.clock_list[0]) || !r.u16(4, &c.clock_list[1])) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  *out = c;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_ied_config(const NvVbiosRom& rom, const NvVbiosIedTable& table, const NvVbiosIedOutput& output,
                                   uint8_t or_protocol, uint8_t wanted_flags, NvVbiosIedConfig* out) {
  for (uint32_t i = 0; i < output.config_count; ++i) {
    NvVbiosIedConfig c;
    const NvVbiosTableStatus status = read_ied_config(rom, table, output, static_cast<uint8_t>(i), &c);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if ((c.protocol == or_protocol || c.protocol == kIedProtocolAny) && c.flags == wanted_flags) {
      *out = c;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

uint8_t ied_wanted_flags(uint8_t link_mask, bool lvds_24bit) {
  return static_cast<uint8_t>((link_mask == 3 ? kIedConfigDualLink : 0) | (lvds_24bit ? kIedConfig24Bit : 0));
}

bool sor_control_register(uint16_t chipset, uint8_t sor, bool armed, uint32_t* address) {
  if (chip_is_pre_nv50(chipset) || sor >= 8) [[unlikely]] return false;
  if (chip_is_volta_or_later(chipset)) {
    *address = (armed ? 0x688300u : 0x680300u) + 0x20u * sor;
  } else if (chipset >= 0xd9) {
    *address = (armed ? 0x640200u : 0x660200u) + 0x20u * sor;
  } else if (chipset >= 0x94) {
    *address = (armed ? 0x610798u : 0x610794u) + 8u * sor;
  } else {
    *address = (armed ? 0x610b74u : 0x610b70u) + 8u * sor;
  }
  return true;
}

bool read_or_protocol(driver::IRegisterSpace& bar0, uint16_t chipset, uint8_t sor, bool armed, uint8_t* protocol) {
  uint32_t address = 0;
  if (!sor_control_register(chipset, sor, armed, &address)) [[unlikely]] return false;
  *protocol = static_cast<uint8_t>((bar0.read32(address) >> 8) & 0xf);
  return true;
}

NvVbiosTableStatus ied_clock_script(const NvVbiosRom& rom, uint16_t list, uint32_t sor_khz, uint16_t* script) {
  if (list == 0) return NvVbiosTableStatus::Absent;
  for (uint32_t i = 0; i < kMaxClockEntries; ++i) {
    uint16_t clock = 0, pointer = 0;
    if (!rom.rd16(uint64_t{list} + 4 * i, &clock) || !rom.rd16(uint64_t{list} + 4 * i + 2, &pointer)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    if (uint64_t{clock} * 10 < sor_khz) {
      if (pointer == 0) return NvVbiosTableStatus::Absent;
      *script = pointer;
      return NvVbiosTableStatus::Ok;
    }
    if (clock == 0) break;   // the terminator, and the SOR clock is 0 as well
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosIedStep ied_step(NvVbiosIedMoment moment) {
  NvVbiosIedStep step;
  switch (moment) {
    case NvVbiosIedMoment::AfterPost: step = {NvVbiosIedStep::Kind::Script, 0}; break;
    case NvVbiosIedMoment::Supervisor1: step = {NvVbiosIedStep::Kind::Script, 1}; break;
    case NvVbiosIedMoment::Supervisor2_0: step = {NvVbiosIedStep::Kind::Script, 2}; break;
    case NvVbiosIedMoment::Supervisor2_1: break;
    case NvVbiosIedMoment::Supervisor2_2: step = {NvVbiosIedStep::Kind::ClockList, 0}; break;
    case NvVbiosIedMoment::Supervisor3: step = {NvVbiosIedStep::Kind::ClockList, 1}; break;
  }
  return step;
}

bool ied_post_arguments(const NvVbiosDcbOutput& output, uint8_t* or_index, uint8_t* link_mask) {
  if (output.or_mask == 0) [[unlikely]] return false;
  *or_index = static_cast<uint8_t>(__builtin_ctz(output.or_mask));
  *link_mask = output.link;
  return true;
}

// --- DisplayPort -------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_dp_table(const NvVbiosRom& rom, uint32_t address, NvVbiosDpTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  NvVbiosDpTable t;
  t.address = address;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  switch (t.version) {
    case 0x20: case 0x21: case 0x30: case 0x40: case 0x41: case 0x42: break;
    default: return NvVbiosTableStatus::UnknownVersion;
  }
  if (!r.u8(1, &t.header_length) || !r.u8(2, &t.entry_length) || !r.u8(3, &t.entry_count) || !r.u8(4, &t.output_length)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.version < 0x40) {
    if (t.header_length < 6 || t.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!r.u8(5, &t.level_length)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  } else {
    if (t.header_length < 8 || t.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!r.u8(5, &t.level_tables) || !r.u8(6, &t.level_length) || !r.u8(7, &t.levels_per_table)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    if (t.header_length > 8) {
      if (!r.u8(8, &t.flags)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      t.has_flags = true;
    }
    if (t.version == 0x42 && t.header_length >= 11) {
      if (!r.u16(9, &t.regular_swing)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      t.has_regular_swing = true;
    }
    if (t.version == 0x42 && t.header_length >= 13) {
      if (!r.u16(11, &t.low_swing)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      t.has_low_swing = true;
    }
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_dp_output(const NvVbiosRom& rom, const NvVbiosDpTable& table, uint8_t index, NvVbiosDpOutput* out) {
  if (index >= table.entry_count) return NvVbiosTableStatus::Absent;
  uint16_t pointer = 0;
  if (!rom.rd16(uint64_t{table.address} + table.header_length + uint64_t{index} * table.entry_length, &pointer)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (pointer == 0) return NvVbiosTableStatus::Absent;
  NvVbiosDpOutput o;
  o.index = index;
  o.address = pointer;
  const TableReader r(rom, pointer);
  const uint8_t length = table.output_length;
  if (table.version < 0x40) {
    if (length < 0x0a) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!r.u16(0, &o.type) || !r.u16(2, &o.mask) || !r.u8(4, &o.level_count) || !r.u8(5, &o.flags) || !r.u16(6, &o.script[0]) ||
        !r.u16(8, &o.script[1])) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    // The length thresholds are the document's (section 12, the output-entry table).
    bool ok = true;
    if (length >= 0x0c) ok = ok && r.u16(0x0a, &o.link_list);
    if (length >= 0x0f) ok = ok && r.u16(0x0c, &o.script[2]) && r.u16(0x0e, &o.script[3]);
    if (length >= 0x11) ok = ok && r.u16(0x10, &o.script[4]);
    if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (table.version == 0x20) o.mask |= kKeyLink;
  } else {
    if (length < 0x09) [[unlikely]] return NvVbiosTableStatus::Invalid;
    uint32_t key = 0;
    if (!r.u32(0, &key) || !r.u8(4, &o.flags) || !r.u16(5, &o.script[0]) || !r.u16(7, &o.script[1])) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    o.type = static_cast<uint16_t>(key);
    o.mask = static_cast<uint16_t>(key >> 16);
    bool ok = true;
    if (length >= 0x0b) ok = ok && r.u16(0x09, &o.link_list);
    if (length >= 0x0d) ok = ok && r.u16(0x0b, &o.script[2]);
    if (length >= 0x0f) ok = ok && r.u16(0x0d, &o.script[3]);
    if (length >= 0x11) ok = ok && r.u16(0x0f, &o.script[4]);
    if (table.version == 0x42 || length >= 0x12) {
      ok = ok && r.u8(0x11, &o.selector);
      o.has_selector = ok;
    }
    if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  *out = o;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_dp_output(const NvVbiosRom& rom, const NvVbiosDpTable& table, uint16_t hasht, uint16_t hashm,
                                  NvVbiosKeyMatch rule, NvVbiosDpOutput* out) {
  for (uint32_t i = 0; i < table.entry_count; ++i) {
    NvVbiosDpOutput o;
    const NvVbiosTableStatus status = read_dp_output(rom, table, static_cast<uint8_t>(i), &o);
    if (status == NvVbiosTableStatus::Absent) continue;
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (display_key_matches(o.type, o.mask, hasht, hashm, rule)) {
      *out = o;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus dp_link_script(const NvVbiosRom& rom, uint16_t list, bool format30, uint8_t link_bw, uint16_t* script) {
  if (list == 0) return NvVbiosTableStatus::Absent;
  const uint32_t stride = format30 ? 3 : 4;
  const uint32_t configured = format30 ? link_bw : uint32_t{link_bw} * 2700;
  for (uint32_t i = 0; i < kMaxLinkEntries; ++i) {
    const uint64_t at = uint64_t{list} + uint64_t{i} * stride;
    uint32_t rate = 0;
    uint16_t pointer = 0;
    if (format30) {
      uint8_t bw = 0;
      if (!rom.rd8(at, &bw) || !rom.rd16(at + 1, &pointer)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      rate = bw;
    } else {
      uint16_t rate10k = 0;
      if (!rom.rd16(at, &rate10k) || !rom.rd16(at + 2, &pointer)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      rate = rate10k;
    }
    if (configured < rate) continue;
    if (pointer == 0) return NvVbiosTableStatus::Absent;
    *script = pointer;
    return NvVbiosTableStatus::Ok;
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosDpScripts dp_scripts_before_training(const NvVbiosDpOutput& output, uint16_t chipset, bool sink_max_downspread) {
  NvVbiosDpScripts s;
  s.scripts[s.count++] = output.script[sink_max_downspread ? kDpScriptEnableSpread : kDpScriptDisableSpread];
  if (!chip_is_ampere_or_later(chipset)) s.scripts[s.count++] = output.script[kDpScriptBeforeTraining];
  return s;
}

NvVbiosTableStatus dp_scripts_for_link(const NvVbiosRom& rom, const NvVbiosDpTable& table, const NvVbiosDpOutput& output,
                                       uint16_t chipset, uint8_t link_bw, NvVbiosDpScripts* out) {
  NvVbiosDpScripts s;
  uint16_t script = 0;
  if (chip_is_ampere_or_later(chipset)) {
    // GA100 and later: script 0 is a second link-compare list in the version 0x30 form.
    const NvVbiosTableStatus status = dp_link_script(rom, output.script[kDpScriptBeforeTraining], true, link_bw, &script);
    if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
    s.scripts[s.count++] = status == NvVbiosTableStatus::Ok ? script : 0;
  }
  script = 0;
  const NvVbiosTableStatus status = dp_link_script(rom, output.link_list, table.version >= 0x30, link_bw, &script);
  if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
  s.scripts[s.count++] = status == NvVbiosTableStatus::Ok ? script : 0;
  *out = s;
  return NvVbiosTableStatus::Ok;
}

bool dp_source_supports_tps3(uint16_t chipset) { return chipset >= 0xd0; }
bool dp_source_supports_tps4(uint16_t chipset) { return chipset >= 0x110; }

void dp_gate_training_patterns(uint16_t chipset, uint8_t* dpcd_max_lane_count, uint8_t* dpcd_max_downspread) {
  if (!dp_source_supports_tps3(chipset)) *dpcd_max_lane_count = static_cast<uint8_t>(*dpcd_max_lane_count & ~0x40);
  if (!dp_source_supports_tps4(chipset)) *dpcd_max_downspread = static_cast<uint8_t>(*dpcd_max_downspread & ~0x80);
}

NvVbiosDpLaneRequest dp_clamp_request(uint8_t voltage_swing, uint8_t pre_emphasis, uint8_t post_cursor2) {
  NvVbiosDpLaneRequest r;
  r.post_cursor2 = post_cursor2 < 3 ? post_cursor2 : 3;
  r.max_post_cursor2 = r.post_cursor2 == 3;
  r.voltage_swing = voltage_swing;
  r.pre_emphasis = pre_emphasis;
  if (pre_emphasis >= 3) {
    r.pre_emphasis = 3;
    r.voltage_swing = 0;
    r.max_pre_emphasis = true;
    r.max_swing = true;
  } else if (voltage_swing >= 3 - pre_emphasis) {
    r.voltage_swing = static_cast<uint8_t>(3 - pre_emphasis);
    r.max_swing = true;
  }
  return r;
}

NvVbiosTableStatus dp_drive_level(const NvVbiosRom& rom, const NvVbiosDpTable& table, const NvVbiosDpOutput& output,
                                  const NvVbiosDpLaneRequest& request, NvVbiosDpLevel* out) {
  static constexpr uint8_t kSwingOffset[4] = {0, 4, 7, 9};
  if (request.voltage_swing > 3 || request.pre_emphasis > 3 || request.voltage_swing + request.pre_emphasis > 3) [[unlikely]] {
    return NvVbiosTableStatus::Invalid;   // not a clamped request
  }
  NvVbiosDpLevel level;
  if (table.version < 0x30) {
    if (table.level_length < 5) [[unlikely]] return NvVbiosTableStatus::Invalid;
    const uint64_t first = uint64_t{output.address} + table.output_length;
    for (uint32_t i = 0; i < output.level_count; ++i) {
      const TableReader r(rom, first + uint64_t{i} * table.level_length);
      uint8_t vs = 0, pe = 0;
      if (!r.u8(0, &vs) || !r.u8(1, &pe)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (vs != request.voltage_swing || pe != request.pre_emphasis) continue;
      if (!r.u8(2, &level.drive_current) || !r.u8(3, &level.pre_emphasis) || !r.u8(4, &level.tx_power_up)) [[unlikely]] {
        return NvVbiosTableStatus::Truncated;
      }
      level.index = i;
      *out = level;
      return NvVbiosTableStatus::Ok;
    }
    return NvVbiosTableStatus::Absent;
  }

  uint32_t index = uint32_t{request.post_cursor2} * 10 + kSwingOffset[request.voltage_swing] + request.pre_emphasis;
  uint64_t first = 0;
  uint32_t count = 0;
  if (table.version == 0x30) {
    first = uint64_t{output.address} + table.output_length;
    count = output.level_count;
  } else {
    first = uint64_t{table.address} + table.header_length + uint64_t{table.entry_length} * table.entry_count;
    count = uint32_t{table.level_tables} * table.levels_per_table;
    if (table.version == 0x42) index += uint32_t{output.selector} * 10;
    else if (output.has_selector && table.output_length >= 0x12) index += uint32_t{output.selector} * 40;
  }
  const uint8_t needed = table.version == 0x42 ? 3 : 4;
  if (table.level_length < needed || index >= count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const TableReader r(rom, first + uint64_t{index} * table.level_length);
  bool ok = true;
  if (table.version == 0x42) {
    ok = r.u8(0, &level.drive_current) && r.u8(1, &level.pre_emphasis) && r.u8(2, &level.tx_power_up);
  } else {
    ok = r.u8(0, &level.post_cursor) && r.u8(1, &level.drive_current) && r.u8(2, &level.pre_emphasis) && r.u8(3, &level.tx_power_up);
  }
  if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  level.index = index;
  *out = level;
  return NvVbiosTableStatus::Ok;
}

// --- DAC load detection ------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus read_dac_load(const NvVbiosRom& rom, uint16_t i_table, uint16_t a_table, uint8_t vbios_major, NvVbiosDacLoad* out) {
  if (i_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosDacLoad d;
  const TableReader r(rom, i_table);
  uint8_t version = 0, header = 0;
  if (!r.u8(0, &version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (version != 0x00 && version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!r.u8(1, &header) || !r.u32(header, &d.dac_value) || !r.u32(uint32_t{header} + 4, &d.tv_dac_value)) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (a_table != 0 && vbios_major >= 0x60) {
    const TableReader a(rom, a_table);
    uint8_t a_version = 0, a_header = 0, a_entry = 0, a_count = 0;
    uint32_t value = 0;
    const NvVbiosTableStatus a_status =
        read_status(a.u8(0, &a_version) && a.u8(1, &a_header) && a.u8(2, &a_entry) && a.u8(3, &a_count));
    if (a_status != NvVbiosTableStatus::Ok) [[unlikely]] return a_status;
    if (a_version == 0x10 && a_header == 4 && a_entry == 4 && a_count == 2) {
      if (!a.u32(4, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      d.dac_value = value & 0x3ff;
      d.from_a_table = true;
    }
  }
  d.present = true;
  *out = d;
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
