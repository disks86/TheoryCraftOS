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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenOutputs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace at = amd_radeon::atom::def;
using amd_atom::AtomConnectorType;
using amd_radeon::AtomConnector;

// 12.2 step 3's connector types as the encoder layer and the monitor code name them. False for the types that are not outputs here
// (composite, S-video, 9-pin DIN: TV, which 12.2 step 2 already drops by device tag).
bool connector_of(AtomConnectorType type, AtomConnector* connector, ConnectorType* kind) {
  switch (type) {
    case AtomConnectorType::Vga: *connector = AtomConnector::Vga, *kind = ConnectorType::Vga; return true;
    case AtomConnectorType::DviI: *connector = AtomConnector::DviI, *kind = ConnectorType::Dvi; return true;
    case AtomConnectorType::DviD: *connector = AtomConnector::DviD, *kind = ConnectorType::Dvi; return true;
    case AtomConnectorType::DviA: *connector = AtomConnector::DviA, *kind = ConnectorType::Dvi; return true;
    case AtomConnectorType::HdmiA: *connector = AtomConnector::HdmiA, *kind = ConnectorType::Hdmi; return true;
    case AtomConnectorType::HdmiB: *connector = AtomConnector::HdmiB, *kind = ConnectorType::Hdmi; return true;
    case AtomConnectorType::Lvds: *connector = AtomConnector::Lvds, *kind = ConnectorType::Internal; return true;
    case AtomConnectorType::DisplayPort: *connector = AtomConnector::DisplayPort, *kind = ConnectorType::DisplayPort; return true;
    case AtomConnectorType::Edp: *connector = AtomConnector::Edp, *kind = ConnectorType::Internal; return true;
    default: return false;
  }
}

const char* name_prefix(AtomConnector c) {
  switch (c) {
    case AtomConnector::Vga: return "VGA";
    case AtomConnector::DviI: case AtomConnector::DviD: case AtomConnector::DviA: return "DVI";
    case AtomConnector::HdmiA: case AtomConnector::HdmiB: return "HDMI";
    case AtomConnector::Lvds: return "LVDS";
    case AtomConnector::DisplayPort: return "DP";
    case AtomConnector::Edp: return "eDP";
    default: return "Output";
  }
}

void set_name(AmdEvergreenOutput& o, uint32_t number) {
  const char* prefix = name_prefix(o.connector);
  uint32_t n = 0;
  while (prefix[n] != 0 && n < sizeof(o.name) - 5) {
    o.name[n] = prefix[n];
    ++n;
  }
  o.name[n++] = '-';
  // At most kMaxOutputs outputs of one kind: two digits.
  if (number >= 10) o.name[n++] = static_cast<char>('0' + number / 10);
  o.name[n++] = static_cast<char>('0' + number % 10);
  o.name[n] = 0;
}

void add_encoder(AmdEvergreenOutput& o, const amd_atom::AtomPathEncoder& encoder, uint16_t device) {
  const amd_atom::AtomObjectId id = amd_atom::decode_object_id(encoder.object);
  if (!encoder_is_internal(id.id)) {
    o.bridge = id.id == at::kEncoderObjectIdNutmeg ? OutputBridge::Nutmeg
               : id.id == at::kEncoderObjectIdTravis ? OutputBridge::Travis : OutputBridge::Other;
    o.bridge_encoder = id.id;
    o.bridge_enum = id.enum_id;
    return;
  }
  if (encoder_is_analog(id.id)) {
    if (o.analog_encoder == 0) o.analog_encoder = id.id, o.analog_device = device;
    return;
  }
  if (o.digital_encoder == 0) {
    o.digital_encoder = id.id;
    o.digital_device = device;
    o.link_b = encoder.linkb;
    o.hbr2 = encoder.has_cap_record && encoder.hbr2_capable && encoder.hbr2_enabled;
  }
}

}  // namespace

amd_radeon::DdcRouter ddc_router_of(const amd_atom::AtomPathRouter& r) {
  amd_radeon::DdcRouter d;
  if (!r.found || r.position == 0xFF || !r.has_i2c) return d;
  d.valid = true;
  d.address = r.i2c_address;
  d.ddc_valid = r.has_ddc_mux;
  d.ddc_mux_pins = r.ddc_mux_pin;
  d.ddc_mux_state = r.ddc_mux_state;
  d.cd_valid = r.has_cd_mux;
  d.cd_mux_pins = r.cd_mux_pin;
  d.cd_mux_state = r.cd_mux_state;
  return d;
}

bool encoder_is_analog(uint8_t id) {
  return id == at::kEncoderObjectIdInternalDac1 || id == at::kEncoderObjectIdInternalDac2 || id == at::kEncoderObjectIdInternalKldscpDac1 ||
         id == at::kEncoderObjectIdInternalKldscpDac2;
}

bool encoder_is_internal(uint8_t id) {
  switch (id) {
    case at::kEncoderObjectIdInternalLvds: case at::kEncoderObjectIdInternalTmds1: case at::kEncoderObjectIdInternalTmds2:
    case at::kEncoderObjectIdInternalDac1: case at::kEncoderObjectIdInternalDac2: case at::kEncoderObjectIdInternalDvo1:
    case at::kEncoderObjectIdInternalLvtm1: case at::kEncoderObjectIdHdmiInternal: case at::kEncoderObjectIdInternalKldscpTmds1:
    case at::kEncoderObjectIdInternalKldscpDvo1: case at::kEncoderObjectIdInternalKldscpDac1: case at::kEncoderObjectIdInternalKldscpDac2:
    case at::kEncoderObjectIdInternalDdi: case at::kEncoderObjectIdInternalUniphy: case at::kEncoderObjectIdInternalKldscpLvtma:
    case at::kEncoderObjectIdInternalUniphy1: case at::kEncoderObjectIdInternalUniphy2: case at::kEncoderObjectIdInternalUniphy3:
      return true;
    default:
      return false;
  }
}

const char* outputs_status_name(OutputsStatus status) {
  switch (status) {
    case OutputsStatus::Ok: return "ok";
    case OutputsStatus::NoTable: return "no object table";
    case OutputsStatus::Malformed: return "object table malformed";
    case OutputsStatus::TooMany: return "too many connectors";
  }
  return "unknown";
}

amd_radeon::RadeonI2cLines i2c_lines_of(const amd_atom::AtomI2cLine& line) {
  amd_radeon::RadeonI2cLines l;
  l.mask_clk_reg = uint32_t{line.clk_mask_reg} * 4, l.mask_data_reg = uint32_t{line.data_mask_reg} * 4;
  l.a_clk_reg = uint32_t{line.clk_a_reg} * 4, l.a_data_reg = uint32_t{line.data_a_reg} * 4;
  l.en_clk_reg = uint32_t{line.clk_en_reg} * 4, l.en_data_reg = uint32_t{line.data_en_reg} * 4;
  l.y_clk_reg = uint32_t{line.clk_y_reg} * 4, l.y_data_reg = uint32_t{line.data_y_reg} * 4;
  // i2c_line_at refuses shifts of 32 or more (the entry is then not valid and never found).
  l.mask_clk = 1u << line.clk_mask_shift, l.mask_data = 1u << line.data_mask_shift;
  l.a_clk = 1u << line.clk_a_shift, l.a_data = 1u << line.data_a_shift;
  l.en_clk = 1u << line.clk_en_shift, l.en_data = 1u << line.data_en_shift;
  l.y_clk = 1u << line.clk_y_shift, l.y_data = 1u << line.data_y_shift;
  l.valid = line.clk_mask_reg != 0;
  l.hw_capable = line.hw_capable;
  l.mm_i2c = line.mm_engine;
  l.id = line.id;
  return l;
}

OutputsStatus read_outputs(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, const BoardIds& ids,
                           amd_atom::AtomDisplayPaths& paths, AmdEvergreenOutputs* out) {
  *out = AmdEvergreenOutputs();
  const amd_atom::AtomError e = amd_atom::read_display_paths(image, &paths);
  if (e == amd_atom::AtomError::TableMissing) [[unlikely]] return OutputsStatus::NoTable;
  if (e != amd_atom::AtomError::None) [[unlikely]] return OutputsStatus::Malformed;
  amd_atom::AtomBoardId board;
  board.device = ids.device, board.subsystem_vendor = ids.subsystem_vendor, board.subsystem_device = ids.subsystem_device;
  amd_atom::apply_connector_quirks(board, &paths);   // a dropped path is counted in paths.skipped
  out->skipped = paths.skipped;
  // DCE4 and later: the GPIO_I2C_Info fix-up of 12.15 (entry 7).
  const amd_atom::AtomI2cFixup fixup = chip.radeon().dce4() ? amd_atom::AtomI2cFixup::Dce4 : amd_atom::AtomI2cFixup::None;
  for (uint32_t p = 0; p < paths.count; ++p) {
    const amd_atom::AtomDisplayPath& path = paths.paths[p];
    AtomConnector connector = AtomConnector::Vga;
    ConnectorType kind = ConnectorType::Unknown;
    if (!connector_of(path.connector_type, &connector, &kind)) {
      ++out->skipped;
      continue;
    }
    // One output per connector object (id, enum and type): the paths of a DVI-I (its DAC and its TMDS encoder) merge.
    AmdEvergreenOutput* o = nullptr;
    for (uint32_t i = 0; i < out->count && !o; ++i) {
      if (out->outputs[i].connector_object == path.connector_object) o = &out->outputs[i];
    }
    if (!o) {
      if (out->count >= kMaxOutputs) [[unlikely]] return OutputsStatus::TooMany;
      o = &out->outputs[out->count++];
      *o = AmdEvergreenOutput();
      o->connector = connector;
      o->kind = kind;
      o->connector_object = path.connector_object;
      o->connector_object_id = static_cast<uint8_t>(path.connector_object & 0xFF);
    }
    o->devices |= path.device_tag;
    for (uint32_t k = 0; k < path.encoder_count; ++k) add_encoder(*o, path.encoders[k], path.device_tag);
    for (uint32_t k = 0; k < path.router_count && k < amd_atom::kMaxPathObjects; ++k) {
      o->router = true;
      if (o->router_usable()) continue;
      const amd_radeon::DdcRouter router = ddc_router_of(path.routers[k]);
      amd_atom::AtomI2cLine line;
      if (!router.valid || amd_atom::find_i2c_line(image, path.routers[k].i2c_line, fixup, &line) != amd_atom::AtomError::None) continue;
      const amd_radeon::RadeonI2cLines lines = i2c_lines_of(line);
      if (!lines.valid) continue;
      o->ddc_router = router;
      o->router_lines = lines;
    }
    if (path.has_ddc && !o->has_ddc) {
      amd_atom::AtomI2cLine line;
      if (amd_atom::find_i2c_line(image, path.ddc_line, fixup, &line) == amd_atom::AtomError::None) {
        o->ddc = i2c_lines_of(line);
        o->has_ddc = o->ddc.valid;
        o->ddc_id = line.id;
      }
    }
    if (path.has_hpd && o->hpd == amd_radeon::kAtomNoHpd) {
      uint8_t pin = 0;
      if (amd_atom::hpd_pin_of(image, path.hpd_gpio_id, kHpdGpioRegisterIndex, &pin) == amd_atom::AtomError::None && pin != 0) {
        o->hpd = static_cast<uint8_t>(pin - 1);
      }
    }
  }
  // Names per kind in table order, and the shared DDC lines.
  uint32_t numbers[16] = {};
  for (uint32_t i = 0; i < out->count; ++i) {
    AmdEvergreenOutput& o = out->outputs[i];
    const uint32_t slot = static_cast<uint32_t>(o.connector) & 15;
    set_name(o, ++numbers[slot]);
    for (uint32_t j = 0; j < out->count; ++j) {
      if (j != i && o.has_ddc && out->outputs[j].has_ddc && out->outputs[j].ddc_id == o.ddc_id) o.shared_ddc = true;
    }
  }
  return OutputsStatus::Ok;
}

}  // namespace hardware::amd_evergreen
