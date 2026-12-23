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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

// --- BIT 'M' -----------------------------------------------------------------------------------------------------------------------------

namespace {

uint16_t token16(const NvVbiosBit& bit, const NvVbiosBitToken& token, uint32_t field) {
  uint16_t value = 0;
  return bit.read16(token, field, &value) ? value : 0;
}
uint32_t token32(const NvVbiosBit& bit, const NvVbiosBitToken& token, uint32_t field) {
  uint32_t value = 0;
  return bit.read32(token, field, &value) ? value : 0;
}

}  // namespace

NvVbiosTableStatus read_memory_token(const NvVbiosBit& bit, NvVbiosMemoryToken* out) {
  NvVbiosBitToken token;
  if (!bit.find('M', &token)) return NvVbiosTableStatus::Absent;
  NvVbiosMemoryToken m;
  m.version = token.version;
  m.length = token.length;
  if (token.version == 1) {
    if (token.length < 5) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!bit.read8(token, 2, &m.ramcfg_count) || !bit.read16(token, 3, &m.strap_xlat)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    m.reset_script = token16(bit, token, 0);
    m.vref_on_script = token16(bit, token, 5);
    m.dqs_on_script = token16(bit, token, 7);
    m.dlcell_on_script = token16(bit, token, 9);
    m.dlcell_off_script = token16(bit, token, 0x0b);
  } else if (token.version == 2) {
    if (token.length < 3) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!bit.read8(token, 0, &m.ramcfg_count) || !bit.read16(token, 1, &m.strap_xlat)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    m.m0203 = token16(bit, token, 3);
    m.m0205 = token32(bit, token, 5);
    m.m0209 = token32(bit, token, 9);
    m.partition_info = token32(bit, token, 0x0d);
    m.script_list = token32(bit, token, 0x11);
  } else {
    return NvVbiosTableStatus::UnknownVersion;
  }
  *out = m;
  return NvVbiosTableStatus::Ok;
}

// --- M0203 -------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_m0203(const NvVbiosRom& rom, uint32_t table, NvVbiosM0203Header* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosM0203Header h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.entry_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.header_length < 5 || h.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (!t.u8(4, &h.type)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.header_length >= 7) {
    if (!t.u16(5, &h.pointer)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    h.has_pointer = true;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_m0203_entry(const NvVbiosRom& rom, const NvVbiosM0203Header& h, uint8_t index, NvVbiosM0203Entry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.entry_length;
  uint8_t b0 = 0, b1 = 0;
  if (!rom.rd8(at, &b0) || !rom.rd8(at + 1, &b1)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  NvVbiosM0203Entry e;
  e.index = index;
  e.memory_type = b0 & 0x0f;
  e.strap = b0 >> 4;
  e.group = b1 & 0x0f;
  *out = e;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_m0203_entry(const NvVbiosRom& rom, const NvVbiosM0203Header& h, uint8_t strap, NvVbiosM0203Entry* out) {
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    NvVbiosM0203Entry e;
    const NvVbiosTableStatus status = read_m0203_entry(rom, h, static_cast<uint8_t>(i), &e);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (!e.skip() && e.strap == strap) {
      *out = e;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

// --- ramcfg ------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus ramcfg_index(const NvVbiosRom& rom, const NvVbiosMemoryToken* token, uint32_t pextdev_boot0, NvVbiosRamcfg* out) {
  NvVbiosRamcfg r;
  r.strap = static_cast<uint8_t>((pextdev_boot0 >> 2) & 0x0f);
  r.index = r.strap;
  r.source = NvVbiosRamcfg::Source::Strap;
  if (token != nullptr) {
    r.count = token->ramcfg_count;
    if (token->m0203_lookup()) {
      NvVbiosM0203Header h;
      NvVbiosTableStatus status = parse_m0203(rom, token->m0203, &h);
      if (status == NvVbiosTableStatus::Truncated || status == NvVbiosTableStatus::Invalid) [[unlikely]] return status;
      if (status == NvVbiosTableStatus::Ok) {
        NvVbiosM0203Entry e;
        status = find_m0203_entry(rom, h, r.strap, &e);
        if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
        if (status == NvVbiosTableStatus::Ok) {
          r.index = e.group;
          r.source = NvVbiosRamcfg::Source::M0203;
          r.has_memory_type = true;
          r.memory_type = e.memory_type;
          *out = r;
          return NvVbiosTableStatus::Ok;
        }
      }
    }
    if (token->strap_xlat != 0) {
      uint8_t value = 0;
      if (!rom.rd8(uint64_t{token->strap_xlat} + r.strap, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      r.index = value;
      r.source = NvVbiosRamcfg::Source::Translation;
    }
  }
  *out = r;
  return NvVbiosTableStatus::Ok;
}

// --- M0205 / M0209 -----------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_m0205(const NvVbiosRom& rom, uint32_t table, NvVbiosM0205Header* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosM0205Header h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_size) || !t.u8(4, &h.sub_count) ||
      !t.u8(5, &h.entry_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.header_length < 6 || h.entry_length < 1 || (h.sub_count != 0 && h.sub_size < 1)) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (h.header_length >= 8) {
    if (!t.u16(6, &h.frequency)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    h.has_frequency = true;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_m0205_entry(const NvVbiosRom& rom, const NvVbiosM0205Header& h, uint8_t index, uint8_t ramcfg, NvVbiosM0205Entry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  if (ramcfg >= h.sub_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  uint8_t b0 = 0, sub0 = 0;
  if (!rom.rd8(at, &b0) || !rom.rd8(at + h.entry_length + uint64_t{ramcfg} * h.sub_size, &sub0)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  NvVbiosM0205Entry e;
  e.index = index;
  e.type = b0 & 0x0f;
  e.m0209_entry = sub0;
  *out = e;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus parse_m0209(const NvVbiosRom& rom, uint32_t table, NvVbiosM0209Header* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosM0209Header h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_size) || !t.u8(4, &h.entry_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.header_length < 5 || h.entry_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *out = h;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_m0209_entry(const NvVbiosRom& rom, const NvVbiosM0209Header& h, uint8_t index, NvVbiosM0209Entry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  uint8_t b[4] = {};
  for (uint32_t i = 0; i < 4; ++i) {
    if (!rom.rd8(at + i, &b[i])) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  NvVbiosM0209Entry e;
  e.index = index;
  e.sub = static_cast<uint32_t>(at + h.entry_length);
  e.sub_size = h.sub_size;
  e.bits = b[0] & 0x3f;
  e.v00_40 = (b[0] & 0x40) != 0;
  e.modulo = b[1];
  e.v02_40 = (b[2] & 0x40) != 0;
  e.remap = b[2] & 0x07;
  e.v03 = b[3];
  *out = e;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus m0209_value(const NvVbiosRom& rom, const NvVbiosM0209Entry& e, uint32_t i, uint32_t* out) {
  if (e.modulo == 0 || e.bits == 0 || e.bits > 25) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint32_t b = (i % e.modulo) * e.bits;
  const uint32_t first = b / 8;
  const uint32_t last = (b + e.bits - 1) / 8;   // last byte holding a bit of the value
  if (last >= e.sub_size) [[unlikely]] return NvVbiosTableStatus::Invalid;
  uint32_t word = 0;
  for (uint32_t k = 0; k <= last - first; ++k) {
    uint8_t byte = 0;
    if (!rom.rd8(uint64_t{e.sub} + first + k, &byte)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    word |= uint32_t{byte} << (8 * k);
  }
  *out = (word >> (b % 8)) & ((1u << e.bits) - 1);
  return NvVbiosTableStatus::Ok;
}

namespace {

// One training slot: the M0209 entry its values come from and, for remap mode 2, the entry they index.
struct TrainingSlot {
  bool present = false;
  NvVbiosM0209Entry values, remap;
};

// Value `i` of a slot after the remap.
NvVbiosTableStatus slot_value(const NvVbiosRom& rom, const TrainingSlot& slot, uint32_t i, uint32_t* out) {
  uint32_t v = 0;
  NvVbiosTableStatus status = m0209_value(rom, slot.values, i, &v);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  if (slot.values.remap == 2) {
    if (v > 511) [[unlikely]] return NvVbiosTableStatus::Invalid;
    status = m0209_value(rom, slot.remap, v, &v);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  }
  *out = v;
  return NvVbiosTableStatus::Ok;
}

bool is_training_slot(uint8_t type) { return type < 10 && ((kGk104TrainingSlots >> type) & 1) != 0; }

}  // namespace

NvVbiosTableStatus gk104_upload_training(const NvVbiosRom& rom, const NvVbiosMemoryToken& token, uint8_t ramcfg, driver::IRegisterSpace& bar0) {
  NvVbiosM0205Header m5;
  NvVbiosM0209Header m9;
  NvVbiosTableStatus status = parse_m0205(rom, token.m0205, &m5);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  status = parse_m0209(rom, token.m0209, &m9);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;

  TrainingSlot slots[10];
  uint32_t mask = 0;
  for (uint32_t e = 0; e < 256 && e < m5.entry_count; ++e) {
    NvVbiosM0205Entry entry;
    status = read_m0205_entry(rom, m5, static_cast<uint8_t>(e), ramcfg, &entry);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (!is_training_slot(entry.type)) continue;
    TrainingSlot& slot = slots[entry.type];
    status = read_m0209_entry(rom, m9, entry.m0209_entry, &slot.values);
    if (status == NvVbiosTableStatus::Absent) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (slot.values.remap == 2) {
      status = read_m0209_entry(rom, m9, slot.values.v03, &slot.remap);
      if (status == NvVbiosTableStatus::Absent) [[unlikely]] return NvVbiosTableStatus::Invalid;
      if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    } else if (slot.values.remap != 1) [[unlikely]] {
      return NvVbiosTableStatus::Invalid;
    }
    slot.present = true;
    mask |= 1u << entry.type;
  }
  if ((mask & kGk104TrainingSlots) != kGk104TrainingSlots) [[unlikely]] return NvVbiosTableStatus::Invalid;

  // Check every value before the first write, so that a bad table leaves the registers alone.
  for (const TrainingSlot& slot : slots) {
    if (!slot.present) continue;
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t v = 0;
      status = slot_value(rom, slot, i, &v);
      if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    }
  }
  auto value = [&](uint32_t slot, uint32_t i) {
    uint32_t v = 0;
    (void)slot_value(rom, slots[slot], i, &v);   // checked above
    return v;
  };
  for (uint32_t i = 0; i < 0x30; ++i) {
    for (uint32_t j = 0; j <= 4; j += 4) {
      bar0.write32(kGk104TrainIndex + j, i << 8);
      bar0.write32(kGk104TrainData + j, value(8, i) << 4 | value(6, i));
      bar0.write32(kGk104TrainData2 + j, value(0, i));
      bar0.write32(kGk104TrainData + j, 0x100 | value(9, i) << 4 | value(7, i));
      bar0.write32(kGk104TrainData2 + j, value(1, i));
    }
  }
  for (uint32_t j = 0; j <= 4; j += 4) {
    for (uint32_t i = 0; i < 0x100; ++i) {
      bar0.write32(kGk104TrainIndex + j, i);
      bar0.write32(kGk104TrainPattern + j, value(4, i));
    }
  }
  return NvVbiosTableStatus::Ok;
}

// --- rammap ------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_rammap(const NvVbiosRom& rom, uint32_t table, NvVbiosRammapHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosRammapHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version != 0x10 && h.version != 0x11) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_size) || !t.u8(4, &h.sub_count) ||
      !t.u8(5, &h.entry_count)) [[unlikely]]
    return NvVbiosTableStatus::Truncated;
  if (h.header_length < 6 || h.entry_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (h.header_length >= 0x15) {
    if (!t.u32(0x10, &h.script_list) || !t.u8(0x14, &h.script_count)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    h.has_scripts = true;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

namespace {

template <uint32_t kBytes>
NvVbiosTableStatus read_raw(const NvVbiosRom& rom, uint64_t at, uint32_t length, NvVbiosRawEntry<kBytes>* out) {
  out->at = static_cast<uint32_t>(at);
  out->length = static_cast<uint8_t>(length);
  for (uint32_t i = 0; i < length && i < kBytes; ++i) {
    if (!rom.rd8(at + i, &out->bytes[i])) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  // The bytes past kBytes are not kept, but the whole entry must be inside the image.
  uint8_t last = 0;
  if (length != 0 && !rom.rd8(at + length - 1, &last)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  return NvVbiosTableStatus::Ok;
}

}  // namespace

NvVbiosTableStatus read_rammap_entry(const NvVbiosRom& rom, const NvVbiosRammapHeader& h, uint8_t index, NvVbiosRammapEntry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  NvVbiosRammapEntry e;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  const NvVbiosTableStatus status = read_raw(rom, at, h.entry_length, &e);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  e.version = h.version;
  e.index = index;
  const uint16_t mask = h.version == 0x11 ? 0x3fff : 0xffff;
  e.min_mhz = static_cast<uint16_t>((e.byte(0) | e.byte(1) << 8) & mask);
  e.max_mhz = static_cast<uint16_t>((e.byte(2) | e.byte(3) << 8) & mask);
  *out = e;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus find_rammap_entry(const NvVbiosRom& rom, const NvVbiosRammapHeader& h, uint32_t mhz, NvVbiosRammapEntry* out) {
  for (uint32_t i = 0; i < h.entry_count; ++i) {
    NvVbiosRammapEntry e;
    const NvVbiosTableStatus status = read_rammap_entry(rom, h, static_cast<uint8_t>(i), &e);
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
    if (e.min_mhz <= mhz && mhz <= e.max_mhz) {
      *out = e;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Absent;
}

uint8_t NvVbiosRamcfgEntry::timing_index() const { return source == Source::Rammap11 ? byte(0x00) : byte(0x01); }

bool NvVbiosRamcfgEntry::dll_off() const {
  switch (source) {
    case Source::Rammap10: return (byte(0x02) & 0x40) != 0;
    case Source::Rammap11: return (byte(0x01) & 0x20) != 0;
    case Source::Perf3x: return (byte(0x03) & 0x04) != 0;
  }
  return false;
}

bool NvVbiosRamcfgEntry::fbvddq() const {
  switch (source) {
    case Source::Rammap10: return (byte(0x04) & 0x08) != 0;
    case Source::Rammap11: return false;
    case Source::Perf3x: return (byte(0x03) & 0x80) != 0;
  }
  return false;
}

NvVbiosTableStatus read_rammap_ramcfg(const NvVbiosRom& rom, const NvVbiosRammapHeader& h, const NvVbiosRammapEntry& entry, uint8_t ramcfg,
                                      NvVbiosRamcfgEntry* out) {
  if (ramcfg >= h.sub_count || h.sub_size == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
  NvVbiosRamcfgEntry r;
  const uint64_t at = uint64_t{entry.at} + h.entry_length + uint64_t{ramcfg} * h.sub_size;
  const NvVbiosTableStatus status = read_raw(rom, at, h.sub_size, &r);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  r.source = h.version == 0x10 ? NvVbiosRamcfgEntry::Source::Rammap10 : NvVbiosRamcfgEntry::Source::Rammap11;
  *out = r;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_perf_ramcfg(const NvVbiosRom& rom, const NvVbiosPerfHeader& perf, uint32_t entry_index, uint8_t ramcfg,
                                    NvVbiosRamcfgEntry* out) {
  if (perf.bmp_form || perf.version < 0x30 || perf.version > 0x3f) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (entry_index >= perf.entry_count) return NvVbiosTableStatus::Absent;
  if (ramcfg >= perf.sub_count || perf.sub_size < 11) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint64_t entry = uint64_t{perf.table} + perf.header_length + uint64_t{entry_index} * perf.stride();
  NvVbiosRamcfgEntry r;
  const NvVbiosTableStatus status = read_raw(rom, entry + perf.entry_length + uint64_t{ramcfg} * perf.sub_size, perf.sub_size, &r);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  r.source = NvVbiosRamcfgEntry::Source::Perf3x;
  if (perf.entry_length > 0x17) {
    if (!rom.rd8(entry + 0x16, &r.perf_16) || !rom.rd8(entry + 0x17, &r.perf_17)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    r.has_perf_flags = true;
  }
  *out = r;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus gk104_run_rammap_scripts(const NvVbiosRom& rom, const NvVbiosRammapHeader& h, driver::IRegisterSpace& bar0,
                                            INvVbiosScriptCall& scripts) {
  if (!h.has_scripts || h.script_count == 0) return NvVbiosTableStatus::Absent;
  // The RAM configuration field is 4 bits wide: a script beyond the 16th could never be selected.
  if (h.script_count > 16) [[unlikely]] return NvVbiosTableStatus::Invalid;
  // Read the whole pointer list first: a list that runs past the image runs nothing.
  for (uint32_t i = 0; i < h.script_count; ++i) {
    uint32_t pointer = 0;
    if (!rom.rd32(uint64_t{h.script_list} + 4u * i, &pointer)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  const uint32_t saved = bar0.read32(kGk104RamcfgField);
  const uint32_t current = (saved >> 4) & 0x0f;
  NvVbiosTableStatus result = NvVbiosTableStatus::Ok;
  for (uint32_t i = 0; i < h.script_count; ++i) {
    if (i == current) continue;
    uint32_t pointer = 0;
    (void)rom.rd32(uint64_t{h.script_list} + 4u * i, &pointer);   // checked above
    bar0.write32(kGk104RamcfgField, (bar0.read32(kGk104RamcfgField) & ~0xf0u) | (i << 4));
    if (!scripts.run_script_at(pointer)) [[unlikely]] {
      result = NvVbiosTableStatus::Invalid;
      break;
    }
  }
  bar0.write32(kGk104RamcfgField, (bar0.read32(kGk104RamcfgField) & ~0xf0u) | (saved & 0xf0u));
  if (result != NvVbiosTableStatus::Ok) [[unlikely]] return result;
  bar0.write32(kGk104RammapDone0, bar0.read32(kGk104RammapDone0) & ~0x11000000u);
  bar0.write32(kGk104RammapDone1, 0xffffffff);
  bar0.write32(kGk104RammapDone2, bar0.read32(kGk104RammapDone2) | 0x10);
  return NvVbiosTableStatus::Ok;
}

// --- Timing ------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_timing(const NvVbiosRom& rom, uint32_t table, NvVbiosTimingHeader* out) {
  if (table == 0) return NvVbiosTableStatus::Absent;
  TableReader t(rom, table);
  NvVbiosTimingHeader h;
  h.table = table;
  if (!t.u8(0, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version == 0x10) {
    if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_count) || !t.u8(3, &h.entry_length)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    if (h.header_length < 4) [[unlikely]] return NvVbiosTableStatus::Invalid;
  } else if (h.version == 0x20) {
    if (!t.u8(1, &h.header_length) || !t.u8(2, &h.entry_length) || !t.u8(3, &h.sub_size) || !t.u8(4, &h.sub_count) ||
        !t.u8(5, &h.entry_count)) [[unlikely]]
      return NvVbiosTableStatus::Truncated;
    if (h.header_length < 6) [[unlikely]] return NvVbiosTableStatus::Invalid;
  } else {
    return NvVbiosTableStatus::UnknownVersion;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

uint8_t NvVbiosTiming20::voltage(uint32_t n) const {
  static constexpr uint8_t kShift[6] = {2, 5, 8, 16, 20, 24};
  return n < 6 ? static_cast<uint8_t>((strength_low >> kShift[n]) & 0x7) : 0;
}

NvVbiosTableStatus read_timing_entry(const NvVbiosRom& rom, const NvVbiosTimingHeader& h, uint8_t index, NvVbiosTimingEntry* out) {
  if (index >= h.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{h.table} + h.header_length + uint64_t{index} * h.stride();
  NvVbiosRawEntry<0x4c> raw;
  NvVbiosTableStatus status = read_raw(rom, at, h.entry_length, &raw);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  NvVbiosTimingEntry e;
  e.version = h.version;
  e.index = index;
  e.length = h.entry_length;
  if (h.version == 0x10) {
    if (h.entry_length < 0x0f) [[unlikely]] return NvVbiosTableStatus::Invalid;
    NvVbiosTiming10& t = e.v10;
    t.t_wr = raw.byte(0x00);
    t.t_wtr = raw.byte(0x01);
    t.cl = raw.byte(0x02);
    t.t_rc = raw.byte(0x03);
    t.t_rfc = raw.byte(0x05);
    t.t_ras = raw.byte(0x07);
    t.t_rp = raw.byte(0x09);
    t.t_rcd_read = raw.byte(0x0a);
    t.t_rcd_write = raw.byte(0x0b);
    t.t_rrd = raw.byte(0x0c);
    t.unk13 = raw.byte(0x0d);
    t.odt = raw.byte(0x0e) & 0x07;
    // Optional fields: raw.byte() is 0 beyond the entry; "24" defaults to 0xff.
    t.unk16 = raw.byte(0x10);
    t.unk18 = raw.byte(0x12);
    t.cwl = raw.byte(0x13);
    t.unk20 = raw.byte(0x14);
    t.unk21 = raw.byte(0x15);
    t.unk24 = raw.has(0x18) ? raw.byte(0x18) : 0xff;
  } else {
    if (h.entry_length < 0x2c) [[unlikely]] return NvVbiosTableStatus::Invalid;
    NvVbiosTiming20& t = e.v20;
    for (uint32_t i = 0; i < 11; ++i) t.value[i] = raw.u32(4 * i);
    if (raw.has(0x32)) {
      t.has_tail = true;
      t.u2c = static_cast<uint16_t>(raw.byte(0x2c) | raw.byte(0x2d) << 8);
      t.b2e = raw.byte(0x2e);
      t.b2f = raw.byte(0x2f);
      t.b30 = raw.byte(0x30);
      t.u31 = static_cast<uint16_t>(raw.byte(0x31) | raw.byte(0x32) << 8);
    }
    if (raw.has(0x37)) {
      t.has_strength = true;
      for (uint32_t i = 0; i < 8; ++i) t.strength_low |= uint64_t{raw.byte(0x2f + i)} << (8 * i);
      t.strength_high = raw.byte(0x37);
    }
    if (raw.has(0x3b)) {
      t.has_timing22 = true;
      t.timing22 = raw.u32(0x38);
    }
  }
  *out = e;
  return NvVbiosTableStatus::Ok;
}

bool gk104_write_timing(const NvVbiosTimingEntry& entry, driver::IRegisterSpace& bar0) {
  if (entry.version != 0x20) [[unlikely]] return false;
  for (uint32_t i = 0; i < 8; ++i) bar0.write32(0x10f290 + 4 * i, entry.v20.value[i]);
  bar0.write32(0x10f2cc, entry.v20.value[8]);
  bar0.write32(0x10f2e8, entry.v20.value[9]);
  bar0.write32(0x10f248, entry.v20.value[10]);
  return true;
}

}  // namespace nv_vbios
}  // namespace hardware
