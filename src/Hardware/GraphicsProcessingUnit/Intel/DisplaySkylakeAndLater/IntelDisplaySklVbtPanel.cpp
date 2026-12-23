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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbtPanel.hpp"

namespace hardware::intel_display_skl {
namespace {

// A little-endian field of `bytes` (at most 8) at `offset`; false (out untouched) when it does not lie inside the view.
bool field(ConstByteView v, uint64_t offset, uint32_t bytes, uint64_t* out) {
  if (bytes > 8 || offset > v.size() || bytes > v.size() - offset) return false;
  uint64_t value = 0;
  for (uint32_t i = 0; i < bytes; ++i) value |= uint64_t{v[offset + i]} << (8 * i);
  *out = value;
  return true;
}
uint32_t field_or(ConstByteView v, uint64_t offset, uint32_t bytes, uint32_t fallback) {
  uint64_t value = 0;
  return field(v, offset, bytes, &value) ? uint32_t(value) : fallback;
}
// Panel `n`'s `width` bits of a per-panel packed field.
constexpr uint32_t per_panel(uint64_t packed, uint32_t panel, uint32_t width) {
  return uint32_t((packed >> (panel * width)) & ((uint64_t{1} << width) - 1));
}

constexpr uint32_t kLfpPtrsPanelName = 0x91;
constexpr uint32_t kDtdBytes = 18, kPnpBytes = 10, kNameBytes = 13, kMinFpTiming = 32;
constexpr uint32_t kGeneratedFpTiming = 38;
constexpr uint32_t kTailDrrsMinRefresh = 0xD2;
constexpr uint32_t kGenericDtdEntryBytes = 28, kGenericDtdUsedBytes = 25;
constexpr uint32_t kBacklightEntryBytes = 6, kBacklightTypePwm = 2;
constexpr uint32_t kMipiConfigBytes = 122, kMipiPpsOffset = 0x2DC, kMipiPpsBytes = 10;
constexpr uint32_t kDscEntryBytes = 13;
constexpr uint32_t kEdidPnpOffset = 8;

uint32_t psr_time_code_us(uint32_t code) {
  constexpr uint32_t table[4] = {500, 100, 2500, 0};
  return code < 4 ? table[code] : 2500;
}

}  // namespace

// ---------------------------------------------------------------- panel type

PanelTypeResult select_panel_type(const IntelDisplaySklVbt& vbt, const PanelTypeInputs& in) {
  PanelTypeResult result;
  if (in.opregion_trusted && in.opregion_type >= 0 && in.opregion_type < int16_t(kVbtPanels)) {
    result.type = uint8_t(in.opregion_type);
    result.source = PanelTypeSource::OpRegion;
    return result;
  }
  const ConstByteView options = vbt.block(kBdbLfpOptions);
  const uint32_t offset = in.second_panel && vbt.bdb_version() >= 212 ? 1u : 0u;
  const uint32_t vbt_type = field_or(options, offset, 1, 0x100u);   // 0x100: no block 40
  if (vbt_type < kVbtPanels) {
    result.type = uint8_t(vbt_type);
    result.source = PanelTypeSource::Vbt;
    return result;
  }
  if (vbt_type == 0xFF) {
    // Match by PnP ID: the EDID's bytes 8-17 against each panel's ID in block 42, exactly first, then without week and year.
    if (in.edid.size() < kEdidPnpOffset + kPnpBytes) {
      result.source = PanelTypeSource::NeedEdid;
      return result;
    }
    LfpDataPointers pointers;
    const ConstByteView data = vbt.block(kBdbLfpData);
    if (vbt_lfp_data_pointers(vbt, &pointers)) {
      const ConstByteView wanted = in.edid.subview(kEdidPnpOffset, kPnpBytes);
      for (uint32_t pass = 0; pass < 2; ++pass) {
        const uint32_t compare = pass == 0 ? kPnpBytes : kPnpBytes - 2;
        for (uint32_t panel = 0; panel < kVbtPanels; ++panel) {
          const ConstByteView id = data.subview(pointers.pnp[panel], kPnpBytes);
          bool same = true;
          for (uint32_t i = 0; i < compare; ++i) same &= id[i] == wanted[i];
          if (same) {
            result.type = uint8_t(panel);
            result.source = PanelTypeSource::PnpId;
            return result;
          }
        }
      }
    }
  }
  result.type = 0;
  result.source = PanelTypeSource::Fallback;
  return result;
}

// ---------------------------------------------------------------- block 41 / 42

bool vbt_lfp_data_pointers(const IntelDisplaySklVbt& vbt, LfpDataPointers* out) {
  *out = LfpDataPointers();
  const ConstByteView data = vbt.block(kBdbLfpData);
  if (data.empty()) return false;
  const ConstByteView ptrs = vbt.block(kBdbLfpDataPointers);
  if (ptrs.empty()) {
    // 8.6.7: generated pointers (BDB 155+): fp_timing, DTD, PnP ID per panel from offset 0, the name table after the 16 entries.
    if (vbt.bdb_version() < 155) return false;
    const uint32_t stride = kGeneratedFpTiming + kDtdBytes + kPnpBytes;
    if (data.size() < uint64_t{stride} * kVbtPanels) return false;
    for (uint32_t i = 0; i < kVbtPanels; ++i) {
      out->fp_timing[i] = stride * i;
      out->dtd[i] = stride * i + kGeneratedFpTiming;
      out->pnp[i] = stride * i + kGeneratedFpTiming + kDtdBytes;
    }
    out->fp_timing_size = kGeneratedFpTiming;
    if (data.size() >= uint64_t{stride} * kVbtPanels + kNameBytes * kVbtPanels) {
      out->name_offset = stride * kVbtPanels;
      out->name_size = kNameBytes;
    }
    out->generated = true;
    return true;
  }
  uint64_t data_offset = 0;
  if (!vbt.offset_in_bdb(data, &data_offset)) [[unlikely]] return false;
  if (ptrs.size() < kLfpPtrsPanelName || ptrs[0] != 3) [[unlikely]] return false;
  struct Table {
    uint32_t offset, size;
  };
  Table tables[kVbtPanels][3];
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    for (uint32_t t = 0; t < 3; ++t) {
      const uint64_t at = 1u + 9u * i + 3u * t;
      const uint32_t raw = field_or(ptrs, at, 2, 0);
      if (raw < data_offset) [[unlikely]] return false;   // before block 42's data
      tables[i][t] = {uint32_t(raw - data_offset), ptrs[at + 2]};
    }
  }
  uint32_t fp_size = tables[0][0].size;
  const uint32_t dtd_size = tables[0][1].size, pnp_size = tables[0][2].size;
  if (fp_size < kMinFpTiming || dtd_size != kDtdBytes || pnp_size != kPnpBytes) [[unlikely]] return false;
  for (uint32_t i = 1; i < kVbtPanels; ++i) {
    for (uint32_t t = 0; t < 3; ++t) {
      if (tables[i][t].size != tables[0][t].size) [[unlikely]] return false;
    }
  }
  // A uniform stride, equal to the three sizes (or 6 more: an fp_timing 6 bytes larger than its pointer says).
  if (tables[1][0].offset <= tables[0][0].offset) [[unlikely]] return false;
  const uint32_t stride = tables[1][0].offset - tables[0][0].offset;
  for (uint32_t i = 0; i + 1 < kVbtPanels; ++i) {
    for (uint32_t t = 0; t < 3; ++t) {
      if (tables[i + 1][t].offset - tables[i][t].offset != stride || tables[i + 1][t].offset < tables[i][t].offset) [[unlikely]] return false;
    }
  }
  const uint32_t expected = fp_size + dtd_size + pnp_size;
  if (stride == expected + 6) fp_size += 6;
  else if (stride != expected) [[unlikely]] return false;
  // Contiguous in panel 0's entry.
  if (tables[0][1].offset != tables[0][0].offset + fp_size || tables[0][2].offset != tables[0][1].offset + dtd_size) [[unlikely]] return false;
  // Inside block 42.
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    if (uint64_t{tables[i][2].offset} + pnp_size > data.size() || uint64_t{tables[i][0].offset} + fp_size > data.size()) [[unlikely]] return false;
  }
  uint32_t name_offset = 0, name_size = 0;
  if (ptrs.size() >= kLfpPtrsPanelName + 3) {
    const uint32_t raw = field_or(ptrs, kLfpPtrsPanelName, 2, 0);
    name_size = ptrs[kLfpPtrsPanelName + 2];
    if (name_size != 0 && name_size != kNameBytes) [[unlikely]] return false;
    if (name_size) {
      if (raw < data_offset || uint64_t{raw - data_offset} + kNameBytes * kVbtPanels > data.size()) [[unlikely]] return false;
      name_offset = uint32_t(raw - data_offset);
    }
  }
  // Each fp_timing ends with the 0xFFFF terminator.
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    if (field_or(data, tables[i][0].offset + fp_size - 2, 2, 0) != 0xFFFFu) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < kVbtPanels; ++i) {
    out->fp_timing[i] = tables[i][0].offset;
    out->dtd[i] = tables[i][1].offset;
    out->pnp[i] = tables[i][2].offset;
  }
  out->fp_timing_size = fp_size;
  out->name_offset = name_offset;
  out->name_size = name_size;
  return true;
}

bool decode_vbt_dtd(ConstByteView d, VbtPanelTiming* out) {
  if (d.size() < kDtdBytes) [[unlikely]] return false;
  VbtPanelTiming t;
  t.clock_khz = (uint32_t{d[0]} | uint32_t{d[1]} << 8) * 10u;
  const uint32_t hactive = uint32_t(d[4] >> 4) << 8 | d[2];
  const uint32_t hblank = uint32_t(d[4] & 0xFu) << 8 | d[3];
  const uint32_t vactive = uint32_t(d[7] >> 4) << 8 | d[5];
  const uint32_t vblank = uint32_t(d[7] & 0xFu) << 8 | d[6];
  const uint32_t sync = uint32_t{d[0x0A]} | uint32_t{d[0x0B]} << 8;
  const uint32_t hsync_off = ((sync >> 14) & 3u) << 8 | d[8];
  const uint32_t hsync_width = ((sync >> 12) & 3u) << 8 | d[9];
  const uint32_t vsync_off = ((sync >> 10) & 3u) << 4 | ((sync >> 4) & 0xFu);
  const uint32_t vsync_width = ((sync >> 8) & 3u) << 4 | (sync & 0xFu);
  t.hactive = uint16_t(hactive);
  t.hsync_start = uint16_t(hactive + hsync_off);
  const uint32_t htotal = hactive + hblank, vtotal = vactive + vblank;
  const uint32_t hsync_end = hactive + hsync_off + hsync_width, vsync_end = vactive + vsync_off + vsync_width;
  t.htotal = uint16_t(htotal);
  t.hsync_end = uint16_t(hsync_end > htotal ? htotal : hsync_end);
  t.vactive = uint16_t(vactive);
  t.vsync_start = uint16_t(vactive + vsync_off);
  t.vtotal = uint16_t(vtotal);
  t.vsync_end = uint16_t(vsync_end > vtotal ? vtotal : vsync_end);
  t.hsync_positive = (d[0x11] >> 6) & 1u;
  t.vsync_positive = (d[0x11] >> 5) & 1u;
  t.width_mm = uint16_t(uint32_t(d[0x0E] >> 4) << 8 | d[0x0C]);
  t.height_mm = uint16_t(uint32_t(d[0x0E] & 0xFu) << 8 | d[0x0D]);
  *out = t;
  return true;
}

bool decode_vbt_generic_dtd(ConstByteView e, VbtPanelTiming* out) {
  if (e.size() < kGenericDtdUsedBytes) [[unlikely]] return false;
  const uint32_t hactive = field_or(e, 0x04, 2, 0), hblank = field_or(e, 0x06, 2, 0), hfp = field_or(e, 0x08, 2, 0), hsync = field_or(e, 0x0A, 2, 0);
  const uint32_t vactive = field_or(e, 0x0C, 2, 0), vblank = field_or(e, 0x0E, 2, 0), vfp = field_or(e, 0x10, 2, 0), vsync = field_or(e, 0x12, 2, 0);
  // Every derived value must fit the 16-bit timing fields.
  if (hactive + hblank > 0xFFFFu || hactive + hfp + hsync > 0xFFFFu || vactive + vblank > 0xFFFFu || vactive + vfp + vsync > 0xFFFFu) [[unlikely]] {
    return false;
  }
  VbtPanelTiming t;
  t.clock_khz = field_or(e, 0x00, 4, 0);
  t.hactive = uint16_t(hactive);
  t.hsync_start = uint16_t(hactive + hfp);
  t.hsync_end = uint16_t(hactive + hfp + hsync);
  t.htotal = uint16_t(hactive + hblank);
  t.vactive = uint16_t(vactive);
  t.vsync_start = uint16_t(vactive + vfp);
  t.vsync_end = uint16_t(vactive + vfp + vsync);
  t.vtotal = uint16_t(vactive + vblank);
  t.width_mm = uint16_t(field_or(e, 0x14, 2, 0));
  t.height_mm = uint16_t(field_or(e, 0x16, 2, 0));
  t.vsync_positive = (e[0x18] >> 6) & 1u;
  t.hsync_positive = (e[0x18] >> 7) & 1u;
  *out = t;
  return true;
}

// ---------------------------------------------------------------- one panel

bool vbt_parse_panel(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint8_t type, VbtPanel* out) {
  if (type >= kVbtPanels) [[unlikely]] return false;
  *out = VbtPanel();
  VbtPanel& p = *out;
  p.panel_type = type;
  const uint16_t v = vbt.bdb_version();
  uint64_t value = 0;

  // Timings and PnP ID: block 58 replaces block 42's DTD.
  LfpDataPointers pointers;
  const ConstByteView lfp = vbt.block(kBdbLfpData);
  const bool have_pointers = vbt_lfp_data_pointers(vbt, &pointers);
  if (have_pointers) {
    p.has_timing = decode_vbt_dtd(lfp.subview(pointers.dtd[type], kDtdBytes), &p.timing);
    ByteView(p.pnp_id).copy_from(lfp.subview(pointers.pnp[type], kPnpBytes));
    p.has_pnp_id = true;
    if (v >= 188 && pointers.name_size == kNameBytes) {
      p.seamless_drrs_min_refresh = uint8_t(field_or(lfp, uint64_t{pointers.name_offset} + kTailDrrsMinRefresh + type, 1, 0));
    }
  }
  if (v >= 229) {
    const ConstByteView generic = vbt.block(kBdbGenericDtd);
    const uint32_t entry = field_or(generic, 0, 2, 0);
    if (entry >= kGenericDtdUsedBytes) {
      p.generic_dtd_size_unexpected = entry != kGenericDtdEntryBytes;
      const uint64_t count = (generic.size() - 2) / entry;
      VbtPanelTiming timing;
      if (type < count && decode_vbt_generic_dtd(generic.subview(2 + uint64_t{entry} * type, entry), &timing)) {
        p.timing = timing;
        p.has_timing = true;
        p.timing_from_generic_dtd = true;
      }
    }
  }

  // DRRS from block 40 (2 bits per panel), then the power features.
  const ConstByteView options = vbt.block(kBdbLfpOptions);
  if (field(options, 0x10, 4, &value)) {
    const uint32_t dps = per_panel(value, type, 2);
    p.drrs = dps == 0 ? VbtDrrs::Static : dps == 2 ? VbtDrrs::Seamless : VbtDrrs::None;
  }
  if (v < 228) {
    if (field(vbt.block(kBdbDriverFeatures), 0x11, 2, &value)) {
      p.psr_enabled = v >= 165 && ((value >> 9) & 1u);
      if (!((value >> 5) & 1u)) p.drrs = (v >= 174 && ((value >> 12) & 1u)) ? VbtDrrs::Static : VbtDrrs::None;
    }
  } else {
    const ConstByteView power = vbt.block(kBdbLfpPower);
    if (field(power, 0x18, 2, &value)) p.psr_enabled = per_panel(value, type, 1);
    if (field(power, 0x1A, 2, &value) && !per_panel(value, type, 1)) {
      p.drrs = field(power, 0x20, 2, &value) && per_panel(value, type, 1) ? VbtDrrs::Static : VbtDrrs::None;
    }
    if (v >= 232 && field(power, 0x36, 2, &value)) p.hobl = per_panel(value, type, 1);
    if (v >= 233 && field(power, 0x38, 2, &value)) p.vrr = per_panel(value, type, 1);
  }

  // Block 43: backlight.
  const ConstByteView light = vbt.block(kBdbLfpBacklight);
  if (field_or(light, 0, 1, 0) == kBacklightEntryBytes && field(light, 1u + kBacklightEntryBytes * type, kBacklightEntryBytes, &value)) {
    const uint32_t bits = uint32_t(value & 0xFF);
    p.backlight_present = (bits & 3u) == kBacklightTypePwm;
    if (p.backlight_present) {
      p.backlight_active_low = (bits >> 2) & 1u;
      p.backlight_pwm_hz = uint16_t(value >> 8);
      const uint32_t entry_min = uint32_t(value >> 24) & 0xFFu;
      if (v >= 191 && field(light, 0x71u + type, 1, &value)) {
        p.backlight_control_type = uint8_t(value & 0xF);
        p.backlight_controller = uint8_t(value >> 4);
      }
      if (v >= 236 && field(light, 0x101u + type, 1, &value)) p.backlight_precision_bits = uint8_t(value);
      if (v >= 234) {
        const uint32_t level = field_or(light, 0x81u + 4u * type, 2, 0);
        uint32_t min_level = field_or(light, 0xC1u + 4u * type, 2, 0);
        const bool scale = v >= 236 ? p.backlight_precision_bits == 16 : level > 255;
        if (scale) {
          min_level /= 255;
          if (v < 236) p.backlight_precision_bits = 16;
        }
        p.backlight_level = uint16_t(level);
        p.backlight_min_brightness = uint8_t(min_level > 255 ? 255 : min_level);
      } else {
        if (v >= 162) p.backlight_level = uint16_t(field_or(light, 0x61u + type, 1, 0));
        p.backlight_min_brightness = uint8_t(entry_min);
      }
      if (v >= 239 && field(light, 0x111u + 2u * type, 2, &value)) p.hdr_dpcd_refresh_timeout_ms = uint32_t((value + 99) / 100);
    }
  }

  // Block 27: eDP.
  const ConstByteView edp = vbt.block(kBdbEdp);
  if (edp.size() >= 10u * type + 10u) {
    p.has_edp = true;
    p.t1_t3 = uint16_t(field_or(edp, 10u * type, 2, 0));
    p.t8 = uint16_t(field_or(edp, 10u * type + 2, 2, 0));
    p.t9 = uint16_t(field_or(edp, 10u * type + 4, 2, 0));
    p.t10 = uint16_t(field_or(edp, 10u * type + 6, 2, 0));
    p.t11_t12 = uint16_t(field_or(edp, 10u * type + 8, 2, 0));
    if (field(edp, 0xA0, 4, &value)) {
      constexpr uint8_t kBpp[4] = {18, 24, 30, 0};
      p.edp_bpp = kBpp[per_panel(value, type, 2)];
    }
    if (field(edp, 0xA4u + 2u * type, 2, &value)) {
      constexpr uint32_t kRate[3] = {162000, 270000, 540000};
      constexpr uint8_t kLanes[4] = {1, 2, 0, 4};
      const uint32_t rate = value & 0xF, lanes = (value >> 4) & 0xF;
      p.fast_link_rate_khz = rate < 3 ? kRate[rate] : 0;
      p.fast_link_lanes = lanes < 4 ? kLanes[lanes] : 0;
      const uint32_t pre = (value >> 8) & 0xF, swing = (value >> 12) & 0xF;
      p.fast_link_preemphasis = uint8_t(pre < 4 ? pre : 0);
      p.fast_link_vswing = uint8_t(swing < 4 ? swing : 0);
    }
    if (v >= 224 && field(edp, 0x2ECu + 2u * type, 2, &value)) p.fast_link_rate_khz = uint32_t(value) * 20u;
    if (field(edp, 0xC4, 4, &value)) p.sdrrs_msa_timing_delay = uint8_t(per_panel(value, type, 2));
    if (v >= 173 && field(edp, 0xCC, 8, &value)) p.low_vswing = per_panel(value, type, 4) == 0;
    if (v >= 244 && field(edp, 0x30Cu + 2u * type, 2, &value)) p.edp_max_link_rate_khz = uint32_t(value) * 20u;
    if (v >= 251 && field(edp, 0x32C, 2, &value)) p.edp_dsc_disable = per_panel(value, type, 1);
    if (v >= 261 && field(edp, 0x350, 2, &value)) p.pipe_joiner = per_panel(value, type, 1);
  }

  // Block 9: PSR.
  const ConstByteView psr = vbt.block(kBdbPsr);
  if (field(psr, 6u * type, 6, &value)) {
    p.has_psr = true;
    p.psr_full_link = value & 1u;
    p.psr_require_aux_wakeup = (value >> 1) & 1u;
    p.psr_idle_frames = uint8_t((value >> 8) & 0xF);
    const uint32_t tp1 = uint32_t(value >> 16) & 0xFFFF, tp2 = uint32_t(value >> 32) & 0xFFFF;
    const bool coded = v >= 205 && info.version >= 9 && info.platform != Platform::Broxton;
    p.psr_tp1_wakeup_us = coded ? psr_time_code_us(tp1) : tp1 * 100u;
    p.psr_tp2_tp3_wakeup_us = coded ? psr_time_code_us(tp2) : tp2 * 100u;
    p.psr2_tp2_tp3_wakeup_us = p.psr_tp2_tp3_wakeup_us;
    if (v >= 226 && field(psr, 0x60, 4, &value)) {
      constexpr uint32_t kPsr2[4] = {500, 100, 2500, 50};
      p.psr2_tp2_tp3_wakeup_us = kPsr2[per_panel(value, type, 2)];
    }
  }

  // Block 1: general features.
  const ConstByteView general = vbt.block(kBdbGeneralFeatures);
  if (field(general, 0, 3, &value)) {
    p.ssc_enabled = (value >> 9) & 1u;
    p.ssc_khz = ((value >> 10) & 1u) ? 100000u : 120000u;
    p.rotate_180 = v >= 181 && ((value >> 18) & 1u);
  }
  if (v >= 249 && field(general, 0x06, 1, &value)) {
    const uint32_t afc = value & 3u;
    p.afc_startup = afc == 1 ? 0 : afc == 2 ? 7 : -1;
  }
  return true;
}

// ---------------------------------------------------------------- block 56

bool vbt_dsc_params(const IntelDisplaySklVbt& vbt, const VbtChild& child, VbtDscParams* out) {
  if (vbt.bdb_version() < 198 || !child.dsi || !child.compression_enable || child.compression_method_cps) return false;
  const ConstByteView block = vbt.block(kBdbCompressionParameters);
  if (field_or(block, 0, 2, 0) != kDscEntryBytes) [[unlikely]] return false;
  const uint64_t count = (block.size() - 2) / kDscEntryBytes;
  if (child.compression_structure_index >= count) [[unlikely]] return false;
  const ConstByteView e = block.subview(2 + uint64_t{kDscEntryBytes} * child.compression_structure_index, kDscEntryBytes);
  VbtDscParams d;
  d.version_major = e[0] & 0xF;
  d.version_minor = e[0] >> 4;
  constexpr uint32_t kBlockSize[4] = {1, 4, 16, 64};
  d.rc_buffer_bytes = 1024u * (uint32_t{e[2]} + 1u) * kBlockSize[e[1] & 3u];
  const uint32_t slices = field_or(e, 3, 4, 0);
  d.slices_per_line = (slices & 4u) ? 4 : (slices & 2u) ? 2 : (slices & 1u) ? 1 : 0;
  d.line_buffer_depth = uint8_t((e[7] & 0xF) + 8);
  d.block_prediction = e[8] & 1u;
  d.max_bpp_code = e[9];
  d.max_bpc = (e[0x0A] & 8u) ? 12 : (e[0x0A] & 4u) ? 10 : (e[0x0A] & 2u) ? 8 : 0;
  d.slice_height = uint16_t(field_or(e, 0x0B, 2, 0));
  *out = d;
  return true;
}

// ---------------------------------------------------------------- block 57

uint32_t vbt_vswing_table_index(VswingPhy phy, bool edp, bool low_swing_edp, uint32_t rate_khz, bool uhbr) {
  const bool above_54 = rate_khz > 540000, above_27 = rate_khz > 270000;
  switch (phy) {
    case VswingPhy::C20: return uhbr ? 5 : 4;
    case VswingPhy::C10: return edp ? (above_54 ? 3 : 2) : (above_27 ? 1 : 0);
    case VswingPhy::JasperLakeCombo:
      if (low_swing_edp) return above_54 ? 0 : above_27 ? 2 : 1;
      return 0;
    case VswingPhy::ElkhartLakeCombo:
    case VswingPhy::Combo:
      if (low_swing_edp) return above_54 ? 2 : 1;
      return above_27 ? 1 : 0;
  }
  return 0;
}

uint32_t VbtVswingTable::value(uint32_t row, uint32_t column) const {
  if (row >= rows || column >= columns) [[unlikely]] return 0;
  return field_or(values, 4ull * (uint64_t{row} * columns + column), 4, 0);
}

bool vbt_vswing_table(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint32_t index, VbtVswingTable* out) {
  if (vbt.bdb_version() < 218) return false;
  const ConstByteView block = vbt.block(kBdbVswingOverride);
  if (block.size() < 2) return false;
  const uint32_t tables = block[0], columns = block[1];
  const uint32_t rows = info.version >= 14 ? 16 : 10;
  if (index >= tables || columns == 0) [[unlikely]] return false;
  const uint64_t table_bytes = uint64_t{rows} * columns * 4;
  const uint64_t offset = 2 + table_bytes * index;
  ConstByteView values;
  if (!block.try_subview(offset, table_bytes, &values)) [[unlikely]] return false;
  out->rows = rows;
  out->columns = columns;
  out->values = values;
  return true;
}

// ---------------------------------------------------------------- block 52

bool vbt_mipi_config(const IntelDisplaySklVbt& vbt, uint8_t panel_type, VbtMipiConfig* out) {
  if (panel_type >= kVbtMipiConfigs) [[unlikely]] return false;
  const ConstByteView block = vbt.block(kBdbMipiConfig);
  ConstByteView c;
  if (!block.try_subview(uint64_t{kMipiConfigBytes} * panel_type, kMipiConfigBytes, &c)) return false;
  const uint16_t v = vbt.bdb_version();
  VbtMipiConfig m;
  const uint32_t mode = field_or(c, 0x02, 4, 0);
  m.command_mode = (mode >> 5) & 1u;
  m.video_mode = DsiVideoMode((mode >> 6) & 3u);
  const uint32_t format = (mode >> 10) & 0xFu;
  m.pixel_format = format <= 4 ? DsiPixelFormat(format) : DsiPixelFormat::Unknown;
  m.rotation_degrees = uint16_t(((mode >> 14) & 3u) * 90u);
  m.bta_disabled = (mode >> 16) & 1u;
  const uint32_t link = field_or(c, 0x06, 2, 0);
  m.dual_link = uint8_t(link & 3u);
  m.lane_count = uint8_t(((link >> 2) & 3u) + 1);
  m.pixel_overlap = uint8_t((link >> 4) & 7u);
  m.bgr = (link >> 7) & 1u;
  if (v >= 197) {
    m.dl_dcs_cabc_ports = uint8_t((link >> 8) & 3u);
    m.dl_dcs_backlight_ports = uint8_t((link >> 10) & 3u);
  }
  m.target_burst_khz = field_or(c, 0x0B, 4, 0);
  m.escape_clock_divider = uint8_t(c[0x17] & 3u);
  const uint32_t flags = field_or(c, 0x18, 2, 0);
  m.eot_disabled = (flags >> 1) & 1u;
  m.clock_stop = (flags >> 2) & 1u;
  if (v >= 219) {
    m.blanking_during_bllp = (flags >> 3) & 1u;
    m.lp_clock_during_lpm = (flags >> 4) & 1u;
  }
  m.hs_tx_timeout = field_or(c, 0x1A, 4, 0);
  m.lp_rx_timeout = field_or(c, 0x1E, 4, 0);
  m.turn_around_timeout = field_or(c, 0x22, 4, 0);
  m.device_reset_timer = field_or(c, 0x26, 4, 0);
  m.master_init_timer = field_or(c, 0x2A, 4, 0);
  m.dbi_bw_timer = field_or(c, 0x2E, 4, 0);
  m.lp_byte_clk = field_or(c, 0x32, 4, 0);
  const uint32_t dphy = field_or(c, 0x36, 4, 0);
  m.prepare_cnt = uint8_t(dphy & 0x3F);
  m.clk_zero_cnt = uint8_t(dphy >> 8);
  m.trail_cnt = uint8_t((dphy >> 16) & 0x1F);
  m.exit_zero_cnt = uint8_t((dphy >> 24) & 0x3F);
  m.clk_lane_switch_cnt = field_or(c, 0x3A, 4, 0);
  m.hl_switch_cnt = field_or(c, 0x3E, 4, 0);
  m.tclk_miss = c[0x5A];
  m.tclk_post = c[0x5B];
  m.tclk_pre = c[0x5D];
  m.tclk_prepare = c[0x5E];
  m.tclk_settle = c[0x5F];
  m.tclk_term_enable = c[0x60];
  m.tclk_trail = c[0x61];
  m.tclk_prepare_clkzero = uint16_t(field_or(c, 0x62, 2, 0));
  m.td_term_enable = c[0x65];
  m.teot = c[0x66];
  m.ths_exit = c[0x67];
  m.ths_prepare = c[0x68];
  m.ths_prepare_hszero = uint16_t(field_or(c, 0x69, 2, 0));
  m.ths_settle = c[0x6C];
  m.ths_skip = c[0x6D];
  m.ths_trail = c[0x6E];
  m.tinit = c[0x6F];
  m.tlpx = c[0x70];
  ConstByteView pps;
  if (v >= 177 && block.try_subview(kMipiPpsOffset + uint64_t{kMipiPpsBytes} * panel_type, kMipiPpsBytes, &pps)) {
    m.has_pps = true;
    m.panel_on_delay = uint16_t(field_or(pps, 0, 2, 0));
    m.bl_enable_delay = uint16_t(field_or(pps, 2, 2, 0));
    m.bl_disable_delay = uint16_t(field_or(pps, 4, 2, 0));
    m.panel_off_delay = uint16_t(field_or(pps, 6, 2, 0));
    m.panel_power_cycle_delay = uint16_t(field_or(pps, 8, 2, 0));
  }
  *out = m;
  return true;
}

bool vbt_dsi_pixel_clock(const VbtMipiConfig& m, uint32_t mode_clock_khz, uint32_t vtotal, uint32_t* pixel_clock_khz) {
  const uint32_t bpp = m.bits_per_pixel();
  if (bpp == 0 || m.lane_count == 0) [[unlikely]] return false;
  uint64_t pclk = mode_clock_khz;
  if (m.dual_link) {
    pclk /= 2;
    if (m.dual_link == 1) pclk += (uint64_t{vtotal} * m.pixel_overlap * 60 + 999) / 1000;
  }
  if (m.video_mode == DsiVideoMode::Burst) {
    const uint64_t bit_rate = pclk * bpp / m.lane_count;
    if (m.target_burst_khz == 0 || m.target_burst_khz < bit_rate || bit_rate == 0) [[unlikely]] return false;
    const uint64_t ratio = (uint64_t{m.target_burst_khz} * 100 + bit_rate - 1) / bit_rate;
    pclk = (pclk * ratio + 99) / 100;
  }
  if (pclk > 0xFFFFFFFFu) [[unlikely]] return false;
  *pixel_clock_khz = uint32_t(pclk);
  return true;
}

// ---------------------------------------------------------------- block 53

bool MipiElementReader::next(MipiElement* e) {
  if (failed_) return false;
  uint8_t opcode = 0;
  if (!stream_.try_get(position_, &opcode)) [[unlikely]] {
    failed_ = true;   // the stream ran out before its end element
    return false;
  }
  ++position_;
  if (opcode == 0) return false;
  *e = MipiElement();
  e->opcode = opcode;
  ConstByteView payload;
  if (version_ >= 3) {
    uint8_t size = 0;
    if (!stream_.try_get(position_, &size) || !stream_.try_subview(position_ + 1, size, &payload)) [[unlikely]] {
      failed_ = true;
      return false;
    }
    position_ += 1u + size;
  } else {
    // Version 1-2: the size follows from the element type.
    uint64_t size = 0, word = 0;
    switch (MipiElementType(opcode)) {
      case MipiElementType::SendPacket: size = field(stream_, position_ + 2, 2, &word) ? 4 + word : 0; break;
      case MipiElementType::Delay: size = 4; break;
      case MipiElementType::Gpio: size = 2; break;
      case MipiElementType::I2c: size = version_ >= 2 && field(stream_, position_ + 6, 1, &word) ? 7 + word : 0; break;
      default: size = 0; break;
    }
    if (size == 0 || !stream_.try_subview(position_, size, &payload)) [[unlikely]] {
      failed_ = true;
      return false;
    }
    position_ += size;
  }
  uint64_t value = 0;
  switch (MipiElementType(opcode)) {
    case MipiElementType::SendPacket: {
      if (!field(payload, 2, 2, &value) || !payload.try_subview(4, value, &e->payload)) [[unlikely]] {
        failed_ = true;
        return false;
      }
      e->hs_mode = payload[0] & 1u;
      e->virtual_channel = uint8_t((payload[0] >> 1) & 3u);
      e->port = uint8_t((payload[0] >> 3) & 3u);
      e->data_type = payload[1];
      return true;
    }
    case MipiElementType::Delay:
      if (!field(payload, 0, 4, &value)) [[unlikely]] break;
      e->delay_us = uint32_t(value);
      return true;
    case MipiElementType::Gpio: {
      const uint32_t base = version_ >= 3 ? 1u : 0u;
      if (payload.size() < base + 2) [[unlikely]] break;
      e->gpio_index = version_ >= 3 ? payload[0] : 0;
      e->gpio_number = payload[base];
      e->gpio_level = payload[base + 1] & 1u;
      e->gpio_source = version_ == 2 ? uint8_t((payload[base + 1] >> 1) & 3u) : 0;
      return true;
    }
    case MipiElementType::I2c:
      if (!field(payload, 6, 1, &value) || !payload.try_subview(7, value, &e->payload)) [[unlikely]] break;
      e->i2c_bus = payload[2];
      e->i2c_address = uint16_t(field_or(payload, 3, 2, 0));
      e->i2c_register = payload[5];
      return true;
    case MipiElementType::Spi:
      e->payload = payload;
      return true;
    case MipiElementType::Pmic:
      if (payload.size() < 15) [[unlikely]] break;
      e->pmic_address = uint16_t(field_or(payload, 1, 2, 0));
      e->pmic_register = field_or(payload, 3, 4, 0);
      e->pmic_value = field_or(payload, 7, 4, 0);
      e->pmic_mask = field_or(payload, 11, 4, 0);
      return true;
    default:
      e->payload = payload;   // an unknown version 3 opcode: skipped by its size
      return true;
  }
  failed_ = true;
  return false;
}

bool vbt_mipi_sequences(const IntelDisplaySklVbt& vbt, const DisplayInfo& info, uint8_t panel_type, VbtMipiSequences* out) {
  *out = VbtMipiSequences();
  const ConstByteView block = vbt.block(kBdbMipiSequence);
  if (block.empty()) return false;
  const uint8_t version = block[0];
  if (version < 1 || version > 3) [[unlikely]] return false;
  ConstByteView data;
  if (version >= 3) {
    uint64_t total = 0;
    if (!field(block, 1, 4, &total) || !block.try_subview(5, total, &data)) [[unlikely]] return false;
  } else {
    data = block.subview(1);
  }
  // Up to six panel entries: ID and size (u16, or u32 on version 3).
  const uint32_t header = version >= 3 ? 5u : 3u;
  ConstByteView panel;
  bool found = false;
  uint64_t index = 0;
  for (uint32_t i = 0; i < kVbtMipiConfigs && index < data.size(); ++i) {
    uint64_t size = 0;
    if (data.size() - index < header || !field(data, index + 1, header - 1, &size)) [[unlikely]] return false;
    const uint8_t id = data[index];
    index += header;
    if (size > data.size() - index) [[unlikely]] return false;
    if (id == panel_type) {
      panel = data.subview(index, size);
      found = true;
      break;
    }
    index += size;
  }
  if (!found) return false;
  // The sequences, each until its end element; byte 0 ends the list.
  uint64_t at = 0;
  for (;;) {
    uint8_t id = 0;
    if (!panel.try_get(at, &id)) [[unlikely]] return false;
    if (id == 0) break;
    if (id >= uint8_t(MipiSequence::Count)) [[unlikely]] return false;
    ++at;
    ConstByteView stream;
    if (version >= 3) {
      uint64_t size = 0;
      if (!field(panel, at, 4, &size) || !panel.try_subview(at + 4, size, &stream)) [[unlikely]] return false;
      at += 4 + size;
    } else {
      stream = panel.subview(at);
    }
    MipiElementReader reader(stream, version);
    MipiElement element;
    while (reader.next(&element)) {
    }
    if (reader.failed()) [[unlikely]] return false;
    if (version < 3) {
      // Versions 1-2 have no size: the sequence is what the walk consumed, end element included.
      stream = stream.first(reader.position());
      at += reader.position();
    } else if (reader.position() != stream.size()) [[unlikely]] {
      return false;   // the end element must be the sequence's last byte
    }
    out->sequence[id] = stream;
  }
  out->version = version;
  if (info.version >= 11 && out->sequence[uint32_t(MipiSequence::InitOtp)].empty() &&
      !out->sequence[uint32_t(MipiSequence::DisplayOn)].empty()) {
    out->sequence[uint32_t(MipiSequence::InitOtp)] = out->sequence[uint32_t(MipiSequence::DisplayOn)];
    out->sequence[uint32_t(MipiSequence::DisplayOn)] = ConstByteView();
    out->swapped_init_otp = true;
  }
  return true;
}

}  // namespace hardware::intel_display_skl
