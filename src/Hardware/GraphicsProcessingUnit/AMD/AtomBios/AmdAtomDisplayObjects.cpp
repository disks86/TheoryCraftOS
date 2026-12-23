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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDisplayObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

namespace gpio = legacy::ATOM_GPIO_I2C_ASSIGMENT;
namespace pin = legacy::ATOM_GPIO_PIN_ASSIGNMENT;
namespace oh = legacy::ATOM_OBJECT_HEADER;
namespace path = legacy::ATOM_DISPLAY_OBJECT_PATH;
namespace paths_table = legacy::ATOM_DISPLAY_OBJECT_PATH_TABLE;
namespace object = legacy::ATOM_OBJECT;
namespace object_table = legacy::ATOM_OBJECT_TABLE;
namespace record = legacy::ATOM_COMMON_RECORD_HEADER;

constexpr uint32_t kCommonHeader = 4;
// Everything the Object_Header reaches lies within a u16 offset plus one structure of its start.
constexpr uint32_t kObjectHeaderReach = 0x10000 + 0x200;

// 12.2 step 3, indexed by the connector object id (0-21).
constexpr AtomConnectorType kConnectorTypes[22] = {
    AtomConnectorType::Unknown,   AtomConnectorType::DviI,    AtomConnectorType::DviI,    AtomConnectorType::DviD,      AtomConnectorType::DviD,
    AtomConnectorType::Vga,       AtomConnectorType::Composite, AtomConnectorType::Svideo, AtomConnectorType::Unknown,  AtomConnectorType::Unknown,
    AtomConnectorType::Din9,      AtomConnectorType::Unknown, AtomConnectorType::HdmiA,   AtomConnectorType::HdmiB,     AtomConnectorType::Lvds,
    AtomConnectorType::Din9,      AtomConnectorType::Unknown, AtomConnectorType::Unknown, AtomConnectorType::Unknown,   AtomConnectorType::DisplayPort,
    AtomConnectorType::Edp,       AtomConnectorType::Unknown,
};

// 12.4: HPD pins by bit position of the HPD GPIO register (index = pin - 1).
constexpr uint8_t kHpdBits[6] = {0, 8, 16, 24, 26, 28};

// The record list of an object (12.2 "Records"). Calls `visit(type, record_reader)` for each record; false when a record lies outside the image.
template <class Visit>
bool walk_records(const AtomTableReader& header, uint16_t record_offset, Visit&& visit) {
  AtomTableReader r = header.at(record_offset);
  // Each record is at least 1 byte long, so the walk ends within the reach of the reader.
  for (uint32_t guard = 0; guard < kObjectHeaderReach; ++guard) {
    uint8_t type = 0, size = 0;
    if (!r.u8(record::ucRecordType, &type) || !r.u8(record::ucRecordSize, &size)) [[unlikely]] return false;
    if (type == 0 || type > legacy::ATOM_MAX_OBJECT_RECORD_NUMBER || size == 0) return true;   // (ATOM_RECORD_END_TYPE included)
    if (size > r.remaining()) [[unlikely]] return false;
    visit(type, size, r.first(size));
    r = r.at(size);
  }
  return false;
}

// Finds `object_id` in an object table at `table_offset`; returns its ATOM_OBJECT reader through *entry. False: not there (or outside).
bool find_object(const AtomTableReader& header, uint16_t table_offset, uint16_t object_id, AtomTableReader* entry, bool* malformed) {
  if (table_offset == 0) return false;   // (a board without routers has no router table)
  const AtomTableReader table = header.at(table_offset);
  uint8_t count = 0;
  if (!table.u8(object_table::ucNumberOfObjects, &count)) [[unlikely]] {
    *malformed = true;
    return false;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = table.at(object_table::asObjects.offset + i * object::kSize);
    uint16_t id = 0;
    if (!e.u16(object::usObjectID, &id)) [[unlikely]] {
      *malformed = true;
      return false;
    }
    if (id == object_id) {
      *entry = e;
      return true;
    }
  }
  return false;
}

AtomError read_encoder(const AtomTableReader& header, uint16_t encoder_table, AtomPathEncoder* enc) {
  enc->linkb = decode_object_id(enc->object).enum_id == 2;
  bool malformed = false;
  AtomTableReader entry = header;
  if (!find_object(header, encoder_table, enc->object, &entry, &malformed)) return malformed ? AtomError::TableMalformed : AtomError::None;
  enc->found = true;
  uint16_t records = 0;
  if (!entry.u16(object::usRecordOffset, &records)) [[unlikely]] return AtomError::TableMalformed;
  const bool ok = walk_records(header, records, [&](uint8_t type, uint8_t, const AtomTableReader& r) {
    if (type != legacy::ATOM_ENCODER_CAP_RECORD_TYPE || enc->has_cap_record) return;
    uint16_t cap = 0;
    if (!r.u16(legacy::ATOM_ENCODER_CAP_RECORD::usEncoderCap, &cap)) return;   // (a record too short for its field: ignored)
    enc->has_cap_record = true;
    enc->hbr2_capable = legacy::ATOM_ENCODER_CAP_RECORD::usHBR2Cap.take(cap) != 0;
    enc->hbr2_enabled = legacy::ATOM_ENCODER_CAP_RECORD::usHBR2En.take(cap) != 0;
  });
  return ok ? AtomError::None : AtomError::TableMalformed;
}

AtomError read_router(const AtomTableReader& header, uint16_t router_table, uint16_t connector, AtomPathRouter* router) {
  bool malformed = false;
  AtomTableReader entry = header;
  if (!find_object(header, router_table, router->object, &entry, &malformed)) return malformed ? AtomError::TableMalformed : AtomError::None;
  router->found = true;
  uint16_t src_dst = 0, records = 0;
  if (!entry.u16(object::usSrcDstTableOffset, &src_dst) || !entry.u16(object::usRecordOffset, &records)) [[unlikely]] return AtomError::TableMalformed;
  // ucNumberOfSrc, that many u16 sources, ucNumberOfDst, that many u16 destinations.
  const AtomTableReader list = header.at(src_dst);
  uint8_t sources = 0, destinations = 0;
  if (!list.u8(0, &sources)) [[unlikely]] return AtomError::TableMalformed;
  const uint32_t dst_at = 1 + uint32_t{sources} * 2;
  if (!list.u8(dst_at, &destinations)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < destinations; ++i) {
    uint16_t id = 0;
    if (!list.u16(dst_at + 1 + i * 2, &id)) [[unlikely]] return AtomError::TableMalformed;
    if (id == connector) {
      router->position = static_cast<uint8_t>(i);
      break;
    }
  }
  constexpr uint32_t kMuxStateOffset = legacy::ATOM_ROUTER_DDC_PATH_SELECT_RECORD::ucMuxState.offset;
  static_assert(kMuxStateOffset == legacy::ATOM_ROUTER_DATA_CLOCK_PATH_SELECT_RECORD::ucMuxState.offset);
  const bool ok = walk_records(header, records, [&](uint8_t type, uint8_t size, const AtomTableReader& r) {
    if (type == legacy::ATOM_I2C_RECORD_TYPE) {
      uint8_t line = 0, address = 0;
      if (!r.u8(legacy::ATOM_I2C_RECORD::sucI2cId, &line) || !r.u8(legacy::ATOM_I2C_RECORD::ucI2CAddr, &address)) return;
      router->has_i2c = true;
      router->i2c_line = line;
      router->i2c_address = address >> 1;
      return;
    }
    const bool ddc = type == legacy::ATOM_ROUTER_DDC_PATH_SELECT_RECORD_TYPE;
    const bool cd = type == legacy::ATOM_ROUTER_DATA_CLOCK_PATH_SELECT_RECORD_TYPE;
    if (!ddc && !cd) return;
    // The mux-state array is indexed by the connector's position, within the record's own size.
    if (router->position == 0xFF || kMuxStateOffset + router->position >= size) return;
    uint8_t mux_type = 0, mux_pin = 0, state = 0;
    if (!r.u8(legacy::ATOM_ROUTER_DDC_PATH_SELECT_RECORD::ucMuxType, &mux_type) ||
        !r.u8(legacy::ATOM_ROUTER_DDC_PATH_SELECT_RECORD::ucMuxControlPin, &mux_pin) || !r.u8(kMuxStateOffset + router->position, &state)) {
      return;
    }
    if (ddc) {
      router->has_ddc_mux = true;
      router->ddc_mux_type = mux_type, router->ddc_mux_pin = mux_pin, router->ddc_mux_state = state;
    } else {
      router->has_cd_mux = true;
      router->cd_mux_type = mux_type, router->cd_mux_pin = mux_pin, router->cd_mux_state = state;
    }
  });
  return ok ? AtomError::None : AtomError::TableMalformed;
}

AtomError read_connector(const AtomTableReader& header, uint16_t connector_table, AtomDisplayPath* p) {
  bool malformed = false;
  AtomTableReader entry = header;
  if (!find_object(header, connector_table, p->connector_object, &entry, &malformed)) return malformed ? AtomError::TableMalformed : AtomError::None;
  uint16_t records = 0;
  if (!entry.u16(object::usRecordOffset, &records)) [[unlikely]] return AtomError::TableMalformed;
  const bool ok = walk_records(header, records, [&](uint8_t type, uint8_t, const AtomTableReader& r) {
    if (type == legacy::ATOM_I2C_RECORD_TYPE && !p->has_ddc) {
      uint8_t line = 0;
      if (!r.u8(legacy::ATOM_I2C_RECORD::sucI2cId, &line)) return;
      p->has_ddc = true;
      p->ddc_line = line;
    } else if (type == legacy::ATOM_HPD_INT_RECORD_TYPE && !p->has_hpd) {
      uint8_t id = 0, state = 0;
      if (!r.u8(legacy::ATOM_HPD_INT_RECORD::ucHPDIntGPIOID, &id) || !r.u8(legacy::ATOM_HPD_INT_RECORD::ucPlugged_PinState, &state)) return;
      p->has_hpd = true;
      p->hpd_gpio_id = id;
      p->plugged_pin_state = state;
    }
  });
  return ok ? AtomError::None : AtomError::TableMalformed;
}

AtomError table_or_error(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

}  // namespace

AtomConnectorType connector_type_of(uint8_t object_id, bool* known) {
  const bool in_table = object_id < sizeof(kConnectorTypes) / sizeof(kConnectorTypes[0]);
  if (known) *known = in_table;
  return in_table ? kConnectorTypes[object_id] : AtomConnectorType::Unknown;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.3

uint32_t i2c_line_count(const AmdAtomImage& image) {
  AtomTable table;
  if (table_or_error(image, data::kGPIO_I2C_Info, &table) != AtomError::None) return 0;
  return table.size < kCommonHeader ? 0 : (table.size - kCommonHeader) / gpio::kSize;
}

AtomError i2c_line_at(const AmdAtomImage& image, uint32_t index, AtomI2cFixup fixup, AtomI2cLine* line, bool* valid) {
  *line = AtomI2cLine();
  *valid = false;
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kGPIO_I2C_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.size < kCommonHeader || index >= (table.size - kCommonHeader) / gpio::kSize) [[unlikely]] return AtomError::BadArgument;
  const AtomTableReader e = AtomTableReader(image, table).at(kCommonHeader + index * gpio::kSize);
  AtomI2cLine l;
  const bool ok = e.u16(gpio::usClkMaskRegisterIndex, &l.clk_mask_reg) && e.u16(gpio::usClkEnRegisterIndex, &l.clk_en_reg) &&
                  e.u16(gpio::usClkY_RegisterIndex, &l.clk_y_reg) && e.u16(gpio::usClkA_RegisterIndex, &l.clk_a_reg) &&
                  e.u16(gpio::usDataMaskRegisterIndex, &l.data_mask_reg) && e.u16(gpio::usDataEnRegisterIndex, &l.data_en_reg) &&
                  e.u16(gpio::usDataY_RegisterIndex, &l.data_y_reg) && e.u16(gpio::usDataA_RegisterIndex, &l.data_a_reg) &&
                  e.u8(gpio::sucI2cId, &l.id) && e.u8(gpio::ucClkMaskShift, &l.clk_mask_shift) && e.u8(gpio::ucClkEnShift, &l.clk_en_shift) &&
                  e.u8(gpio::ucClkY_Shift, &l.clk_y_shift) && e.u8(gpio::ucClkA_Shift, &l.clk_a_shift) &&
                  e.u8(gpio::ucDataMaskShift, &l.data_mask_shift) && e.u8(gpio::ucDataEnShift, &l.data_en_shift) &&
                  e.u8(gpio::ucDataY_Shift, &l.data_y_shift) && e.u8(gpio::ucDataA_Shift, &l.data_a_shift);
  if (!ok) [[unlikely]] return AtomError::TableMalformed;
  // 12.15 fix-ups, before anything is derived from the entry.
  if (fixup == AtomI2cFixup::R4xx && (l.clk_mask_reg == 0x18 || l.clk_mask_reg == 0x19 || l.clk_mask_reg == 0x1A)) {
    l.clk_mask_shift = 0x19;
    l.data_mask_shift = 0x18;
  } else if (fixup == AtomI2cFixup::Dce4 && index == 7 && l.clk_mask_reg == 0x1936 && l.id == 0) {
    l.id = 0x97;
    l.data_mask_shift = l.data_en_shift = l.data_y_shift = l.data_a_shift = 8;
  } else if (fixup == AtomI2cFixup::Dce3 && index == 4 && l.clk_mask_reg == 0x1FDA && l.id == 0x94) {
    l.id = 0x14;
  }
  // A shift of 32 or more names no bit of a 32-bit register: such an entry cannot be driven.
  const uint8_t shifts[8] = {l.clk_mask_shift, l.clk_en_shift, l.clk_y_shift, l.clk_a_shift,
                             l.data_mask_shift, l.data_en_shift, l.data_y_shift, l.data_a_shift};
  bool shifts_ok = true;
  for (uint8_t s : shifts) shifts_ok &= s < 32;
  l.line_mux = static_cast<uint8_t>(legacy::ATOM_I2C_ID_CONFIG::bfI2C_LineMux.take(l.id));
  l.engine_id = static_cast<uint8_t>(legacy::ATOM_I2C_ID_CONFIG::bfHW_EngineID.take(l.id));
  l.hw_capable = legacy::ATOM_I2C_ID_CONFIG::bfHW_Capable.take(l.id) != 0;
  l.mm_engine = l.id == 0xA0;
  *line = l;
  *valid = l.clk_mask_reg != 0 && shifts_ok;
  return AtomError::None;
}

AtomError find_i2c_line(const AmdAtomImage& image, uint8_t id, AtomI2cFixup fixup, AtomI2cLine* line) {
  *line = AtomI2cLine();
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kGPIO_I2C_Info, &table); e != AtomError::None) [[unlikely]] return e;
  const uint32_t count = i2c_line_count(image);
  for (uint32_t i = 0; i < count; ++i) {
    AtomI2cLine candidate;
    bool valid = false;
    if (const AtomError e = i2c_line_at(image, i, fixup, &candidate, &valid); e != AtomError::None) [[unlikely]] return e;
    if (valid && candidate.id == id) {
      *line = candidate;
      return AtomError::None;
    }
  }
  return AtomError::BadArgument;
}

void AmdAtomGpioI2c::update(uint16_t reg, uint32_t clear, uint32_t set) {
  const uint32_t old = host_.read_register(reg);
  host_.write_register(reg, (old & ~clear) | set);
}

void AmdAtomGpioI2c::prepare() {
  if (line_.hw_capable) update(line_.clk_mask_reg, kDdcPadBit, 0);
  update(line_.clk_a_reg, 1u << line_.clk_a_shift, 0);
  update(line_.data_a_reg, 1u << line_.data_a_shift, 0);
  update(line_.clk_en_reg, 1u << line_.clk_en_shift, 0);
  update(line_.data_en_reg, 1u << line_.data_en_shift, 0);
  update(line_.clk_mask_reg, 0, 1u << line_.clk_mask_shift);
  update(line_.data_mask_reg, 0, 1u << line_.data_mask_shift);
}

void AmdAtomGpioI2c::finish() {
  update(line_.clk_mask_reg, 1u << line_.clk_mask_shift, 0);
  update(line_.data_mask_reg, 1u << line_.data_mask_shift, 0);
}

void AmdAtomGpioI2c::drive(uint16_t reg, uint8_t shift, bool low) {
  const uint32_t bit = 1u << shift;
  update(reg, low ? 0 : bit, low ? bit : 0);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.4

AtomError hpd_pin_of(const AmdAtomImage& image, uint8_t gpio_id, uint32_t hpd_register, uint8_t* hpd) {
  *hpd = 0;
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kGPIO_Pin_LUT, &table); e != AtomError::None) [[unlikely]] return e;
  const AtomTableReader t(image, table);
  const uint32_t count = table.size < kCommonHeader ? 0 : (table.size - kCommonHeader) / pin::kSize;
  for (uint32_t i = 0; i < count; ++i) {
    const AtomTableReader e = t.at(kCommonHeader + i * pin::kSize);
    uint16_t reg = 0;
    uint8_t shift = 0, id = 0;
    if (!e.u16(pin::usGpioPin_AIndex, &reg) || !e.u8(pin::ucGpioPinBitShift, &shift) || !e.u8(pin::ucGPIO_ID, &id)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (id != gpio_id) continue;
    if (reg != hpd_register) return AtomError::None;   // (another register: no HPD)
    for (uint32_t p = 0; p < sizeof(kHpdBits); ++p) {
      if (kHpdBits[p] == shift) {
        *hpd = static_cast<uint8_t>(p + 1);
        break;
      }
    }
    return AtomError::None;
  }
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.2

AtomError read_display_paths(const AmdAtomImage& image, AtomDisplayPaths* out) {
  out->device_support = 0;
  out->declared = 0;
  out->count = 0;
  out->skipped = 0;
  AtomTable table;
  if (const AtomError e = table_or_error(image, data::kObject_Header, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || table.crev < 2) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader header(image, table.offset, kObjectHeaderReach);
  uint16_t connectors = 0, routers = 0, encoders = 0, path_table = 0;
  if (!header.u16(oh::usDeviceSupport, &out->device_support) || !header.u16(oh::usConnectorObjectTableOffset, &connectors) ||
      !header.u16(oh::usRouterObjectTableOffset, &routers) || !header.u16(oh::usEncoderObjectTableOffset, &encoders) ||
      !header.u16(oh::usDisplayPathTableOffset, &path_table)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  AtomTableReader p = header.at(path_table);
  if (!p.u8(paths_table::ucNumOfDispPath, &out->declared)) [[unlikely]] return AtomError::TableMalformed;
  p = p.at(paths_table::asDispPath.offset);
  constexpr uint16_t kTvOrCv = legacy::ATOM_DEVICE_TV1_SUPPORT | legacy::ATOM_DEVICE_CV_SUPPORT;
  for (uint32_t i = 0; i < out->declared; ++i) {
    uint16_t tag = 0, size = 0, connector = 0, gpu = 0;
    if (!p.u16(path::usDeviceTag, &tag) || !p.u16(path::usSize, &size) || !p.u16(path::usConnObjectId, &connector) ||
        !p.u16(path::usGPUObjectId, &gpu)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    if (size < path::kSize || size > p.remaining()) [[unlikely]] return AtomError::TableMalformed;
    const uint32_t objects = (size - path::kSize) / 2;
    if (objects > kMaxPathObjects) [[unlikely]] return AtomError::TableMalformed;
    const AtomTableReader this_path = p.first(size);
    p = p.at(size);

    // Steps 2-3: unsupported or TV/CV tags, and connectors whose type is unknown or whose id is invalid, are skipped.
    const AtomObjectId conn = decode_object_id(connector);
    bool known = false;
    const AtomConnectorType type = connector_type_of(conn.id, &known);
    const bool usable = (tag & out->device_support) != 0 && (tag & kTvOrCv) == 0 && conn.valid &&
                        conn.type == legacy::GRAPH_OBJECT_TYPE_CONNECTOR && known && type != AtomConnectorType::Unknown;
    if (!usable) {
      ++out->skipped;
      continue;
    }
    if (out->count >= kMaxDisplayPaths) [[unlikely]] return AtomError::TableMalformed;
    AtomDisplayPath& d = out->paths[out->count];
    d = AtomDisplayPath();
    d.device_tag = tag;
    d.connector_object = connector;
    d.gpu_object = gpu;
    d.connector_type = type;
    for (uint32_t k = 0; k < objects; ++k) {
      uint16_t id = 0;
      if (!this_path.u16(path::kSize + k * 2, &id)) [[unlikely]] return AtomError::TableMalformed;
      const AtomObjectId o = decode_object_id(id);
      if (!o.valid) continue;   // (an invalid id names nothing to set up)
      if (o.type == legacy::GRAPH_OBJECT_TYPE_ENCODER) {
        AtomPathEncoder& enc = d.encoders[d.encoder_count++];
        enc.object = id;
        if (const AtomError e = read_encoder(header, encoders, &enc); e != AtomError::None) [[unlikely]] return e;
      } else if (o.type == legacy::GRAPH_OBJECT_TYPE_ROUTER) {
        AtomPathRouter& r = d.routers[d.router_count++];
        r.object = id;
        if (const AtomError e = read_router(header, routers, connector, &r); e != AtomError::None) [[unlikely]] return e;
      }
    }
    if (const AtomError e = read_connector(header, connectors, &d); e != AtomError::None) [[unlikely]] return e;
    ++out->count;
  }
  return AtomError::None;
}

}  // namespace hardware::amd_atom
