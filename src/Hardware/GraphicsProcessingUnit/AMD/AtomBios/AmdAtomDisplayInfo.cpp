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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

namespace v14 = fw::display_object_info_table_v1_4;
namespace v15 = fw::display_object_info_table_v1_5;
namespace p2 = fw::atom_display_object_path_v2;
namespace p3 = fw::atom_display_object_path_v3;
namespace rec = fw::atom_common_record_header;
namespace pin = fw::atom_gpio_pin_assignment;

static_assert(v14::display_path.offset == v15::display_path.offset && p2::kSize == p3::kSize);
static_assert(p2::display_objid.offset == p3::display_objid.offset && p2::disp_recordoffset.offset == p3::disp_recordoffset.offset &&
              p2::encoderobjid.offset == p3::encoderobjid.offset && p2::device_tag.offset == p3::device_tag.offset);

constexpr uint32_t kCommonHeader = 4;
// Everything the table reaches lies within a u16 offset plus one record (at most 255 bytes) of its start.
constexpr uint32_t kReach = 0x10000 + 0x100;

enum class List : uint8_t { Display, Encoder, ExtEncoder };

// Walks one record list. Calls visit(type, size, reader of the record) for each record; false when a record header lies outside the image.
template <class Visit>
bool walk_records(const AtomTableReader& table, uint16_t offset, bool* limit_hit, Visit&& visit) {
  if (offset == 0) return true;   // (no list)
  AtomTableReader r = table.at(offset);
  for (uint32_t n = 0; n < kMaxFwRecords; ++n) {
    uint8_t type = 0, size = 0;
    if (!r.u8(rec::record_type, &type) || !r.u8(rec::record_size, &size)) [[unlikely]] return false;
    if (type == fw::ATOM_RECORD_END_TYPE || size == 0) return true;
    if (size > r.remaining()) [[unlikely]] return false;
    visit(type, size, r.first(size));
    r = r.at(size);
  }
  *limit_hit = true;
  return true;
}

void read_bracket(uint8_t type, uint8_t size, const AtomTableReader& r, AtomBracketLayout* b) {
  if (b->present) return;
  if (type == fw::ATOM_BRACKET_LAYOUT_RECORD_TYPE) {
    namespace br = fw::atom_bracket_layout_record;
    // The fixed part; the slots follow at conn_info, as many as the record's size holds (at most conn_num).
    if (size < br::conn_info.offset) return;
    AtomBracketLayout l;
    l.present = true;
    l.length = r.u8_or0(br::bracketlen);
    l.width = r.u8_or0(br::bracketwidth);
    l.connectors = r.u8_or0(br::conn_num);
    namespace slot = fw::atom_connector_layout_info;
    const uint32_t room = (size - br::conn_info.offset) / slot::kSize;
    uint32_t n = room < l.connectors ? room : l.connectors;
    n = n < kMaxBracketConnectors ? n : kMaxBracketConnectors;
    for (uint32_t i = 0; i < n; ++i) {
      const AtomTableReader s = r.at(br::conn_info.offset + i * slot::kSize);
      AtomBracketSlot& out = l.slots[i];
      if (!s.u16(slot::connectorobjid, &out.connector_object) || !s.u8(slot::connector_type, &out.connector_type) ||
          !s.u8(slot::position, &out.position)) [[unlikely]] {
        return;
      }
      l.slot_count = static_cast<uint8_t>(i + 1);
    }
    *b = l;
  } else if (type == fw::ATOM_BRACKET_LAYOUT_V2_RECORD_TYPE) {
    namespace br = fw::atom_bracket_layout_record_v2;
    if (size < br::kSize) return;
    AtomBracketLayout l;
    l.present = true;
    l.v2 = true;
    l.length = r.u8_or0(br::bracketlen);
    l.width = r.u8_or0(br::bracketwidth);
    l.connectors = r.u8_or0(br::conn_num);
    l.mini_type = r.u8_or0(br::mini_type);
    *b = l;
  }
}

void read_display_record(uint8_t crev, uint8_t type, uint8_t size, const AtomTableReader& r, AtomFwDisplayPath* p) {
  read_bracket(type, size, r, &p->bracket);
  switch (type) {
    case fw::ATOM_I2C_RECORD_TYPE:
      if (p->has_i2c || size < fw::atom_i2c_record::kSize) return;
      p->has_i2c = true;
      p->i2c_id = r.u8_or0(fw::atom_i2c_record::i2c_id);
      p->i2c_slave_address = r.u8_or0(fw::atom_i2c_record::i2c_slave_addr);
      return;
    case fw::ATOM_HPD_INT_RECORD_TYPE:
      if (p->has_hpd || size < fw::atom_hpd_int_record::kSize) return;
      p->has_hpd = true;
      p->hpd_pin_id = r.u8_or0(fw::atom_hpd_int_record::pin_id);
      p->hpd_plugged_state = r.u8_or0(fw::atom_hpd_int_record::plugin_pin_state);
      return;
    case fw::ATOM_DISP_CONNECTOR_CAPS_RECORD_TYPE:   // 1.4
      if (crev != 4 || p->has_connector_caps || size < fw::atom_disp_connector_caps_record::kSize) return;
      p->has_connector_caps = true;
      p->connector_caps = r.u32_or0(fw::atom_disp_connector_caps_record::connectcaps);
      return;
    case fw::ATOM_CONNECTOR_CAP_RECORD_TYPE:   // 1.5
      if (crev != 5 || p->has_connector_caps || size < fw::atom_connector_caps_record::kSize) return;
      p->has_connector_caps = true;
      p->connector_caps = r.u16_or0(fw::atom_connector_caps_record::connector_caps);
      return;
    case fw::ATOM_CONNECTOR_SPEED_UPTO:   // 1.5
      if (crev != 5 || p->has_speed || size < fw::atom_connector_speed_record::kSize) return;
      p->has_speed = true;
      p->speed = decode_connector_speed(r.u32_or0(fw::atom_connector_speed_record::connector_max_speed));
      return;
    case fw::ATOM_CONNECTOR_HPDPIN_LUT_RECORD_TYPE:
      if (p->has_hpd_lut || size < fw::atom_connector_hpdpin_lut_record::kSize) return;
      p->has_hpd_lut = true;
      for (uint32_t i = 0; i < 8; ++i) p->hpd_pin_map[i] = r.u8_or0(AtomField{fw::atom_connector_hpdpin_lut_record::hpd_pin_map.offset + i, 1});
      return;
    case fw::ATOM_CONNECTOR_AUXDDC_LUT_RECORD_TYPE:
      if (p->has_aux_ddc_lut || size < fw::atom_connector_auxddc_lut_record::kSize) return;
      p->has_aux_ddc_lut = true;
      for (uint32_t i = 0; i < 8; ++i) p->aux_ddc_map[i] = r.u8_or0(AtomField{fw::atom_connector_auxddc_lut_record::aux_ddc_map.offset + i, 1});
      return;
    case fw::ATOM_CONNECTOR_FORCED_TMDS_CAP_RECORD_TYPE:
      if (p->has_forced_tmds || size < fw::atom_connector_forced_tmds_cap_record::kSize) return;
      p->has_forced_tmds = true;
      p->max_tmds_clock_2_5mhz = r.u8_or0(fw::atom_connector_forced_tmds_cap_record::maxtmdsclkrate_in2_5mhz);
      return;
    default:
      return;
  }
}

}  // namespace

AtomConnectorSpeed decode_connector_speed(uint32_t mbps) {
  AtomConnectorSpeed s;
  s.max_mbps = mbps;
  s.hbr2 = mbps >= 5400;
  s.hdmi_6g = mbps >= 5940;
  s.hbr3 = mbps >= 8100;
  s.uhbr10 = mbps >= 10000;
  s.uhbr13_5 = mbps >= 13500;
  s.uhbr20 = mbps >= 20000;
  return s;
}

uint32_t AtomFwDisplayInfo::connector_count() const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < count && i < kMaxFwDisplayPaths; ++i) n += paths[i].counts();
  return n;
}

const AtomFwDisplayPath* AtomFwDisplayInfo::find_by_connector(uint16_t object) const {
  for (uint32_t i = 0; i < count && i < kMaxFwDisplayPaths; ++i)
    if (paths[i].counts() && paths[i].display_object == object) return &paths[i];
  return nullptr;
}

const AtomFwDisplayPath* AtomFwDisplayInfo::find_by_encoder(uint16_t object) const {
  for (uint32_t i = 0; i < count && i < kMaxFwDisplayPaths; ++i)
    if (paths[i].counts() && paths[i].encoder_object == object) return &paths[i];
  return nullptr;
}

AtomError read_display_object_info(const AmdAtomImage& image, AtomFwDisplayInfo* info) {
  info->crev = 0;
  info->supported_devices = 0;
  info->declared = 0;
  info->count = 0;
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kdisplayobjectinfo);
  if (!table.present()) [[unlikely]] return table.error;
  if (table.frev != 1 || (table.crev != 4 && table.crev != 5)) [[unlikely]] return AtomError::BadRevision;
  const uint8_t crev = table.crev;
  const AtomTableReader t(image, table.offset, kReach);
  uint8_t declared = 0;
  uint16_t supported = 0;
  if (!t.u16(v14::supporteddevices, &supported) || !t.u8(v14::number_of_path, &declared)) [[unlikely]] return AtomError::TableMalformed;
  if (declared > kMaxFwDisplayPaths) [[unlikely]] return AtomError::TableMalformed;
  info->crev = crev;
  info->supported_devices = supported;
  info->declared = declared;
  for (uint32_t i = 0; i < declared; ++i) {
    const AtomTableReader e = t.at(v14::display_path.offset + i * p2::kSize);
    AtomFwDisplayPath& p = info->paths[i];
    p = AtomFwDisplayPath();
    if (!e.u16(p2::display_objid, &p.display_object) || !e.u16(p2::disp_recordoffset, &p.display_records) ||
        !e.u16(p2::encoderobjid, &p.encoder_object) || !e.u16(p2::device_tag, &p.device_tag)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (crev == 4) {
      uint8_t priority = 0;
      if (!e.u16(p2::extencoderobjid, &p.ext_encoder_object) || !e.u16(p2::encoder_recordoffset, &p.encoder_records) ||
          !e.u16(p2::extencoder_recordoffset, &p.ext_encoder_records) || !e.u8(p2::priority_id, &priority)) [[unlikely]] {
        return AtomError::TableMalformed;
      }
      p.priority = priority;
    }
    bool limit = false;
    bool ok = walk_records(t, p.display_records, &limit, [&](uint8_t type, uint8_t size, const AtomTableReader& r) {
      read_display_record(crev, type, size, r, &p);
    });
    // 1.4 only: the encoder's records (encoder caps) and the external encoder's.
    if (crev == 4) {
      ok = ok && walk_records(t, p.encoder_records, &limit, [&](uint8_t type, uint8_t size, const AtomTableReader& r) {
        read_bracket(type, size, r, &p.bracket);
        if (type != fw::ATOM_ENCODER_CAP_RECORD_TYPE || p.has_encoder_caps || size < fw::atom_encoder_caps_record::kSize) return;
        p.has_encoder_caps = true;
        p.encoder_caps.raw = r.u32_or0(fw::atom_encoder_caps_record::encodercaps);
      });
      ok = ok && walk_records(t, p.ext_encoder_records, &limit, [&](uint8_t type, uint8_t size, const AtomTableReader& r) {
        read_bracket(type, size, r, &p.bracket);
      });
    }
    if (!ok) [[unlikely]] {
      info->count = 0;
      return AtomError::TableMalformed;
    }
    p.record_limit_hit = limit;
    info->count = static_cast<uint8_t>(i + 1);
  }
  return AtomError::None;
}

AtomError fw_i2c_pin(const AmdAtomImage& image, uint8_t i2c_id, AtomFwGpioPin* out) {
  *out = AtomFwGpioPin();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kgpio_pin_lut);
  if (!table.present()) [[unlikely]] return table.error;
  if (table.crev != 1) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader t(image, table);
  const uint32_t count = table.size < kCommonHeader ? 0 : (table.size - kCommonHeader) / pin::kSize;
  // The hardware-capable bit (7), engine id (6:4) and line mux (3:0) together are the whole id byte.
  constexpr uint8_t kMatch = 0x80 | 0x70 | 0x0F;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = t.at(kCommonHeader + i * pin::kSize);
    AtomFwGpioPin p;
    if (!e.u32(pin::data_a_reg_index, &p.register_index) || !e.u8(pin::gpio_bitshift, &p.bit_shift) ||
        !e.u8(pin::gpio_mask_bitshift, &p.mask_bit_shift) || !e.u8(pin::gpio_id, &p.gpio_id)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if ((p.gpio_id & kMatch) == (i2c_id & kMatch)) {
      *out = p;
      return AtomError::None;
    }
  }
  return AtomError::TableMalformed;
}

}  // namespace hardware::amd_atom
