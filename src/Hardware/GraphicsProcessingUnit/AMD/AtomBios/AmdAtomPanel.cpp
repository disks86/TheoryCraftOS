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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

namespace dtd = legacy::ATOM_DTD_FORMAT;
namespace fdtd = fw::atom_dtd_format;
namespace lvds = legacy::ATOM_LVDS_INFO;
namespace lcd13 = legacy::ATOM_LCD_INFO_V13;
namespace timing = legacy::ATOM_MODE_TIMING;
namespace tv = legacy::ATOM_ANALOG_TV_INFO;

static_assert(dtd::kSize == fdtd::kSize && dtd::usPixClk.offset == fdtd::pixclk.offset && dtd::usHActive.offset == fdtd::h_active.offset &&
              dtd::usHBlanking_Time.offset == fdtd::h_blanking_time.offset && dtd::usVActive.offset == fdtd::v_active.offset &&
              dtd::usVBlanking_Time.offset == fdtd::v_blanking_time.offset && dtd::usHSyncOffset.offset == fdtd::h_sync_offset.offset &&
              dtd::usHSyncWidth.offset == fdtd::h_sync_width.offset && dtd::usVSyncOffset.offset == fdtd::v_sync_offset.offset &&
              dtd::usVSyncWidth.offset == fdtd::v_syncwidth.offset && dtd::ucHBorder.offset == fdtd::h_border.offset &&
              dtd::ucVBorder.offset == fdtd::v_border.offset && dtd::susModeMiscInfo.offset == fdtd::miscinfo.offset);
static_assert(lvds::sLCDTiming.offset == lcd13::sLCDTiming.offset && lvds::usModePatchTableOffset.offset == lcd13::usExtInfoTableOffset.offset &&
              lvds::ucLVDS_Misc.offset == lcd13::ucLCD_Misc.offset && lvds::ucSS_Id.offset == lcd13::ucSS_Id.offset);
static_assert(legacy::ATOM_LVDS_INFO_V12::usOffDelayInMs.offset == lvds::usOffDelayInMs.offset);

constexpr uint32_t kFakeEdidHeader = 3;   // sizeof(ATOM_FAKE_EDID_PATCH_RECORD) with its one-byte string: an empty record is 3 bytes
constexpr uint32_t kRecordReach = 0x10000 + 0x200;

AtomError data_table(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

// Additions on u16 fields: the sums of two u16 can exceed u16; they are kept in u32 and cut to the mode's u16 fields as the drivers' int
// arithmetic would leave them, so a corrupted table gives a nonsense mode but never undefined behaviour.
constexpr uint16_t sum16(uint32_t a, uint32_t b) { return static_cast<uint16_t>(a + b); }

AtomError dtd_mode(const AmdAtomImage& image, uint32_t offset, bool double_scan, AtomMode* mode) {
  *mode = AtomMode();
  const AtomTableReader r(image, offset, dtd::kSize);
  uint16_t clk = 0, ha = 0, hb = 0, va = 0, vb = 0, hso = 0, hsw = 0, vso = 0, vsw = 0, hmm = 0, vmm = 0, misc = 0;
  uint8_t hbo = 0, vbo = 0;
  if (!r.u16(dtd::usPixClk, &clk) || !r.u16(dtd::usHActive, &ha) || !r.u16(dtd::usHBlanking_Time, &hb) || !r.u16(dtd::usVActive, &va) ||
      !r.u16(dtd::usVBlanking_Time, &vb) || !r.u16(dtd::usHSyncOffset, &hso) || !r.u16(dtd::usHSyncWidth, &hsw) ||
      !r.u16(dtd::usVSyncOffset, &vso) || !r.u16(dtd::usVSyncWidth, &vsw) || !r.u16(dtd::usImageHSize, &hmm) || !r.u16(dtd::usImageVSize, &vmm) ||
      !r.u8(dtd::ucHBorder, &hbo) || !r.u8(dtd::ucVBorder, &vbo) || !r.u16(dtd::susModeMiscInfo, &misc)) [[unlikely]] {
    return AtomError::BadRead;
  }
  AtomMode m;
  m.clock_khz = uint32_t{clk} * 10;
  m.hdisplay = ha;
  m.htotal = sum16(ha, hb);
  m.hsync_start = sum16(ha, hso);
  m.hsync_end = sum16(m.hsync_start, hsw);
  m.vdisplay = va;
  m.vtotal = sum16(va, vb);
  m.vsync_start = sum16(va, vso);
  m.vsync_end = sum16(m.vsync_start, vsw);
  m.h_border = hbo;
  m.v_border = vbo;
  m.width_mm = hmm;
  m.height_mm = vmm;
  m.nhsync = (misc & legacy::ATOM_HSYNC_POLARITY) != 0;
  m.nvsync = (misc & legacy::ATOM_VSYNC_POLARITY) != 0;
  m.csync = (misc & legacy::ATOM_COMPOSITESYNC) != 0;
  m.interlace = (misc & legacy::ATOM_INTERLACE) != 0;
  m.doublescan = double_scan && (misc & legacy::ATOM_DOUBLE_CLOCK_MODE) != 0;
  m.h_replication2 = (misc & legacy::ATOM_H_REPLICATIONBY2) != 0;
  m.v_replication2 = (misc & legacy::ATOM_V_REPLICATIONBY2) != 0;
  *mode = m;
  return AtomError::None;
}

// The mode patch records (12.12). False when a record lies outside the image.
bool walk_lcd_records(const AmdAtomImage& image, uint32_t offset, AtomLcdRecords* out) {
  const AtomTableReader all(image, offset, kRecordReach);
  uint32_t at = 0;
  // Every record is at least 2 bytes long, so the walk ends within the reach.
  for (uint32_t guard = 0; guard < kRecordReach; ++guard) {
    uint8_t type = 0;
    if (!all.u8(at, &type)) [[unlikely]] return false;
    const AtomTableReader r = all.at(at);
    switch (type) {
      case legacy::ATOM_RECORD_END_TYPE:
        out->ended = true;
        return true;
      case legacy::LCD_MODE_PATCH_RECORD_MODE_TYPE:
        if (!r.covers(0, legacy::ATOM_PATCH_RECORD_MODE::kSize)) [[unlikely]] return false;
        if (out->mode_patches < 0xFF) ++out->mode_patches;
        at += legacy::ATOM_PATCH_RECORD_MODE::kSize;
        break;
      case legacy::LCD_RTS_RECORD_TYPE:
        if (!r.u8(legacy::ATOM_LCD_RTS_RECORD::ucRTSValue, &out->rts)) [[unlikely]] return false;
        out->has_rts = true;
        at += legacy::ATOM_LCD_RTS_RECORD::kSize;
        break;
      case legacy::LCD_CAP_RECORD_TYPE:
        if (!r.u16(legacy::ATOM_LCD_MODE_CONTROL_CAP::usLCDCap, &out->lcd_cap)) [[unlikely]] return false;
        out->has_cap = true;
        at += legacy::ATOM_LCD_MODE_CONTROL_CAP::kSize;
        break;
      case legacy::LCD_FAKE_EDID_PATCH_RECORD_TYPE: {
        uint8_t length = 0;
        if (!r.u8(legacy::ATOM_FAKE_EDID_PATCH_RECORD::ucFakeEDIDLength, &length)) [[unlikely]] return false;
        const uint32_t bytes = length == 128 ? 128u : uint32_t{length} * 128u;
        const uint32_t record = bytes ? kFakeEdidHeader + bytes : kFakeEdidHeader;
        if (!r.covers(0, record)) [[unlikely]] return false;
        if (bytes && !out->has_fake_edid) {
          out->has_fake_edid = true;
          out->fake_edid_offset = r.image_offset(legacy::ATOM_FAKE_EDID_PATCH_RECORD::ucFakeEDIDString.offset);
          out->fake_edid_bytes = bytes;
        }
        at += record;
        break;
      }
      case legacy::LCD_PANEL_RESOLUTION_RECORD_TYPE:
        if (!r.u16(legacy::ATOM_PANEL_RESOLUTION_PATCH_RECORD::usHSize, &out->panel_width_mm) ||
            !r.u16(legacy::ATOM_PANEL_RESOLUTION_PATCH_RECORD::usVSize, &out->panel_height_mm)) [[unlikely]] {
          return false;
        }
        out->has_panel_size = true;
        at += legacy::ATOM_PANEL_RESOLUTION_PATCH_RECORD::kSize;
        break;
      default:
        return true;   // an unknown record type ends the walk
    }
  }
  return true;
}

}  // namespace

AtomError legacy_dtd_mode(const AmdAtomImage& image, uint32_t offset, AtomMode* mode) { return dtd_mode(image, offset, true, mode); }
AtomError fw_dtd_mode(const AmdAtomImage& image, uint32_t offset, AtomMode* mode) { return dtd_mode(image, offset, false, mode); }

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.12

AtomError read_legacy_lcd(const AmdAtomImage& image, AtomLegacyLcd* lcd) {
  *lcd = AtomLegacyLcd();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kLCD_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || table.crev < 1 || table.crev > 3) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  if (!r.covers(lvds::ucSS_Id)) [[unlikely]] return AtomError::TableMalformed;
  AtomLegacyLcd l;
  l.frev = table.frev;
  l.crev = table.crev;
  if (dtd_mode(image, r.image_offset(lvds::sLCDTiming.offset), true, &l.native) != AtomError::None) [[unlikely]] return AtomError::TableMalformed;
  l.misc = r.u8_or0(lvds::ucLVDS_Misc);
  l.ss_id = r.u8_or0(lvds::ucSS_Id);
  l.off_delay_ms = table.crev == 3 ? static_cast<uint16_t>(uint32_t{r.u8_or0(lcd13::ucOffDelay_in4Ms)} * 4) : r.u16_or0(lvds::usOffDelayInMs);
  l.record_table = r.u16_or0(lvds::usModePatchTableOffset);
  if (l.record_table != 0) {
    // Absolute image offset for frev 1 crev < 2, otherwise relative to the table.
    l.record_offset = table.crev < 2 ? l.record_table : table.offset + l.record_table;
    if (!walk_lcd_records(image, l.record_offset, &l.records)) [[unlikely]] return AtomError::TableMalformed;
    if (l.records.has_panel_size) {
      l.native.width_mm = l.records.panel_width_mm;
      l.native.height_mm = l.records.panel_height_mm;
    }
  }
  *lcd = l;
  return AtomError::None;
}

AtomError read_fw_lcd(const AmdAtomImage& image, AtomFwLcd* lcd) {
  *lcd = AtomFwLcd();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kLCD_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 2 || table.crev < 1) [[unlikely]] return AtomError::BadRevision;
  namespace f = fw::lcd_info_v2_1;
  const AtomTableReader r(image, table);
  if (!r.covers(f::lcd_timing)) [[unlikely]] return AtomError::TableMalformed;
  AtomFwLcd l;
  l.crev = table.crev;
  if (dtd_mode(image, r.image_offset(f::lcd_timing.offset), false, &l.native) != AtomError::None) [[unlikely]] return AtomError::TableMalformed;
  // atom_dtd_format has no image size: those bytes are reserved.
  l.native.width_mm = 0;
  l.native.height_mm = 0;
  l.backlight_pwm_hz = r.u16_or0(f::backlight_pwm);
  l.special_handle_cap = r.u16_or0(f::special_handle_cap);
  l.panel_misc = r.u16_or0(f::panel_misc);
  l.lvds_max_slink_pclk = r.u16_or0(f::lvds_max_slink_pclk);
  l.lvds_ss_percentage = r.u16_or0(f::lvds_ss_percentage);
  l.lvds_ss_rate_10hz = r.u16_or0(f::lvds_ss_rate_10hz);
  l.pwr_on_digon_to_de = r.u8_or0(f::pwr_on_digon_to_de);
  l.pwr_on_de_to_vary_bl = r.u8_or0(f::pwr_on_de_to_vary_bl);
  l.pwr_down_vary_bloff_to_de = r.u8_or0(f::pwr_down_vary_bloff_to_de);
  l.pwr_down_de_to_digoff = r.u8_or0(f::pwr_down_de_to_digoff);
  l.pwr_off_delay = r.u8_or0(f::pwr_off_delay);
  l.pwr_on_vary_bl_to_blon = r.u8_or0(f::pwr_on_vary_bl_to_blon);
  l.pwr_down_bloff_to_vary_bloff = r.u8_or0(f::pwr_down_bloff_to_vary_bloff);
  l.panel_bpc = r.u8_or0(f::panel_bpc);
  l.dpcd_edp_config_cap = r.u8_or0(f::dpcd_edp_config_cap);
  l.dpcd_max_link_rate = r.u8_or0(f::dpcd_max_link_rate);
  l.dpcd_max_lane_count = r.u8_or0(f::dpcd_max_lane_count);
  l.dpcd_max_downspread = r.u8_or0(f::dpcd_max_downspread);
  l.min_bl_level = r.u8_or0(f::min_allowed_bl_level);
  l.max_bl_level = r.u8_or0(f::max_allowed_bl_level);
  l.boot_bl_level = r.u8_or0(f::bootup_bl_level);
  l.dp_lvds_rx_id = r.u8_or0(f::dplvdsrxid);
  *lcd = l;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.13

uint8_t backlight_level(IAmdAtomHost& host, uint32_t scratch_base) {
  const uint32_t s2 = host.read_register(scratch_base + 2);
  return static_cast<uint8_t>((s2 & legacy::ATOM_S2_CURRENT_BL_LEVEL_MASK) >> legacy::ATOM_S2_CURRENT_BL_LEVEL_SHIFT);
}

void store_backlight_level(IAmdAtomHost& host, uint32_t scratch_base, uint8_t level) {
  const uint32_t s2 = host.read_register(scratch_base + 2);
  const uint32_t updated = (s2 & ~legacy::ATOM_S2_CURRENT_BL_LEVEL_MASK) | (uint32_t{level} << legacy::ATOM_S2_CURRENT_BL_LEVEL_SHIFT);
  if (updated != s2) host.write_register(scratch_base + 2, updated);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.14

AtomError read_tv_info(const AmdAtomImage& image, AtomTvInfo* info) {
  *info = AtomTvInfo();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kAnalogTV_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || (table.crev != 1 && table.crev != 2)) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  AtomTvInfo t;
  uint8_t boot = 0;
  if (!r.u8(tv::ucTV_SuppportedStandard, &t.supported) || !r.u8(tv::ucTV_BootUpDefaultStandard, &boot) ||
      !r.u8(tv::ucExt_TV_ASIC_ID, &t.ext_asic_id) || !r.u8(tv::ucExt_TV_ASIC_SlaveAddr, &t.ext_asic_slave)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  t.crev = table.crev;
  t.boot_default = (boot >= 1 && boot <= 8) ? static_cast<AtomTvStandard>(boot) : AtomTvStandard::Ntsc;
  *info = t;
  return AtomError::None;
}

AtomError tv_timing(const AmdAtomImage& image, AtomTvStandard standard, AtomMode* mode) {
  *mode = AtomMode();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kAnalogTV_Info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 1 || (table.crev != 1 && table.crev != 2)) [[unlikely]] return AtomError::BadRevision;
  const uint32_t index = tv_timing_index(standard);
  const AtomTableReader r(image, table);
  if (table.crev == 2) {
    const uint32_t at = tv::aModeTimings.offset + index * dtd::kSize;
    if (!r.covers(at, dtd::kSize)) [[unlikely]] return AtomError::TableMalformed;
    return dtd_mode(image, r.image_offset(at), true, mode);
  }
  const AtomTableReader t = r.at(tv::aModeTimings.offset + index * timing::kSize);
  uint16_t ht = 0, hd = 0, hss = 0, hsw = 0, vt = 0, vd = 0, vss = 0, vsw = 0, clk = 0, misc = 0;
  if (!t.u16(timing::usCRTC_H_Total, &ht) || !t.u16(timing::usCRTC_H_Disp, &hd) || !t.u16(timing::usCRTC_H_SyncStart, &hss) ||
      !t.u16(timing::usCRTC_H_SyncWidth, &hsw) || !t.u16(timing::usCRTC_V_Total, &vt) || !t.u16(timing::usCRTC_V_Disp, &vd) ||
      !t.u16(timing::usCRTC_V_SyncStart, &vss) || !t.u16(timing::usCRTC_V_SyncWidth, &vsw) || !t.u16(timing::usPixelClock, &clk) ||
      !t.u16(timing::susModeMiscInfo, &misc)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  AtomMode m;
  m.clock_khz = uint32_t{clk} * 10;
  m.htotal = ht;
  m.hdisplay = hd;
  m.hsync_start = hss;
  m.hsync_end = sum16(hss, hsw);
  m.vtotal = vt;
  m.vdisplay = vd;
  m.vsync_start = vss;
  m.vsync_end = sum16(vss, vsw);
  m.nhsync = (misc & legacy::ATOM_HSYNC_POLARITY) != 0;
  m.nvsync = (misc & legacy::ATOM_VSYNC_POLARITY) != 0;
  m.csync = (misc & legacy::ATOM_COMPOSITESYNC) != 0;
  m.interlace = (misc & legacy::ATOM_INTERLACE) != 0;
  m.doublescan = (misc & legacy::ATOM_DOUBLE_CLOCK_MODE) != 0;
  if (index == 1) {
    // The PAL entries of shipped images hold totals one too large.
    m.htotal = static_cast<uint16_t>(m.htotal - 1);
    m.vtotal = static_cast<uint16_t>(m.vtotal - 1);
  }
  *mode = m;
  return AtomError::None;
}

AtomError tv_encoder_control(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, bool enable, AtomTvStandard standard, bool component,
                             uint32_t pixel_clock_khz, AtomRun* run) {
  if (!image.is_open() || !interpreter.ready()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.command_table(command::kTVEncoderControl);
  if (!table.present()) [[unlikely]] return table.error;
  if (pixel_clock_khz / 10 > 0xFFFF) [[unlikely]] return AtomError::BadArgument;
  namespace p = legacy::TV_ENCODER_CONTROL_PARAMETERS;
  AtomParams<legacy::TV_ENCODER_CONTROL_PS_ALLOCATION::kSize> ps;
  ps.set(p::usPixelClock, pixel_clock_khz / 10);
  ps.set(p::ucTvStandard, component ? kAtomTvComponent : static_cast<uint8_t>(standard));
  ps.set(p::ucAction, enable ? legacy::ATOM_ENABLE : legacy::ATOM_DISABLE);
  if (!ps.ok()) [[unlikely]] return AtomError::BadArgument;
  const AtomRun result = interpreter.execute(command::kTVEncoderControl, ps.view());
  if (run) *run = result;
  return result.error;
}

AtomError read_dac_adjust(const AmdAtomImage& image, AtomDacAdjust* adjust) {
  *adjust = AtomDacAdjust();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kCompassionateData, &table); e != AtomError::None) [[unlikely]] return e;
  namespace c = legacy::COMPASSIONATE_DATA;
  const AtomTableReader r(image, table);
  uint8_t bg1 = 0, dac1 = 0, bg_crt2 = 0, dac_crt2 = 0, bg_ntsc = 0, dac_ntsc = 0, bg_pal = 0, dac_pal = 0;
  if (!r.u8(c::ucDAC1_BG_Adjustment, &bg1) || !r.u8(c::ucDAC1_DAC_Adjustment, &dac1) || !r.u8(c::ucDAC2_CRT2_BG_Adjustment, &bg_crt2) ||
      !r.u8(c::ucDAC2_CRT2_DAC_Adjustment, &dac_crt2) || !r.u8(c::ucDAC2_NTSC_BG_Adjustment, &bg_ntsc) ||
      !r.u8(c::ucDAC2_NTSC_DAC_Adjustment, &dac_ntsc) || !r.u8(c::ucDAC2_PAL_BG_Adjustment, &bg_pal) ||
      !r.u8(c::ucDAC2_PAL_DAC_Adjustment, &dac_pal)) [[unlikely]] {
    return AtomError::TableMalformed;
  }
  AtomDacAdjust a;
  a.primary = (uint32_t{bg1} << 8) | dac1;
  a.tv_dac_vga = (uint32_t{bg_crt2} << 16) | (uint32_t{dac_crt2} << 20);
  a.tv_dac_ntsc = (uint32_t{bg_ntsc} << 16) | (uint32_t{dac_ntsc} << 20);
  a.tv_dac_pal = (uint32_t{bg_pal} << 16) | (uint32_t{dac_pal} << 20);
  *adjust = a;
  return AtomError::None;
}

bool AtomTmdsPll::select(uint32_t pixel_clock_10khz, uint32_t* out) const {
  for (uint32_t i = 0; i < count && i < kTmdsEntries; ++i) {
    if (limit_10khz[i] > pixel_clock_10khz) {
      *out = value[i];
      return true;
    }
  }
  return false;
}

AtomError read_tmds_pll(const AmdAtomImage& image, AtomTmdsPll* pll) {
  *pll = AtomTmdsPll();
  AtomTable table;
  if (const AtomError e = data_table(image, data::kTMDS_Info, &table); e != AtomError::None) [[unlikely]] return e;
  namespace t = legacy::ATOM_TMDS_INFO;
  namespace m = legacy::ATOM_MISC_CONTROL_INFO;
  const AtomTableReader r(image, table);
  AtomTmdsPll p;
  if (!r.u16(t::usMaxFrequency, &p.max_frequency_10khz)) [[unlikely]] return AtomError::TableMalformed;
  for (uint32_t i = 0; i < kTmdsEntries; ++i) {
    const AtomTableReader e = r.at(t::asMiscInfo.offset + i * m::kSize);
    uint16_t freq = 0;
    uint8_t pump = 0, duty = 0, gain = 0, swing = 0;
    if (!e.u16(m::usFrequency, &freq) || !e.u8(m::ucPLL_ChargePump, &pump) || !e.u8(m::ucPLL_DutyCycle, &duty) || !e.u8(m::ucPLL_VCO_Gain, &gain) ||
        !e.u8(m::ucPLL_VoltageSwing, &swing)) [[unlikely]] {
      return AtomError::TableMalformed;
    }
    p.value[i] = (uint32_t{pump} & 0x3F) | ((uint32_t{gain} & 0x3F) << 6) | ((uint32_t{duty} & 0xF) << 12) | ((uint32_t{swing} & 0xF) << 16);
    p.count = static_cast<uint8_t>(i + 1);
    if (freq == p.max_frequency_10khz) {
      p.limit_10khz[i] = kTmdsNoLimit;
      break;
    }
    p.limit_10khz[i] = freq;
  }
  *pll = p;
  return AtomError::None;
}

}  // namespace hardware::amd_atom
