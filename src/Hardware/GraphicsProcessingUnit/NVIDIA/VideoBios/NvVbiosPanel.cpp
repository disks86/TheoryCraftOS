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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTableReader.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

constexpr uint32_t kMaxClockRecords = 256;   // the tables end at clock 0; the bound only stops a broken image
constexpr uint8_t kScriptDone = 0x71;

// The first record of a clock-compare table at `table` (records of `stride` bytes, u16 clock in 10 kHz first) with
// pixel >= clock x 10; a clock of 0 always matches. *record = its address.
NvVbiosTableStatus walk_clock_table(const NvVbiosRom& rom, uint64_t table, uint32_t stride, uint32_t pixel_khz, uint64_t* record) {
  for (uint32_t i = 0; i < kMaxClockRecords; ++i) {
    const uint64_t at = table + uint64_t{i} * stride;
    uint16_t clock = 0;
    if (!rom.rd16(at, &clock)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (pixel_khz >= uint32_t{clock} * 10) {
      *record = at;
      return NvVbiosTableStatus::Ok;
    }
  }
  return NvVbiosTableStatus::Invalid;   // no terminator within the bound
}

// Runs one script with the head selected through CR44, keeping the PLL-to-head binding bits of SEL_CLK.
bool run_on_head(driver::IRegisterSpace& bar0, NvVbiosVga& vga, INvVbiosScriptRunner& runner, bool is_sub, uint8_t sub, uint16_t script,
                 const NvVbiosDcbOutput& output, int head) {
  vga.set_owner(head == 1 ? kVgaOwnerHeadB : kVgaOwnerHeadA);
  const uint32_t binding = bar0.read32(kSelClk) & kSelClkHeadBinding;
  const bool ok = is_sub ? runner.run_sub(sub, output, head) : runner.run_script(script, output, head);
  bar0.update32(kSelClk, kSelClkHeadBinding, binding);
  return ok;
}

}  // namespace

// --- Strap -------------------------------------------------------------------------------------------------------------------------------

uint8_t read_fp_strap(driver::IRegisterSpace& bar0, NvVbiosVga& vga, uint16_t chipset, const NvVbiosRom& rom, const NvVbiosBmp* bmp) {
  uint8_t flags = 0;
  if (bmp != nullptr && bmp->info().major < 5 && rom.raw8(0x48, &flags) && (flags & 0x04) != 0) {
    return static_cast<uint8_t>(vga.crtc_scratch(0x0f, 0) & 0x0f);
  }
  if (chipset >= 0x110) return static_cast<uint8_t>(bar0.read32(kFpStrapGm10x) & 0x0f);
  const uint32_t boot0 = bar0.read32(0x101000);
  if (!chip_is_pre_nv50(chipset)) return static_cast<uint8_t>((boot0 >> 24) & 0x0f);
  return static_cast<uint8_t>((boot0 >> 16) & 0x0f);
}

bool legacy_mobile_flag(NvVbiosVga& vga, uint8_t vbios_major, uint8_t feature_byte) {
  if (vbios_major < 5) return (vga.crtc(0x4b, 0) & 0x40) != 0;
  return (feature_byte & 0x10) != 0;
}

// --- FP mode table -----------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_fp_mode_table(const NvVbiosRom& rom, uint32_t address, NvVbiosFpModeTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  NvVbiosFpModeTable t;
  t.address = address;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  switch (t.version) {
    case 0x05: t.record_length = 42; t.record_adjust = -1; t.entry_count = kFpStrapNone; break;
    case 0x10: t.record_length = 44; t.record_adjust = 0; t.entry_count = kFpStrapNone; break;
    case 0x20:
      if (!r.u8(1, &t.header_length) || !r.u8(2, &t.record_length) || !r.u8(3, &t.entry_count) || !r.u8(4, &t.min_front_porch))
          [[unlikely]] {
        return NvVbiosTableStatus::Truncated;
      }
      t.record_adjust = -7;
      if (t.record_length == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
      break;
    default: return NvVbiosTableStatus::UnknownVersion;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus fp_strap_translation(const NvVbiosRom& rom, const NvVbiosBmp* bmp, uint32_t lvds_table, NvVbiosFpXlat* out) {
  if (lvds_table != 0) {
    NvVbiosLvdsTable lvds;
    const NvVbiosTableStatus status = parse_lvds_table(rom, lvds_table, bmp, &lvds);
    if (status == NvVbiosTableStatus::Truncated) [[unlikely]] return status;
    if (status == NvVbiosTableStatus::Ok && (lvds.version == 0x30 || lvds.version == 0x40)) {
      out->address = lvds.address + lvds.header_length + 1u;
      out->width = lvds.record_length;
      return NvVbiosTableStatus::Ok;
    }
  }
  if (bmp != nullptr && bmp->info().fp_strap_table.present && bmp->info().fp_strap_table.value != 0) {
    out->address = bmp->info().fp_strap_table.value;
    out->width = 1;
    return NvVbiosTableStatus::Ok;
  }
  return NvVbiosTableStatus::Absent;
}

NvVbiosTableStatus fp_record_index(const NvVbiosRom& rom, const NvVbiosFpModeTable& table, const NvVbiosFpXlat& xlat, uint8_t strap,
                                   uint8_t* index, bool* no_ddc) {
  if (strap > 0x0f) [[unlikely]] return NvVbiosTableStatus::Invalid;
  uint8_t value = 0;
  if (!rom.rd8(uint64_t{xlat.address} + uint64_t{strap} * xlat.width, &value)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (no_ddc != nullptr) *no_ddc = strap != kFpStrapNone || value != kFpStrapNone;
  if (strap == kFpStrapNone || value == kFpStrapNone) return NvVbiosTableStatus::Absent;
  if (value >= table.entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  *index = value;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_fp_mode(const NvVbiosRom& rom, const NvVbiosFpModeTable& table, uint8_t index, NvVbiosFpMode* out) {
  if (index >= table.entry_count) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const int64_t start = int64_t{table.address} + table.header_length + int64_t{table.record_length} * index + table.record_adjust;
  if (start < 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const TableReader r(rom, static_cast<uint64_t>(start));
  uint16_t clock = 0, f[8] = {};
  uint8_t flags = 0;
  static constexpr uint8_t kFields[8] = {11, 17, 19, 21, 25, 31, 33, 35};
  bool ok = r.u16(7, &clock) && r.u8(37, &flags);
  for (uint32_t i = 0; i < 8 && ok; ++i) ok = r.u16(kFields[i], &f[i]);
  if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  NvVbiosFpMode m;
  m.pixel_khz = uint32_t{clock} * 10;
  // Stored minus 1.
  m.hdisplay = static_cast<uint16_t>(f[0] + 1);
  m.hsync_start = static_cast<uint16_t>(f[1] + 1);
  m.hsync_end = static_cast<uint16_t>(f[2] + 1);
  m.htotal = static_cast<uint16_t>(f[3] + 1);
  m.vdisplay = static_cast<uint16_t>(f[4] + 1);
  m.vsync_start = static_cast<uint16_t>(f[5] + 1);
  m.vsync_end = static_cast<uint16_t>(f[6] + 1);
  m.vtotal = static_cast<uint16_t>(f[7] + 1);
  m.hsync_positive = (flags & 0x10) != 0;
  m.vsync_positive = (flags & 0x01) != 0;
  *out = m;
  return NvVbiosTableStatus::Ok;
}

// --- LVDS --------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_lvds_table(const NvVbiosRom& rom, uint32_t address, const NvVbiosBmp* bmp, NvVbiosLvdsTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  NvVbiosLvdsTable t;
  t.address = address;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  const uint32_t bmp_dual_link = bmp != nullptr ? bmp->info().dual_link_khz : 90000;
  switch (t.version) {
    case 0x0a:
      t.header_length = 2;
      if (!r.u8(1, &t.record_length)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (t.record_length < 7) [[unlikely]] return NvVbiosTableStatus::Invalid;
      t.dual_link_khz = bmp_dual_link;
      *out = t;
      return NvVbiosTableStatus::Ok;
    case 0x30:
    case 0x40:
      if (!r.u8(1, &t.header_length) || !r.u8(2, &t.record_length)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (t.header_length < (t.version == 0x30 ? 0x1f : 7) || t.record_length == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
      break;
    default: return NvVbiosTableStatus::UnknownVersion;
  }
  bool ok = r.u8(4, &t.strapless_24bit);
  t.has_strapless_mask = true;
  uint16_t dual = 0;
  ok = ok && r.u16(5, &dual);
  t.dual_link_khz = uint32_t{dual} * 10;
  if (t.header_length >= 15) {
    ok = ok && r.u16(7, &t.panel_on_script[0]) && r.u16(9, &t.panel_on_script[1]) && r.u16(11, &t.panel_off_script[0]) &&
         r.u16(13, &t.panel_off_script[1]);
    t.has_scripts = true;
  }
  t.has_reset_tables = t.header_length >= 31;
  if (!ok) [[unlikely]] return NvVbiosTableStatus::Truncated;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

namespace {

NvVbiosTableStatus decode_lvds_record(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, uint8_t index, NvVbiosLvdsPanel* out) {
  NvVbiosLvdsPanel p;
  p.record_index = index;
  EntryReader e(rom, uint64_t{table.address} + table.header_length + uint64_t{index} * table.record_length, table.record_length);
  uint8_t config = 0;
  if (!e.u8(0, &config)) [[unlikely]] return e.status();
  if (table.version == 0x0a) {
    p.power_off_before_reset = (config & 0x01) != 0;
    p.reset_after_clock_change = (config & 0x02) != 0;
    p.dual_link = (config & 0x04) != 0;
    p.link_c_increment = (config & 0x08) != 0;
    p.bpp24 = (config & 0x10) != 0;
    for (uint32_t op = 1; op <= 6; ++op) {
      if (!e.u8(op, &p.script_index[op])) [[unlikely]] return e.status();
    }
    if (table.record_length >= 9 && !e.u16(7, &p.off_delay_ms)) [[unlikely]] return e.status();
  } else {
    p.dual_link = (config & 0x01) != 0;
    p.bpp24 = (config & 0x02) != 0;
    p.power_off_before_reset = true;   // both assumed for these versions
    p.reset_after_clock_change = true;
  }
  *out = p;
  return NvVbiosTableStatus::Ok;
}

}  // namespace

NvVbiosTableStatus read_lvds_panel_strapped(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, const NvVbiosBmp* bmp, uint8_t strap,
                                            NvVbiosLvdsPanel* out) {
  if (strap > 0x0f) [[unlikely]] return NvVbiosTableStatus::Invalid;
  uint8_t index = strap;
  if (table.version == 0x0a) {
    if (bmp == nullptr || !bmp->info().lvds_strap_table.present || bmp->info().lvds_strap_table.value == 0) [[unlikely]] {
      return NvVbiosTableStatus::Invalid;   // version 0x0a needs the BMP's strap translation table
    }
    if (!rom.rd8(uint64_t{bmp->info().lvds_strap_table.value} + strap, &index)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  return decode_lvds_record(rom, table, index, out);
}

NvVbiosTableStatus read_lvds_panel_edid(const NvVbiosRom& rom, const NvVbiosLvdsTable& table, const NvVbiosBmp* bmp, uint16_t chipset,
                                        uint32_t pixel_khz, uint8_t or_mask, NvVbiosLvdsPanel* out) {
  const bool nv25_28 = chipset >= 0x25 && chipset <= 0x28;
  if (table.version == 0x0a) {
    uint8_t index = 0;
    if (chipset >= 0x17 && chipset < 0x25) {
      const bool second_pair = bmp != nullptr && bmp->info().lvds_single_link_a.present && (bmp->info().lvds_single_link_a.value & 1);
      index = static_cast<uint8_t>((second_pair ? 2 : 0) + (pixel_khz >= table.dual_link_khz ? 1 : 0));
    } else if (nv25_28) {
      index = 0;   // the real VBIOS matches a "pidt" panel-id table (no public layout)
    } else if (chipset == 0x31 || chipset == 0x34) {
      index = pixel_khz >= 140000 ? 3 : pixel_khz >= table.dual_link_khz ? 2 : 0;
    } else {
      return NvVbiosTableStatus::Invalid;   // the document gives no EDID rule for this chip
    }
    return decode_lvds_record(rom, table, index, out);
  }
  NvVbiosLvdsPanel p;
  p.power_off_before_reset = true;
  p.reset_after_clock_change = true;
  p.dual_link = !nv25_28 && pixel_khz >= table.dual_link_khz;
  const uint32_t set = or_mask == 4 ? 1 : 0;
  p.bpp24 = (table.strapless_24bit >> (set * 2 + (p.dual_link ? 1 : 0))) & 1;
  *out = p;
  return NvVbiosTableStatus::Ok;
}

NvVbiosPanelStatus NvVbiosLvds::script_for(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, uint32_t pixel_khz, bool* is_sub,
                                           uint8_t* sub, uint16_t* script) const {
  const uint32_t number = static_cast<uint32_t>(op);
  *is_sub = false;
  *sub = 0;
  *script = 0;
  if (number < 1 || number > 6) [[unlikely]] return NvVbiosPanelStatus::Invalid;
  if (table_.version == 0x0a) {
    *is_sub = true;
    *sub = static_cast<uint8_t>(panel_.script_index[number] + (panel_.link_c_increment && output.or_mask == 4 ? 1 : 0));
    return NvVbiosPanelStatus::Ok;
  }
  const uint32_t set = output.or_mask == 4 ? 1 : 0;
  switch (op) {
    case NvVbiosLvdsOp::Init: return NvVbiosPanelStatus::Ok;   // versions 0x30/0x40 have no init script
    case NvVbiosLvdsOp::PanelOn:
    case NvVbiosLvdsOp::BacklightOn: *script = table_.has_scripts ? table_.panel_on_script[set] : 0; return NvVbiosPanelStatus::Ok;
    case NvVbiosLvdsOp::PanelOff:
    case NvVbiosLvdsOp::BacklightOff: *script = table_.has_scripts ? table_.panel_off_script[set] : 0; return NvVbiosPanelStatus::Ok;
    case NvVbiosLvdsOp::Reset: break;
  }
  if (!table_.has_reset_tables) return NvVbiosPanelStatus::Ok;
  uint16_t clock_table = 0;
  const uint64_t pointer = uint64_t{table_.address} + 15 + 8 * set + (panel_.dual_link ? 4 : 0) + (panel_.bpp24 ? 2 : 0);
  if (!rom_.rd16(pointer, &clock_table)) [[unlikely]] return NvVbiosPanelStatus::Truncated;
  if (clock_table == 0) return NvVbiosPanelStatus::Ok;
  uint64_t record = 0;
  const NvVbiosTableStatus status = walk_clock_table(rom_, clock_table, 4, pixel_khz, &record);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] {
    return status == NvVbiosTableStatus::Truncated ? NvVbiosPanelStatus::Truncated : NvVbiosPanelStatus::Invalid;
  }
  if (!rom_.rd16(record + 2, script)) [[unlikely]] return NvVbiosPanelStatus::Truncated;
  return NvVbiosPanelStatus::Ok;
}

NvVbiosPanelStatus NvVbiosLvds::run_one(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz) {
  bool is_sub = false;
  uint8_t sub = 0;
  uint16_t script = 0;
  const NvVbiosPanelStatus status = script_for(op, output, pixel_khz, &is_sub, &sub, &script);
  if (status != NvVbiosPanelStatus::Ok) [[unlikely]] return status;
  last_op_[head] = static_cast<uint8_t>(op);
  if (!is_sub && script == 0) return NvVbiosPanelStatus::Skipped;
  const bool ok = run_on_head(bar0_, vga_, runner_, is_sub, sub, script, output, head);
  bar0_.write32(kPbusPowerCtrl2, 0);   // some scripts set it and break the video overlay
  if (!ok) [[unlikely]] return NvVbiosPanelStatus::ScriptFailed;
  if (op == NvVbiosLvdsOp::PanelOff && table_.version == 0x0a && panel_.off_delay_ms != 0) {
    time_.delay_us(uint64_t{panel_.off_delay_ms} * 1000);
  }
  return NvVbiosPanelStatus::Ok;
}

NvVbiosPanelStatus NvVbiosLvds::run(NvVbiosLvdsOp op, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz) {
  if (head != 0 && head != 1) [[unlikely]] return NvVbiosPanelStatus::Invalid;
  if (last_op_[head] == static_cast<uint8_t>(op)) return NvVbiosPanelStatus::Skipped;
  bool ran = false;
  if (op == NvVbiosLvdsOp::Init) init_done_ = true;
  if (table_.version < 0x30 && !init_done_) {
    init_done_ = true;
    const NvVbiosPanelStatus status = run_one(NvVbiosLvdsOp::Init, output, head, pixel_khz);
    if (status != NvVbiosPanelStatus::Ok && status != NvVbiosPanelStatus::Skipped) [[unlikely]] return status;
    ran = ran || status == NvVbiosPanelStatus::Ok;
  }
  if (op == NvVbiosLvdsOp::PanelOn && panel_.reset_after_clock_change) {
    const NvVbiosPanelStatus status = run(NvVbiosLvdsOp::Reset, output, head, pixel_khz);
    if (status != NvVbiosPanelStatus::Ok && status != NvVbiosPanelStatus::Skipped) [[unlikely]] return status;
    ran = ran || status == NvVbiosPanelStatus::Ok;
  }
  if (op == NvVbiosLvdsOp::Reset && panel_.power_off_before_reset) {
    const NvVbiosPanelStatus status = run(NvVbiosLvdsOp::PanelOff, output, head, pixel_khz);
    if (status != NvVbiosPanelStatus::Ok && status != NvVbiosPanelStatus::Skipped) [[unlikely]] return status;
    ran = ran || status == NvVbiosPanelStatus::Ok;
  }
  const NvVbiosPanelStatus status = run_one(op, output, head, pixel_khz);
  if (status == NvVbiosPanelStatus::Skipped && ran) return NvVbiosPanelStatus::Ok;
  return status;
}

void NvVbiosLvds::reset_history() {
  last_op_[0] = last_op_[1] = 0;
  init_done_ = false;
}

// --- TMDS --------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_tmds_table(const NvVbiosRom& rom, uint32_t address, NvVbiosTmdsTable* out) {
  if (address == 0) return NvVbiosTableStatus::Absent;
  NvVbiosTmdsTable t;
  t.address = address;
  t.bit_records = true;
  const TableReader r(rom, address);
  if (!r.u8(0, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (t.version != 0x11) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!r.u16(7, &t.script_pointer[0]) || !r.u16(9, &t.script_pointer[1]) || !r.u16(11, &t.clock_table[0]) ||
      !r.u16(13, &t.clock_table[1])) [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus tmds_table_from_bmp(const NvVbiosBmp& bmp, NvVbiosTmdsTable* out) {
  NvVbiosTmdsTable t;
  for (uint32_t i = 0; i < 2; ++i) {
    if (bmp.info().tmds_script_table[i].present) t.clock_table[i] = bmp.info().tmds_script_table[i].value;
  }
  if (t.clock_table[0] == 0 && t.clock_table[1] == 0) return NvVbiosTableStatus::Absent;
  *out = t;
  return NvVbiosTableStatus::Ok;
}

bool tmds_scripts_empty(const NvVbiosRom& rom, const NvVbiosTmdsTable& table) {
  for (uint16_t pointer : table.script_pointer) {
    uint8_t opcode = 0;
    if (pointer != 0 && (!rom.rd8(pointer, &opcode) || opcode != kScriptDone)) return false;
  }
  return true;
}

bool tmds_scripts_apply(uint16_t chipset, uint8_t location) {
  if (location == 0) return true;
  return chipset < 0x17 || chipset == 0x1a || chipset == 0x20;
}

NvVbiosTableStatus tmds_clock_script(const NvVbiosRom& rom, const NvVbiosTmdsTable& table, uint8_t or_mask, uint32_t pixel_khz,
                                     NvVbiosTmdsScript* out) {
  if (or_mask == 0) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint32_t ffs = static_cast<uint32_t>(__builtin_ctz(or_mask)) + 1;
  if (ffs > 3) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint16_t clock_table = table.clock_table[ffs == 1 ? 0 : 1];
  if (clock_table == 0) return NvVbiosTableStatus::Absent;
  uint64_t record = 0;
  const NvVbiosTableStatus status = walk_clock_table(rom, clock_table, table.bit_records ? 4 : 3, pixel_khz, &record);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] return status;
  NvVbiosTmdsScript s;
  if (table.bit_records) {
    if (!rom.rd16(record + 2, &s.script)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (s.script == 0) return NvVbiosTableStatus::Absent;
  } else {
    s.is_sub = true;
    if (!rom.rd8(record + 2, &s.sub)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  }
  *out = s;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTmdsResult run_tmds(const NvVbiosRom& rom, const NvVbiosTmdsTable& table, driver::IRegisterSpace& bar0, NvVbiosVga& vga,
                           INvVbiosScriptRunner& runner, uint16_t chipset, const NvVbiosDcbOutput& output, int head, uint32_t pixel_khz) {
  NvVbiosTmdsResult result;
  if (head != 0 && head != 1) [[unlikely]] {
    result.status = NvVbiosPanelStatus::Invalid;
    return result;
  }
  if (!tmds_scripts_apply(chipset, output.location)) return result;
  NvVbiosTmdsScript script;
  const NvVbiosTableStatus status = tmds_clock_script(rom, table, output.or_mask, pixel_khz, &script);
  if (status == NvVbiosTableStatus::Absent) return result;
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] {
    result.status = status == NvVbiosTableStatus::Truncated ? NvVbiosPanelStatus::Truncated : NvVbiosPanelStatus::Invalid;
    return result;
  }
  if (!run_on_head(bar0, vga, runner, script.is_sub, script.sub, script.script, output, head)) [[unlikely]] {
    result.status = NvVbiosPanelStatus::ScriptFailed;
    return result;
  }
  result.status = NvVbiosPanelStatus::Ok;
  result.bind_dual_link = pixel_khz >= 165000;
  return result;
}

// --- No DCB ------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus make_up_outputs(const NvVbiosBmp* bmp, bool has_bit, bool two_heads, bool tv_encoder_found, bool imac_g4,
                                   NvVbiosMadeUpOutputs* out) {
  if (has_bit) [[unlikely]] return NvVbiosTableStatus::Invalid;   // a BIT image without a usable DCB is an error
  if (bmp == nullptr) [[unlikely]] return NvVbiosTableStatus::Absent;
  const uint8_t all = two_heads ? 3 : 1;
  NvVbiosMadeUpOutputs o;
  auto add = [&](uint8_t type, uint8_t or_mask, uint8_t heads, uint8_t i2c, uint8_t location) {
    NvVbiosDcbOutput& e = o.outputs[o.count];
    e = NvVbiosDcbOutput{};
    e.index = static_cast<uint8_t>(o.count);
    e.type = type;
    e.or_mask = or_mask;
    e.heads = heads;
    e.i2c_index = i2c;
    e.location = location;
    ++o.count;
  };
  const NvVbiosBmpInfo& info = bmp->info();
  if (imac_g4) {
    add(kDcbOutputTmds, 2, all, 0, 1);
    add(kDcbOutputAnalog, 4, all, 1, 0);
  } else {
    add(kDcbOutputAnalog, 2, 1, info.i2c_crt.present ? info.i2c_crt.value : kDcbI2cNone, 0);
    const bool tmds = (info.tmds_script_table[0].present && info.tmds_script_table[0].value != 0) ||
                      (info.tmds_script_table[1].present && info.tmds_script_table[1].value != 0);
    if (tv_encoder_found) {
      add(kDcbOutputTv, 1, all, info.i2c_tv.present ? info.i2c_tv.value : kDcbI2cNone, 1);
    } else if (tmds) {
      add(kDcbOutputTmds, 2, all, info.i2c_panel.present ? info.i2c_panel.value : kDcbI2cNone, 1);
    }
  }
  *out = o;
  return NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
