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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"

namespace hardware {
namespace nv_vbios {

namespace {

inline uint32_t bits(uint32_t value, uint32_t low, uint32_t count) { return (value >> low) & ((1u << count) - 1); }

// A u16 header pointer at `field`, present only when the header covers it.
[[nodiscard]] bool header_pointer(const NvVbiosRom& rom, const NvVbiosDcbHeader& h, uint32_t field, uint16_t* out) {
  *out = 0;
  if (field + 2u > h.header_length) return true;
  return rom.rd16(h.address + field, out);
}

// One DCB 4.x word pair of the quirk replacement lists (section 16).
struct WordPair {
  uint32_t conn, conf;
};
constexpr WordPair kXfx0ca3[] = {{0x02001300, 0x00000028}, {0x01010312, 0x00020030}, {0x01010310, 0x00000028}, {0x02022362, 0x00020010}};
constexpr WordPair kXfx0615[] = {{0x02002300, 0x00000028}, {0x01010312, 0x00020030}, {0x04020310, 0x00000028}, {0x02021322, 0x00020010}};

// The per-entry board quirks. False drops the entry.
[[nodiscard]] bool entry_quirk(const NvVbiosPciIds& ids, uint32_t* conn, uint32_t* conf) {
  if (ids.is(0x040d, 0x1028, 0x019b) && *conn == 0x02026312 && *conf == 0x00000020) return false;
  if (ids.is(0x0201, 0x1462, 0x8851) && *conn == 0xf2005014 && *conf == 0xffffffff) {
    // A TMDS output on I2C 1, heads value 1, OR B; made up, so off-chip (location 1) as every made-up digital output.
    *conn = uint32_t{kDcbOutputTmds} | 1u << 4 | 1u << 8 | 1u << 20 | 2u << 24;
    *conf = 0;
    return true;
  }
  if (ids.is(0x0421, 0x3842, 0xc793)) {
    if (*conn == 0x02000300) *conn = 0x02011300;
    else if (*conn == 0x02011300) *conn = 0x02000300;
    else if (*conn == 0x04011310) *conn = 0x04000310;
    else if (*conn == 0x02011312) *conn = 0x02000312;
  }
  return true;
}

uint8_t dp_bw_code(uint32_t rate) {
  constexpr uint8_t kCodes[4] = {0x06, 0x0a, 0x14, 0x1e};
  return kCodes[rate > 3 ? 3 : rate];
}

uint8_t dp_lane_count(uint32_t field) {
  if (field == 0x0f || field == 4) return 4;
  if (field == 3 || field == 2) return 2;
  return 1;
}

uint8_t lowest_bit_index_plus_one(uint8_t value) { return value == 0 ? 0 : static_cast<uint8_t>(__builtin_ctz(value) + 1); }

}  // namespace

// --- Header ------------------------------------------------------------------------------------------------------------------------------

NvVbiosTableStatus parse_dcb_header(const NvVbiosRom& rom, uint16_t chipset, bool has_bit, const NvVbiosBmp* bmp, NvVbiosDcbHeader* out) {
  *out = NvVbiosDcbHeader{};
  if (chipset == 0x04) return NvVbiosTableStatus::Absent;
  if (!has_bit && (bmp == nullptr || !bmp->info().dcb_pointer_valid)) return NvVbiosTableStatus::Absent;
  uint16_t pointer = 0;
  if (!rom.rd16(kDcbPointer, &pointer)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (pointer == 0) return NvVbiosTableStatus::Absent;
  NvVbiosDcbHeader h;
  h.address = pointer;
  if (!rom.rd8(h.address, &h.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.version == 0) return NvVbiosTableStatus::Absent;
  if (h.version >= 0x42 || h.version < 0x15) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;

  uint32_t signature = 0;
  if (h.version >= 0x30) {
    if (!rom.rd8(h.address + 1, &h.header_length) || !rom.rd8(h.address + 2, &h.entry_count) ||
        !rom.rd8(h.address + 3, &h.entry_length) || !rom.rd32(h.address + 6, &signature)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    if (signature != kDcbSignature || h.header_length < 10 || h.entry_length < 8) [[unlikely]] return NvVbiosTableStatus::Invalid;
    if (!header_pointer(rom, h, 0x04, &h.i2c_table) || !header_pointer(rom, h, 0x0a, &h.gpio_table) ||
        !header_pointer(rom, h, 0x0c, &h.input_devices_table) || !header_pointer(rom, h, 0x0e, &h.personal_cinema_table) ||
        !header_pointer(rom, h, 0x10, &h.spread_spectrum_table) || !header_pointer(rom, h, 0x12, &h.extdev_table) ||
        !header_pointer(rom, h, 0x14, &h.connector_table) || !header_pointer(rom, h, 0x17, &h.hdtv_table) ||
        !header_pointer(rom, h, 0x19, &h.switched_outputs_table)) [[unlikely]] {
      return NvVbiosTableStatus::Truncated;
    }
    if (h.header_length >= 0x17) {
      if (!rom.rd8(h.address + 0x16, &h.flags)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      h.has_flags = true;
    }
    *out = h;
    return NvVbiosTableStatus::Ok;
  }

  if (!rom.rd16(h.address + 2, &h.i2c_table)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (h.i2c_table <= h.address) [[unlikely]] return NvVbiosTableStatus::Invalid;
  const uint32_t span = h.i2c_table - h.address;
  if (h.version >= 0x20) {
    if (!rom.rd32(h.address + 4, &signature)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (signature != kDcbSignature) [[unlikely]] return NvVbiosTableStatus::Invalid;
    h.header_length = 8;
    h.entry_length = 8;
    h.entry_count = static_cast<uint8_t>(span / 8 > 0xff ? 0xff : span / 8);
  } else {
    if (h.address < 7) [[unlikely]] return NvVbiosTableStatus::Invalid;
    constexpr uint8_t kDevRec[7] = {'D', 'E', 'V', '_', 'R', 'E', 'C'};
    for (uint32_t i = 0; i < 7; ++i) {
      uint8_t c = 0;
      if (!rom.rd8(h.address - 7 + i, &c)) [[unlikely]] return NvVbiosTableStatus::Truncated;
      if (c != kDevRec[i]) [[unlikely]] return NvVbiosTableStatus::Invalid;
    }
    h.header_length = 4;
    h.entry_length = 10;
    h.entry_count = static_cast<uint8_t>(span / 10 > 0xff ? 0xff : span / 10);
  }

  if (h.version >= 0x22 && h.address >= 0x0f) {
    uint8_t marker = 0, config = 0, line = 0;
    if (!rom.rd8(h.address - 1, &marker)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (marker >= 0x13 && !rom.rd16(h.address - 0x0f, &h.gpio_table)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    if (!rom.rd8(h.address - 5, &config) || !rom.rd8(h.address - 4, &line)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    h.tv_dac_gpio_present = (config & 0x01) != 0;
    h.tv_dac_gpio_active_low = (config & 0x02) != 0;
    h.tv_dac_gpio_line = line >> 4;
  }
  *out = h;
  return NvVbiosTableStatus::Ok;
}

// --- Output entries ----------------------------------------------------------------------------------------------------------------------

uint16_t NvVbiosDcbOutput::hasht() const {
  const uint16_t ext = location != 0 ? static_cast<uint16_t>(extdev << 8) : 0;
  return static_cast<uint16_t>(ext | location << 4 | type);
}

uint16_t NvVbiosDcbOutput::hashm(uint8_t dcb_version) const {
  const uint16_t l = dcb_version >= 0x40 ? link : 0;
  return static_cast<uint16_t>(heads << 8 | l << 6 | or_mask);
}

uint16_t dcb_hashm_for_head(const NvVbiosDcbOutput& output, uint8_t head) {
  return static_cast<uint16_t>((0x100u << (head & 3)) | uint32_t{lowest_bit_index_plus_one(output.link)} << 6 | output.or_mask);
}

bool decode_dcb_output(uint8_t version, uint32_t conn, uint32_t conf, uint8_t index, NvVbiosDcbOutput* out) {
  NvVbiosDcbOutput o;
  o.index = index;
  o.conn = conn;
  o.conf = conf;

  if (version < 0x20) {
    // DCB 1.5 (section 6, "Output entries, DCB 1.5").
    switch (conn & 0x0f) {
      case 0: o.type = kDcbOutputAnalog; break;
      case 1: o.type = kDcbOutputTv; break;
      case 2:
      case 4: o.type = (conn & 0x10) != 0 ? kDcbOutputLvds : kDcbOutputTmds; break;
      case 3: o.type = kDcbOutputLvds; break;
      default: return false;
    }
    o.i2c_index = static_cast<uint8_t>(bits(conn, 14, 4));
    o.heads = static_cast<uint8_t>(bits(conn, 18, 3) + 1);
    o.or_mask = o.heads;
    o.location = static_cast<uint8_t>(bits(conn, 21, 4));
    o.bus = static_cast<uint8_t>(bits(conn, 25, 3));
    if (o.type == kDcbOutputAnalog) o.crt_max_khz = (conf & 0xffff) * 10;
    if (o.type == kDcbOutputLvds) {
      o.lvds_power_scripts = true;
      o.lvds_use_straps = bits(conn, 8, 6) != 0x10;
    }
    if (o.type == kDcbOutputTv && o.location == 0) o.i2c_index = kDcbI2cNone;
    *out = o;
    return true;
  }

  o.type = static_cast<uint8_t>(bits(conn, 0, 4));
  o.i2c_index = static_cast<uint8_t>(bits(conn, 4, 4));
  o.heads = static_cast<uint8_t>(bits(conn, 8, 4));
  o.connector = static_cast<uint8_t>(bits(conn, 12, 4));
  o.bus = static_cast<uint8_t>(bits(conn, 16, 4));
  o.location = static_cast<uint8_t>(bits(conn, 20, 2));
  o.not_boot_display = bits(conn, 22, 1) != 0;
  o.bbdr = bits(conn, 23, 1) != 0;
  o.or_mask = static_cast<uint8_t>(bits(conn, 24, 4));
  o.virtual_device = bits(conn, 28, 1) != 0;
  o.i2c_upper_default = bits(conf, 20, 1) != 0;

  switch (o.type) {
    case kDcbOutputAnalog:
      o.crt_max_khz = version < 0x30 ? (conf & 0xffff) * 10 : (conf & 0xff) * 10000;
      break;
    case kDcbOutputTv:
      o.tv_component = version >= 0x30 && bits(conf, 7, 1) != 0;
      if (version >= 0x40) o.tv_sdtv_format = static_cast<uint8_t>(bits(conf, 0, 3));
      o.tv_dac = static_cast<uint8_t>(bits(conf, 16, 4) << 4 | bits(conf, 4, 4));
      o.tv_encoder = static_cast<uint8_t>(bits(conf, 8, 8));
      o.tv_e = bits(conf, 20, 1) != 0;
      o.tv_connectors = static_cast<uint8_t>(bits(conf, 21, 2));
      o.tv_hdtv_format = static_cast<uint8_t>(bits(conf, 23, 4));
      break;
    case kDcbOutputLvds:
      if (version < 0x22) {
        o.lvds_use_straps = true;
        o.lvds_power_scripts = (conf & 0x0c) != 0;
      } else {
        o.lvds_use_straps = (conf & 0x01) != 0;
        o.lvds_edid_acpi = (conf & 0x02) != 0;
        o.lvds_power_scripts = (conf & 0x04) != 0;
        o.link = static_cast<uint8_t>(bits(conf, 4, 2));
      }
      break;
    case kDcbOutputTmds:
      if (version >= 0x22 && version < 0x30) o.tmds_slave = static_cast<uint8_t>(bits(conf, 4, 3));
      else if (version >= 0x30 && version < 0x40) o.tmds_slave = static_cast<uint8_t>(bits(conf, 8, 3));
      break;
    default:
      break;
  }

  if (version >= 0x40 && o.is_digital()) {
    o.dfp = true;
    o.link = static_cast<uint8_t>(bits(conf, 4, 2));
    o.dfp_edid_source = static_cast<uint8_t>(bits(conf, 0, 2));
    o.dfp_power_control = static_cast<uint8_t>(bits(conf, 2, 2));
    o.dfp_hdmi_allowed = bits(conf, 17, 1) != 0;
    o.pad_macros = version >= 0x41;
    if (o.location != 0) o.extdev = static_cast<uint8_t>(bits(conf, 8, 8));
    if (o.type == kDcbOutputDp) {
      o.dp_link_bw = dp_bw_code(bits(conf, 21, 3));
      o.dp_lanes = dp_lane_count(bits(conf, 24, 4));
    }
    o.dual_link = o.link == 3;
  } else if (o.type == kDcbOutputTmds || o.type == kDcbOutputLvds) {
    const uint8_t low = static_cast<uint8_t>(o.or_mask & (0u - o.or_mask));
    o.dual_link = o.or_mask != 0 && o.or_mask == 3 * low;
  }
  if (o.type == kDcbOutputTv && o.location == 0) o.i2c_index = kDcbI2cNone;
  *out = o;
  return true;
}

bool NvVbiosDcb::add(uint32_t conn, uint32_t conf, uint8_t index) {
  NvVbiosDcbOutput o;
  if (!decode_dcb_output(header_.version, conn, conf, index, &o)) return false;
  if (count_ >= kMaxOutputs) [[unlikely]] {
    overflowed_ = true;
    return true;
  }
  outputs_[count_++] = o;
  return true;
}

void NvVbiosDcb::merge_below_21() {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    NvVbiosDcbOutput& o = outputs_[i];
    bool merged = false;
    for (uint32_t j = 0; j < kept; ++j) {
      NvVbiosDcbOutput& k = outputs_[j];
      if (k.i2c_index == o.i2c_index && k.type == o.type && k.location == o.location && k.or_mask == o.or_mask) {
        k.heads = static_cast<uint8_t>(k.heads | o.heads);
        merged = true;
        break;
      }
    }
    if (!merged) outputs_[kept++] = o;
  }
  count_ = kept;
}

NvVbiosTableStatus NvVbiosDcb::open(const NvVbiosRom& rom, uint16_t chipset, bool has_bit, const NvVbiosBmp* bmp, const NvVbiosPciIds& ids) {
  count_ = 0;
  overflowed_ = false;
  connector_table_trusted_ = true;
  const NvVbiosTableStatus status = parse_dcb_header(rom, chipset, has_bit, bmp, &header_);
  if (status != NvVbiosTableStatus::Ok) return status;

  const WordPair* replacement = nullptr;
  uint32_t replacement_count = 0;
  if (ids.is(0x0ca3, 0x1682, 0x3003)) {
    replacement = kXfx0ca3;
    replacement_count = sizeof(kXfx0ca3) / sizeof(kXfx0ca3[0]);
  } else if (ids.is(0x0615, 0x1682, 0x2605)) {
    replacement = kXfx0615;
    replacement_count = sizeof(kXfx0615) / sizeof(kXfx0615[0]);
  }
  if (replacement != nullptr) {
    for (uint32_t i = 0; i < replacement_count; ++i) {
      if (!add(replacement[i].conn, replacement[i].conf, static_cast<uint8_t>(i))) break;
    }
    return NvVbiosTableStatus::Ok;
  }

  NvVbiosTableStatus result = NvVbiosTableStatus::Ok;
  const uint32_t conf_offset = header_.version < 0x20 ? 6 : 4;
  for (uint32_t i = 0; i < header_.entry_count; ++i) {
    const uint64_t at = uint64_t{header_.first_entry()} + uint64_t{i} * header_.entry_length;
    uint32_t conn = 0, conf = 0;
    if (!rom.rd32(at, &conn)) [[unlikely]] {
      result = NvVbiosTableStatus::Truncated;
      break;
    }
    if (conn == 0x00000000 || conn == 0xffffffff) break;
    if (header_.version >= 0x20 && (conn & 0x0f) == kDcbOutputEol) break;
    if (!rom.rd32(at + conf_offset, &conf)) [[unlikely]] {
      result = NvVbiosTableStatus::Truncated;
      break;
    }
    if (!entry_quirk(ids, &conn, &conf)) continue;
    if (header_.version >= 0x20) {
      const uint8_t type = conn & 0x0f;
      if (type == kDcbOutputEol) break;
      if (type == kDcbOutputUnused) continue;
    }
    if (!add(conn, conf, static_cast<uint8_t>(i))) break;
  }
  if (header_.version < 0x21) merge_below_21();
  return result;
}

bool NvVbiosDcb::make_up_connectors(const NvVbiosPciIds& ids) {
  if (!ids.is(0x0392, 0x107d, 0x20a2)) {
    for (uint32_t i = 0; i < count_; ++i) {
      if (outputs_[i].connector != 0) return false;
    }
  }
  uint8_t next = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    NvVbiosDcbOutput& o = outputs_[i];
    bool shared = false;
    if (o.i2c_index != kDcbI2cNone) {
      for (uint32_t j = 0; j < i; ++j) {
        if (outputs_[j].i2c_index == o.i2c_index) {
          o.connector = outputs_[j].connector;
          shared = true;
          break;
        }
      }
    }
    if (!shared) o.connector = next++;
  }
  connector_table_trusted_ = count_ <= 1;
  return true;
}

bool NvVbiosDcb::set_output_words(uint32_t index, uint32_t conn, uint32_t conf) {
  if (index >= count_) [[unlikely]] return false;
  NvVbiosDcbOutput o;
  if (!decode_dcb_output(header_.version, conn, conf, outputs_[index].index, &o)) [[unlikely]] return false;
  outputs_[index] = o;
  return true;
}

void NvVbiosDcb::disable_output(uint32_t index) {
  if (index >= count_) [[unlikely]] return;
  outputs_[index].type = kDcbOutputUnused;
  outputs_[index].conn |= 0x0f;
}

// --- Connector table ---------------------------------------------------------------------------------------------------------------------

uint8_t hotplug_gpio_function(uint8_t hotplug_select) {
  constexpr uint8_t kFunctions[7] = {0x07, 0x08, 0x51, 0x52, 0x5e, 0x5f, 0x60};
  const uint8_t select = hotplug_select & 0x7f;
  return select == 0 ? 0 : kFunctions[__builtin_ctz(select)];
}

NvVbiosTableStatus parse_connector_table(const NvVbiosRom& rom, const NvVbiosDcbHeader& dcb, NvVbiosConnectorTable* out) {
  *out = NvVbiosConnectorTable{};
  if (dcb.version < 0x30 || dcb.header_length < 0x16 || dcb.connector_table == 0) return NvVbiosTableStatus::Absent;
  NvVbiosConnectorTable t;
  t.address = dcb.connector_table;
  if (!rom.rd8(t.address, &t.version)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  if (t.version != 0x30 && t.version != 0x40) [[unlikely]] return NvVbiosTableStatus::UnknownVersion;
  if (!rom.rd8(t.address + 1, &t.header_length) || !rom.rd8(t.address + 2, &t.entry_count) || !rom.rd8(t.address + 3, &t.entry_length))
      [[unlikely]] {
    return NvVbiosTableStatus::Truncated;
  }
  if (t.header_length < 4 || t.entry_length < 2) [[unlikely]] return NvVbiosTableStatus::Invalid;
  if (t.header_length >= 5) {
    if (!rom.rd8(t.address + 4, &t.platform)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    t.has_platform = true;
  }
  *out = t;
  return NvVbiosTableStatus::Ok;
}

NvVbiosTableStatus read_connector(const NvVbiosRom& rom, const NvVbiosConnectorTable& table, uint8_t index, NvVbiosConnector* out) {
  *out = NvVbiosConnector{};
  if (table.address == 0 || index >= table.entry_count) return NvVbiosTableStatus::Absent;
  const uint64_t at = uint64_t{table.address} + table.header_length + uint64_t{index} * table.entry_length;
  NvVbiosConnector c;
  c.index = index;
  if (table.entry_length >= 4) {
    if (!rom.rd32(at, &c.raw)) [[unlikely]] return NvVbiosTableStatus::Truncated;
  } else {
    uint16_t raw = 0;
    if (!rom.rd16(at, &raw)) [[unlikely]] return NvVbiosTableStatus::Truncated;
    c.raw = raw;
  }
  const uint32_t r = c.raw;
  c.type = static_cast<uint8_t>(bits(r, 0, 8));
  c.location = static_cast<uint8_t>(bits(r, 8, 4));
  c.hotplug = static_cast<uint8_t>(bits(r, 12, 2) | bits(r, 16, 2) << 2 | bits(r, 24, 3) << 4);
  c.dp2dvi = static_cast<uint8_t>(bits(r, 14, 2) | bits(r, 18, 2) << 2);
  c.aux_select = static_cast<uint8_t>(bits(r, 20, 4));
  c.psr_frame_lock = bits(r, 27, 1) != 0;
  c.lcd_id = static_cast<uint8_t>(bits(r, 28, 3));
  c.hotplug_function = hotplug_gpio_function(c.hotplug);
  *out = c;
  return c.skip() ? NvVbiosTableStatus::Absent : NvVbiosTableStatus::Ok;
}

}  // namespace nv_vbios
}  // namespace hardware
