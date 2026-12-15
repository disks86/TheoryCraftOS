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

// See NvBiosDp.hpp. After nouveau nvkm/subdev/bios/dp.c and disp.c, nvkm/engine/disp/dp.c and nv50.c (MIT license).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBiosDp.hpp"

namespace hardware {
namespace nv {

namespace {

constexpr uint32_t kMaxRateEntries = 64;      // (nouveau's walks of the rate tables have no end but a match)

// The header both tables share: version, header bytes, entry bytes, entry count. Empty unless BIT entry `id` points at one.
struct TableHeader {
  uint32_t at = 0;
  uint8_t version = 0, header = 0, length = 0, count = 0;
};
Optional<TableHeader> table_header(const NvBios& bios, uint8_t id) {
  BitEntry bit;
  uint16_t at = 0;
  TableHeader t;
  if (!bios.bit_entry(id, &bit) || bit.version != 1 || bit.length < 2 || !bios.rd16(bit.offset, &at) || at == 0) return Optional<TableHeader>();
  t.at = at;
  if (!bios.rd08(t.at, &t.version) || !bios.rd08(t.at + 1, &t.header) || !bios.rd08(t.at + 2, &t.length) || !bios.rd08(t.at + 3, &t.count)) [[unlikely]]
    return Optional<TableHeader>();
  return t;
}

// nouveau keeps 16-bit offsets: one past 64 KiB names nothing here.
bool in_reach(uint32_t offset) { return offset <= 0xffff; }

}  // namespace

Optional<NvBiosDpOutput> find_dp_output(const NvBios& bios, uint16_t hasht, uint16_t hashm) {
  const Optional<TableHeader> table = table_header(bios, 'd');
  if (!table) return Optional<NvBiosDpOutput>();
  const uint32_t t = table->at;
  const uint8_t version = table->version;
  const bool with_output = version == 0x20 || version == 0x21 || version == 0x30;     // the levels follow each output's entry
  const bool shared = version >= 0x40 && version <= 0x42;                              // one array of levels for all of them
  if (!with_output && !shared) return Optional<NvBiosDpOutput>();
  uint8_t header = 0, level_bytes = 0;
  if (!bios.rd08(t + 4, &header)) [[unlikely]] return Optional<NvBiosDpOutput>();
  if (with_output && !bios.rd08(t + 5, &level_bytes)) [[unlikely]] return Optional<NvBiosDpOutput>();

  for (uint32_t i = 0; i < table->count; ++i) {
    uint16_t at = 0, type = 0, mask = 0;
    if (!bios.rd16(t + table->header + i * table->length, &at)) [[unlikely]] return Optional<NvBiosDpOutput>();
    if (at == 0) continue;
    const uint32_t e = at;
    if (!bios.rd16(e, &type) || !bios.rd16(e + 2, &mask)) [[unlikely]] continue;
    if (version == 0x20) mask |= 0x00c0;           // (either link)
    if (type != hasht || (mask & hashm) != hashm) continue;

    NvBiosDpOutput out;
    out.version = version;
    out.entry = e;
    bool ok = true;
    auto script = [&](uint32_t offset, uint16_t* to) { ok = ok && bios.rd16(e + offset, to); };
    if (with_output) {
      ok = bios.rd08(e + 4, &out.level_count) && bios.rd08(e + 5, &out.flags);
      script(0x06, &out.script[0]);
      script(0x08, &out.script[1]);
      // (nouveau decides by the length of a level which of the entry's later fields exist: nvbios_dpout_parse compares *len)
      if (level_bytes >= 0x0c) script(0x0a, &out.link_compare);
      if (level_bytes >= 0x0f) {
        script(0x0c, &out.script[2]);
        script(0x0e, &out.script[3]);
      }
      if (level_bytes >= 0x11) script(0x10, &out.script[4]);
      out.levels = e + header;
      out.level_bytes = level_bytes;
    } else {
      uint8_t per_group = 0, groups = 0;
      ok = bios.rd08(e + 4, &out.flags);
      script(0x05, &out.script[0]);
      script(0x07, &out.script[1]);
      script(0x09, &out.link_compare);
      script(0x0b, &out.script[2]);
      script(0x0d, &out.script[3]);
      script(0x0f, &out.script[4]);
      ok = ok && bios.rd08(t + 6, &out.level_bytes) && bios.rd08(t + 7, &groups) && bios.rd08(t + 5, &per_group);
      // (nouveau's arithmetic here is in bytes: both products are cut to 8 bits)
      out.level_count = static_cast<uint8_t>(groups * per_group);
      out.levels = t + ((uint32_t{table->header} + uint32_t{table->length} * table->count) & 0xff);
      // nvbios_dpcfg_match: 0x42 always has the group, the older ones when the entry is long enough for it
      if (version == 0x42 || header >= 0x12) ok = ok && bios.rd08(e + 0x11, &out.level_group);
    }
    if (!ok) [[unlikely]] return Optional<NvBiosDpOutput>();
    return out;
  }
  return Optional<NvBiosDpOutput>();
}

Optional<DpDriveLevel> find_dp_drive_level(const NvBios& bios, const NvBiosDpOutput& output, uint32_t post_cursor, uint32_t swing, uint32_t pre) {
  if (swing > 3 || pre > 3 - swing || post_cursor > 3) [[unlikely]] return Optional<DpDriveLevel>();
  // The levels in order: swing 0 with pre-emphasis 0..3, swing 1 with 0..2, swing 2 with 0..1, swing 3.
  static constexpr uint8_t kFirst[4] = {0, 4, 7, 9};
  auto at = [&](uint32_t index) { return output.levels + index * output.level_bytes; };
  if (output.level_bytes == 0) [[unlikely]] return Optional<DpDriveLevel>();
  uint32_t index = 0;
  if (output.version >= 0x30) {
    index = post_cursor * 10 + kFirst[swing] + pre;
    index += output.version >= 0x42 ? output.level_group * 10u : output.version >= 0x40 ? output.level_group * 40u : 0u;
    index &= 0xff;                                 // (nvbios_dpcfg_parse takes a u8)
  } else {
    for (; index < output.level_count; ++index) {  // older tables name their levels
      uint8_t vs = 0, pe = 0;
      if (!bios.rd08(at(index), &vs) || !bios.rd08(at(index) + 1, &pe)) [[unlikely]] return Optional<DpDriveLevel>();
      if (vs == swing && pe == pre) break;
    }
  }
  if (index >= output.level_count || !in_reach(at(index))) [[unlikely]] return Optional<DpDriveLevel>();
  const uint32_t e = at(index);
  DpDriveLevel level;
  bool ok = false;
  switch (output.version) {
    case 0x20: case 0x21: ok = bios.rd08(e + 2, &level.drive_current) && bios.rd08(e + 3, &level.pre_emphasis) && bios.rd08(e + 4, &level.tx_pu); break;
    case 0x30: case 0x40: case 0x41:
      ok = bios.rd08(e, &level.post_cursor) && bios.rd08(e + 1, &level.drive_current) && bios.rd08(e + 2, &level.pre_emphasis) && bios.rd08(e + 3, &level.tx_pu);
      break;
    case 0x42: ok = bios.rd08(e, &level.drive_current) && bios.rd08(e + 1, &level.pre_emphasis) && bios.rd08(e + 2, &level.tx_pu); break;
    default: break;
  }
  if (!ok) [[unlikely]] return Optional<DpDriveLevel>();
  return level;
}

uint16_t find_dp_link_script(const NvBios& bios, uint32_t table, bool by_code, uint8_t bandwidth_code) {
  if (table == 0) return 0;
  for (uint32_t i = 0; i < kMaxRateEntries; ++i) {
    uint16_t script = 0, limit = 0;
    if (by_code) {
      uint8_t code = 0;
      if (!bios.rd08(table + i * 3, &code) || !bios.rd16(table + i * 3 + 1, &script)) [[unlikely]] return 0;
      limit = code;
    } else if (!bios.rd16(table + i * 4, &limit) || !bios.rd16(table + i * 4 + 2, &script)) [[unlikely]] {
      return 0;
    }
    if (bandwidth_code * (by_code ? 1u : 2700u) >= limit) return script;
  }
  return 0;
}

Optional<NvBiosDisplayOutput> find_display_output(const NvBios& bios, uint16_t hasht, uint16_t mask) {
  const Optional<TableHeader> table = table_header(bios, 'U');
  if (!table || table->version < 0x20 || table->version > 0x22 || table->length < 2) return Optional<NvBiosDisplayOutput>();
  uint8_t header = 0;
  if (!bios.rd08(table->at + 4, &header)) [[unlikely]] return Optional<NvBiosDisplayOutput>();
  if (header < 0x0a) return Optional<NvBiosDisplayOutput>();
  for (uint32_t i = 0; i < table->count; ++i) {
    uint16_t at = 0, type = 0, entry_mask = 0;
    if (!bios.rd16(table->at + table->header + i * table->length, &at)) [[unlikely]] return Optional<NvBiosDisplayOutput>();
    if (at == 0) continue;
    const uint32_t e = at;
    if (!bios.rd16(e, &type) || !bios.rd16(e + 2, &entry_mask)) [[unlikely]] continue;
    if (table->version == 0x20) entry_mask |= 0x00c0;
    if (type != hasht || (entry_mask & mask) != mask) continue;
    NvBiosDisplayOutput out;
    bool ok = bios.rd08(e + 5, &out.config_count) && bios.rd16(e + 6, &out.script[0]) && bios.rd16(e + 8, &out.script[1]);
    if (header >= 0x0c) ok = ok && bios.rd16(e + 0x0a, &out.script[2]);
    if (!ok) [[unlikely]] return Optional<NvBiosDisplayOutput>();
    out.configs = e + header;
    out.config_bytes = 6;
    return out;
  }
  return Optional<NvBiosDisplayOutput>();
}

uint16_t find_display_on_script(const NvBios& bios, const NvBiosDisplayOutput& output, uint32_t stage, uint8_t protocol, uint8_t flags, uint32_t khz) {
  if (stage > 1) [[unlikely]] return 0;
  for (uint32_t i = 0; i < output.config_count; ++i) {
    const uint32_t c = output.configs + i * output.config_bytes;
    uint8_t p = 0, f = 0;
    uint16_t clocks = 0;
    if (!in_reach(c) || !bios.rd08(c, &p) || !bios.rd08(c + 1, &f) || !bios.rd16(c + 2 + stage * 2, &clocks)) [[unlikely]] return 0;
    if ((p != 0xff && p != protocol) || f != flags) continue;
    if (clocks == 0) return 0;
    for (uint32_t k = 0; k < kMaxRateEntries; ++k) {
      uint16_t limit = 0, script = 0;
      if (!bios.rd16(uint32_t{clocks} + k * 4, &limit) || !bios.rd16(uint32_t{clocks} + k * 4 + 2, &script)) [[unlikely]] return 0;
      if (khz / 10 >= limit) return script;
    }
    return 0;
  }
  return 0;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

bool NvOutputBios::drive_table(const DcbOutput& output, DpDriveTable* out) {
  const Optional<NvBiosDpOutput> info = find_dp_output(bios_, output.hasht, output.hashm);
  if (!info) return false;
  DpDriveTable table;
  for (uint32_t swing = 0; swing < 4; ++swing)
    for (uint32_t pre = 0; pre <= 3 - swing; ++pre) {
      const Optional<DpDriveLevel> level = find_dp_drive_level(bios_, *info, 0, swing, pre);
      if (!level) [[unlikely]] return false;
      table.level[swing][pre] = *level;
    }
  *out = table;
  return true;
}

void NvOutputBios::run(uint16_t offset, const DcbOutput& output, int head, uint32_t sor, uint8_t link) {
  if (offset == 0) return;
  NvInitOptions options;
  options.head = head;
  options.or_index = static_cast<int>(sor);
  options.link = link;
  options.board = board_;
  options.output.present = true;
  options.output.or_mask = output.or_mask;
  options.output.i2c_index = output.i2c_index;
  if (board_ && output.connector < board_->connector_count) options.output.connector_type = board_->connectors[output.connector].type;
  if (const Optional<NvBiosDpOutput> info = find_dp_output(bios_, output.hasht, output.hashm)) {
    options.output.has_dp_info = true;
    options.output.dp_info_flags = info->flags;
  }
  NvInitScript script(bios_, chip_, registers_, vga_, hooks_, nullptr, options);
  ++scripts_run_;
  if (!script.run(offset)) ++scripts_failed_;
}

void NvOutputBios::run_dp_script(DpScript script, const DcbOutput& output, uint32_t sor, uint8_t link, uint8_t bandwidth_code) {
  const Optional<NvBiosDpOutput> info = find_dp_output(bios_, output.hasht, output.hashm);
  if (!info) return;
  // From Ampere on script[0] is not a script but a table of link rates (nvkm_dp_train_init, nvkm_dp_train_links).
  const bool ampere = chip_.card_type >= 0x170;
  auto execute = [&](uint16_t offset) { run(offset, output, -1, sor, link); };
  switch (script) {
    case DpScript::SpreadOn: execute(info->script[2]); break;
    case DpScript::SpreadOff: execute(info->script[3]); break;
    case DpScript::BeforeTraining: if (!ampere) execute(info->script[0]); break;
    case DpScript::LinkRate:
      if (ampere) execute(find_dp_link_script(bios_, info->script[0], true, bandwidth_code));
      execute(find_dp_link_script(bios_, info->link_compare, info->version >= 0x30, bandwidth_code));
      break;
    case DpScript::AfterTraining: execute(info->script[1]); break;
    case DpScript::Disable: execute(info->script[4]); break;
  }
}

void NvOutputBios::run_output_script(OutputScript script, const DcbOutput& output, uint32_t head, uint32_t sor, uint8_t link, uint32_t protocol,
                                     uint8_t flags, uint32_t khz) {
  if (head > 7) [[unlikely]] return;
  // nv50_disp_super_iedt: the head, the output's first link (1 A, 2 B) and its ORs
  const uint32_t first_link = output.sorconf_link ? static_cast<uint32_t>(__builtin_ctz(output.sorconf_link)) + 1 : 0;
  const Optional<NvBiosDisplayOutput> info = find_display_output(bios_, output.hasht, static_cast<uint16_t>(0x100u << head | first_link << 6 | output.or_mask));
  if (!info) return;
  uint16_t offset = 0;
  switch (script) {
    case OutputScript::Off1: offset = info->script[1]; break;
    case OutputScript::Off2: offset = info->script[2]; break;
    case OutputScript::On2: offset = find_display_on_script(bios_, *info, 0, static_cast<uint8_t>(protocol & 0xf), flags, khz); break;
    case OutputScript::On3: offset = find_display_on_script(bios_, *info, 1, static_cast<uint8_t>(protocol & 0xf), flags, khz); break;
  }
  run(offset, output, static_cast<int>(head), sor, link);
}

void NvOutputBios::run_encoder_scripts(const BoardInfo& board) {
  const uint32_t count = board.output_count < BoardInfo::kMaxOutputs ? board.output_count : BoardInfo::kMaxOutputs;
  for (uint32_t i = 0; i < count; ++i) {
    const DcbOutput& output = board.outputs[i];
    const Optional<NvBiosDisplayOutput> info = find_display_output(bios_, output.hasht, output.hashm);
    if (!info) continue;
    const uint32_t first_or = output.or_mask ? static_cast<uint32_t>(__builtin_ctz(output.or_mask)) : 0xFFFFFFFFu;
    run(info->script[0], output, -1, first_or, output.sorconf_link == 2 ? 1 : 0);
  }
}

}  // namespace nv
}  // namespace hardware
