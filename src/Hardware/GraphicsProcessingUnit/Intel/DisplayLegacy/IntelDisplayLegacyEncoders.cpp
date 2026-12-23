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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyEncoders.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

// --- CRT

CrtSettings IntelDisplayLegacyCrtEncoder::settings_of(const EncoderContext& context) {
  CrtSettings settings;
  settings.pipe = context.transcoder;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  return settings;
}

DisplayStatus IntelDisplayLegacyCrtEncoder::pre_enable(const EncoderContext& context) {
  return crt_set_dpms(io_, settings_of(context), CrtDpms::Off);
}

DisplayStatus IntelDisplayLegacyCrtEncoder::enable(const EncoderContext& context) {
  return crt_set_dpms(io_, settings_of(context), CrtDpms::On);
}

DisplayStatus IntelDisplayLegacyCrtEncoder::disable(const EncoderContext& context) {
  return crt_set_dpms(io_, settings_of(context), CrtDpms::Off);
}

DisplayStatus IntelDisplayLegacyCrtEncoder::post_disable(const EncoderContext&) {
  // The DAC went off in disable(); nothing is left on.
  return DisplayStatus::Ok;
}

// --- LVDS

DisplayStatus IntelDisplayLegacyLvdsEncoder::pre_enable(const EncoderContext& context) {
  LvdsSettings settings = settings_;
  settings.pipe = context.transcoder;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  return lvds_.pre_enable(settings, &pps_);
}

DisplayStatus IntelDisplayLegacyLvdsEncoder::enable(const EncoderContext&) { return lvds_.enable(pps_, backlight_, level_); }

DisplayStatus IntelDisplayLegacyLvdsEncoder::disable(const EncoderContext&) { return lvds_.disable(pps_, backlight_); }

DisplayStatus IntelDisplayLegacyLvdsEncoder::post_disable(const EncoderContext&) {
  // The port went off with the panel in disable().
  return DisplayStatus::Ok;
}

// --- HDMI

bool IntelDisplayLegacyHdmiEncoder::dpio_phy() const {
  return port_.layout() == HdmiPortLayout::Vlv || port_.layout() == HdmiPortLayout::Chv;
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::prepare(const EncoderContext& context) {
  HdmiPortSettings settings = settings_;
  settings.pipe = context.transcoder;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  settings.port_clock_khz = context.port_clock_khz;
  return port_.prepare(settings);
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::set_infoframes(const EncoderContext& context) {
  if (!infoframes_ || !settings_.hdmi_sink) return DisplayStatus::Ok;
  InfoframeTarget target;
  target.port = port_number_;
  target.pipe = context.transcoder;
  return infoframes_set(io_, target, *infoframes_);
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::pre_pll_enable(const EncoderContext& context) {
  if (!dpio_phy()) return DisplayStatus::Ok;
  // Section 12.2 step 2: the port register without its enable bit, then the PHY before the PLL (four TMDS lanes).
  if (port_.layout() == HdmiPortLayout::Chv && context.chv_phy == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  const DisplayStatus status = prepare(context);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (port_.layout() == HdmiPortLayout::Vlv) return vlv_phy_pre_pll_enable(io_, port_number_);
  bool taken = false;
  const DisplayStatus phy = chv_phy_pre_pll_enable(io_, port_number_, context.pipe, 4, *context.chv_phy, &taken);
  // The clock distribution is released after the PLL even when this failed part way.
  phy_clocks_ = true;
  cl2_taken_ = taken;
  return phy;
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::pre_enable(const EncoderContext& context) {
  if (dpio_phy()) {
    // Section 12.2 step 4: infoframes, then the port on with its PHY lanes programmed (section 12.12) and the lanes ready.
    const DisplayStatus status = set_infoframes(context);
    if (status != DisplayStatus::Ok) [[unlikely]] return status;
    return port_.enable();
  }
  const DisplayStatus status = prepare(context);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  return set_infoframes(context);
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::enable(const EncoderContext&) {
  // Valleyview/Cherryview turned the port on in pre_enable().
  if (dpio_phy()) return DisplayStatus::Ok;
  return port_.enable();
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::disable(const EncoderContext&) {
  // A port that never came on has nothing to switch off.
  if (!port_.enabled()) return DisplayStatus::Ok;
  return port_.disable(interrupts_);
}

DisplayStatus IntelDisplayLegacyHdmiEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

DisplayStatus IntelDisplayLegacyHdmiEncoder::post_pll_disable(const EncoderContext& context) {
  if (!phy_clocks_) return DisplayStatus::Ok;
  phy_clocks_ = false;
  const bool release = cl2_taken_;
  cl2_taken_ = false;
  if (context.chv_phy == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  return chv_phy_post_pll_disable(io_, port_number_, context.pipe, *context.chv_phy, release);
}

// --- DisplayPort

bool IntelDisplayLegacyDpEncoder::cpu_edp() const {
  const DpPortLayout layout = port_.layout();
  return layout == DpPortLayout::IlkPortA || layout == DpPortLayout::SnbPortA || layout == DpPortLayout::IvbPortA;
}

bool IntelDisplayLegacyDpEncoder::dpio_phy() const { return port_.layout() == DpPortLayout::Vlv || port_.layout() == DpPortLayout::Chv; }

DisplayStatus IntelDisplayLegacyDpEncoder::prepare(const EncoderContext& context) {
  DpPortSettings settings = settings_;
  settings.pipe = context.transcoder;
  settings.lanes = link_.lanes;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  return port_.prepare(settings);
}

DisplayStatus IntelDisplayLegacyDpEncoder::pre_pll_enable(const EncoderContext& context) {
  if (!dpio_phy()) return DisplayStatus::Ok;
  if (port_.layout() == DpPortLayout::Chv && context.chv_phy == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  const DisplayStatus status = prepare(context);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (port_.layout() == DpPortLayout::Vlv) return vlv_phy_pre_pll_enable(io_, port_number_);
  bool taken = false;
  const DisplayStatus phy = chv_phy_pre_pll_enable(io_, port_number_, context.pipe, link_.lanes, *context.chv_phy, &taken);
  phy_clocks_ = true;
  cl2_taken_ = taken;
  return phy;
}

DisplayStatus IntelDisplayLegacyDpEncoder::pre_enable(const EncoderContext& context) {
  if (dpio_phy()) {
    // Section 12.2 step 4 and 12.21: the PHY before the port is enabled. The port itself comes on with training (12.6, encoder enable).
    if (port_.layout() == DpPortLayout::Vlv) return vlv_phy_pre_encoder_enable(io_, port_number_, context.pipe);
    return chv_phy_pre_encoder_enable(io_, port_number_, link_.lanes, context.port_clock_khz);
  }
  // The eDP PLL runs before the port value is prepared: the prepared value keeps the PLL bits DP_A holds.
  if (cpu_edp() && !edp_pll_enabled(io_)) {
    const DisplayStatus pll = edp_pll_enable(io_, context.pipe, link_.rate_khz);
    if (pll != DisplayStatus::Ok) [[unlikely]] return pll;
  }
  const DisplayStatus status = prepare(context);
  if (status != DisplayStatus::Ok && cpu_edp()) [[unlikely]] (void)edp_pll_disable(io_);
  return status;
}

DisplayStatus IntelDisplayLegacyDpEncoder::enable(const EncoderContext&) { return port_.enable(aux_, caps_, link_, panel_, &outcome_); }

DisplayStatus IntelDisplayLegacyDpEncoder::disable(const EncoderContext&) {
  if (!port_.enabled()) return DisplayStatus::Ok;
  return port_.disable(&aux_, panel_);
}

DisplayStatus IntelDisplayLegacyDpEncoder::post_disable(const EncoderContext&) {
  // The PHY ports also reset their lanes when the port never came on (their pre-PLL steps ran).
  if (port_.enabled() || dpio_phy()) return port_.post_disable(panel_);
  // A port that never came on (or failed its training and went off again) may still have its eDP PLL running.
  if (cpu_edp() && edp_pll_enabled(io_)) return edp_pll_disable(io_);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDpEncoder::post_pll_disable(const EncoderContext& context) {
  if (!phy_clocks_) return DisplayStatus::Ok;
  phy_clocks_ = false;
  const bool release = cl2_taken_;
  cl2_taken_ = false;
  if (context.chv_phy == nullptr) [[unlikely]] return DisplayStatus::InvalidArgument;
  return chv_phy_post_pll_disable(io_, port_number_, context.pipe, *context.chv_phy, release);
}

// --- Haswell/Broadwell DDI DisplayPort

DisplayStatus IntelDisplayLegacyDdiDpEncoder::pre_enable(const EncoderContext& context) {
  DdiDpSettings settings = settings_;
  settings.transcoder = context.transcoder;
  settings.pipe = context.pipe;
  settings.lanes = link_.lanes;
  settings.bpc = context.bpc;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  const DisplayStatus status = port_.pre_enable(aux_, caps_, link_, settings, panel_, &outcome_);
  up_ = status == DisplayStatus::Ok;
  return status;
}

DisplayStatus IntelDisplayLegacyDdiDpEncoder::enable(const EncoderContext&) { return port_.enable(panel_); }

DisplayStatus IntelDisplayLegacyDdiDpEncoder::disable(const EncoderContext&) {
  // A failed pre-enable already took the port down again.
  if (!up_) return DisplayStatus::Ok;
  up_ = false;
  return port_.disable(&aux_, panel_);
}

DisplayStatus IntelDisplayLegacyDdiDpEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

// --- Haswell/Broadwell DDI HDMI/DVI

DdiHdmiSettings IntelDisplayLegacyDdiHdmiEncoder::settings_of(const EncoderContext& context) const {
  DdiHdmiSettings settings = settings_;
  settings.transcoder = context.transcoder;
  settings.pipe = context.pipe;
  settings.pll = context.port_pll;
  settings.bpc = context.bpc;
  settings.hsync_high = context.mode.hsync_positive;
  settings.vsync_high = context.mode.vsync_positive;
  return settings;
}

DisplayStatus IntelDisplayLegacyDdiHdmiEncoder::pre_enable(const EncoderContext& context) {
  const DdiHdmiSettings settings = settings_of(context);
  DisplayStatus status = ddi_hdmi_pre_enable(io_, settings);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  selected_ = true;
  if (infoframes_ && !settings.dvi) {
    InfoframeTarget target;
    target.port = settings.port;
    target.pipe = settings.transcoder;
    status = infoframes_set(io_, target, *infoframes_);
  }
  return status;
}

DisplayStatus IntelDisplayLegacyDdiHdmiEncoder::enable(const EncoderContext& context) { return ddi_hdmi_enable(io_, settings_of(context)); }

DisplayStatus IntelDisplayLegacyDdiHdmiEncoder::disable(const EncoderContext& context) {
  if (!selected_) return DisplayStatus::Ok;
  selected_ = false;
  const DdiHdmiSettings settings = settings_of(context);
  DisplayStatus status = DisplayStatus::Ok;
  if (infoframes_ && !settings.dvi) {
    InfoframeTarget target;
    target.port = settings.port;
    target.pipe = settings.transcoder;
    status = infoframes_off(io_, target);
  }
  const DisplayStatus off = ddi_hdmi_disable(io_, settings);
  return status != DisplayStatus::Ok ? status : off;
}

DisplayStatus IntelDisplayLegacyDdiHdmiEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

// --- Haswell/Broadwell VGA through FDI

DisplayStatus IntelDisplayLegacyHswCrtEncoder::pre_enable(const EncoderContext& context) {
  HswFdiSettings fdi;
  fdi.lanes = context.fdi_lanes;
  fdi.polarity_reversed = polarity_reversed_;
  DisplayStatus status = hsw_fdi_train(io_, fdi);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)hsw_fdi_disable(io_);
    return status;
  }
  trained_ = true;
  // The DAC register set up with the mode's syncs on transcoder A, the DAC itself still off.
  CrtSettings crt;
  crt.pipe = kTranscoderA;
  crt.hsync_high = context.mode.hsync_positive;
  crt.vsync_high = context.mode.vsync_positive;
  status = crt_set_dpms(io_, crt, CrtDpms::Off);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)hsw_fdi_disable(io_);
    trained_ = false;
  }
  return status;
}

DisplayStatus IntelDisplayLegacyHswCrtEncoder::enable(const EncoderContext& context) {
  if (!trained_) [[unlikely]] return DisplayStatus::WrongState;
  DdiFunction function;
  function.port = kPortE;
  function.mode = DdiMode::Fdi;
  function.bpc = context.bpc;
  function.hsync_high = context.mode.hsync_positive;
  function.vsync_high = context.mode.vsync_positive;
  function.lanes = context.fdi_lanes;
  const Optional<uint32_t> func = trans_ddi_func_ctl(kTranscoderA, function);
  if (!func.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  io_.write(reg::kTransDdiFuncCtl, func.value(), kTranscoderA);
  (void)io_.modify(reg::kTransconf, 0, reg::kTransconfEnable, kTranscoderA);
  // The PCH transcoder from iCLKIP at the mode's clock, then the DAC.
  DisplayStatus status = lpt_transcoder_enable(io_, context.mode.clock_khz, &pixel_clock_khz_);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  pch_on_ = true;
  CrtSettings crt;
  crt.pipe = kTranscoderA;
  crt.hsync_high = context.mode.hsync_positive;
  crt.vsync_high = context.mode.vsync_positive;
  return crt_set_dpms(io_, crt, CrtDpms::On);
}

DisplayStatus IntelDisplayLegacyHswCrtEncoder::disable(const EncoderContext& context) {
  DisplayStatus first = DisplayStatus::Ok;
  const auto keep = [&first](DisplayStatus s) {
    if (first == DisplayStatus::Ok && s != DisplayStatus::Ok) [[unlikely]] first = s;
  };
  CrtSettings crt;
  crt.pipe = kTranscoderA;
  keep(crt_set_dpms(io_, crt, CrtDpms::Off));
  keep(ddi_transcoder_off(io_, kTranscoderA));
  (void)io_.modify(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask(), 0, kTranscoderA);
  keep(disable_panel_fitter(io_, context.pipe));
  if (pch_on_) {
    keep(lpt_transcoder_disable(io_));
    keep(iclkip_disable(io_));
    pch_on_ = false;
  }
  if (trained_) {
    keep(hsw_fdi_disable(io_));
    trained_ = false;
  }
  return first;
}

DisplayStatus IntelDisplayLegacyHswCrtEncoder::post_disable(const EncoderContext&) { return DisplayStatus::Ok; }

}  // namespace hardware::intel_display_legacy
