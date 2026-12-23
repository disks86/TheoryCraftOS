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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomDceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

namespace d41 = fw::atom_display_controller_info_v4_1;
namespace d44 = fw::atom_display_controller_info_v4_4;
namespace d45 = fw::atom_display_controller_info_v4_5;
namespace gold = fw::atom_dc_golden_table_v1;
namespace s31 = fw::atom_smu_info_v3_1;
namespace s32 = fw::atom_smu_info_v3_2;
namespace s33 = fw::atom_smu_info_v3_3;
namespace s35 = fw::atom_smu_info_v3_5;
namespace s36 = fw::atom_smu_info_v3_6;
namespace s40 = fw::atom_smu_info_v4_0;
namespace i11 = fw::atom_integrated_system_info_v1_11;
namespace i12 = fw::atom_integrated_system_info_v1_12;
namespace i21 = fw::atom_integrated_system_info_v2_1;
namespace i22 = fw::atom_integrated_system_info_v2_2;
namespace i23 = fw::atom_integrated_system_info_v2_3;
namespace edp = fw::edp_info_table;
namespace ext = fw::atom_external_display_connection_info;
namespace path = fw::atom_ext_display_path;
namespace rts = fw::atom_hdmi_retimer_redriver_set;
namespace reg = fw::atom_i2c_reg_info;

// dce_info 4.1-4.5 share every field up to remotedisplayconfig (4.1 names some of them differently); 4.4 and 4.5 share the latencies.
static_assert(d41::display_caps.offset == d45::display_caps.offset && d41::bootup_dispclk_10khz.offset == d45::bootup_dispclk_10khz.offset &&
              d41::dce_refclk_10khz.offset == d45::dce_refclk_10khz.offset &&
              d41::i2c_engine_refclk_10khz.offset == d45::i2c_engine_refclk_10khz.offset &&
              d41::dvi_ss_percentage.offset == d45::dvi_ss_percentage.offset && d41::dp_ss_mode.offset == d45::dp_ss_mode.offset &&
              d41::hardcode_mode_num.offset == d45::dfp_hardcode_mode_num.offset && d41::dpphy_refclk_10khz.offset == d45::dpphy_refclk_10khz.offset &&
              d41::dceip_min_ver.offset == d45::dcnip_min_ver.offset && d41::dceip_max_ver.offset == d45::dcnip_max_ver.offset &&
              d41::max_disp_pipe_num.offset == d45::max_disp_pipe_num.offset && d41::remotedisplayconfig.offset == d45::remotedisplayconfig.offset);
static_assert(d44::dispclk_pll_vco_freq.offset == d45::dispclk_pll_vco_freq.offset && d44::dp_ref_clk_freq.offset == d45::dp_ref_clk_freq.offset &&
              d44::max_mclk_chg_lat.offset == d45::max_mclk_chg_lat.offset && d44::max_sr_exit_lat.offset == d45::max_sr_exit_lat.offset &&
              d44::max_sr_enter_exit_lat.offset == d45::max_sr_enter_exit_lat.offset &&
              d44::dc_golden_table_offset.offset == d45::dc_golden_table_offset.offset &&
              d44::dc_golden_table_ver.offset == d45::dc_golden_table_ver.offset && d44::hw_chip_id.offset == d45::hw_chip_id.offset);
// The golden dwords of 4.5 are the golden table's, in the same order.
static_assert(d45::aux_dphy_rx_control0_val.offset - gold::aux_dphy_rx_control0_val.offset ==
                  d45::dc_gpio_aux_ctrl_5_val.offset - gold::dc_gpio_aux_ctrl_5_val.offset &&
              d45::aux_dphy_tx_control_val.offset - d45::aux_dphy_rx_control0_val.offset == gold::aux_dphy_tx_control_val.offset);
constexpr uint32_t kGoldenUsedBytes = gold::dc_gpio_aux_ctrl_5_val.end();

// smu_info 3.1-3.6 share the spread fields; 3.3, 3.5 and 3.6 the WAFL fields; bootup_dcefclk sits at one offset where it exists.
static_assert(s31::gpuclk_ss_percentage.offset == s36::gpuclk_ss_percentage.offset && s31::sclk_ss_percentage.offset == s36::sclk_ss_percentage.offset &&
              s31::gpuclk_ss_mode.offset == s36::gpuclk_ss_mode.offset && s31::gpuclk_ss_rate_10hz.offset == s36::gpuclk_ss_rate_10hz.offset);
static_assert(s33::waflclk_ss_percentage.offset == s36::waflclk_ss_percentage.offset && s33::waflclk_ss_mode.offset == s36::waflclk_ss_mode.offset &&
              s33::syspll3_0_vco_freq_10khz.offset == s36::syspll3_0_vco_freq_10khz.offset);
static_assert(s32::bootup_dcefclk_10khz.offset == s35::bootup_dcefclk_10khz.offset &&
              s32::bootup_dcefclk_10khz.offset == s40::bootup_dcefclk_10khz.offset);

// integrated_info: the common head of every revision, the v11 block (1.11 = 1.12), the 2.x head (2.1 = 2.2 = 2.3).
static_assert(i11::htc_tmp_limit.offset == i12::htc_tmp_limit.offset && i11::extdispconninfo.offset == i12::extdispconninfo.offset &&
              i11::dp0_retimer_set.offset == i12::dp0_retimer_set.offset && i11::dp3_retimer_set.offset == i12::dp3_retimer_set.offset &&
              i11::min_allowed_bl_level.offset == i12::min_allowed_bl_level.offset);
static_assert(i11::vbios_misc.offset == i21::vbios_misc.offset && i11::gpucapinfo.offset == i21::gpucapinfo.offset &&
              i11::system_config.offset == i21::system_config.offset && i11::cpucapinfo.offset == i21::cpucapinfo.offset &&
              i11::gpuclk_ss_percentage.offset == i21::gpuclk_ss_percentage.offset && i11::gpuclk_ss_type.offset == i21::gpuclk_ss_type.offset);
static_assert(i21::dpphy_override.offset == i23::dpphy_override.offset && i21::htc_tmp_limit.offset == i23::htc_tmp_limit.offset &&
              i21::edp1_info.offset == i23::edp1_info.offset && i21::edp2_info.offset == i23::edp2_info.offset &&
              i21::extdispconninfo.offset == i22::extdispconninfo.offset && i21::extdispconninfo.offset == i23::extdispconninfo.offset &&
              i22::gpuclk_ss_percentage.offset == i21::gpuclk_ss_percentage.offset);
static_assert(ext::path.bytes == kExtDisplayPaths * path::kSize && ext::kSize == 140);
static_assert(rts::HdmiRegSetting.bytes == kRetimerRegs * reg::kSize && rts::Hdmi6GhzRegSetting.bytes == kRetimer6gRegs * reg::kSize);
static_assert(i21::dp1_retimer_set.offset - i21::dp0_retimer_set.offset == rts::kSize &&
              i11::dp1_retimer_set.offset - i11::dp0_retimer_set.offset == rts::kSize);

AtomError present_table(const AmdAtomImage& image, uint32_t index, AtomTable* table) {
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  *table = image.data_table(index);
  return table->present() ? AtomError::None : table->error;
}

AtomSignalSpread signal_spread(const AtomTableReader& r, AtomField percentage, AtomField rate, AtomField mode) {
  AtomSignalSpread s;
  s.percentage = r.u16_or0(percentage);
  s.rate_10hz = r.u16_or0(rate);
  s.mode = r.u8_or0(mode);
  return s;
}

void read_golden(const AtomTableReader& r, AtomDcGolden* g) {
  AtomDcGolden out;
  if (!r.u32(gold::aux_dphy_rx_control0_val, &out.aux_dphy_rx_control0) || !r.u32(gold::aux_dphy_tx_control_val, &out.aux_dphy_tx_control) ||
      !r.u32(gold::aux_dphy_rx_control1_val, &out.aux_dphy_rx_control1)) [[unlikely]] {
    return;
  }
  const AtomField aux[kGpioAuxControls] = {gold::dc_gpio_aux_ctrl_0_val, gold::dc_gpio_aux_ctrl_1_val, gold::dc_gpio_aux_ctrl_2_val,
                                           gold::dc_gpio_aux_ctrl_3_val, gold::dc_gpio_aux_ctrl_4_val, gold::dc_gpio_aux_ctrl_5_val};
  for (uint32_t i = 0; i < kGpioAuxControls; ++i) {
    if (!r.u32(aux[i], &out.gpio_aux_ctrl[i])) [[unlikely]] return;
  }
  out.present = true;
  *g = out;
}

AtomSpreadSpectrum fw_spread(uint16_t percentage, uint16_t rate_10hz, uint8_t mode) {
  AtomSpreadSpectrum ss;
  ss.percentage = percentage;
  ss.percentage_divider = 1000;
  ss.rate = rate_10hz;
  ss.rate_in_khz = false;
  ss.type = mode;
  return ss;
}

AtomExtDisplayPath read_path(const AtomTableReader& r) {
  AtomExtDisplayPath p;
  p.device_tag = r.u16_or0(path::device_tag);
  p.device_acpi_enum = r.u16_or0(path::device_acpi_enum);
  p.connector_object = r.u16_or0(path::connectorobjid);
  p.aux_ddc_lut_index = r.u8_or0(path::auxddclut_index);
  p.hpd_lut_index = r.u8_or0(path::hpdlut_index);
  p.ext_encoder_object = r.u16_or0(path::ext_encoder_objid);
  p.channel_mapping = r.u8_or0(path::channelmapping);
  p.chpn_invert = r.u8_or0(path::chpninvert);
  p.caps = r.u16_or0(path::caps);
  return p;
}

}  // namespace

bool read_ext_display_connection(const AtomTableReader& table, uint32_t base, bool fix_swing, AtomExtDisplayInfo* out) {
  if (!table.covers(base, ext::kSize)) return false;
  const AtomTableReader r = table.at(base).first(ext::kSize);
  AtomExtDisplayInfo info;
  for (uint32_t i = 0; i < sizeof(info.guid); ++i) info.guid[i] = r.u8_or0(AtomField{ext::guid.offset + i, 1});
  for (uint32_t i = 0; i < kExtDisplayPaths; ++i) info.paths[i] = read_path(r.at(ext::path.offset + i * path::kSize).first(path::kSize));
  info.checksum = r.u8_or0(ext::checksum);
  info.stereo_pin_id = r.u8_or0(ext::stereopinid);
  info.remote_display_config = r.u8_or0(ext::remotedisplayconfig);
  info.edp_to_lvds_rx_id = r.u8_or0(ext::edptolvdsrxid);
  info.has_fix_dp_voltage_swing = fix_swing;
  info.fix_dp_voltage_swing = fix_swing ? r.u8_or0(ext::fixdpvoltageswing) : 0;
  *out = info;
  return true;
}

namespace {

AtomRetimerSet read_retimer(const AtomTableReader& r) {
  AtomRetimerSet s;
  s.slave_address_8bit = r.u8_or0(rts::HdmiSlvAddr);
  s.reg_count = r.u8_or0(rts::HdmiRegNum);
  s.reg6g_count = r.u8_or0(rts::Hdmi6GRegNum);
  for (uint32_t i = 0; i < kRetimerRegs; ++i) {
    const AtomTableReader e = r.at(rts::HdmiRegSetting.offset + i * reg::kSize);
    s.regs[i] = {e.u8_or0(reg::ucI2cRegIndex), e.u8_or0(reg::ucI2cRegVal)};
  }
  for (uint32_t i = 0; i < kRetimer6gRegs; ++i) {
    const AtomTableReader e = r.at(rts::Hdmi6GhzRegSetting.offset + i * reg::kSize);
    s.regs6g[i] = {e.u8_or0(reg::ucI2cRegIndex), e.u8_or0(reg::ucI2cRegVal)};
  }
  return s;
}

namespace t14h = fw::atom_14nm_dpphy_dvihdmi_tuningset;
namespace t14s = fw::atom_14nm_dpphy_dp_setting;
namespace t14d = fw::atom_14nm_dpphy_dp_tuningset;
namespace tdh = fw::atom_DCN_dpphy_dvihdmi_tuningset;
namespace tds = fw::atom_DCN_dpphy_dp_setting;
namespace tdd = fw::atom_DCN_dpphy_dp_tuningset;
static_assert(t14h::kSize == tdh::kSize && t14d::kSize == tdd::kSize && t14s::kSize == tds::kSize &&
              t14d::dptuning.bytes == kDpTuningLevels * t14s::kSize && tdd::dptunings.offset == t14d::dptuning.offset);
static_assert(t14h::max_symclk_in10khz.offset == tdh::max_symclk_in10khz.offset && t14h::phy_sel.offset == tdh::phy_sel.offset &&
              t14d::phy_sel.offset == tdd::phy_sel.offset && t14d::table_size.offset == tdd::table_size.offset);

AtomTmdsTuning read_tmds_tuning(const AtomTableReader& table, AtomField at, bool dcn) {
  AtomTmdsTuning t;
  if (!table.covers(at)) return t;
  const AtomTableReader r = table.at(at.offset).first(at.bytes);
  t.present = true;
  t.max_symclk_10khz = r.u32_or0(tdh::max_symclk_in10khz);
  t.encoder_mode = r.u8_or0(tdh::encoder_mode);
  t.phy_sel = r.u8_or0(tdh::phy_sel);
  if (dcn) {
    t.tx_eq_main = r.u8_or0(tdh::tx_eq_main);
    t.tx_eq_pre = r.u8_or0(tdh::tx_eq_pre);
    t.tx_eq_post = r.u8_or0(tdh::tx_eq_post);
    t.tx_vboost_lvl = r.u8_or0(tdh::tx_vboost_lvl);
  } else {
    t.margin_deemph = r.u16_or0(t14h::margindeemph);
    t.deemph_6db_4 = r.u8_or0(t14h::deemph_6db_4);
    t.boostadj = r.u8_or0(t14h::boostadj);
    t.tx_driver_fifty_ohms = r.u8_or0(t14h::tx_driver_fifty_ohms);
    t.deemph_sel = r.u8_or0(t14h::deemph_sel);
  }
  return t;
}

AtomDpTuning read_dp_tuning(const AtomTableReader& table, AtomField at, bool dcn) {
  AtomDpTuning t;
  if (!table.covers(at)) return t;
  const AtomTableReader r = table.at(at.offset).first(at.bytes);
  t.present = true;
  t.phy_sel = r.u8_or0(tdd::phy_sel);
  t.version = r.u8_or0(tdd::version);
  t.table_size = r.u16_or0(tdd::table_size);
  for (uint32_t i = 0; i < kDpTuningLevels; ++i) {
    const AtomTableReader e = r.at(tdd::dptunings.offset + i * tds::kSize).first(tds::kSize);
    AtomDpTuningLevel& l = t.levels[i];
    l.vs_pemph_level = e.u8_or0(tds::dp_vs_pemph_level);
    if (dcn) {
      l.tx_eq_main = e.u8_or0(tds::tx_eq_main);
      l.tx_eq_pre = e.u8_or0(tds::tx_eq_pre);
      l.tx_eq_post = e.u8_or0(tds::tx_eq_post);
      l.tx_vboost_lvl = e.u8_or0(tds::tx_vboost_lvl);
    } else {
      l.margin_deemph = e.u16_or0(t14s::margindeemph);
      l.deemph_6db_4 = e.u8_or0(t14s::deemph_6db_4);
      l.boostadj = e.u8_or0(t14s::boostadj);
    }
  }
  return t;
}

void read_phy_tuning(const AtomTableReader& r, uint8_t frev, uint8_t crev, AtomPhyTuning* out) {
  AtomPhyTuning t;
  if (frev == 1 && crev == 11) {
    t.layout = AtomPhyTuningLayout::Phy14nm;
    t.tmds[kTuningTmds] = read_tmds_tuning(r, i11::dvi_tuningset, false);
    t.tmds[kTuningHdmiClk5] = read_tmds_tuning(r, i11::hdmi_tuningset, false);
    t.tmds[kTuningHdmiClk8] = read_tmds_tuning(r, i11::hdmi6g_tuningset, false);
    t.dp[kTuningRbr] = read_dp_tuning(r, i11::dp_tuningset, false);
    t.dp[kTuningHbr] = read_dp_tuning(r, i11::dp_hbr_tuningset, false);
    t.dp[kTuningHbr2] = read_dp_tuning(r, i11::dp_hbr2_tuningset, false);
    t.dp[kTuningHbr3] = read_dp_tuning(r, i11::dp_hbr3_tuningset, false);
    t.dp[kTuningEdp] = read_dp_tuning(r, i11::edp_tuningset, false);
  } else if (frev == 1 && crev == 12) {
    t.layout = AtomPhyTuningLayout::Dcn;
    t.tmds[kTuningTmds] = read_tmds_tuning(r, i12::TMDS_tuningset, true);
    t.tmds[kTuningHdmiClk5] = read_tmds_tuning(r, i12::hdmiCLK5_tuningset, true);
    t.tmds[kTuningHdmiClk6] = read_tmds_tuning(r, i12::hdmiCLK6_tuningset, true);
    t.tmds[kTuningHdmiClk8] = read_tmds_tuning(r, i12::hdmiCLK8_tuningset, true);
    t.dp[kTuningRbr] = read_dp_tuning(r, i12::rbr_tuningset, true);
    t.dp[kTuningHbr] = read_dp_tuning(r, i12::hbr_tuningset, true);
    t.dp[kTuningHbr2] = read_dp_tuning(r, i12::hbr2_tuningset, true);
    t.dp[kTuningHbr3] = read_dp_tuning(r, i12::hbr3_tuningset, true);
    t.dp[kTuningEdp] = read_dp_tuning(r, i12::edp_tunings, true);
  } else if (frev == 2 && crev == 1) {
    t.layout = AtomPhyTuningLayout::Dcn;
    t.tmds[kTuningTmds] = read_tmds_tuning(r, i21::TMDS_tuningset, true);
    t.tmds[kTuningHdmiClk5] = read_tmds_tuning(r, i21::hdmiCLK5_tuningset, true);
    t.tmds[kTuningHdmiClk6] = read_tmds_tuning(r, i21::hdmiCLK6_tuningset, true);
    t.tmds[kTuningHdmiClk8] = read_tmds_tuning(r, i21::hdmiCLK8_tuningset, true);
    t.dp[kTuningRbr] = read_dp_tuning(r, i21::rbr_tuningset, true);
    t.dp[kTuningHbr] = read_dp_tuning(r, i21::hbr_tuningset, true);
    t.dp[kTuningHbr2] = read_dp_tuning(r, i21::hbr2_tuningset, true);
    t.dp[kTuningHbr3] = read_dp_tuning(r, i21::hbr3_tuningset, true);
    t.dp[kTuningEdp] = read_dp_tuning(r, i21::edp_tunings, true);
  }
  *out = t;
}

namespace cam = fw::atom_camera_data;
namespace camm = fw::atom_camera_module_info;
namespace camt = fw::atom_camera_dphy_timing_param;
namespace camf = fw::atom_camera_flashlight_info;
static_assert(cam::cameraInfo.bytes == 3 * camm::kSize && camm::timingparam.bytes == 6 * camt::kSize && cam::dphy_param.bytes == 6 &&
              cam::flashInfo.bytes == camf::kSize);

AtomCameraData read_camera(const AtomTableReader& r) {
  AtomCameraData c;
  c.version_code = r.u32_or0(cam::versionCode);
  c.crc = r.u32_or0(cam::crc_val);
  for (uint32_t m = 0; m < 3; ++m) {
    const AtomTableReader e = r.at(cam::cameraInfo.offset + m * camm::kSize).first(camm::kSize);
    AtomCameraData::Module& mod = c.modules[m];
    mod.id = e.u8_or0(camm::module_id);
    for (uint32_t i = 0; i < 8; ++i) mod.name[i] = e.u8_or0(AtomField{camm::module_name.offset + i, 1});
    for (uint32_t t = 0; t < 6; ++t) {
      const AtomTableReader p = e.at(camm::timingparam.offset + t * camt::kSize).first(camt::kSize);
      mod.timing[t].profile_id = p.u8_or0(camt::profile_id);
      mod.timing[t].param = p.u32_or0(camt::param);
    }
  }
  const AtomTableReader f = r.at(cam::flashInfo.offset).first(camf::kSize);
  c.flashlight_id = f.u8_or0(camf::flashlight_id);
  for (uint32_t i = 0; i < 8; ++i) c.flashlight_name[i] = f.u8_or0(AtomField{camf::name.offset + i, 1});
  for (uint32_t i = 0; i < 3; ++i) c.dphy_elec[i] = r.u16_or0(AtomField{cam::dphy_param.offset + 2 * i, 2});
  return c;
}

AtomEdpInfo read_edp(const AtomTableReader& r) {
  AtomEdpInfo e;
  e.backlight_pwm_hz = r.u16_or0(edp::edp_backlight_pwm_hz);
  e.ss_percentage = r.u16_or0(edp::edp_ss_percentage);
  e.ss_rate_10hz = r.u16_or0(edp::edp_ss_rate_10hz);
  e.pwr_on_off_delay = r.u8_or0(edp::edp_pwr_on_off_delay);
  e.pwr_on_vary_bl_to_blon = r.u8_or0(edp::edp_pwr_on_vary_bl_to_blon);
  e.pwr_down_bloff_to_vary_bloff = r.u8_or0(edp::edp_pwr_down_bloff_to_vary_bloff);
  e.panel_bpc = r.u8_or0(edp::edp_panel_bpc);
  e.bootup_bl_level = r.u8_or0(edp::edp_bootup_bl_level);
  return e;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------------
// dce_info

AtomError read_dce_info(const AmdAtomImage& image, AtomDceInfo* info) {
  *info = AtomDceInfo();
  AtomTable table;
  if (const AtomError e = present_table(image, data::kdce_info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 4 || table.crev < 1 || table.crev > 5) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  if (!r.covers(d41::dpphy_refclk_10khz)) [[unlikely]] return AtomError::TableMalformed;
  AtomDceInfo d;
  d.crev = table.crev;
  d.display_caps = r.u32_or0(d45::display_caps);
  d.bootup_dispclk_10khz = r.u32_or0(d45::bootup_dispclk_10khz);
  d.dce_refclk_10khz = r.u16_or0(d45::dce_refclk_10khz);
  d.i2c_engine_refclk_10khz = r.u16_or0(d45::i2c_engine_refclk_10khz);
  d.dpphy_refclk_10khz = r.u16_or0(d45::dpphy_refclk_10khz);
  d.dvi = signal_spread(r, d45::dvi_ss_percentage, d45::dvi_ss_rate_10hz, d45::dvi_ss_mode);
  d.hdmi = signal_spread(r, d45::hdmi_ss_percentage, d45::hdmi_ss_rate_10hz, d45::hdmi_ss_mode);
  d.dp = signal_spread(r, d45::dp_ss_percentage, d45::dp_ss_rate_10hz, d45::dp_ss_mode);
  d.dfp_hardcode_mode_num = r.u8_or0(d45::dfp_hardcode_mode_num);
  if (table.crev >= 2) {
    d.dfp_hardcode_refreshrate = r.u8_or0(d45::dfp_hardcode_refreshrate);
    d.vga_hardcode_mode_num = r.u8_or0(d45::vga_hardcode_mode_num);
    d.vga_hardcode_refreshrate = r.u8_or0(d45::vga_hardcode_refreshrate);
  }
  if (table.crev >= 4) d.hw_chip_id = r.u16_or0(d45::hw_chip_id);   // reserved2 before 4.4
  d.dcnip_min_ver = r.u8_or0(d45::dcnip_min_ver);
  d.dcnip_max_ver = r.u8_or0(d45::dcnip_max_ver);
  d.max_disp_pipe_num = r.u8_or0(d45::max_disp_pipe_num);
  d.max_vbios_active_disp_pipe_num = r.u8_or0(d45::max_vbios_active_disp_pipe_num);
  d.max_ppll_num = r.u8_or0(d45::max_ppll_num);
  d.max_disp_phy_num = r.u8_or0(d45::max_disp_phy_num);
  d.max_aux_pairs = r.u8_or0(d45::max_aux_pairs);
  d.remote_display_config = r.u8_or0(d45::remotedisplayconfig);
  if (table.crev >= 4) {
    d.dispclk_pll_vco_10khz = r.u32_or0(d45::dispclk_pll_vco_freq);
    d.dp_ref_clk_10khz = r.u32_or0(d45::dp_ref_clk_freq);
    d.max_mclk_chg_lat_100ns = r.u32_or0(d45::max_mclk_chg_lat);
    d.max_sr_exit_lat_100ns = r.u32_or0(d45::max_sr_exit_lat);
    d.max_sr_enter_exit_lat_100ns = r.u32_or0(d45::max_sr_enter_exit_lat);
  }
  if (table.crev == 4) {
    const uint16_t offset = r.u16_or0(d44::dc_golden_table_offset);
    const uint16_t version = r.u16_or0(d44::dc_golden_table_ver);
    if (offset != 0 && version == 1) {
      // The offset counts from the start of dce_info; the golden table is a structure of its own, not inside the declared size.
      read_golden(AtomTableReader(image, table.offset + offset, kGoldenUsedBytes), &d.golden);
    }
  } else if (table.crev == 5) {
    read_golden(r.at(d45::aux_dphy_rx_control0_val.offset), &d.golden);
  }
  *info = d;
  return AtomError::None;
}

AtomError read_display_clocks(const AmdAtomImage& image, AtomDisplayClocks* clocks) {
  *clocks = AtomDisplayClocks();
  AtomTable fwi;
  if (const AtomError e = present_table(image, data::kfirmwareinfo, &fwi); e != AtomError::None) [[unlikely]] return e;
  if (fwi.frev != 3 || fwi.crev < 1 || fwi.crev > 5) [[unlikely]] return AtomError::BadRevision;
  AtomDceInfo dce;
  if (const AtomError e = read_dce_info(image, &dce); e != AtomError::None) [[unlikely]] return e;
  const bool allowed = fwi.crev <= 3 || (fwi.crev == 4 && dce.crev >= 4) || (fwi.crev == 5 && dce.crev == 5);
  if (!allowed) [[unlikely]] return AtomError::BadRevision;
  AtomDisplayClocks c;
  c.firmware_info_crev = fwi.crev;
  c.dce_info_crev = dce.crev;
  c.crystal_10khz = dce.crystal_10khz();
  c.dpphy_refclk_10khz = dce.dpphy_refclk_10khz;
  c.i2c_engine_refclk_10khz = dce.i2c_engine_refclk_10khz;
  c.dispclk_pll_vco_10khz = dce.dispclk_pll_vco_10khz;
  const AtomTable smu = image.data_table(data::ksmu_info);
  if (smu.present()) {
    const AtomTableReader r(image, smu);
    const bool v3 = smu.frev == 3;
    if (v3 && smu.crev >= 3) c.smu_syspll3_0_vco_10khz = r.u32_or0(s33::syspll3_0_vco_freq_10khz);
    const bool has_dcefclk = (v3 && (smu.crev == 2 || smu.crev == 3 || smu.crev == 5)) || (smu.frev == 4 && smu.crev == 0);
    if (has_dcefclk) c.bootup_dcefclk_10khz = r.u32_or0(s32::bootup_dcefclk_10khz);
  }
  *clocks = c;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// smu_info spread and the per-signal spread

AtomError read_smu_spread(const AmdAtomImage& image, AtomSmuSpread* ss) {
  *ss = AtomSmuSpread();
  AtomTable table;
  if (const AtomError e = present_table(image, data::ksmu_info, &table); e != AtomError::None) [[unlikely]] return e;
  if (table.frev != 3 || table.crev < 1 || table.crev > 6) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  if (!r.covers(s31::gpuclk_ss_rate_10hz)) [[unlikely]] return AtomError::TableMalformed;
  AtomSmuSpread s;
  s.crev = table.crev;
  s.sclk_ss_percentage = r.u16_or0(s31::sclk_ss_percentage);
  s.sclk_ss_rate_10hz = r.u16_or0(s31::sclk_ss_rate_10hz);
  s.gpuclk_ss_mode = r.u8_or0(s31::gpuclk_ss_mode);
  s.gpuclk_ss_percentage = r.u16_or0(s31::gpuclk_ss_percentage);
  s.gpuclk_ss_rate_10hz = r.u16_or0(s31::gpuclk_ss_rate_10hz);
  if (table.crev >= 3 && table.crev != 4) {
    // 3.4 is not a documented layout: its WAFL fields are not read.
    s.has_wafl = r.covers(s33::waflclk_ss_percentage);
    s.waflclk_ss_mode = r.u8_or0(s33::waflclk_ss_mode);
    s.waflclk_ss_percentage = r.u16_or0(s33::waflclk_ss_percentage);
  }
  *ss = s;
  return AtomError::None;
}

AtomError find_fw_display_ss(const AmdAtomImage& image, AtomFwSsSignal signal, bool* found, AtomSpreadSpectrum* ss) {
  *found = false;
  *ss = AtomSpreadSpectrum();
  AtomSpreadSpectrum s;
  if (signal == AtomFwSsSignal::Xgmi) {
    AtomSmuSpread smu;
    if (const AtomError e = read_smu_spread(image, &smu); e != AtomError::None) [[unlikely]] return e;
    if (!smu.has_wafl) return AtomError::None;
    s = fw_spread(smu.waflclk_ss_percentage, 0, smu.waflclk_ss_mode);
  } else {
    AtomDceInfo dce;
    if (const AtomError e = read_dce_info(image, &dce); e != AtomError::None) [[unlikely]] return e;
    if (signal == AtomFwSsSignal::Dvi) {
      s = fw_spread(dce.dvi.percentage, dce.dvi.rate_10hz, dce.dvi.mode);
    } else if (signal == AtomFwSsSignal::Hdmi) {
      s = fw_spread(dce.hdmi.percentage, dce.hdmi.rate_10hz, dce.hdmi.mode);
    } else if (dce.crev == 1) {
      s = fw_spread(dce.dp.percentage, dce.dp.rate_10hz, dce.dp.mode);
    } else if (dce.crev <= 4) {
      AtomSmuSpread smu;
      const AtomError e = read_smu_spread(image, &smu);
      if (e == AtomError::TableMissing) return AtomError::None;
      if (e != AtomError::None) [[unlikely]] return e;
      s = fw_spread(smu.gpuclk_ss_percentage, smu.gpuclk_ss_rate_10hz, smu.gpuclk_ss_mode);
    } else {
      AtomIntegratedDisplay integrated;
      const AtomError e = read_integrated_display(image, &integrated);
      if (e == AtomError::None) {
        s = fw_spread(integrated.gpuclk_ss_percentage, 0, static_cast<uint8_t>(integrated.gpuclk_ss_type));
      } else if (e == AtomError::TableMissing) {
        s = fw_spread(dce.dp.percentage, dce.dp.rate_10hz, dce.dp.mode);
      } else [[unlikely]] {
        return e;
      }
    }
  }
  if (s.percentage == 0) return AtomError::None;
  *ss = s;
  *found = true;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// integrated_info

const AtomExtDisplayPath* AtomExtDisplayInfo::find(uint16_t connector_object) const {
  if (connector_object == 0) return nullptr;
  for (const AtomExtDisplayPath& p : paths) {
    if (p.connector_object == connector_object) return &p;
  }
  return nullptr;
}

bool AtomRetimerSet::usable() const {
  if (slave_address_8bit == 0 || reg_count > kRetimerRegs || reg6g_count > kRetimer6gRegs) return false;
  bool ok = true;
  for (uint32_t i = 0; i < reg_count; ++i) ok &= regs[i].index <= kRetimerMaxIndex;
  for (uint32_t i = 0; i < reg6g_count; ++i) ok &= regs6g[i].index <= kRetimerMaxIndex;
  return ok;
}

AtomError read_integrated_display(const AmdAtomImage& image, AtomIntegratedDisplay* info) {
  *info = AtomIntegratedDisplay();
  AtomTable table;
  if (const AtomError e = present_table(image, data::kintegratedsysteminfo, &table); e != AtomError::None) [[unlikely]] return e;
  const bool v11 = table.frev == 1 && (table.crev == 11 || table.crev == 12);
  const bool v2 = table.frev == 2 && table.crev >= 1 && table.crev <= 3;
  if (!v11 && !v2) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  const AtomField head_end = v11 ? i11::htc_tmp_limit : i21::htc_tmp_limit;
  if (!r.covers(head_end)) [[unlikely]] return AtomError::TableMalformed;
  AtomIntegratedDisplay d;
  d.frev = table.frev;
  d.crev = table.crev;
  d.vbios_misc = r.u32_or0(i11::vbios_misc);
  d.gpucapinfo = r.u32_or0(i11::gpucapinfo);
  d.system_config = r.u32_or0(i11::system_config);
  d.cpucapinfo = r.u32_or0(i11::cpucapinfo);
  d.gpuclk_ss_percentage = r.u16_or0(i11::gpuclk_ss_percentage);
  d.gpuclk_ss_type = r.u16_or0(i11::gpuclk_ss_type);
  if (v11) {
    d.dpphy_override = r.u16_or0(i11::dpphy_override);
    d.memorytype = r.u8_or0(i11::memorytype);
    d.umachannelnumber = r.u8_or0(i11::umachannelnumber);
    d.htc_hyst_limit = r.u8_or0(i11::htc_hyst_limit);
    d.htc_tmp_limit = r.u8_or0(i11::htc_tmp_limit);
    d.has_v11_panel = true;
    d.lvds_ss_percentage = r.u16_or0(i11::lvds_ss_percentage);
    d.lvds_ss_rate_10hz = r.u16_or0(i11::lvds_ss_rate_10hz);
    d.hdmi_ss_percentage = r.u16_or0(i11::hdmi_ss_percentage);
    d.hdmi_ss_rate_10hz = r.u16_or0(i11::hdmi_ss_rate_10hz);
    d.dvi_ss_percentage = r.u16_or0(i11::dvi_ss_percentage);
    d.dvi_ss_rate_10hz = r.u16_or0(i11::dvi_ss_rate_10hz);
    d.lvds_misc = r.u16_or0(i11::lvds_misc);
    d.backlight_pwm_hz = r.u16_or0(i11::backlight_pwm_hz);
    d.pwr_on_digon_to_de = r.u8_or0(i11::pwr_on_digon_to_de);
    d.pwr_on_de_to_vary_bl = r.u8_or0(i11::pwr_on_de_to_vary_bl);
    d.pwr_down_vary_bloff_to_de = r.u8_or0(i11::pwr_down_vary_bloff_to_de);
    d.pwr_down_de_to_digoff = r.u8_or0(i11::pwr_down_de_to_digoff);
    d.pwr_off_delay = r.u8_or0(i11::pwr_off_delay);
    d.pwr_on_vary_bl_to_blon = r.u8_or0(i11::pwr_on_vary_bl_to_blon);
    d.pwr_down_bloff_to_vary_bloff = r.u8_or0(i11::pwr_down_bloff_to_vary_bloff);
    d.min_allowed_bl_level = r.u8_or0(i11::min_allowed_bl_level);
    d.has_ext_display = read_ext_display_connection(r, i11::extdispconninfo.offset, false, &d.ext_display);
    static_assert(i11::camera_info.offset == i12::camera_info.offset && i11::camera_info.bytes == cam::kSize);
    if (r.covers(i11::camera_info)) {
      d.has_camera = true;
      d.camera = read_camera(r.at(i11::camera_info.offset).first(cam::kSize));
    }
  } else {
    d.dpphy_override = r.u16_or0(i21::dpphy_override);
    d.memorytype = r.u8_or0(i21::memorytype);
    d.umachannelnumber = r.u8_or0(i21::umachannelnumber);
    d.htc_hyst_limit = r.u8_or0(i21::htc_hyst_limit);
    d.htc_tmp_limit = r.u8_or0(i21::htc_tmp_limit);
    if (r.covers(i21::edp2_info)) {
      d.has_edp = true;
      d.edp[0] = read_edp(r.at(i21::edp1_info.offset).first(edp::kSize));
      d.edp[1] = read_edp(r.at(i21::edp2_info.offset).first(edp::kSize));
    }
    d.has_ext_display = read_ext_display_connection(r, i21::extdispconninfo.offset, table.crev >= 2, &d.ext_display);
    if (table.crev == 3 && r.covers(i23::vram_bit_width)) {
      d.has_v23_ids = true;
      d.gpu_package_id = r.u8_or0(i23::gpu_package_id);
      d.cpuid = r.u32_or0(i23::cpuid);
      d.vram_bit_width = r.u32_or0(i23::vram_bit_width);
    }
  }
  read_phy_tuning(r, table.frev, table.crev, &d.phy_tuning);
  // The retimer sets: 1.11, 1.12 and 2.1 (2.2 and 2.3 have none).
  const bool sets = v11 || table.crev == 1;
  const uint32_t first = v11 ? i11::dp0_retimer_set.offset : i21::dp0_retimer_set.offset;
  if (sets && r.covers(first, kRetimerSets * rts::kSize)) {
    d.has_retimer_sets = true;
    for (uint32_t i = 0; i < kRetimerSets; ++i) d.retimer[i] = read_retimer(r.at(first + i * rts::kSize).first(rts::kSize));
  }
  *info = d;
  return AtomError::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// HDMI retimer and redriver programming

bool AtomHwI2cBus::write(uint8_t address, ConstByteView data) {
  AtomI2cMessage m;
  m.address = address;
  m.write_data = data;
  return hw_i2c_transfer(*interpreter_, *image_, line_id_, ArrayView<const AtomI2cMessage>(&m, 1)) == AtomError::None;
}

bool AtomHwI2cBus::read_register(uint8_t address, uint8_t index, uint8_t* value) {
  uint8_t data = 0;
  AtomI2cMessage ms[2];
  ms[0].address = address;
  ms[0].write_data = ConstByteView(&index, 1);
  ms[1].address = address;
  ms[1].read = true;
  ms[1].read_data = ByteView(&data, 1);
  if (hw_i2c_transfer(*interpreter_, *image_, line_id_, ArrayView<const AtomI2cMessage>(ms, 2)) != AtomError::None) [[unlikely]] return false;
  *value = data;
  return true;
}

namespace {

constexpr uint8_t kRetimerApplyRegister = 0x0A;
constexpr uint8_t kRetimerApplyBit = 0x04;   // apply the RX/TX change

bool write_pair(IAtomI2cBus& bus, uint8_t slave, uint8_t index, uint8_t value) {
  const uint8_t bytes[2] = {index, value};
  return bus.write(slave, ConstByteView(bytes, 2));
}

// One {index, value} pair of a retimer set (step 2): the write, then for 0x0A-0x0C register 0x0A again with the apply bit.
bool write_retimer_pair(IAtomI2cBus& bus, uint8_t slave, AtomRetimerPair p) {
  if (!write_pair(bus, slave, p.index, p.value)) [[unlikely]] return false;
  if (p.index < 0x0A || p.index > 0x0C) return true;
  uint8_t apply = p.value;
  if (p.index != kRetimerApplyRegister) {
    if (!bus.read_register(slave, kRetimerApplyRegister, &apply)) [[unlikely]] return false;
  }
  return write_pair(bus, slave, kRetimerApplyRegister, static_cast<uint8_t>(apply | kRetimerApplyBit));
}

// Step 5: the 640 x 480 writes.
bool write_vga_fixup(IAtomI2cBus& bus, uint8_t slave) {
  return write_pair(bus, slave, 0xFF, 0x01) && write_pair(bus, slave, 0x00, 0x23) && write_pair(bus, slave, 0xFF, 0x00);
}

}  // namespace

AtomError program_hdmi_ext_chip(IAtomI2cBus& bus, const AtomHdmiChipRequest& request, AtomHdmiChipAction* action) {
  AtomHdmiChipAction done = AtomHdmiChipAction::None;
  if (action) *action = done;
  const uint8_t chip = static_cast<uint8_t>(request.chip_caps & kExtChipMask);
  const bool over_340 = request.tmds_clock_khz > kHdmi6gThresholdKhz;
  bool ok = true;
  if (chip == static_cast<uint8_t>(AtomExtChip::Sn65dp159)) {
    const AtomIntegratedDisplay* in = request.integrated;
    const AtomRetimerSet* set = nullptr;
    if (in && in->has_retimer_sets && in->retimer_settings_valid() && request.dig < kRetimerSets && in->retimer[request.dig].usable()) {
      set = &in->retimer[request.dig];
    }
    if (set) {
      done = AtomHdmiChipAction::RetimerFromTable;
      const uint8_t slave = static_cast<uint8_t>(set->slave_address_8bit >> 1);
      for (uint32_t i = 0; ok && i < set->reg_count; ++i) ok = write_retimer_pair(bus, slave, set->regs[i]);
      for (uint32_t i = 0; ok && over_340 && i < set->reg6g_count; ++i) ok = write_retimer_pair(bus, slave, set->regs6g[i]);
      if (ok && request.vga_640x480) ok = write_vga_fixup(bus, slave);
    } else {
      done = AtomHdmiChipAction::RetimerDefault;
      const uint8_t slave = kRetimerDefaultSlave;
      const AtomRetimerPair sequence[] = {
          {0x0A, 0x13}, {0x0A, 0x17}, {0x0B, static_cast<uint8_t>(over_340 ? 0xDA : 0xD8)}, {0x0A, 0x17},
          {0x0C, static_cast<uint8_t>(over_340 ? 0x1D : 0x91)}, {0x0A, 0x17},
      };
      for (const AtomRetimerPair& p : sequence) {
        if (!ok) break;
        ok = write_pair(bus, slave, p.index, p.value);
      }
      if (ok && request.vga_640x480) ok = write_vga_fixup(bus, slave);
    }
  } else if (chip == static_cast<uint8_t>(AtomExtChip::Pi3eqx1204)) {
    done = AtomHdmiChipAction::Redriver;
    uint8_t buffer[kRedriverBufferBytes] = {};
    buffer[3] = 0x4E;
    buffer[4] = 0x4E;
    buffer[5] = 0x4E;
    buffer[6] = over_340 ? 0x4E : 0x4A;
    ok = bus.write(kRedriverSlave, ConstByteView(buffer, sizeof(buffer)));
  }
  if (action) *action = done;
  return ok ? AtomError::None : AtomError::I2cFailed;
}

}  // namespace hardware::amd_atom
