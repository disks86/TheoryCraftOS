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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Outputs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"

namespace hardware::amd_r600 {
namespace {

using amd_radeon::AtomConnector;
namespace at = amd_radeon::atom::def;

constexpr uint8_t kTypeEncoder = 2;   // GRAPH_OBJECT_TYPE_ENCODER

struct Kind {
  AtomConnector connector;
  ConnectorType kind;
  const char* prefix;
  bool output;   // false: not a display output of this driver (TV, component)
};
// Indexed by amd_atom::AtomConnectorType.
constexpr Kind kKinds[] = {
    {AtomConnector::Vga, ConnectorType::Unknown, "", false},                // Unknown
    {AtomConnector::DviI, ConnectorType::Dvi, "DVI", true},                 // DviI
    {AtomConnector::DviD, ConnectorType::Dvi, "DVI", true},                 // DviD
    {AtomConnector::Vga, ConnectorType::Vga, "VGA", true},                  // Vga
    {AtomConnector::Composite, ConnectorType::Composite, "TV", false},      // Composite
    {AtomConnector::SVideo, ConnectorType::Composite, "TV", false},         // Svideo
    {AtomConnector::NinePinDin, ConnectorType::Composite, "TV", false},     // Din9
    {AtomConnector::HdmiA, ConnectorType::Hdmi, "HDMI", true},              // HdmiA
    {AtomConnector::HdmiB, ConnectorType::Hdmi, "HDMI", true},              // HdmiB
    {AtomConnector::Lvds, ConnectorType::Internal, "LVDS", true},           // Lvds
    {AtomConnector::DisplayPort, ConnectorType::DisplayPort, "DP", true},   // DisplayPort
    {AtomConnector::Edp, ConnectorType::Internal, "eDP", true},             // Edp
    {AtomConnector::DviA, ConnectorType::Dvi, "DVI", true},                 // DviA
};
static_assert(sizeof(kKinds) / sizeof(kKinds[0]) == static_cast<uint32_t>(amd_atom::AtomConnectorType::DviA) + 1);

const Kind& kind_of(amd_atom::AtomConnectorType type) {
  const uint32_t i = static_cast<uint32_t>(type);
  return kKinds[i < sizeof(kKinds) / sizeof(kKinds[0]) ? i : 0];
}

amd_atom::AtomI2cFixup i2c_fixup(const AmdR600Chip& chip) {
  return chip.radeon().dce3() ? amd_atom::AtomI2cFixup::Dce3 : amd_atom::AtomI2cFixup::None;
}

// 12.3: a GPIO_I2C_Info line as the bit-banged DDC of RadeonKmsCore 12.11 takes it (byte offsets, masks).
amd_radeon::RadeonI2cLines lines_of(const amd_atom::AtomI2cLine& line) {
  amd_radeon::RadeonI2cLines l;
  l.valid = line.clk_mask_reg != 0;
  l.hw_capable = line.hw_capable;
  l.mm_i2c = line.mm_engine;
  l.id = line.id;
  l.mask_clk_reg = uint32_t{line.clk_mask_reg} * 4, l.mask_data_reg = uint32_t{line.data_mask_reg} * 4;
  l.a_clk_reg = uint32_t{line.clk_a_reg} * 4, l.a_data_reg = uint32_t{line.data_a_reg} * 4;
  l.en_clk_reg = uint32_t{line.clk_en_reg} * 4, l.en_data_reg = uint32_t{line.data_en_reg} * 4;
  l.y_clk_reg = uint32_t{line.clk_y_reg} * 4, l.y_data_reg = uint32_t{line.data_y_reg} * 4;
  // Shifts above 31 cannot name a bit of a 32-bit register: such a line is unusable.
  const uint8_t shifts[8] = {line.clk_mask_shift, line.data_mask_shift, line.clk_a_shift, line.data_a_shift,
                             line.clk_en_shift,   line.data_en_shift,   line.clk_y_shift, line.data_y_shift};
  for (uint8_t s : shifts) l.valid = l.valid && s < 32;
  if (!l.valid) [[unlikely]] return amd_radeon::RadeonI2cLines();
  l.mask_clk = 1u << line.clk_mask_shift, l.mask_data = 1u << line.data_mask_shift;
  l.a_clk = 1u << line.clk_a_shift, l.a_data = 1u << line.data_a_shift;
  l.en_clk = 1u << line.clk_en_shift, l.en_data = 1u << line.data_en_shift;
  l.y_clk = 1u << line.clk_y_shift, l.y_data = 1u << line.data_y_shift;
  return l;
}

void name_output(AmdR600Output& o, const char* prefix, uint32_t number) {
  uint32_t n = 0;
  for (; prefix[n] != 0 && n < sizeof(o.name) - 4; ++n) o.name[n] = prefix[n];
  o.name[n++] = '-';
  if (number >= 10) o.name[n++] = static_cast<char>('0' + number / 10 % 10);
  o.name[n++] = static_cast<char>('0' + number % 10);
  o.name[n] = 0;
}

// Adds an encoder (with the device it drives) to an output.
void add_encoder(AmdR600Output& o, uint16_t encoder_object, uint16_t device) {
  const amd_atom::AtomObjectId id = amd_atom::decode_object_id(encoder_object);
  if (!id.valid || id.type != kTypeEncoder || id.id == 0) return;
  if (!encoder_is_internal(id.id)) {
    o.external_encoder = true;
    if (o.ext_encoder == 0) o.ext_encoder = id.id, o.ext_encoder_enum = id.enum_id;
    return;
  }
  if (encoder_is_analog(id.id)) {
    if (o.analog_encoder == 0) o.analog_encoder = id.id, o.analog_device = device;
  } else if (o.digital_encoder == 0) {
    o.digital_encoder = id.id;
    o.digital_device = device;
    o.link_b = id.enum_id == 2;
  }
}

void finish_ddc(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, bool has_line, uint8_t line_id, AmdR600Output& o) {
  if (!has_line) return;
  amd_atom::AtomI2cLine line;
  if (amd_atom::find_i2c_line(image, line_id, i2c_fixup(chip), &line) != amd_atom::AtomError::None) return;   // no such line: no DDC
  o.ddc = lines_of(line);
  o.has_ddc = o.ddc.valid;
}

// RadeonKmsCore 12.11 "DDC router": the first router of the path with an I2C record whose line the BIOS describes.
void add_router(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, const amd_atom::AtomDisplayPath& path, AmdR600Output& o) {
  for (uint32_t r = 0; r < path.router_count && r < amd_atom::kMaxPathObjects && !o.ddc_router.valid; ++r) {
    const amd_atom::AtomPathRouter& router = path.routers[r];
    if (!router.found || !router.has_i2c || router.position == 0xFF) continue;
    amd_atom::AtomI2cLine line;
    if (amd_atom::find_i2c_line(image, router.i2c_line, i2c_fixup(chip), &line) != amd_atom::AtomError::None) continue;
    const amd_radeon::RadeonI2cLines bus = lines_of(line);
    if (!bus.valid) continue;
    amd_radeon::DdcRouter d;
    d.valid = true;
    d.address = router.i2c_address;
    d.ddc_valid = router.has_ddc_mux;
    d.ddc_mux_pins = router.ddc_mux_pin, d.ddc_mux_state = router.ddc_mux_state;
    d.cd_valid = router.has_cd_mux;
    d.cd_mux_pins = router.cd_mux_pin, d.cd_mux_state = router.cd_mux_state;
    o.ddc_router = d;
    o.router_bus = bus;
  }
}

AmdR600OutputsStatus status_of(amd_atom::AtomError e) {
  return e == amd_atom::AtomError::TableMissing ? AmdR600OutputsStatus::NoTable : AmdR600OutputsStatus::Malformed;
}

void name_all(AmdR600Outputs* out) {
  uint32_t numbers[sizeof(kKinds) / sizeof(kKinds[0])] = {};
  for (uint32_t i = 0; i < out->count; ++i) {
    AmdR600Output& o = out->outputs[i];
    for (uint32_t k = 0; k < sizeof(kKinds) / sizeof(kKinds[0]); ++k) {
      if (kKinds[k].connector == o.connector && kKinds[k].output) {
        // DVI-I, DVI-D and DVI-A share one numbering, as HDMI-A and HDMI-B do.
        uint32_t slot = k;
        for (uint32_t j = 0; j < k; ++j) {
          if (kKinds[j].prefix[0] != 0 && kKinds[j].prefix == kKinds[k].prefix) {
            slot = j;
            break;
          }
        }
        name_output(o, kKinds[k].prefix, ++numbers[slot]);
        break;
      }
    }
  }
}

AmdR600OutputsStatus from_object_table(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, const AmdR600BoardIds& ids,
                                       amd_atom::AtomDisplayPaths& paths, AmdR600Outputs* out) {
  if (const amd_atom::AtomError e = amd_atom::read_display_paths(image, &paths); e != amd_atom::AtomError::None) [[unlikely]] {
    return status_of(e);
  }
  amd_atom::apply_connector_quirks(amd_atom::AtomBoardId{ids.device, ids.subsystem_vendor, ids.subsystem_device}, &paths);
  out->skipped = paths.skipped;
  for (uint32_t p = 0; p < paths.count; ++p) {
    const amd_atom::AtomDisplayPath& path = paths.paths[p];
    const Kind& kind = kind_of(path.connector_type);
    if (!kind.output) {
      ++out->skipped;
      continue;
    }
    // Paths of one connector object are one output (a DVI-I has an analog and a digital path).
    AmdR600Output* o = nullptr;
    for (uint32_t i = 0; i < out->count; ++i) {
      if (out->outputs[i].connector_object_id == static_cast<uint8_t>(path.connector_object) &&
          out->outputs[i].connector == kind.connector) {
        o = &out->outputs[i];
      }
    }
    if (!o) {
      if (out->count >= kMaxOutputs) [[unlikely]] return AmdR600OutputsStatus::TooMany;
      o = &out->outputs[out->count++];
      *o = AmdR600Output();
      o->connector = kind.connector;
      o->kind = kind.kind;
      o->connector_object_id = static_cast<uint8_t>(path.connector_object);
      finish_ddc(image, chip, path.has_ddc, path.ddc_line, *o);
      if (path.has_hpd) {
        uint8_t pin = 0;
        if (amd_atom::hpd_pin_of(image, path.hpd_gpio_id, kAvivoDcGpioHpdA / 4, &pin) == amd_atom::AtomError::None && pin != 0) {
          o->hpd = static_cast<uint8_t>(pin - 1);
        }
      }
    }
    o->devices = static_cast<uint16_t>(o->devices | path.device_tag);
    o->router = o->router || path.router_count != 0;
    add_router(image, chip, path, *o);
    for (uint32_t e = 0; e < path.encoder_count; ++e) add_encoder(*o, path.encoders[e].object, path.device_tag);
  }
  out->object_table = true;
  return AmdR600OutputsStatus::Ok;
}

AmdR600OutputsStatus from_supported_devices(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, const AmdR600BoardIds& ids,
                                            AmdR600Outputs* out) {
  amd_atom::AtomLegacyChip legacy;
  legacy.board = amd_atom::AtomBoardId{ids.device, ids.subsystem_vendor, ids.subsystem_device};
  legacy.avivo = true;
  legacy.igp = chip.igp();
  legacy.i2c_fixup = i2c_fixup(chip);
  amd_atom::AtomBoardConnectors board;
  if (const amd_atom::AtomError e = amd_atom::read_supported_devices(image, legacy, &board); e != amd_atom::AtomError::None) [[unlikely]] {
    return status_of(e);
  }
  out->skipped = board.dropped_by_quirk;
  for (uint32_t c = 0; c < board.count; ++c) {
    const amd_atom::AtomBoardConnector& bc = board.connectors[c];
    const Kind& kind = kind_of(bc.type);
    if (!kind.output) {
      ++out->skipped;
      continue;
    }
    if (out->count >= kMaxOutputs) [[unlikely]] return AmdR600OutputsStatus::TooMany;
    AmdR600Output& o = out->outputs[out->count++];
    o = AmdR600Output();
    o.connector = kind.connector;
    o.kind = kind.kind;
    o.connector_object_id = static_cast<uint8_t>(bc.connector_object);
    o.devices = bc.devices;
    finish_ddc(image, chip, bc.has_ddc, bc.ddc_line, o);
    if (bc.hpd_pin != 0) o.hpd = static_cast<uint8_t>(bc.hpd_pin - 1);
    // One encoder per device (12.2.1 step 7), in device order.
    uint32_t e = 0;
    for (uint32_t bit = 0; bit < 16 && e < bc.encoder_count; ++bit) {
      const uint16_t device = static_cast<uint16_t>(1u << bit);
      if ((bc.devices & device) == 0) continue;
      add_encoder(o, bc.encoders[e++], device);
    }
  }
  out->object_table = false;
  return AmdR600OutputsStatus::Ok;
}

}  // namespace

bool encoder_is_analog(uint8_t id) {
  return id == at::kEncoderObjectIdInternalDac1 || id == at::kEncoderObjectIdInternalDac2 || id == at::kEncoderObjectIdInternalKldscpDac1 ||
         id == at::kEncoderObjectIdInternalKldscpDac2;
}

bool AmdR600Output::dp_bridge() const {
  return ext_encoder == at::kEncoderObjectIdNutmeg || ext_encoder == at::kEncoderObjectIdTravis;
}

bool encoder_is_internal(uint8_t id) {
  switch (id) {
    case at::kEncoderObjectIdInternalLvds: case at::kEncoderObjectIdInternalTmds1: case at::kEncoderObjectIdInternalTmds2:
    case at::kEncoderObjectIdInternalDac1: case at::kEncoderObjectIdInternalDac2: case at::kEncoderObjectIdInternalDvo1:
    case at::kEncoderObjectIdInternalLvtm1: case at::kEncoderObjectIdHdmiInternal: case at::kEncoderObjectIdInternalKldscpTmds1:
    case at::kEncoderObjectIdInternalKldscpDvo1: case at::kEncoderObjectIdInternalKldscpDac1: case at::kEncoderObjectIdInternalKldscpDac2:
    case at::kEncoderObjectIdInternalDdi: case at::kEncoderObjectIdInternalUniphy: case at::kEncoderObjectIdInternalKldscpLvtma:
    case at::kEncoderObjectIdInternalUniphy1: case at::kEncoderObjectIdInternalUniphy2:
      return true;
    default:
      return false;
  }
}

const char* outputs_status_name(AmdR600OutputsStatus status) {
  switch (status) {
    case AmdR600OutputsStatus::Ok: return "ok";
    case AmdR600OutputsStatus::NoTable: return "no output table";
    case AmdR600OutputsStatus::Malformed: return "malformed output table";
    case AmdR600OutputsStatus::TooMany: return "too many outputs";
  }
  return "unknown";
}

AmdR600OutputsStatus read_outputs(const amd_atom::AmdAtomImage& image, const AmdR600Chip& chip, const AmdR600BoardIds& ids,
                                  amd_atom::AtomDisplayPaths& paths, AmdR600Outputs* out) {
  *out = AmdR600Outputs();
  AmdR600OutputsStatus status = from_object_table(image, chip, ids, paths, out);
  if (status == AmdR600OutputsStatus::NoTable) {
    *out = AmdR600Outputs();
    status = from_supported_devices(image, chip, ids, out);
  }
  if (status != AmdR600OutputsStatus::Ok) [[unlikely]] {
    *out = AmdR600Outputs();
    return status;
  }
  name_all(out);
  return AmdR600OutputsStatus::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Modes

uint32_t AmdR600Mode::refresh_millihz() const {
  const uint64_t frame = uint64_t{htotal} * vtotal;
  if (frame == 0) return 0;
  return static_cast<uint32_t>((uint64_t{clock_khz} * 1000000 + frame / 2) / frame);
}

bool AmdR600Mode::sane() const {
  const bool h = hdisplay != 0 && hdisplay < hsync_start && hsync_start < hsync_end && hsync_end <= htotal;
  const bool v = vdisplay != 0 && vdisplay < vsync_start && vsync_start < vsync_end && vsync_end <= vtotal;
  return h & v & (clock_khz != 0);
}

amd_radeon::AtomCrtcTiming AmdR600Mode::timing() const {
  amd_radeon::AtomCrtcTiming t;
  t.hdisplay = hdisplay, t.hsync_start = hsync_start, t.hsync_end = hsync_end, t.htotal = htotal, t.hblank_end = htotal;
  t.vdisplay = vdisplay, t.vsync_start = vsync_start, t.vsync_end = vsync_end, t.vtotal = vtotal, t.vblank_end = vtotal;
  t.nhsync = nhsync, t.nvsync = nvsync, t.csync = csync;
  return t;
}

bool edid_dtd_mode(ConstByteView d, AmdR600Mode* out) {
  if (d.size() < 18) [[unlikely]] return false;
  const uint32_t clock_10khz = d[0] | (uint32_t{d[1]} << 8);
  if (clock_10khz == 0) return false;   // a display descriptor
  const uint32_t b4 = d[4], b7 = d[7], b10 = d[10], b11 = d[11];
  const uint32_t hactive = d[2] | ((b4 >> 4) << 8);
  const uint32_t hblank = d[3] | ((b4 & 0x0F) << 8);
  const uint32_t vactive = d[5] | ((b7 >> 4) << 8);
  const uint32_t vblank = d[6] | ((b7 & 0x0F) << 8);
  const uint32_t hsync_offset = d[8] | ((b11 >> 6) << 8);
  const uint32_t hsync_width = d[9] | (((b11 >> 4) & 3) << 8);
  const uint32_t vsync_offset = (b10 >> 4) | (((b11 >> 2) & 3) << 4);
  const uint32_t vsync_width = (b10 & 0x0F) | ((b11 & 3) << 4);
  const uint8_t flags = d[17];
  const bool interlaced = (flags & 0x80) != 0;
  const bool stereo = (flags & 0x60) != 0;
  const uint32_t sync = (flags >> 3) & 3;   // 0, 1 analog composite; 2 digital composite; 3 digital separate
  if (interlaced || stereo || sync < 2) return false;
  AmdR600Mode m;
  m.clock_khz = clock_10khz * 10;
  // Every field is at most 12 bits: the sums fit 16 bits.
  m.hdisplay = static_cast<uint16_t>(hactive);
  m.hsync_start = static_cast<uint16_t>(hactive + hsync_offset);
  m.hsync_end = static_cast<uint16_t>(hactive + hsync_offset + hsync_width);
  m.htotal = static_cast<uint16_t>(hactive + hblank);
  m.vdisplay = static_cast<uint16_t>(vactive);
  m.vsync_start = static_cast<uint16_t>(vactive + vsync_offset);
  m.vsync_end = static_cast<uint16_t>(vactive + vsync_offset + vsync_width);
  m.vtotal = static_cast<uint16_t>(vactive + vblank);
  if (sync == 3) {
    m.nvsync = (flags & 0x04) == 0;
    m.nhsync = (flags & 0x02) == 0;
  } else {
    m.csync = true;   // digital composite: bit 1 is the composite polarity, the vertical sync is serrated or not (bit 2)
    m.nhsync = (flags & 0x02) == 0;
    m.nvsync = m.nhsync;
  }
  if (!m.sane()) [[unlikely]] return false;
  *out = m;
  return true;
}

namespace {

bool block_checksum_ok(ConstByteView block) {
  uint32_t sum = 0;
  for (uint8_t b : block) sum += b;
  return (sum & 0xFF) == 0;
}

void add_mode(const AmdR600Mode& m, ArrayView<AmdR600Mode> out, uint32_t* count) {
  for (uint32_t i = 0; i < *count; ++i) {
    AmdR600Mode a = out[i], b = m;
    a.preferred = b.preferred = false;
    if (a == b) return;
  }
  if (*count >= out.size()) return;
  out[(*count)++] = m;
}

bool base_block_ok(ConstByteView edid) {
  static constexpr uint8_t kHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  if (edid.size() < 128) [[unlikely]] return false;
  const ConstByteView base = edid.first(128);
  for (uint32_t i = 0; i < 8; ++i)
    if (base[i] != kHeader[i]) [[unlikely]] return false;
  return block_checksum_ok(base);
}

// CTA-861 7.5: the data block collection runs from byte 4 to the DTD offset in byte 2; each block is a tag (bits 7:5) and a length.
bool cta_has_hdmi_vsdb(ConstByteView ext) {
  const uint32_t end = ext[2];
  if (end < 4 || end > 127) return false;
  for (uint32_t at = 4; at < end;) {
    const uint32_t tag = ext[at] >> 5, length = ext[at] & 0x1F;
    if (length > end - at - 1) [[unlikely]] return false;   // a block leaves the collection: the rest cannot be trusted
    if (tag == 3 && length >= 3 && ext[at + 1] == 0x03 && ext[at + 2] == 0x0C && ext[at + 3] == 0x00) return true;
    at += 1 + length;
  }
  return false;
}

}  // namespace

uint32_t edid_modes(ConstByteView edid, ArrayView<AmdR600Mode> out) {
  constexpr uint32_t kBlock = 128;
  if (!base_block_ok(edid)) [[unlikely]] return 0;
  const ConstByteView base = edid.first(kBlock);
  uint32_t count = 0;
  for (uint32_t slot = 0; slot < 4; ++slot) {
    AmdR600Mode m;
    if (!edid_dtd_mode(base.subview(0x36 + slot * 18, 18), &m)) continue;
    m.preferred = slot == 0;   // EDID 1.4: the first DTD is the preferred timing
    add_mode(m, out, &count);
  }
  const uint64_t blocks = edid.size() / kBlock;
  for (uint64_t b = 1; b < blocks; ++b) {
    const ConstByteView ext = edid.subview(b * kBlock, kBlock);
    if (ext[0] != 0x02 || !block_checksum_ok(ext)) continue;   // only CTA extensions carry DTDs here
    const uint32_t start = ext[2];
    if (start < 4) continue;   // 0: no DTDs; 1-3 would overlap the header
    for (uint32_t at = start; at + 18 <= kBlock - 1; at += 18) {
      AmdR600Mode m;
      if (ext[at] == 0 && ext[at + 1] == 0) break;   // padding ends the list
      if (edid_dtd_mode(ext.subview(at, 18), &m)) add_mode(m, out, &count);
    }
  }
  return count;
}

bool edid_sink(ConstByteView edid, AmdR600EdidSink* out) {
  if (!base_block_ok(edid)) [[unlikely]] return false;
  bool any = false;   // a block of zeros past the header (a bus that reads back zeros with a matching checksum) is no EDID
  for (uint32_t i = 8; i < 127; ++i) any = any || edid[i] != 0;
  if (!any) [[unlikely]] return false;
  AmdR600EdidSink s;
  s.digital = (edid[20] & 0x80) != 0;
  const uint64_t blocks = edid.size() / 128;
  for (uint64_t b = 1; b < blocks; ++b) {
    const ConstByteView ext = edid.subview(b * 128, 128);
    if (ext[0] != 0x02 || !block_checksum_ok(ext)) continue;
    s.hdmi = s.hdmi || cta_has_hdmi_vsdb(ext);
    // CTA-861 7.5: byte 3 bit 6 "basic audio" (revision 2 and later; revision 1 has no flags byte).
    s.audio = s.audio || (ext[1] >= 2 && (ext[3] & 0x40) != 0);
  }
  *out = s;
  return true;
}

ArrayView<const AmdR600Mode> fallback_modes() {
  // VESA DMT 1.13: 640x480@60 (25.175 MHz), 800x600@60 (40 MHz), 1024x768@60 (65 MHz).
  static constexpr AmdR600Mode kModes[3] = {
      {25175, 640, 656, 752, 800, 480, 490, 492, 525, true, true, false, false},
      {40000, 800, 840, 968, 1056, 600, 601, 605, 628, false, false, false, false},
      {65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, true, true, false, true},
  };
  return ArrayView<const AmdR600Mode>(kModes, 3);
}

}  // namespace hardware::amd_r600
