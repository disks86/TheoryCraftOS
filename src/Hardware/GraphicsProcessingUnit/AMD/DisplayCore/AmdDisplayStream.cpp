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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStream.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using Sig = AmdDisplaySignal;
using CS = AmdDisplayClockSignal;

constexpr uint32_t kDrrStaticEvent = 0x80;   // 7.3 step 11: the static-screen event of an active DRR

[[nodiscard]] S from_clock(ClockStatus status) {
  switch (status) {
    case ClockStatus::Ok: return S::Ok;
    case ClockStatus::NotSupported: return S::NotSupported;
    case ClockStatus::MissingRegister: return S::MissingRegister;
    case ClockStatus::BadArgument: return S::BadArgument;
    case ClockStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

[[nodiscard]] bool is_dp(Sig s) { return amd_display_signal_is_dp(s); }
[[nodiscard]] bool subsampled(AmdDisplayPixelEncoding e) {
  return e == AmdDisplayPixelEncoding::YCbCr422 || e == AmdDisplayPixelEncoding::YCbCr420;
}

[[nodiscard]] bool dig_mode(Sig signal, AmdDisplayDigMode* mode) {
  switch (signal) {
    case Sig::DisplayPort: case Sig::Edp: *mode = AmdDisplayDigMode::DpSst; return true;
    case Sig::DisplayPortMst: *mode = AmdDisplayDigMode::DpMst; return true;
    case Sig::Hdmi: *mode = AmdDisplayDigMode::TmdsHdmi; return true;
    case Sig::Dvi: *mode = AmdDisplayDigMode::TmdsDvi; return true;
    default: return false;
  }
}

[[nodiscard]] AmdVbiosEncoderMode encoder_mode(Sig signal) {
  if (signal == Sig::Hdmi || signal == Sig::HdmiFrl) return AmdVbiosEncoderMode::Hdmi;
  if (signal == Sig::Dvi) return AmdVbiosEncoderMode::Dvi;
  return AmdVbiosEncoderMode::DisplayPort;
}

// The gating of one block's domain where the version has one (15.3); a version without per-block domains has nothing to gate.
[[nodiscard]] S gate(AmdDisplayClocks& clocks, AmdDisplayVersion version, PgBlock block, uint32_t instance) {
  if (amd_display_pg_domain(version, block, instance) < 0) return S::Ok;
  return from_clock(clocks.power_gate_block(block, instance, true));
}

}  // namespace

uint64_t amd_display_frame_us(const AmdDisplayTiming& timing, uint32_t pixel_clock_100hz) {
  if (pixel_clock_100hz == 0) [[unlikely]] return 0;
  // v_total x h_total pixels at pixel_clock_100hz x 100 Hz: x 10^6 / (clock x 100) = x 10^4 / clock microseconds.
  const uint64_t pixels = uint64_t(timing.v_total) * timing.h_total;
  return (pixels * 10'000 + pixel_clock_100hz - 1) / pixel_clock_100hz;
}

AmdDisplayStatus AmdDisplayStream::validate(const AmdDisplayStreamConfig& c) const {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (c.opp_count == 0 || c.opp_count > kAmdDisplayMaxOdm || c.opp_count != c.timing.odm_segments) [[unlikely]] return S::BadArgument;
  if (c.pixel_clock_100hz == 0 || c.timing.h_total == 0 || c.timing.v_total == 0 || c.timing.h_active == 0) [[unlikely]] return S::BadArgument;
  if (c.planes.size() > kAmdDisplayMaxStreamPlanes) [[unlikely]] return S::BadArgument;
  for (const AmdDisplayStreamPlane& plane : c.planes) {
    if (plane.opp_index >= c.opp_count) [[unlikely]] return S::BadArgument;
  }
  const bool hpo = c.clock_signal == CS::DisplayPort128b132b;
  if (c.timing.signal == Sig::Virtual) [[unlikely]] return S::NotSupported;
  const bool frl_clock = c.clock_signal == CS::HdmiFrl, frl_signal = c.timing.signal == Sig::HdmiFrl;
  if (frl_clock != frl_signal || (!frl_clock && c.frl != nullptr)) [[unlikely]] return S::BadArgument;
  if (frl_clock) {
    if (!frl_link_.supported() || !frl_stream_.supported()) [[unlikely]] return S::NotSupported;
    if (c.frl == nullptr || c.frl->phy == nullptr || c.frl->ddc == nullptr) [[unlikely]] return S::BadArgument;
    // The encoder's DSC mode follows the stream's DSC, and DSC needs its PPS.
    if ((c.dsc != nullptr) != (c.frl->attributes.dsc != AmdDisplayFrlDsc::Off)) [[unlikely]] return S::BadArgument;
    if (c.dsc != nullptr && c.frl->pps.size() != kAmdDisplayFrlPpsBytes) [[unlikely]] return S::BadArgument;
    return S::Ok;
  }
  if (hpo && !amd_dcn_at_least_31(group_)) [[unlikely]] return S::NotSupported;
  if (!hpo && !link_encoder_.supported()) [[unlikely]] return S::NotSupported;
  return S::Ok;
}

AmdDisplayDpgSlice AmdDisplayStream::slice(const AmdDisplayStreamConfig& c, uint32_t index) const {
  AmdDisplayDpgSlice s;
  const AmdDisplayTiming& t = c.timing;
  const uint32_t width = t.h_active + t.h_border_left + t.h_border_right;
  s.width = width / c.opp_count;
  s.height = t.v_active + t.v_border_top + t.v_border_bottom;
  s.x_offset = s.width * index;
  return s;
}

AmdVbiosTransmitter AmdDisplayStream::transmitter(const AmdDisplayStreamConfig& c) const {
  AmdVbiosTransmitter t;
  t.transmitter = c.link.transmitter;
  t.dig = c.link.dig;
  t.hpd = c.link.hpd;
  t.lanes = c.link.lanes;
  t.connector_object_id = c.link.connector_object_id;
  t.mode = encoder_mode(c.timing.signal);
  const uint64_t pixel_khz = c.pixel_clock_100hz / 10;
  t.symbol_clock_khz = is_dp(c.timing.signal) ? c.link.link_rate_code * 27'000u : uint32_t(pixel_khz);
  if (c.timing.signal == Sig::Hdmi && c.link.hdmi.tmds_character_khz != 0) t.symbol_clock_khz = c.link.hdmi.tmds_character_khz;
  return t;
}

AmdDisplayStatus AmdDisplayStream::program_pixel_clock(const AmdDisplayStreamConfig& c) {
  AmdPixelClockPlan plan;
  const S status = pixel_clock_.select_source(c.otg, c.clock_signal, c.pixel_clock_100hz, c.bpc, AmdPixelEncoding(uint8_t(c.timing.encoding)),
                                              c.dprefclk_khz, c.dtbclk, &plan);
  if (status != S::Ok) [[unlikely]] return status;
  if (!plan.vbios_pixel_clock) return S::Ok;
  AmdVbiosPixelClock clock;
  clock.otg = c.otg;
  clock.pll = c.pll;
  clock.transmitter = c.link.transmitter;
  clock.clock_100hz = plan.vbios_clock_100hz;
  clock.bpc = uint8_t(c.bpc);
  clock.mode = encoder_mode(c.timing.signal);
  // AtomBios.md 12.11 crev 7: DVI above 165 MHz is dual link.
  clock.dvi_dual_link = c.timing.signal == Sig::Dvi && c.pixel_clock_100hz > 1'650'000;
  return vbios_.set_pixel_clock(clock) ? S::Ok : S::Failed;
}

AmdDisplayStatus AmdDisplayStream::program_opps(const AmdDisplayStreamConfig& c) {
  const bool sub = subsampled(c.timing.encoding);
  for (uint32_t i = 0; i < c.opp_count; ++i) {
    const uint32_t opp = c.opps[i];
    S status = opp_.set_pipe_clock(opp, true);
    if (status != S::Ok) [[unlikely]] return status;
    status = opp_.set_left_edge_extra_pixel(opp, sub && i > 0);
    if (status != S::Ok) [[unlikely]] return status;
    status = opp_.set_format(opp, c.format);
    if (status != S::Ok) [[unlikely]] return status;
    status = mpc_.set_output_depth(opp, c.mpc_output_bits);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStream::blank_opps(const AmdDisplayStreamConfig& c) {
  for (uint32_t i = 0; i < c.opp_count; ++i) {
    S status = opp_.blank_with_black(c.opps[i], slice(c, i), c.black);
    if (status != S::Ok) [[unlikely]] return status;
    status = opp_.wait_pattern_update(c.opps[i]);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStream::enable_hpo_dp(const AmdDisplayStreamConfig& c) {
  AmdDisplayHpoStreamClocks clocks;
  clocks.otg = c.otg;
  clocks.stream_encoder = c.link.stream_encoder;
  clocks.phy = c.link.transmitter;
  clocks.dtbclk = c.dtbclk;
  S status = amd_display_hpo_enable_stream_clocks(pixel_clock_, registers_, identity_, clocks);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_display_set_otg_output(registers_, identity_.version, c.otg, AmdDisplayOtgOutput::HpoDp);
  if (status != S::Ok) [[unlikely]] return status;
  return hpo_link_.enable(c.link.dig, c.link.lanes);
}

AmdDisplayStatus AmdDisplayStream::enable_frl(const AmdDisplayStreamConfig& c) {
  const AmdDisplayStreamFrl& frl = *c.frl;
  const AmdDisplayTiming& t = c.timing;
  S status = amd_display_set_otg_output(registers_, identity_.version, c.otg, AmdDisplayOtgOutput::HpoFrl);
  if (status != S::Ok) [[unlikely]] return status;
  // Sequences 2.3 steps 1 to 7.
  AmdDisplayFrlLinkConfig link = frl.link;
  link.otg = c.otg;
  link.pixel_clock_100hz = c.pixel_clock_100hz;
  link.bpc = c.bpc;
  link.encoding = AmdPixelEncoding(uint8_t(t.encoding));
  link.dprefclk_khz = c.dprefclk_khz;
  link.dtbclk = c.dtbclk;
  AmdDisplayFrlTrainer trainer(frl_link_, *frl.phy, *frl.ddc, time_);
  AmdDisplayFrlLink bring_up(frl_link_, trainer, *frl.phy, pixel_clock_, registers_, *frl.ddc, time_, identity_.version);
  status = bring_up.enable(link, &frl_result_);
  if (status == S::Ok && frl_result_.outcome == AmdDisplayFrlOutcome::NoFrl) {
    // The sink has no FRL: the link is off again; the OTG goes back to the DIO for the TMDS stream the caller lights instead.
    status = amd_display_set_otg_output(registers_, identity_.version, c.otg, AmdDisplayOtgOutput::Dio);
    return status != S::Ok ? status : S::NotSupported;
  }
  if (status != S::Ok) [[unlikely]] return status;
  // Step 8: the stream encoder (2.5), its packets, the DSC PPS (2.6).
  const uint32_t active = t.h_active + t.h_border_left + t.h_border_right;
  AmdDisplayFrlStreamAttributes attributes = frl.attributes;
  attributes.encoding = t.encoding;
  attributes.bpc = c.bpc;
  attributes.odm_segments = c.opp_count;
  attributes.h_active = active;
  attributes.h_blank = t.h_total - active;
  status = frl_stream_.enable(c.otg);
  if (status == S::Ok) status = frl_stream_.set_attributes(attributes);
  if (status == S::Ok && frl.packets != nullptr) status = frl_stream_.set_packets(*frl.packets);
  if (status == S::Ok && c.dsc != nullptr) {
    AmdDisplayFrlCvtemTiming cvtem = frl.cvtem;
    cvtem.h_total = t.h_total;
    cvtem.h_active = t.h_active;
    cvtem.h_border_left = t.h_border_left;
    cvtem.h_border_right = t.h_border_right;
    cvtem.h_sync_width = t.h_sync_width;
    cvtem.h_front_porch = t.h_front_porch;
    status = frl_stream_.set_dsc_pps(frl.pps, cvtem);
  }
  return status;
}

AmdDisplayStatus AmdDisplayStream::disable_frl(const AmdDisplayStreamConfig& c) {
  const AmdDisplayFrlRate* row = amd_display_frl_rate(c.frl->link.rate);
  if (row == nullptr) [[unlikely]] return S::BadArgument;
  AmdDisplayFrlPhyLink phy = c.frl->link.phy;
  phy.lanes = row->lanes;
  phy.character_khz = row->character_khz;
  AmdDisplayFrlTrainer trainer(frl_link_, *c.frl->phy, *c.frl->ddc, time_);
  AmdDisplayFrlLink link(frl_link_, trainer, *c.frl->phy, pixel_clock_, registers_, *c.frl->ddc, time_, identity_.version);
  S status = link.disable(phy, c.otg);
  if (status == S::Ok) status = amd_display_set_otg_output(registers_, identity_.version, c.otg, AmdDisplayOtgOutput::Dio);
  if (status != S::Ok) [[unlikely]] return status;
  // The stream's DTO: the DP DTO on DCN 3.0 and the DCN 4.x DTO, the DTBCLK DTO the link programmed on DCN 3.1 to 3.6.
  if (group_ == G::Dcn31 || group_ == G::Dcn32 || group_ == G::Dcn35) {
    AmdDtbclkDtoRequest request = c.dtbclk;
    request.hdmi = true;
    return pixel_clock_.disable_dtbclk_dto(c.otg, request);
  }
  return pixel_clock_.disable_dp_dto(c.otg);
}

AmdDisplayStatus AmdDisplayStream::enable_link(const AmdDisplayStreamConfig& c, IAmdDisplayStreamHooks& hooks) {
  const Sig signal = c.timing.signal;
  const bool hpo = c.clock_signal == CS::DisplayPort128b132b;
  S status = S::Ok;
  if (c.frl != nullptr) {
    status = enable_frl(c);
  } else if (hpo) {
    status = enable_hpo_dp(c);
  } else {
    AmdDisplayDigMode mode;
    if (!dig_mode(signal, &mode)) [[unlikely]] return S::BadArgument;
    status = link_encoder_.set_back_end(c.link.dig, mode, c.link.hpd, 1u << c.link.stream_encoder);
    if (status == S::Ok && is_dp(signal)) status = link_encoder_.configure_dp(c.link.dig, c.link.panel_mode, c.link.lanes);
    if (status == S::Ok) status = link_encoder_.set_enabled(c.link.dig, true);
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (c.frl != nullptr) return enable_dsc(c);   // the FRL PHY, training and stream encoder are done
  // AtomBios.md 12.10: eDP panel power on, then the transmitter, then DP training.
  const AmdVbiosTransmitter phy = transmitter(c);
  if (signal == Sig::Edp && !vbios_.transmitter_control(phy, AmdVbiosTransmitterAction::PanelPowerOn)) [[unlikely]] return S::Failed;
  if (!vbios_.transmitter_control(phy, AmdVbiosTransmitterAction::Enable)) [[unlikely]] return S::Failed;
  if (is_dp(signal)) {
    status = hooks.train_link();
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 12.9: the stream encoder.
  if (hpo) {
    status = hpo_stream_.enable(c.link.stream_encoder, c.link.dig);
    if (status != S::Ok) [[unlikely]] return status;
    AmdDisplayHpoPixelFormat format;
    format.encoding = c.link.dp.encoding;
    format.bpc = c.link.dp.bpc;
    format.dsc = c.dsc != nullptr;
    status = hpo_stream_.set_pixel_format(c.link.stream_encoder, format, false);
    if (status != S::Ok) [[unlikely]] return status;
    AmdDisplayDpStreamAttributes attributes = c.link.dp;
    attributes.timing = c.timing;
    uint8_t misc0 = 0, misc1 = 0;
    status = amd_display_hpo_misc(attributes, &misc0, &misc1);
    if (status != S::Ok) [[unlikely]] return status;
    AmdDisplayHpoMsa msa;
    status = amd_display_hpo_msa(c.timing, uint64_t(c.pixel_clock_100hz) * 100, misc0, misc1, &msa);
    if (status != S::Ok) [[unlikely]] return status;
    status = hpo_stream_.set_msa(c.link.stream_encoder, msa);
    if (status != S::Ok) [[unlikely]] return status;
    const uint32_t h_blank = c.timing.h_total - c.timing.h_active - c.timing.h_border_left - c.timing.h_border_right;
    const uint64_t stream_kbps = uint64_t(c.pixel_clock_100hz) / 10 * c.link.dp.bpc * 3;
    uint32_t width = 0;
    status = amd_display_hpo_hblank_width(h_blank, c.pixel_clock_100hz / 10, stream_kbps, &width);
    if (status == S::Ok) status = hpo_stream_.set_hblank_width(c.link.stream_encoder, width);
  } else if (is_dp(signal)) {
    AmdDisplayDpStreamAttributes attributes = c.link.dp;
    attributes.timing = c.timing;
    status = stream_encoder_.set_dp_attributes(c.link.stream_encoder, attributes, c.opp_count);
  } else if (signal == Sig::Hdmi) {
    status = stream_encoder_.hdmi_setup(c.link.stream_encoder, c.link.hdmi);
  } else {
    status = stream_encoder_.dvi_setup(c.link.stream_encoder);
  }
  if (status != S::Ok) [[unlikely]] return status;
  return enable_dsc(c);
}

AmdDisplayStatus AmdDisplayStream::enable_dsc(const AmdDisplayStreamConfig& c) {
  // 12.6: DSC, and the OTG's DSC fields.
  if (c.dsc == nullptr) return S::Ok;
  const S status = dsc_.enable(c.dsc->dsc, c.opps[0], c.dsc->stream, c.dsc->rate_control);
  if (status != S::Ok) [[unlikely]] return status;
  return otg_.set_dsc(c.otg, c.dsc->otg_mode, c.dsc->bytes_per_pixel_u3_28, c.dsc->slice_width);
}

AmdDisplayStatus AmdDisplayStream::connect_planes(const AmdDisplayStreamConfig& c) {
  S status = otg_.lock(c.otg);
  if (status != S::Ok) [[unlikely]] return status;
  for (const AmdDisplayStreamPlane& plane : c.planes) {
    const uint32_t pipe = plane.pipe;
    status = hubp_.set_clock(pipe, true);
    if (status == S::Ok) status = dpp_.set_clock(pipe, true);
    if (status == S::Ok && plane.dppclk_khz != 0) status = from_clock(clocks_.set_dpp_dto(pipe, plane.dppclk_khz, plane.dppclk_reference_khz));
    if (status == S::Ok) status = dpp_.power_memories(pipe, true);
    if (status == S::Ok) status = hubp_.program(pipe, c.otg, plane.surface);
    if (status == S::Ok) status = dpp_.set_format(pipe, plane.surface.format, plane.zero_fill_expansion, plane.alpha);
    if (status == S::Ok) status = dpp_.set_scaler(pipe, plane.scaler);
    if (status == S::Ok) status = mpc_.insert(pipe, pipe, c.opps[plane.opp_index], c.otg, kAmdMpcNone);
    if (status == S::Ok) status = mpc_.set_blend(pipe, plane.blend);
    if (status == S::Ok) status = hubp_.flip(pipe, plane.address, false);
    if (status == S::Ok) status = hubp_.unblank(pipe);
    if (status != S::Ok) [[unlikely]] {
      (void)otg_.unlock(c.otg);   // the failure is the one reported; the lock must not stay taken
      return status;
    }
  }
  return otg_.unlock(c.otg);
}

AmdDisplayStatus AmdDisplayStream::unblank(const AmdDisplayStreamConfig& c) {
  for (uint32_t i = 0; i < c.opp_count; ++i) {
    const S status = opp_.set_video(c.opps[i]);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (c.frl != nullptr) return frl_stream_.unblank();
  if (c.clock_signal == CS::DisplayPort128b132b) return hpo_stream_.unblank(c.link.stream_encoder, c.otg, false);
  if (!is_dp(c.timing.signal)) return S::Ok;   // TMDS has no stream blank of its own (12.9.2 is DP)
  AmdDisplayDpUnblank p;
  p.pixel_clock_khz = c.pixel_clock_100hz / 10;
  p.link_rate_code = c.link.link_rate_code;
  p.ycbcr420 = c.timing.encoding == AmdDisplayPixelEncoding::YCbCr420;
  p.two_pixels_per_container = c.timing.two_pixels_per_clock && !p.ycbcr420;
  p.opp_count = c.opp_count;
  return stream_encoder_.dp_unblank(c.link.stream_encoder, p);
}

AmdDisplayStatus AmdDisplayStream::blank_encoder(const AmdDisplayStreamConfig& c) {
  if (c.frl != nullptr) return frl_stream_.blank();
  if (c.clock_signal == CS::DisplayPort128b132b) return hpo_stream_.blank(c.link.stream_encoder);
  if (is_dp(c.timing.signal)) return stream_encoder_.dp_blank(c.link.stream_encoder);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayStream::light(const AmdDisplayStreamConfig& c, IAmdDisplayStreamHooks& hooks) {
  S status = validate(c);
  if (status != S::Ok) [[unlikely]] return status;
  // 1.
  status = hooks.raise_clocks();
  if (status != S::Ok) [[unlikely]] return status;
  // 2. DCN 3.2+.
  if (uint8_t(group_) >= uint8_t(G::Dcn32)) {
    status = pixel_clock_.set_pixel_rate_divider(c.otg, c.pixel_rate_k1, c.pixel_rate_k2);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 3.
  if (c.opp_count > 1) {
    const uint32_t width = c.timing.h_active + c.timing.h_border_left + c.timing.h_border_right;
    const uint32_t segment = width / c.opp_count;
    status = otg_.set_odm(c.otg, ArrayView<const uint8_t>(c.opps, c.opp_count), c.timing.h_active, segment, width - segment * (c.opp_count - 1u));
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 4 to 6.
  status = otg_.enable_clocks(c.otg);
  if (status == S::Ok) status = program_pixel_clock(c);
  if (status == S::Ok) status = otg_.program_timing(c.otg, c.timing, c.sync);
  if (status != S::Ok) [[unlikely]] return status;
  // 7.
  const AmdDisplayTiming& t = c.timing;
  const uint32_t h_blank = t.h_total - t.h_active - t.h_border_left - t.h_border_right;
  for (uint32_t i = 0; i < c.opp_count; ++i) {
    status = mpc_.set_output_rate(c.opps[i], t.two_pixels_per_clock || t.interlaced, h_blank, c.opp_count);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 8, 9.
  status = program_opps(c);
  if (status == S::Ok) status = blank_opps(c);
  if (status != S::Ok) [[unlikely]] return status;
  // 10: the OPP source is routed here without ODM (set_odm already did it with ODM).
  status = otg_.enable(c.otg, c.opp_count == 1 ? c.opps[0] : 0xFFu);
  if (status != S::Ok) [[unlikely]] return status;
  time_.delay_us(amd_display_frame_us(t, c.pixel_clock_100hz));
  // 11.
  if (c.drr) {
    status = otg_.set_drr(c.otg, c.drr_range);
    if (status != S::Ok) [[unlikely]] return status;
  }
  const uint32_t events = c.static_screen_events | (c.drr ? kDrrStaticEvent : 0u);
  if (events != 0) {
    status = otg_.set_static_screen(c.otg, events, c.static_screen_frames);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 12 to 15.
  status = enable_link(c, hooks);
  if (status == S::Ok) status = connect_planes(c);
  if (status == S::Ok) status = unblank(c);
  if (status != S::Ok) [[unlikely]] return status;
  return hooks.lower_clocks();
}

AmdDisplayStatus AmdDisplayStream::put_out(const AmdDisplayStreamConfig& c) {
  S status = validate(c);
  if (status != S::Ok) [[unlikely]] return status;
  // Blank.
  status = blank_opps(c);
  if (status == S::Ok) status = blank_encoder(c);
  if (status != S::Ok) [[unlikely]] return status;
  // OTG off.
  status = otg_.disable(c.otg);
  if (status != S::Ok) [[unlikely]] return status;
  // PHY off, then the eDP panel.
  const AmdVbiosTransmitter phy = transmitter(c);
  if (c.frl != nullptr) {
    status = disable_frl(c);
  } else if (!vbios_.transmitter_control(phy, AmdVbiosTransmitterAction::Disable)) [[unlikely]] {
    return S::Failed;
  } else if (c.clock_signal == CS::DisplayPort128b132b) {
    status = hpo_stream_.disable(c.link.stream_encoder);
    if (status == S::Ok) status = hpo_link_.disable(c.link.dig);
    AmdDisplayHpoStreamClocks clocks;
    clocks.otg = c.otg;
    clocks.stream_encoder = c.link.stream_encoder;
    clocks.phy = c.link.transmitter;
    clocks.dtbclk = c.dtbclk;
    if (status == S::Ok) status = amd_display_hpo_disable_stream_clocks(pixel_clock_, registers_, identity_, clocks);
    if (status == S::Ok) status = amd_display_set_otg_output(registers_, identity_.version, c.otg, AmdDisplayOtgOutput::Dio);
  } else {
    status = link_encoder_.set_enabled(c.link.dig, false);
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (c.timing.signal == Sig::Edp && !vbios_.transmitter_control(phy, AmdVbiosTransmitterAction::PanelPowerOff)) [[unlikely]] return S::Failed;
  // Planes: out of the tree, HUBP blanked, idle, clocks off, gated.
  for (const AmdDisplayStreamPlane& plane : c.planes) {
    const uint32_t pipe = plane.pipe;
    status = mpc_.remove(pipe, c.opps[plane.opp_index]);
    if (status == S::Ok) status = hubp_.blank(pipe);
    if (status == S::Ok && registers_.has(AmdDisplayReg::MpccStatus, pipe)) status = mpc_.wait_idle(pipe);
    if (status == S::Ok) status = hubp_.set_clock(pipe, false);
    if (status == S::Ok) status = dpp_.set_clock(pipe, false);
    if (status == S::Ok) status = gate(clocks_, identity_.version, PgBlock::Dpp, pipe);
    if (status == S::Ok) status = gate(clocks_, identity_.version, PgBlock::Hubp, pipe);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (c.dsc != nullptr) {
    status = dsc_.disable(c.dsc->dsc);
    if (status == S::Ok) status = otg_.set_dsc(c.otg, 0, 0, 0);
    if (status == S::Ok) status = gate(clocks_, identity_.version, PgBlock::Dsc, c.dsc->dsc);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // The OTG, OPP and pixel clocks.
  status = otg_.disable_clocks(c.otg);
  if (status != S::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < c.opp_count; ++i) {
    status = opp_.set_pipe_clock(c.opps[i], false);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // The DP DTO this unit programmed (DCN 3.0 and later; before, the VBIOS owns the source).
  if (amd_dcn_at_least_30(group_) && (is_dp(c.timing.signal) || c.clock_signal == CS::DisplayPort128b132b)) return pixel_clock_.disable_dp_dto(c.otg);
  return S::Ok;
}

}  // namespace hardware::amd_display
