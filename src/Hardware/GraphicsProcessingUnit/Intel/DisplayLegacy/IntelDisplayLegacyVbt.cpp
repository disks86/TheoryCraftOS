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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"

namespace hardware::intel_display_legacy {

namespace {

namespace cdc = vbt::child_device_config;

constexpr uint32_t kVbtHeaderSize = vbt::vbt_header::kSize;   // 48
constexpr uint32_t kBdbHeaderSize = vbt::bdb_header::kSize;   // 22
constexpr uint32_t kBlockHeaderSize = 3;
constexpr uint32_t kGeneralDefinitionsHeader = vbt::bdb_general_definitions::kSize;   // 5
constexpr uint32_t kLegacyChildSize = vbt::kLegacyChildDeviceConfigSize;             // 33
constexpr uint8_t kSdvoAddress1 = 0x70;
constexpr uint8_t kSdvoAddress2 = 0x72;

[[nodiscard]] uint32_t le16(ConstByteView data, uint64_t offset) {
  uint8_t a = 0, b = 0;
  (void)data.try_get(offset, &a);
  (void)data.try_get(offset + 1, &b);
  return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8);
}

[[nodiscard]] uint32_t le32(ConstByteView data, uint64_t offset) {
  return le16(data, offset) | (le16(data, offset + 2) << 16);
}

// The view [offset, offset + count) of `data` clipped to it (empty past the end).
[[nodiscard]] ConstByteView clipped(ConstByteView data, uint64_t offset, uint64_t count) {
  if (offset >= data.size()) return ConstByteView();
  const uint64_t left = data.size() - offset;
  return data.subview(offset, count < left ? count : left);
}

[[nodiscard]] bool valid_gmbus_pin(const Chip& chip, uint32_t pin) {
  // Pins 1 to 6 (section 12.15); pin 6 (port D) does not exist on Lynx Point LP.
  if (pin == 6 && chip.pch == Pch::LynxPointLp) return false;
  return pin >= 1 && pin <= 6;
}

}  // namespace

// ---- Fields ------------------------------------------------------------------------------------------------------------------------

uint32_t vbt_field(ConstByteView data, const vbt::VbtField& field, uint32_t element) {
  if (field.bits == 0 || field.bits > 32 || element >= field.count) [[unlikely]] return 0;
  const uint64_t start = field.byte + static_cast<uint64_t>(element) * field.stride;
  const uint32_t span = (field.bit + field.bits + 7) / 8;   // at most 5 bytes
  uint64_t raw = 0;
  for (uint32_t i = 0; i < span; ++i) {
    uint8_t byte = 0;
    (void)data.try_get(start + i, &byte);   // past the end: zero (section 8.6.3)
    raw |= static_cast<uint64_t>(byte) << (8 * i);
  }
  return static_cast<uint32_t>((raw >> field.bit) & ((uint64_t{1} << field.bits) - 1));
}

ConstByteView vbt_field_bytes(ConstByteView data, const vbt::VbtField& field, uint32_t element) {
  if (element >= field.count) [[unlikely]] return ConstByteView();
  const uint64_t stride = field.stride;
  return clipped(data, field.byte + static_cast<uint64_t>(element) * stride, stride);
}

const char* vbt_status_name(VbtStatus status) {
  switch (status) {
    case VbtStatus::Ok: return "ok";
    case VbtStatus::TooSmall: return "too small";
    case VbtStatus::BadSignature: return "bad signature";
    case VbtStatus::BadSize: return "bad size";
    case VbtStatus::BadBdb: return "bad BDB";
    case VbtStatus::BadBlock: return "bad block";
  }
  return "unknown";
}

uint8_t VbtChild::aux_port() const {
  switch (aux_channel) {
    case vbt::kDpAuxA: return 0;
    case vbt::kDpAuxB: return 1;
    case vbt::kDpAuxC: return 2;
    case vbt::kDpAuxD: return 3;
    default: return kVbtNoValue;
  }
}

// ---- Defaults ----------------------------------------------------------------------------------------------------------------------

// The SSC frequency of the `ssc_freq` bit: the document (section 3.3) names 66, 96 and 100 MHz on GMCH and 100/120 MHz on PCH parts;
// which bit value is which per generation was settled from the reference driver (intel_bios_ssc_frequency), see the status file.
uint32_t vbt_ssc_frequency_khz(Platform platform, bool alternate) {
  const uint8_t generation = display_generation(platform);
  if (generation == 2) return alternate ? 66667 : 48000;
  if (generation <= 4) return alternate ? 100000 : 96000;
  return alternate ? 100000 : 120000;
}

VbtInfo vbt_defaults(Platform platform) {
  VbtInfo info;
  info.lvds_use_ssc = true;
  info.lvds_ssc_khz = vbt_ssc_frequency_khz(platform, !is_pch_split(platform));
  return info;
}

// ---- VBT ---------------------------------------------------------------------------------------------------------------------------

VbtStatus Vbt::open(ConstByteView data, Vbt* out) {
  if (data.size() < kVbtHeaderSize) [[unlikely]] return VbtStatus::TooSmall;
  if (data[0] != '$' || data[1] != 'V' || data[2] != 'B' || data[3] != 'T') [[unlikely]] return VbtStatus::BadSignature;
  const uint32_t vbt_size = vbt_field(data, vbt::vbt_header::kVbtSize);
  if (vbt_size > data.size()) [[unlikely]] return VbtStatus::BadSize;
  const uint32_t bdb_offset = vbt_field(data, vbt::vbt_header::kBdbOffset);
  // Step 3: bdb_offset + 22 <= vbt_size, without overflow.
  if (bdb_offset > vbt_size || vbt_size - bdb_offset < kBdbHeaderSize) [[unlikely]] return VbtStatus::BadBdb;
  const ConstByteView header = data.subview(bdb_offset, kBdbHeaderSize);
  const uint32_t bdb_size = vbt_field(header, vbt::bdb_header::kBdbSize);
  if (bdb_size > vbt_size - bdb_offset) [[unlikely]] return VbtStatus::BadBdb;
  out->bdb_ = data.subview(bdb_offset, bdb_size);
  out->version_ = static_cast<uint16_t>(vbt_field(header, vbt::bdb_header::kVersion));
  out->header_size_ = static_cast<uint16_t>(vbt_field(header, vbt::bdb_header::kHeaderSize));
  return VbtStatus::Ok;
}

bool Vbt::find_block(uint8_t id, ConstByteView* out) const {
  *out = ConstByteView();
  const uint64_t size = bdb_.size();
  uint64_t index = header_size_;
  while (index <= size && size - index >= kBlockHeaderSize) {
    const uint8_t block_id = bdb_[index];
    const uint32_t block_size = le16(bdb_, index + 1);
    index += kBlockHeaderSize;
    if (block_size > size - index) [[unlikely]] return false;
    if (block_id == id) {
      uint64_t extent = block_size;
      // Block 53 version 3+: a 32-bit size at data offset 1 that counts the data after the 5-byte sequence header.
      if (id == vbt::kBdbMipiSequence && block_size >= 5 && bdb_[index] >= 3) {
        const uint64_t sequence = le32(bdb_, index + 1);
        if (sequence > size - index - 5) [[unlikely]] return false;
        extent = sequence + 5;
      }
      *out = bdb_.subview(index, extent);
      return true;
    }
    index += block_size;
  }
  return true;
}

Optional<DisplayMode> vbt_decode_dtd(ConstByteView dtd, uint16_t* width_mm, uint16_t* height_mm) {
  namespace d = vbt::bdb_edid_dtd;
  const uint32_t hactive = vbt_field(dtd, d::kHactiveHi) << 8 | vbt_field(dtd, d::kHactiveLo);
  const uint32_t hblank = vbt_field(dtd, d::kHblankHi) << 8 | vbt_field(dtd, d::kHblankLo);
  const uint32_t hsync_off = vbt_field(dtd, d::kHsyncOffHi) << 8 | vbt_field(dtd, d::kHsyncOffLo);
  const uint32_t hsync_width = vbt_field(dtd, d::kHsyncPulseWidthHi) << 8 | vbt_field(dtd, d::kHsyncPulseWidthLo);
  const uint32_t vactive = vbt_field(dtd, d::kVactiveHi) << 8 | vbt_field(dtd, d::kVactiveLo);
  const uint32_t vblank = vbt_field(dtd, d::kVblankHi) << 8 | vbt_field(dtd, d::kVblankLo);
  const uint32_t vsync_off = vbt_field(dtd, d::kVsyncOffHi) << 4 | vbt_field(dtd, d::kVsyncOffLo);
  const uint32_t vsync_width = vbt_field(dtd, d::kVsyncPulseWidthHi) << 4 | vbt_field(dtd, d::kVsyncPulseWidthLo);
  const uint32_t clock = vbt_field(dtd, d::kClock);
  if (hactive == 0 || vactive == 0 || clock == 0) [[unlikely]] return {};
  DisplayMode mode;
  mode.clock_khz = clock * 10;
  // Every sum stays below 2^14 (12-bit active and blank, 10-bit offsets and widths), so the uint16_t fields hold them.
  mode.hdisplay = static_cast<uint16_t>(hactive);
  mode.htotal = static_cast<uint16_t>(hactive + hblank);
  mode.hsync_start = static_cast<uint16_t>(hactive + hsync_off);
  const uint32_t hsync_end = hactive + hsync_off + hsync_width;
  mode.hsync_end = static_cast<uint16_t>(hsync_end > mode.htotal ? mode.htotal : hsync_end);
  mode.vdisplay = static_cast<uint16_t>(vactive);
  mode.vtotal = static_cast<uint16_t>(vactive + vblank);
  mode.vsync_start = static_cast<uint16_t>(vactive + vsync_off);
  const uint32_t vsync_end = vactive + vsync_off + vsync_width;
  mode.vsync_end = static_cast<uint16_t>(vsync_end > mode.vtotal ? mode.vtotal : vsync_end);
  mode.hsync_positive = vbt_field(dtd, d::kHsyncPositive) != 0;
  mode.vsync_positive = vbt_field(dtd, d::kVsyncPositive) != 0;
  if (width_mm) *width_mm = static_cast<uint16_t>(vbt_field(dtd, d::kHimageHi) << 8 | vbt_field(dtd, d::kHimageLo));
  if (height_mm) *height_mm = static_cast<uint16_t>(vbt_field(dtd, d::kVimageHi) << 8 | vbt_field(dtd, d::kVimageLo));
  return mode;
}

namespace {

// Block 1.
void parse_general_features(const Chip& chip, uint16_t version, ConstByteView block, VbtInfo* info) {
  namespace g = vbt::bdb_general_features;
  info->int_tv_support = vbt_field(block, g::kIntTvSupport) != 0;
  // The integrated-CRT bit is trusted only from BDB 155 on Haswell, Broadwell and Valleyview (reference driver; earlier VBTs leave it
  // unset on boards with a VGA connector).
  if (version >= 155 && (is_ddi(chip.platform) || chip.platform == Platform::Valleyview)) {
    info->int_crt_support = vbt_field(block, g::kIntCrtSupport) != 0;
  }
  info->lvds_use_ssc = vbt_field(block, g::kEnableSsc) != 0;
  info->lvds_ssc_khz = vbt_ssc_frequency_khz(chip.platform, vbt_field(block, g::kSscFreq) != 0);
  info->display_clock_mode = vbt_field(block, g::kDisplayClockMode) != 0;
  info->fdi_rx_polarity_inverted = vbt_field(block, g::kFdiRxPolarityInverted) != 0;
  if (version >= g::kRotate180.min_bdb) info->rotate_180 = vbt_field(block, g::kRotate180) != 0;
}

// Block 12: integrated LVDS (reference driver: Ironlake and later count only INT_LVDS; before, from BDB 134, INT_LVDS and
// INT_SDVO_LVDS).
void parse_driver_features(const Chip& chip, uint16_t version, ConstByteView block, VbtInfo* info) {
  const uint32_t config = vbt_field(block, vbt::bdb_driver_features::kLvdsConfig);
  if (display_generation(chip.platform) >= 5) {
    if (config != vbt::kBdbDriverFeatureIntLvds) info->int_lvds_support = false;
  } else if (version >= 134 && config != vbt::kBdbDriverFeatureIntLvds && config != vbt::kBdbDriverFeatureIntSdvoLvds) {
    info->int_lvds_support = false;
  }
}

VbtChild decode_child(const Chip& chip, uint16_t version, ConstByteView entry) {
  VbtChild child;
  child.handle = static_cast<uint16_t>(vbt_field(entry, cdc::kHandle));
  child.device_type = static_cast<uint16_t>(vbt_field(entry, cdc::kDeviceType));
  child.dvo_port = static_cast<uint8_t>(vbt_field(entry, cdc::kDvoPort));
  child.ddc_pin = static_cast<uint8_t>(vbt_field(entry, cdc::kDdcPin));
  child.i2c_pin = static_cast<uint8_t>(vbt_field(entry, cdc::kI2cPin));
  child.target_addr = static_cast<uint8_t>(vbt_field(entry, cdc::kTargetAddr));
  child.dvo_wiring = static_cast<uint8_t>(vbt_field(entry, cdc::kDvoWiring));
  child.aux_channel = static_cast<uint8_t>(vbt_field(entry, cdc::kAuxChannel));
  if (version >= cdc::kHdmiLevelShifterValue.min_bdb) child.hdmi_level_shift = static_cast<uint8_t>(vbt_field(entry, cdc::kHdmiLevelShifterValue));
  if (version >= cdc::kHdmiMaxDataRate.min_bdb) child.hdmi_max_data_rate = static_cast<uint8_t>(vbt_field(entry, cdc::kHdmiMaxDataRate));
  if (version >= cdc::kLaneReversal.min_bdb) child.lane_reversal = vbt_field(entry, cdc::kLaneReversal) != 0;
  // Port A cannot carry HDMI before display version 12 (section 8.6.4): a DDI port A child claiming TMDS is made DP-only.
  const bool port_a = child.dvo_port == vbt::kDvoPortHdmia || child.dvo_port == vbt::kDvoPortDpa;
  if (is_ddi(chip.platform) && port_a && child.is_tmds()) {
    child.device_type = static_cast<uint16_t>((child.device_type & ~vbt::kDeviceTypeTmdsDviSignaling) | vbt::kDeviceTypeNotHdmiOutput);
  }
  return child;
}

// Block 2.
void parse_general_definitions(const Chip& chip, uint16_t version, ConstByteView block, VbtInfo* info) {
  namespace gd = vbt::bdb_general_definitions;
  const uint32_t pin = vbt_field(block, gd::kCrtDdcGmbusPin);
  if (valid_gmbus_pin(chip, pin)) info->crt_ddc_pin = static_cast<uint8_t>(pin);
  if (block.size() < kGeneralDefinitionsHeader) [[unlikely]] return;
  const uint32_t entry_size = vbt_field(block, gd::kChildDevSize);
  if (entry_size < kLegacyChildSize) [[unlikely]] {
    info->child_table_unusable = true;
    return;
  }
  const uint64_t count = (block.size() - kGeneralDefinitionsHeader) / entry_size;
  const uint32_t used = entry_size < cdc::kSize ? entry_size : cdc::kSize;   // min(child_dev_size, 44); the rest reads as zero
  for (uint64_t i = 0; i < count; ++i) {
    const ConstByteView entry = block.subview(kGeneralDefinitionsHeader + i * entry_size, used);
    if (vbt_field(entry, cdc::kDeviceType) == 0) continue;
    if (info->child_count == kVbtMaxChildren) [[unlikely]] {
      info->children_dropped = true;
      break;
    }
    info->children[info->child_count++] = decode_child(chip, version, entry);
  }
  // SDVO device mapping (display versions 3 to 7): children with an SDVO address on DVO port B or C; the first one per port wins.
  const uint8_t generation = display_generation(chip.platform);
  if (generation < 3 || generation > 7) return;
  for (const VbtChild& child : info->child_view()) {
    if (child.target_addr != kSdvoAddress1 && child.target_addr != kSdvoAddress2) continue;
    if (child.dvo_port != vbt::kDevicePortDvob && child.dvo_port != vbt::kDevicePortDvoc) continue;
    VbtSdvoMapping& mapping = info->sdvo[child.dvo_port - vbt::kDevicePortDvob];
    if (mapping.valid) continue;
    mapping.valid = true;
    mapping.target_addr = child.target_addr;
    mapping.dvo_wiring = child.dvo_wiring;
    mapping.ddc_pin = child.ddc_pin;
    mapping.i2c_pin = child.i2c_pin;
  }
}

// One table of block 41, made relative to block 42's data.
struct PanelTable {
  uint32_t offset = 0;
  uint32_t size = 0;
};
struct PanelTables {
  PanelTable fp_timing, dtd, pnp;
};

struct LfpLayout {
  bool valid = false;
  PanelTables panels[kVbtPanels];
  PanelTable names;
};

// Block 41, validated against block 42 (section 8.6.7).
LfpLayout read_lfp_pointers(ConstByteView ptrs, uint64_t data_start, ConstByteView data) {
  namespace p = vbt::bdb_lfp_data_ptrs;
  namespace e = vbt::lfp_data_ptr;
  namespace t = vbt::lfp_data_ptr_table;
  LfpLayout layout;
  if (vbt_field(ptrs, p::kNumEntries) != 3) [[unlikely]] return layout;
  bool ok = true;
  auto table = [&](ConstByteView entry, const vbt::VbtField& which) {
    const ConstByteView bytes = vbt_field_bytes(entry, which);
    const uint32_t offset = vbt_field(bytes, t::kOffset);
    PanelTable out;
    if (offset < data_start) [[unlikely]] ok = false;
    out.offset = offset >= data_start ? static_cast<uint32_t>(offset - data_start) : 0;
    out.size = vbt_field(bytes, t::kTableSize);
    return out;
  };
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    const ConstByteView entry = vbt_field_bytes(ptrs, p::kPtr, i);
    layout.panels[i].fp_timing = table(entry, e::kFpTiming);
    layout.panels[i].dtd = table(entry, e::kDvoTiming);
    layout.panels[i].pnp = table(entry, e::kPanelPnpId);
  }
  const ConstByteView name_bytes = vbt_field_bytes(ptrs, p::kPanelName);
  const uint32_t name_size = vbt_field(name_bytes, t::kTableSize);
  if (name_size != 0) {
    const uint32_t name_offset = vbt_field(name_bytes, t::kOffset);
    if (name_offset < data_start) [[unlikely]] ok = false;
    layout.names = {name_offset >= data_start ? static_cast<uint32_t>(name_offset - data_start) : 0, name_size};
  }
  if (!ok) [[unlikely]] return layout;
  PanelTables& first = layout.panels[0];
  if (first.fp_timing.size < 32 || first.dtd.size != vbt::bdb_edid_dtd::kSize || first.pnp.size != vbt::bdb_edid_pnp_id::kSize) [[unlikely]] {
    return layout;
  }
  if (name_size != 0 && name_size != vbt::bdb_edid_product_name::kSize) [[unlikely]] return layout;
  const uint64_t stride = static_cast<uint64_t>(layout.panels[1].fp_timing.offset) - first.fp_timing.offset;
  const uint32_t table_fp_size = first.fp_timing.size;
  uint32_t fp_size = table_fp_size;
  const uint64_t entry = static_cast<uint64_t>(fp_size) + first.dtd.size + first.pnp.size;
  if (layout.panels[1].fp_timing.offset < first.fp_timing.offset) [[unlikely]] return layout;
  if (stride == entry + 6) {
    fp_size += 6;   // a stride 6 larger is accepted by growing the fp_timing table
  } else if (stride != entry) [[unlikely]] {
    return layout;
  }
  // The three tables contiguous in panel 0's entry, which starts the block.
  if (first.dtd.offset != first.fp_timing.offset + static_cast<uint64_t>(fp_size) || first.pnp.offset != first.dtd.offset + first.dtd.size ||
      first.pnp.offset + static_cast<uint64_t>(first.pnp.size) != stride) [[unlikely]] {
    return layout;
  }
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    PanelTables& panel = layout.panels[i];
    const uint64_t step = stride * i;
    if (panel.fp_timing.offset != first.fp_timing.offset + step || panel.dtd.offset != first.dtd.offset + step ||
        panel.pnp.offset != first.pnp.offset + step) [[unlikely]] {
      return layout;
    }
    if (panel.fp_timing.size != table_fp_size || panel.dtd.size != first.dtd.size || panel.pnp.size != first.pnp.size) [[unlikely]] {
      return layout;
    }
    panel.fp_timing.size = fp_size;
  }
  // Everything inside block 42; each fp_timing ends with 0xFFFF.
  if (first.fp_timing.offset + stride * kVbtPanels > data.size()) [[unlikely]] return layout;
  if (name_size != 0 && layout.names.offset + static_cast<uint64_t>(name_size) * kVbtPanels > data.size()) [[unlikely]] return layout;
  for (const PanelTables& panel : layout.panels) {
    if (le16(data, panel.fp_timing.offset + panel.fp_timing.size - 2) != 0xFFFF) [[unlikely]] return layout;
  }
  layout.valid = true;
  return layout;
}

// Block 41 generated for a VBT without one (BDB 155+): fp_timing 38, DTD 18, PnP 10 per panel from offset 0, the names after them.
LfpLayout generate_lfp_pointers(ConstByteView data) {
  LfpLayout layout;
  constexpr uint32_t kFp = 38;
  constexpr uint32_t kStride = kFp + vbt::bdb_edid_dtd::kSize + vbt::bdb_edid_pnp_id::kSize;
  if (static_cast<uint64_t>(kStride) * kVbtPanels > data.size()) [[unlikely]] return layout;
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    layout.panels[i].fp_timing = {i * kStride, kFp};
    layout.panels[i].dtd = {i * kStride + kFp, vbt::bdb_edid_dtd::kSize};
    layout.panels[i].pnp = {i * kStride + kFp + vbt::bdb_edid_dtd::kSize, vbt::bdb_edid_pnp_id::kSize};
  }
  const uint32_t names = kStride * kVbtPanels;
  if (names + static_cast<uint64_t>(vbt::bdb_edid_product_name::kSize) * kVbtPanels <= data.size()) {
    layout.names = {names, vbt::bdb_edid_product_name::kSize};
  }
  layout.valid = true;
  return layout;
}

[[nodiscard]] bool pnp_equal(ConstByteView a, ConstByteView b, uint32_t bytes) {
  if (a.size() < bytes || b.size() < bytes) return false;
  for (uint32_t i = 0; i < bytes; ++i) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

}  // namespace

VbtStatus Vbt::parse(const Chip& chip, ConstByteView edid_pnp, VbtInfo* out) const {
  VbtInfo info = vbt_defaults(chip.platform);
  info.from_vbt = true;
  info.bdb_version = version_;
  ConstByteView block;

  if (!find_block(vbt::kBdbGeneralFeatures, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty()) parse_general_features(chip, version_, block, &info);
  if (!find_block(vbt::kBdbGeneralDefinitions, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty()) parse_general_definitions(chip, version_, block, &info);
  if (!find_block(vbt::kBdbDriverFeatures, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty()) parse_driver_features(chip, version_, block, &info);

  // Panel type (block 40).
  ConstByteView options, data, ptrs;
  if (!find_block(vbt::kBdbLfpOptions, &options) || !find_block(vbt::kBdbLfpData, &data) || !find_block(vbt::kBdbLfpDataPtrs, &ptrs))
      [[unlikely]] {
    return VbtStatus::BadBlock;
  }
  LfpLayout layout;
  if (!data.empty()) {
    if (!ptrs.empty()) {
      const uint64_t data_start = static_cast<uint64_t>(data.data() - bdb_.data());   // block 42's data offset in the BDB
      layout = read_lfp_pointers(ptrs, data_start, data);
    } else if (version_ >= 155) {
      layout = generate_lfp_pointers(data);
    }
  }
  if (!options.empty()) {
    namespace o = vbt::bdb_lfp_options;
    const uint32_t type = vbt_field(options, o::kPanelType);
    uint32_t chosen = type < kVbtPanels ? type : 0;
    if (type == 0xFF && layout.valid && edid_pnp.size() >= vbt::bdb_edid_pnp_id::kSize) {
      // Match by PnP ID: exact first, then with week and year (the last two bytes) ignored.
      bool found = false;
      for (uint32_t pass = 0; pass < 2 && !found; ++pass) {
        const uint32_t compare = pass == 0 ? vbt::bdb_edid_pnp_id::kSize : vbt::bdb_edid_pnp_id::kMfgWeek.byte;
        for (uint32_t i = 0; i < kVbtPanels; ++i) {
          const PanelTable& pnp = layout.panels[i].pnp;
          if (pnp_equal(clipped(data, pnp.offset, pnp.size), edid_pnp, compare)) {
            chosen = i;
            found = true;
            break;
          }
        }
      }
      info.panel.type_from_pnp = found;
    }
    info.panel.type = static_cast<uint8_t>(chosen);
    info.panel.dither = vbt_field(options, o::kPixelDither) != 0;
    if (options.size() >= 16) info.panel.drrs = static_cast<uint8_t>(vbt_panel_bits(vbt_field(options, o::kDpsPanelTypeBits), chosen, 2));
  }
  const uint32_t panel = info.panel.type;

  // Panel timing (block 42 through 41; block 58 replaces it from BDB 229).
  if (layout.valid) {
    const PanelTables& tables = layout.panels[panel];
    const ConstByteView dtd = clipped(data, tables.dtd.offset, tables.dtd.size);
    if (Optional<DisplayMode> mode = vbt_decode_dtd(dtd, &info.panel.width_mm, &info.panel.height_mm); mode.has_value()) {
      info.panel.has_mode = true;
      info.panel.fixed_mode = mode.value();
      // The LVDS register value of fp_timing, when its size is that of the mode (the reference driver's check).
      const ConstByteView fp = clipped(data, tables.fp_timing.offset, tables.fp_timing.size);
      namespace f = vbt::fp_timing;
      if (vbt_field(fp, f::kXRes) == info.panel.fixed_mode.hdisplay && vbt_field(fp, f::kYRes) == info.panel.fixed_mode.vdisplay) {
        info.panel.has_lvds_value = true;
        info.panel.lvds_value = vbt_field(fp, f::kLvdsRegVal);
      }
    }
  }
  if (version_ >= 229) {
    if (!find_block(vbt::kBdbGenericDtd, &block)) [[unlikely]] return VbtStatus::BadBlock;
    namespace gd = vbt::generic_dtd_entry;
    const uint32_t entry_size = vbt_field(block, vbt::bdb_generic_dtd::kGdtdSize);
    if (block.size() >= 2 && entry_size != 0) {
      const uint64_t entries = (block.size() - 2) / entry_size;
      if (panel < entries) {
        const ConstByteView entry = block.subview(2 + static_cast<uint64_t>(panel) * entry_size, entry_size);
        const uint32_t hactive = vbt_field(entry, gd::kHactive), vactive = vbt_field(entry, gd::kVactive);
        const uint32_t clock = vbt_field(entry, gd::kPixelClock);
        const uint32_t htotal = hactive + vbt_field(entry, gd::kHblank), vtotal = vactive + vbt_field(entry, gd::kVblank);
        const uint32_t hss = hactive + vbt_field(entry, gd::kHfrontPorch), vss = vactive + vbt_field(entry, gd::kVfrontPorch);
        const uint32_t hse = hss + vbt_field(entry, gd::kHsync), vse = vss + vbt_field(entry, gd::kVsync);
        if (hactive != 0 && vactive != 0 && clock != 0 && htotal <= 0xFFFF && vtotal <= 0xFFFF && hse <= 0xFFFF && vse <= 0xFFFF) {
          DisplayMode mode;
          mode.clock_khz = clock;
          mode.hdisplay = static_cast<uint16_t>(hactive);
          mode.hsync_start = static_cast<uint16_t>(hss);
          mode.hsync_end = static_cast<uint16_t>(hse > htotal ? htotal : hse);
          mode.htotal = static_cast<uint16_t>(htotal);
          mode.vdisplay = static_cast<uint16_t>(vactive);
          mode.vsync_start = static_cast<uint16_t>(vss);
          mode.vsync_end = static_cast<uint16_t>(vse > vtotal ? vtotal : vse);
          mode.vtotal = static_cast<uint16_t>(vtotal);
          mode.hsync_positive = vbt_field(entry, gd::kHsyncPositivePolarity) != 0;
          mode.vsync_positive = vbt_field(entry, gd::kVsyncPositivePolarity) != 0;
          info.panel.has_mode = true;
          info.panel.fixed_mode = mode;
          info.panel.width_mm = static_cast<uint16_t>(vbt_field(entry, gd::kWidthMm));
          info.panel.height_mm = static_cast<uint16_t>(vbt_field(entry, gd::kHeightMm));
        }
      }
    }
  }

  // Backlight (block 43).
  if (!find_block(vbt::kBdbLfpBacklight, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty() && vbt_field(block, vbt::bdb_lfp_backlight::kEntrySize) == vbt::lfp_backlight_data_entry::kSize) {
    namespace b = vbt::bdb_lfp_backlight;
    namespace be = vbt::lfp_backlight_data_entry;
    const ConstByteView entry = vbt_field_bytes(block, b::kData, panel);
    info.backlight.present = vbt_field(entry, be::kType) == vbt::kBdbBacklightTypePwm;
    if (info.backlight.present) {
      info.backlight.active_low = vbt_field(entry, be::kActiveLowPwm) != 0;
      info.backlight.pwm_hz = static_cast<uint16_t>(vbt_field(entry, be::kPwmFreqHz));
      if (version_ >= b::kBacklightControl.min_bdb) {
        const ConstByteView method = vbt_field_bytes(block, b::kBacklightControl, panel);
        info.backlight.control_type = static_cast<uint8_t>(vbt_field(method, vbt::lfp_backlight_control_method::kType));
        info.backlight.controller = static_cast<uint8_t>(vbt_field(method, vbt::lfp_backlight_control_method::kController));
      }
      if (version_ >= b::kBrightnessMinLevel.min_bdb) {
        const uint32_t level = vbt_field(vbt_field_bytes(block, b::kBrightnessLevel, panel), vbt::lfp_brightness_level::kLevel);
        uint32_t min_level = vbt_field(vbt_field_bytes(block, b::kBrightnessMinLevel, panel), vbt::lfp_brightness_level::kLevel);
        const bool precision16 = version_ >= b::kBrightnessPrecisionBits.min_bdb ? vbt_field(block, b::kBrightnessPrecisionBits, panel) == 16
                                                                                 : level > 255;
        if (precision16) min_level /= 255;
        info.backlight.min_level = static_cast<uint8_t>(min_level > 255 ? 255 : min_level);
      } else {
        info.backlight.min_level = static_cast<uint8_t>(vbt_field(entry, be::kMinBrightness));
      }
    }
  }

  // eDP (block 27).
  if (!find_block(vbt::kBdbEdp, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty()) {
    namespace ed = vbt::bdb_edp;
    namespace ps = vbt::edp_power_seq;
    namespace fl = vbt::edp_fast_link_params;
    VbtEdp& edp = info.edp;
    edp.present = true;
    const ConstByteView seq = vbt_field_bytes(block, ed::kPowerSeqs, panel);
    edp.pps.power_up = vbt_field(seq, ps::kT1T3);
    edp.pps.backlight_on = vbt_field(seq, ps::kT8);
    edp.pps.backlight_off = vbt_field(seq, ps::kT9);
    edp.pps.power_down = vbt_field(seq, ps::kT10);
    edp.pps.power_cycle = vbt_field(seq, ps::kT11T12);
    constexpr uint8_t kDepth[4] = {18, 24, 30, 0};
    edp.bpp = kDepth[vbt_panel_bits(vbt_field(block, ed::kColorDepth), panel, 2)];
    const ConstByteView link = vbt_field_bytes(block, ed::kFastLinkParams, panel);
    constexpr uint32_t kRates[4] = {162000, 270000, 540000, 0};
    const uint32_t rate = vbt_field(link, fl::kRate);
    edp.link_rate_khz = rate < 4 ? kRates[rate] : 0;
    if (version_ >= ed::kEdpFastLinkTrainingRate.min_bdb) edp.link_rate_khz = vbt_field(block, ed::kEdpFastLinkTrainingRate, panel) * 20;
    constexpr uint8_t kLanes[16] = {1, 2, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    edp.lanes = kLanes[vbt_field(link, fl::kLanes) & 0xF];
    edp.preemphasis = static_cast<uint8_t>(vbt_field(link, fl::kPreemphasis) & 3);
    edp.vswing = static_cast<uint8_t>(vbt_field(link, fl::kVswing) & 3);
    if (version_ >= ed::kEdpVswingPreemph.min_bdb) {
      // A 64-bit field read as two halves: panel n in bits 4n+3:4n.
      const uint64_t table = static_cast<uint64_t>(le32(block, ed::kEdpVswingPreemph.byte)) |
                             (static_cast<uint64_t>(le32(block, ed::kEdpVswingPreemph.byte + 4)) << 32);
      edp.low_vswing = vbt_panel_bits(table, panel, 4) == 0;
    }
    edp.msa_timing_delay = static_cast<uint8_t>(vbt_panel_bits(vbt_field(block, ed::kSdrrsMsaTimingDelay), panel, 2));
  }

  // PSR (block 9, section 12.23): the panel's entry; before BDB 205 (and on every platform of this unit) the wake-up times count in
  // 100 us steps.
  if (!find_block(vbt::kBdbPsr, &block)) [[unlikely]] return VbtStatus::BadBlock;
  if (!block.empty()) {
    namespace pt = vbt::psr_table;
    VbtPsr& psr = info.psr;
    psr.present = true;
    const ConstByteView entry = vbt_field_bytes(block, vbt::bdb_psr::kPsrTable, panel);
    psr.full_link = vbt_field(entry, pt::kFullLink) != 0;
    psr.require_aux_to_wakeup = vbt_field(entry, pt::kRequireAuxToWakeup) != 0;
    psr.idle_frames = static_cast<uint8_t>(vbt_field(entry, pt::kIdleFrames));
    psr.lines_to_wait = static_cast<uint8_t>(vbt_field(entry, pt::kLinesToWait));
    psr.tp1_wakeup_us = vbt_field(entry, pt::kTp1WakeupTime) * 100;
    psr.tp2_tp3_wakeup_us = vbt_field(entry, pt::kTp2Tp3WakeupTime) * 100;
  }

  // The SDVO LVDS panel (blocks 22 and 23): the DTD block 22's panel type selects among block 23's four; a type past them, a short
  // block or a DTD without a size gives no mode.
  ConstByteView sdvo_options, sdvo_dtds;
  if (!find_block(vbt::kBdbSdvoLvdsOptions, &sdvo_options) || !find_block(vbt::kBdbSdvoLvdsDtd, &sdvo_dtds)) [[unlikely]] {
    return VbtStatus::BadBlock;
  }
  if (!sdvo_options.empty() && !sdvo_dtds.empty()) {
    const uint32_t type = vbt_field(sdvo_options, vbt::bdb_sdvo_lvds_options::kPanelType);
    info.sdvo_panel.panel_type = static_cast<uint8_t>(type);
    const ConstByteView dtd = vbt_field_bytes(sdvo_dtds, vbt::bdb_sdvo_lvds_dtd::kDtd, type);
    if (dtd.size() == vbt::bdb_sdvo_lvds_dtd::kDtd.stride) {
      if (const Optional<DisplayMode> mode = vbt_decode_dtd(dtd, nullptr, nullptr); mode.has_value()) {
        info.sdvo_panel.has_mode = true;
        info.sdvo_panel.fixed_mode = mode.value();
      }
    }
  }

  *out = info;
  return VbtStatus::Ok;
}

// ---- OpRegion ----------------------------------------------------------------------------------------------------------------------

namespace {

constexpr uint64_t kMailbox1 = 0x100;
constexpr uint64_t kMailbox3 = 0x300;
constexpr uint64_t kMailbox4 = 0x400;
constexpr uint64_t kMailbox5 = 0x1C00;
constexpr uint32_t kMboxAcpi = 1u << 0;
constexpr uint32_t kMboxAsle = 1u << 2;
constexpr uint32_t kMboxAsleExt = 1u << 4;
constexpr uint32_t kPconHeadless = 1u << 13;

// Mailbox 1 (ACPI), offsets from 0x100.
constexpr uint64_t kDrdy = 0x00, kCsts = 0x04, kDidl = 0x20, kCadl = 0x60, kChpd = 0xA8, kDid2 = 0xC4;
// Mailbox 3 (ASLE), offsets from 0x300 (from the field list of section 8.6.5: bclm is 20 u16, plut 74 bytes, fdss a u64).
constexpr uint64_t kArdy = 0x00, kAslc = 0x04, kTche = 0x08, kBclp = 0x10, kCblv = 0x18, kRvda = 0xBA, kRvds = 0xC2;

constexpr uint32_t kAslcRequestMask = 0x1FF;
constexpr uint32_t kAslcBacklight = 1u << 1;
constexpr uint32_t kAslcBacklightFailed = 1u << 12;
constexpr uint32_t kBclpValid = 1u << 31;
constexpr uint32_t kCblvValid = 1u << 31;
constexpr uint32_t kTcheBacklight = 1u << 1;

[[nodiscard]] uint64_t read_bytes(driver::IRegisterSpace& space, uint64_t offset, uint32_t bytes) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < bytes; ++i) value |= (space.read(offset + i, 1) & 0xFF) << (8 * i);
  return value;
}

}  // namespace

uint32_t opregion_address(const IPciBus& bus, PciAddress gpu) { return bus.read32(gpu, kAslsOffset); }

const char* opregion_status_name(OpRegionStatus status) {
  switch (status) {
    case OpRegionStatus::Ok: return "ok";
    case OpRegionStatus::NoOpRegion: return "no OpRegion";
    case OpRegionStatus::BadSignature: return "bad signature";
    case OpRegionStatus::NoVbt: return "no VBT";
    case OpRegionStatus::BadVbtLocation: return "bad VBT location";
    case OpRegionStatus::OutOfMemory: return "out of memory";
    case OpRegionStatus::BadVbt: return "bad VBT";
  }
  return "unknown";
}

OpRegionStatus OpRegion::read_header(OpRegionHeader* out) const {
  if (region_.length() < kOpRegionSize) [[unlikely]] return OpRegionStatus::NoOpRegion;
  static constexpr char kSignature[] = "IntelGraphicsMem";
  for (uint32_t i = 0; i < 16; ++i) {
    if (region_.read(i, 1) != static_cast<uint8_t>(kSignature[i])) [[unlikely]] return OpRegionStatus::BadSignature;
  }
  OpRegionHeader header;
  header.size_kb = region_.read32(0x10);
  const uint32_t version = region_.read32(0x14);
  header.revision = static_cast<uint8_t>(version >> 8);
  header.minor = static_cast<uint8_t>(version >> 16);
  header.major = static_cast<uint8_t>(version >> 24);
  header.mboxes = region_.read32(0x58);
  header.pcon = region_.read32(0x60);
  const bool v23 = header.major > 2 || (header.major == 2 && header.minor >= 3);
  header.headless = v23 && (header.pcon & kPconHeadless) != 0;
  if (header.mboxes & kMboxAsle) {
    header.rvda = read_bytes(region_, kMailbox3 + kRvda, 8);
    header.rvds = static_cast<uint32_t>(read_bytes(region_, kMailbox3 + kRvds, 4));
  }
  *out = header;
  return OpRegionStatus::Ok;
}

VbtLocation mailbox4_vbt(const OpRegionHeader& header) {
  VbtLocation location;
  location.in_opregion = true;
  location.offset = kMailbox4;
  location.bytes = static_cast<uint32_t>(((header.mboxes & kMboxAsleExt) ? kMailbox5 : kOpRegionSize) - kMailbox4);
  return location;
}

Optional<VbtLocation> raw_vbt(const OpRegionHeader& header, uint64_t opregion_physical) {
  if (header.major < 2 || !(header.mboxes & kMboxAsle) || header.rvda == 0 || header.rvds == 0) return {};
  VbtLocation location;
  location.in_opregion = false;
  location.bytes = header.rvds;
  if (header.major == 2 && header.minor == 0) {
    location.physical = header.rvda;
  } else {
    if (header.rvda < kOpRegionSize || header.rvda > UINT64_MAX - opregion_physical) [[unlikely]] return {};
    location.physical = opregion_physical + header.rvda;
  }
  if (location.physical > UINT64_MAX - location.bytes) [[unlikely]] return {};
  return location;
}

OpRegionStatus OpRegion::copy_vbt(driver::IRegisterSpace& space, uint64_t offset, uint32_t bytes, ByteBuffer* out) {
  if (offset > space.length() || space.length() - offset < bytes) [[unlikely]] return OpRegionStatus::BadVbtLocation;
  out->clear();
  if (!out->append_unwritten(bytes)) [[unlikely]] return OpRegionStatus::OutOfMemory;
  ByteView target = out->writable_view();
  uint64_t i = 0;
  if ((offset & 3) == 0) {
    for (; bytes - i >= 4; i += 4) {
      const uint32_t value = space.read32(offset + i);
      for (uint32_t b = 0; b < 4; ++b) target[i + b] = static_cast<uint8_t>(value >> (8 * b));
    }
  }
  for (; i < bytes; ++i) target[i] = static_cast<uint8_t>(space.read(offset + i, 1));
  Vbt vbt;
  if (Vbt::open(out->view(), &vbt) != VbtStatus::Ok) [[unlikely]] {
    out->clear();
    return OpRegionStatus::BadVbt;
  }
  out->truncate(vbt_field(out->view(), vbt::vbt_header::kVbtSize));
  return OpRegionStatus::Ok;
}

bool OpRegion::driver_ready(const OpRegionHeader& header, ArrayView<const AcpiOutputType> outputs) {
  if (!(header.mboxes & kMboxAcpi)) [[unlikely]] return false;
  region_.write32(kMailbox1 + kChpd, 1);
  // One ID per output in connector order, the index counting per type; didl holds 8, did2 7 more; cadl holds 8.
  uint32_t per_type[5] = {};
  uint32_t written = 0;
  for (const AcpiOutputType type : outputs) {
    if (written == 15) break;
    const uint32_t kind = static_cast<uint32_t>(type);
    const uint32_t id = acpi_device_id(type, per_type[kind < 5 ? kind : 0]++);
    const uint64_t slot = written < 8 ? kMailbox1 + kDidl + 4 * written : kMailbox1 + kDid2 + 4 * (written - 8);
    region_.write32(slot, id);
    if (written < 8) region_.write32(kMailbox1 + kCadl + 4 * written, id);
    ++written;
  }
  if (written < 8) {
    region_.write32(kMailbox1 + kDidl + 4 * written, 0);
    region_.write32(kMailbox1 + kCadl + 4 * written, 0);
  } else if (written < 15) {
    region_.write32(kMailbox1 + kDid2 + 4 * (written - 8), 0);
  }
  region_.write32(kMailbox1 + kCsts, 0);
  region_.write32(kMailbox1 + kDrdy, 1);
  return true;
}

void OpRegion::driver_suspend(const OpRegionHeader& header) {
  if (header.mboxes & kMboxAcpi) region_.write32(kMailbox1 + kDrdy, 0);
  if (header.mboxes & kMboxAsle) region_.write32(kMailbox3 + kArdy, 0);
}

bool OpRegion::asle_ready(const OpRegionHeader& header) {
  if (!(header.mboxes & kMboxAsle)) [[unlikely]] return false;
  region_.write32(kMailbox3 + kArdy, 0);
  region_.write32(kMailbox3 + kTche, kTcheBacklight);
  region_.write32(kMailbox3 + kArdy, 1);
  return true;
}

uint32_t OpRegion::handle_asle(const OpRegionHeader& header, IAsleBacklight& backlight) {
  if (!(header.mboxes & kMboxAsle)) [[unlikely]] return 0;
  const uint32_t request = region_.read32(kMailbox3 + kAslc);
  if ((request & kAslcRequestMask) == 0) return 0;   // not a request
  uint32_t status = 0;
  // Bits 0 and 2 to 8 are accepted without an action (section 8.6.5).
  if (request & kAslcBacklight) {
    const uint32_t bclp = region_.read32(kMailbox3 + kBclp);
    const uint32_t level = bclp & ~kBclpValid;
    if (!(bclp & kBclpValid) || level > 255) [[unlikely]] {
      status |= kAslcBacklightFailed;
    } else if (!backlight.native_backlight()) {
      if (!backlight.set_backlight_fraction(level)) [[unlikely]] {
        status |= kAslcBacklightFailed;
      } else {
        region_.write32(kMailbox3 + kCblv, ((level * 100 + 254) / 255) | kCblvValid);
      }
    }
  }
  region_.write32(kMailbox3 + kAslc, status);
  return status;
}

}  // namespace hardware::intel_display_legacy
