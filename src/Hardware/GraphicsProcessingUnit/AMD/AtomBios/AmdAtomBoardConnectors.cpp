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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

using namespace legacy;
namespace sdi = legacy::ATOM_SUPPORTED_DEVICES_INFO;
namespace conn_info = legacy::ATOM_CONNECTOR_INFO;
namespace conn_i2c = legacy::ATOM_CONNECTOR_INFO_I2C;

constexpr uint16_t bit(uint32_t index) { return static_cast<uint16_t>(1u << index); }

// Object ids of type `type` and enum 1 (12.1).
constexpr uint16_t object_id(uint32_t type, uint32_t id) {
  return static_cast<uint16_t>((type << OBJECT_TYPE_SHIFT) | (GRAPH_OBJECT_ENUM_ID1 << ENUM_ID_SHIFT) | id);
}
constexpr uint16_t encoder(uint32_t id) { return object_id(GRAPH_OBJECT_TYPE_ENCODER, id); }
constexpr uint16_t connector(uint32_t id) { return object_id(GRAPH_OBJECT_TYPE_CONNECTOR, id); }
static_assert(connector(CONNECTOR_OBJECT_ID_7PIN_DIN) == 0x310F && connector(CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D) == 0x3103,
              "the connector ids 12.15's quirks write");

// Step 2, indexed by the connector-type nibble.
constexpr AtomConnectorType kNibbleTypes[16] = {
    AtomConnectorType::Unknown, AtomConnectorType::Vga,     AtomConnectorType::DviI,    AtomConnectorType::DviD,
    AtomConnectorType::DviA,    AtomConnectorType::Svideo,  AtomConnectorType::Composite, AtomConnectorType::Lvds,
    AtomConnectorType::Unknown, AtomConnectorType::Unknown, AtomConnectorType::HdmiA,   AtomConnectorType::HdmiB,
    AtomConnectorType::Unknown, AtomConnectorType::Unknown, AtomConnectorType::Din9,    AtomConnectorType::DisplayPort,
};
// Nibbles of digital connectors (DVI-I, DVI-D, LVDS, digital link, HDMI-A/B, DisplayPort): a bit-6 entry with one is worth a log line.
constexpr uint16_t kDigitalNibbles = bit(2) | bit(3) | bit(7) | bit(8) | bit(10) | bit(11) | bit(15);

// Step 9's table, indexed by AtomConnectorType: the ObjectID.h connector of the same kind (the document does not list radeon's table; see the
// status file). DVI-A has no connector object of its own and takes the single-link DVI-I id (the analog half of a DVI-I socket).
constexpr uint8_t kConnectorObjects[] = {
    CONNECTOR_OBJECT_ID_NONE,              // Unknown
    CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_I, // DviI
    CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D, // DviD
    CONNECTOR_OBJECT_ID_VGA,               // Vga
    CONNECTOR_OBJECT_ID_COMPOSITE,         // Composite
    CONNECTOR_OBJECT_ID_SVIDEO,            // Svideo
    CONNECTOR_OBJECT_ID_9PIN_DIN,          // Din9
    CONNECTOR_OBJECT_ID_HDMI_TYPE_A,       // HdmiA
    CONNECTOR_OBJECT_ID_HDMI_TYPE_B,       // HdmiB
    CONNECTOR_OBJECT_ID_LVDS,              // Lvds
    CONNECTOR_OBJECT_ID_DISPLAYPORT,       // DisplayPort
    CONNECTOR_OBJECT_ID_eDP,               // Edp
    CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_I, // DviA
};
static_assert(sizeof(kConnectorObjects) == static_cast<uint32_t>(AtomConnectorType::DviA) + 1);

// The DFP devices of the walk: ATOM_DEVICE_DFP_SUPPORT without bit 6, which this walk treats as TV2 (12.2.1).
constexpr uint16_t kDfpDevices = static_cast<uint16_t>(ATOM_DEVICE_DFP_SUPPORT & ~ATOM_DEVICE_TV2_SUPPORT);
constexpr uint16_t kCrtDevices = ATOM_DEVICE_CRT_SUPPORT;
constexpr uint16_t kLcdDevices = ATOM_DEVICE_LCD_SUPPORT;

bool board_is(const AtomBoardId& b, uint16_t device, uint16_t vendor, uint16_t subsystem) {
  return b.device == device && b.subsystem_vendor == vendor && b.subsystem_device == subsystem;
}

AtomError data_table(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

// Step 3 / quirk 0x93: whether `id` names a valid GPIO_I2C_Info line (after the chip's fix-up).
bool line_exists(const AmdAtomImage& image, uint8_t id, AtomI2cFixup fixup) {
  AtomI2cLine line;
  return find_i2c_line(image, id, fixup, &line) == AtomError::None;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.15

bool apply_connector_quirks(const AtomBoardId& b, AtomQuirkTarget* t) {
  const uint16_t d = t->devices;
  // 0x791E 1043:826D and 0x7941 1849:7941: HDMI-A on DFP3 is a DVI-D.
  if ((board_is(b, 0x791E, 0x1043, 0x826D) || board_is(b, 0x7941, 0x1849, 0x7941)) && t->type == AtomConnectorType::HdmiA &&
      (d & ATOM_DEVICE_DFP3_SUPPORT)) {
    t->type = AtomConnectorType::DviD;
  }
  // 0x796E 1462:7302: no DFP2 or DFP3.
  if (board_is(b, 0x796E, 0x1462, 0x7302) && (d & (ATOM_DEVICE_DFP2_SUPPORT | ATOM_DEVICE_DFP3_SUPPORT))) return false;
  // 0x7941 147B:2412: the DVI-I does not exist.
  if (board_is(b, 0x7941, 0x147B, 0x2412) && t->type == AtomConnectorType::DviI) return false;
  // 0x5653 1462:0291: the LVDS has no DDC.
  if (board_is(b, 0x5653, 0x1462, 0x0291) && t->type == AtomConnectorType::Lvds) {
    t->has_ddc = false;
    t->line_mux = kLineLcdShared;
  }
  // 0x7146 17AF:2058 and 0x7142 1458:2134: no DFP1.
  if ((board_is(b, 0x7146, 0x17AF, 0x2058) || board_is(b, 0x7142, 0x1458, 0x2134)) && (d & ATOM_DEVICE_DFP1_SUPPORT)) return false;
  // 0x71C5 106B:0080 (Apple): no CRT1 or DFP2; CRT2 on line 0x90.
  if (board_is(b, 0x71C5, 0x106B, 0x0080)) {
    if (d & (ATOM_DEVICE_CRT1_SUPPORT | ATOM_DEVICE_DFP2_SUPPORT)) return false;
    if (d & ATOM_DEVICE_CRT2_SUPPORT) t->line_mux = 0x90;
  }
  // Any board: a TV1 typed DVI-I is a 9-pin DIN (7-pin DIN connector object, enum 1).
  if ((d & ATOM_DEVICE_TV1_SUPPORT) && t->type == AtomConnectorType::DviI) {
    t->type = AtomConnectorType::Din9;
    t->line_mux = connector(CONNECTOR_OBJECT_ID_7PIN_DIN);
  }
  // 0x9598 1043:01DA / 1043:01E4 and 0x95C5 1043:01E2: the HDMI-A is a DVI-I.
  if ((board_is(b, 0x9598, 0x1043, 0x01DA) || board_is(b, 0x9598, 0x1043, 0x01E4) || board_is(b, 0x95C5, 0x1043, 0x01E2)) &&
      t->type == AtomConnectorType::HdmiA) {
    t->type = AtomConnectorType::DviI;
  }
  // Any board: an HDMI-A whose device set includes a CRT is a VGA.
  if (t->type == AtomConnectorType::HdmiA && (d & kCrtDevices)) {
    t->type = AtomConnectorType::Vga;
    t->line_mux = 0;
  }
  // 0x95C4 / 0x9591 1025:013C: the docking-station DVI-I on DFP1 shares the laptop's encoder.
  if ((board_is(b, 0x95C4, 0x1025, 0x013C) || board_is(b, 0x9591, 0x1025, 0x013C)) && t->type == AtomConnectorType::DviI &&
      (d & ATOM_DEVICE_DFP1_SUPPORT)) {
    return false;
  }
  // 0x9498 1682:2452: a device without DDC (other than TV/CV) uses line 0x93.
  if (board_is(b, 0x9498, 0x1682, 0x2452) && !t->has_ddc && (d & (ATOM_DEVICE_TV_SUPPORT | ATOM_DEVICE_CV_SUPPORT)) == 0) {
    t->has_ddc = true;
    t->ddc_line = 0x93;
  }
  // 0x9802 / 0x9805 / 0x9806 1734:11BD: the VGA is a DVI-I on 0x3103, the DVI-D a DVI-I.
  if (board_is(b, 0x9802, 0x1734, 0x11BD) || board_is(b, 0x9805, 0x1734, 0x11BD) || board_is(b, 0x9806, 0x1734, 0x11BD)) {
    if (t->type == AtomConnectorType::Vga) {
      t->type = AtomConnectorType::DviI;
      t->line_mux = connector(CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D);
    } else if (t->type == AtomConnectorType::DviD) {
      t->type = AtomConnectorType::DviI;
    }
  }
  return true;
}

void apply_connector_quirks(const AtomBoardId& board, AtomDisplayPaths* paths) {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < paths->count && i < kMaxDisplayPaths; ++i) {
    AtomDisplayPath p = paths->paths[i];
    AtomQuirkTarget t;
    t.devices = p.device_tag;
    t.type = p.connector_type;
    t.line_mux = p.connector_object;
    t.has_ddc = p.has_ddc;
    t.ddc_line = p.ddc_line;
    if (!apply_connector_quirks(board, &t)) {
      ++paths->skipped;
      continue;
    }
    p.connector_type = t.type;
    p.connector_object = t.line_mux;
    p.has_ddc = t.has_ddc;
    p.ddc_line = t.ddc_line;
    paths->paths[kept++] = p;
  }
  paths->count = static_cast<uint8_t>(kept);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.2.1

AtomConnectorType supported_devices_connector_type(uint8_t nibble) { return kNibbleTypes[nibble & 0xF]; }

uint16_t legacy_device_encoder(uint8_t device, uint8_t dac, const AtomLegacyChip& chip) {
  switch (device) {
    case ATOM_DEVICE_CRT1_INDEX:
    case ATOM_DEVICE_CRT2_INDEX:
    case ATOM_DEVICE_TV1_INDEX:
    case ATOM_DEVICE_TV2_INDEX:
    case ATOM_DEVICE_CV_INDEX:
      switch (dac) {
        case 1:
          if (chip.rs300_class) return encoder(ENCODER_OBJECT_ID_INTERNAL_DAC2);
          return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC1 : ENCODER_OBJECT_ID_INTERNAL_DAC1);
        case 2: return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DAC2 : ENCODER_OBJECT_ID_INTERNAL_DAC2);
        case 3: return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DVO1 : ENCODER_OBJECT_ID_INTERNAL_DVO1);
        default: return 0;
      }
    case ATOM_DEVICE_LCD1_INDEX:
      return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_LVTM1 : ENCODER_OBJECT_ID_INTERNAL_LVDS);
    case ATOM_DEVICE_DFP1_INDEX:
      if (chip.rs300_class) return encoder(ENCODER_OBJECT_ID_INTERNAL_DVO1);
      return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_KLDSCP_TMDS1 : ENCODER_OBJECT_ID_INTERNAL_TMDS1);
    case ATOM_DEVICE_LCD2_INDEX:
    case ATOM_DEVICE_DFP2_INDEX:
      if (chip.rs600_class) return encoder(ENCODER_OBJECT_ID_INTERNAL_DDI);
      return encoder(chip.avivo ? ENCODER_OBJECT_ID_INTERNAL_KLDSCP_DVO1 : ENCODER_OBJECT_ID_INTERNAL_DVO1);
    case ATOM_DEVICE_DFP3_INDEX:
      return encoder(ENCODER_OBJECT_ID_INTERNAL_LVTM1);
    default:
      return 0;   // DFP4, DFP5 and the reserved indices have no encoder
  }
}

AtomError read_supported_devices(const AmdAtomImage& image, const AtomLegacyChip& chip, AtomBoardConnectors* out) {
  *out = AtomBoardConnectors();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kSupportedDevicesInfo, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev == 0 || table.frev > 2) [[unlikely]] return AtomError::BadRevision;
  out->frev = table.frev;
  out->crev = table.crev;
  const AtomTableReader r(image, table);
  if (!r.u16(sdi::usDeviceSupport, &out->device_support)) [[unlikely]] return AtomError::TableMalformed;
  // Entry count: radeon's 10 (frev 1) or 16, cut to what the declared size holds ((size - 6) / 2 or / 3).
  const uint32_t entry_bytes = table.frev == 1 ? conn_i2c::kSize : conn_i2c::kSize + 1;
  const uint32_t fits = (table.size - sdi::asConnInfo.offset) / entry_bytes;
  const uint32_t limit = table.frev == 1 ? 10 : kMaxBoardDevices;
  const uint32_t entries = fits < limit ? fits : limit;
  out->entries = static_cast<uint8_t>(entries);
  // The interrupt-source bytes follow the connector entries the size holds (0x1A for the 36-byte _2, 0x26 for the 54-byte _2d1); they are
  // used only with frev > 1 and crev > 1 (step 4).
  const uint32_t bitmap_at = sdi::asConnInfo.offset + fits * conn_i2c::kSize;
  const bool use_bitmaps = table.frev > 1 && table.crev > 1;

  AtomBoardConnector devices[kMaxBoardDevices];
  bool valid[kMaxBoardDevices] = {};
  for (uint32_t i = 0; i < entries; ++i) {
    // Step 1.
    if ((out->device_support & bit(i)) == 0 || i == ATOM_DEVICE_CV_INDEX) continue;
    uint8_t info = 0, line = 0;
    if (!r.u8(sdi::asConnInfo.offset + i * conn_i2c::kSize + conn_i2c::sucConnectorInfo.offset, &info) ||
        !r.u8(sdi::asConnInfo.offset + i * conn_i2c::kSize + conn_i2c::sucI2cId.offset, &line)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    const uint8_t nibble = static_cast<uint8_t>(conn_info::bfConnectorType.take(info));
    const uint8_t dac = static_cast<uint8_t>(conn_info::bfAssociatedDAC.take(info));
    if (i == ATOM_DEVICE_TV2_INDEX && (kDigitalNibbles & bit(nibble))) ++out->digital_tv2;
    // Step 2.
    AtomBoardConnector c;
    c.type = supported_devices_connector_type(nibble);
    if (c.type == AtomConnectorType::Unknown) continue;
    c.devices = bit(i);
    // Step 3: TV1 and TV2 get no DDC and the pseudo line ids 50 and 51; every other device's line is looked up.
    if (i == ATOM_DEVICE_TV1_INDEX || i == ATOM_DEVICE_TV2_INDEX) {
      c.line_mux = i == ATOM_DEVICE_TV1_INDEX ? kLineTv1 : kLineTv2;
    } else {
      c.line_mux = line;
      c.ddc_line = line;
      c.has_ddc = line_exists(image, line, chip.i2c_fixup);
    }
    // Step 4.
    if (use_bitmaps) {
      uint8_t source = 0xFF;
      if (!r.u8(bitmap_at + i, &source)) [[unlikely]] return AtomError::TableMalformed;
      c.hpd_pin = source == 0x04 ? 1 : (source == 0x0A ? 2 : 0);
    } else {
      c.hpd_pin = i == ATOM_DEVICE_DFP1_INDEX ? 1 : (i == ATOM_DEVICE_DFP2_INDEX ? 2 : 0);
    }
    // Step 5.
    if (i == ATOM_DEVICE_CRT1_INDEX || i == ATOM_DEVICE_CRT2_INDEX) c.type = AtomConnectorType::Vga;
    // Step 6.
    AtomQuirkTarget t;
    t.devices = c.devices;
    t.type = c.type;
    t.line_mux = c.line_mux;
    t.has_ddc = c.has_ddc;
    t.ddc_line = c.ddc_line;
    if (!apply_connector_quirks(chip.board, &t)) {
      ++out->dropped_by_quirk;
      continue;
    }
    c.type = t.type;
    c.line_mux = t.line_mux;
    if (t.has_ddc && (!c.has_ddc || t.ddc_line != c.ddc_line)) {
      c.ddc_line = t.ddc_line;
      c.has_ddc = line_exists(image, t.ddc_line, chip.i2c_fixup);   // a quirk that names a line: it must exist
    } else {
      c.has_ddc = t.has_ddc;
    }
    // Step 7.
    if (const uint16_t enc = legacy_device_encoder(static_cast<uint8_t>(i), dac, chip); enc != 0) c.encoders[c.encoder_count++] = enc;
    devices[i] = c;
    valid[i] = true;
  }

  // Step 8: devices that share a line id.
  for (uint32_t i = 0; i < kMaxBoardDevices; ++i) {
    if (!valid[i]) continue;
    for (uint32_t j = i + 1; j < kMaxBoardDevices; ++j) {
      if (!valid[j] || devices[i].line_mux != devices[j].line_mux) continue;
      AtomBoardConnector& a = devices[i];
      AtomBoardConnector& b = devices[j];
      const bool a_lcd = (a.devices & kLcdDevices) != 0, b_lcd = (b.devices & kLcdDevices) != 0;
      if (a_lcd || b_lcd) {
        // The LCD gets the pseudo line 53 and no DDC; the two stay apart.
        AtomBoardConnector& lcd = a_lcd ? a : b;
        lcd.line_mux = kLineLcdShared;
        lcd.has_ddc = false;
        continue;
      }
      const bool a_dfp_b_crt = (a.devices & kDfpDevices) && (b.devices & kCrtDevices);
      const bool a_crt_b_dfp = (a.devices & kCrtDevices) && (b.devices & kDfpDevices);
      if (!a_dfp_b_crt && !a_crt_b_dfp) continue;
      // One DVI-I connector, with the DFP's HPD.
      a.devices = static_cast<uint16_t>(a.devices | b.devices);
      a.type = AtomConnectorType::DviI;
      if (a_crt_b_dfp) a.hpd_pin = b.hpd_pin;
      a.has_ddc = a.has_ddc || b.has_ddc;
      for (uint32_t k = 0; k < b.encoder_count && a.encoder_count < kMaxBoardDevices; ++k) a.encoders[a.encoder_count++] = b.encoders[k];
      valid[j] = false;
    }
  }

  // Step 9: connector object ids; DFP2 on a discrete board takes the link count from XTMDS_Info.
  AtomTable xtmds;
  if (data_table(image, data::kXTMDS_Info, &xtmds) == AtomError::None) {
    uint8_t link = 0;
    if (AtomTableReader(image, xtmds).u8(legacy::ATOM_XTMDS_INFO::ucSupportedLink, &link)) {
      out->xtmds_present = true;
      out->xtmds_dual_link = (link & 0x1) != 0;
    }
  }
  for (uint32_t i = 0; i < kMaxBoardDevices; ++i) {
    if (!valid[i]) continue;
    AtomBoardConnector c = devices[i];
    uint8_t id = kConnectorObjects[static_cast<uint32_t>(c.type)];
    const bool dvi = c.type == AtomConnectorType::DviI || c.type == AtomConnectorType::DviD;
    if (!chip.igp && dvi && (c.devices & ATOM_DEVICE_DFP2_SUPPORT) && out->xtmds_present) {
      if (c.type == AtomConnectorType::DviI) {
        id = out->xtmds_dual_link ? CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_I : CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_I;
      } else {
        id = out->xtmds_dual_link ? CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_D : CONNECTOR_OBJECT_ID_SINGLE_LINK_DVI_D;
      }
    }
    c.connector_object = connector(id);
    out->connectors[out->count++] = c;
  }
  return AtomError::None;
}

}  // namespace hardware::amd_atom
