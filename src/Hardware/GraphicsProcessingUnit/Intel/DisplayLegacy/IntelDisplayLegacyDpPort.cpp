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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"

namespace hardware::intel_display_legacy {

namespace {

[[nodiscard]] bool pattern_in_cpt_field(DpPortLayout layout) { return layout == DpPortLayout::Cpt || layout == DpPortLayout::IvbPortA; }
[[nodiscard]] bool is_port_a(DpPortLayout layout) {
  return layout == DpPortLayout::IlkPortA || layout == DpPortLayout::SnbPortA || layout == DpPortLayout::IvbPortA;
}
[[nodiscard]] bool combined_code(DpPortLayout layout) { return layout == DpPortLayout::SnbPortA || layout == DpPortLayout::IvbPortA; }
[[nodiscard]] bool phy_levels(DpPortLayout layout) { return layout == DpPortLayout::Vlv || layout == DpPortLayout::Chv; }
[[nodiscard]] bool valid_lanes(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

constexpr driver::RegisterField kCombinedDrive{22, 6};   // EDP_LINK_TRAIN_VOL_EMP_MASK_SNB_B / _IVB (27:22)

// The layouts of the PCH ports B to D by south display.
Optional<DpPortLayout> pch_port_layout(Pch pch) {
  if (pch == Pch::IbexPeak) return DpPortLayout::Ibx;
  if (pch == Pch::CougarPoint) return DpPortLayout::Cpt;
  return {};
}

// The pipe select bits of a layout (0 for Cougar Point ports B to D, which have none). False for a pipe the field cannot hold.
bool pipe_select(DpPortLayout layout, uint8_t pipe, uint32_t* bits) {
  switch (layout) {
    case DpPortLayout::Cpt: *bits = 0; return true;
    case DpPortLayout::IvbPortA:
      if (pipe > 2) [[unlikely]] return false;
      *bits = reg::kDpPipeSelMaskIvb.place(pipe);
      return true;
    case DpPortLayout::Chv:
      if (pipe > 2) [[unlikely]] return false;
      *bits = reg::kDpPipeSelMaskChv.place(pipe);
      return true;
    default:
      if (pipe > 1) [[unlikely]] return false;
      *bits = pipe == 1 ? reg::kDpPipeSelMask : 0u;
      return true;
  }
}

// The lane field of DISPLAY_PHY_CONTROL's power-down override for (phy, channel) and its enable bit (section 7.7).
[[nodiscard]] constexpr uint32_t override_enable_bit(uint8_t phy, uint8_t channel) { return 1u << (2u * phy + channel + 27u); }
[[nodiscard]] constexpr uint8_t override_mask(uint32_t control, uint8_t phy, uint8_t channel) {
  return static_cast<uint8_t>((control >> (8u * phy + 4u * channel + 11u)) & 0xFu);
}

[[nodiscard]] bool has_frame_counter(Platform platform) {
  return is_g4x(platform) || display_generation(platform) >= 5 || is_vlv_or_chv(platform);
}

}  // namespace

Optional<DpPortLayout> dp_port_layout(const Chip& chip, uint8_t port) {
  if (port > kPortD) [[unlikely]] return {};
  switch (chip.platform) {
    case Platform::G45:
    case Platform::GM45:
      if (port == kPortA) return {};
      return DpPortLayout::G4x;
    case Platform::Ironlake:
      if (port == kPortA) return DpPortLayout::IlkPortA;
      return pch_port_layout(chip.pch);
    case Platform::SandyBridge:
      if (port == kPortA) return DpPortLayout::SnbPortA;
      return pch_port_layout(chip.pch);
    case Platform::IvyBridge:
      if (port == kPortA) return DpPortLayout::IvbPortA;
      return pch_port_layout(chip.pch);
    case Platform::Valleyview:
      if (port == kPortB || port == kPortC) return DpPortLayout::Vlv;
      return {};
    case Platform::Cherryview:
      if (port != kPortA) return DpPortLayout::Chv;
      return {};
    default: return {};
  }
}

Optional<reg::Reg> dp_port_register(const Chip& chip, uint8_t port) {
  const Optional<DpPortLayout> layout = dp_port_layout(chip, port);
  if (!layout) [[unlikely]] return {};
  switch (*layout) {
    case DpPortLayout::G4x: return port == kPortB ? reg::kDpB : port == kPortC ? reg::kDpC : reg::kDpD;
    case DpPortLayout::Ibx:
    case DpPortLayout::Cpt: return port == kPortB ? reg::kPchDpB : port == kPortC ? reg::kPchDpC : reg::kPchDpD;
    case DpPortLayout::IlkPortA:
    case DpPortLayout::SnbPortA:
    case DpPortLayout::IvbPortA: return reg::kDpA;
    case DpPortLayout::Vlv:
    case DpPortLayout::Chv: return port == kPortB ? reg::kVlvDpB : port == kPortC ? reg::kVlvDpC : reg::kChvDpD;
  }
  return {};
}

DpDriveLimits dp_drive_limits(DpPortLayout layout) {
  const bool high = layout == DpPortLayout::Ibx || layout == DpPortLayout::Cpt || phy_levels(layout);
  return high ? DpDriveLimits{3, 3} : DpDriveLimits{2, 2};
}

DpDrive clamp_dp_drive(DpPortLayout layout, uint8_t lane_set) {
  const DpDriveLimits limits = dp_drive_limits(layout);
  uint8_t pre = static_cast<uint8_t>((lane_set & Dpcd::kTrainPreEmphasisMask) >> Dpcd::kTrainPreEmphasisShift);
  uint8_t swing = static_cast<uint8_t>(lane_set & Dpcd::kTrainVoltageMask);
  pre = pre > limits.max_pre_emphasis ? limits.max_pre_emphasis : pre;
  const uint8_t swing_max = static_cast<uint8_t>(3 - pre) < limits.max_swing ? static_cast<uint8_t>(3 - pre) : limits.max_swing;
  swing = swing > swing_max ? swing_max : swing;
  return DpDrive{swing, pre};
}

uint32_t snb_port_a_code(const DpDrive& d) {
  const uint32_t key = uint32_t{d.swing} << 4 | d.pre_emphasis;
  switch (key) {
    case 0x00: case 0x10: return 0x00;   // 400-600 mV, 0 dB
    case 0x01: return 0x01;              // 400 mV, 3.5 dB
    case 0x02: case 0x12: return 0x3A;   // 400-600 mV, 6 dB
    case 0x11: case 0x21: return 0x39;   // 600-800 mV, 3.5 dB
    case 0x20: case 0x30: return 0x38;   // 800-1200 mV, 0 dB
    default: return 0x00;
  }
}

uint32_t ivb_port_a_code(const DpDrive& d) {
  const uint32_t key = uint32_t{d.swing} << 4 | d.pre_emphasis;
  switch (key) {
    case 0x00: return 0x24;
    case 0x01: return 0x2A;
    case 0x02: return 0x2F;
    case 0x10: return 0x30;
    case 0x11: return 0x36;
    case 0x12: return 0x2F;
    case 0x20: return 0x38;
    case 0x21: return 0x3E;
    default: return 0x00;   // 500 mV, 0 dB
  }
}

uint32_t dp_drive_bits(DpPortLayout layout, const DpDrive& drive) {
  if (phy_levels(layout)) return 0;
  if (layout == DpPortLayout::SnbPortA) return kCombinedDrive.place(snb_port_a_code(drive));
  if (layout == DpPortLayout::IvbPortA) return kCombinedDrive.place(ivb_port_a_code(drive));
  return reg::kDpVoltageMask.place(drive.swing) | reg::kDpPreEmphasisMask.place(drive.pre_emphasis);
}

uint32_t dp_drive_mask(DpPortLayout layout) {
  if (phy_levels(layout)) return 0;
  if (combined_code(layout)) return kCombinedDrive.mask();
  return reg::kDpVoltageMask.mask() | reg::kDpPreEmphasisMask.mask();
}

uint32_t dp_pattern_bits(DpPortLayout layout, DpTrainPattern pattern) {
  const uint32_t code = static_cast<uint32_t>(pattern);   // 0 pattern 1, 1 pattern 2, 2 idle, 3 normal in both fields
  return pattern_in_cpt_field(layout) ? reg::kDpLinkTrainMaskCpt.place(code) : reg::kDpLinkTrainMask.place(code);
}

uint32_t dp_pattern_mask(DpPortLayout layout) {
  return pattern_in_cpt_field(layout) ? reg::kDpLinkTrainMaskCpt.mask() : reg::kDpLinkTrainMask.mask();
}

Optional<uint32_t> dp_port_value(DpPortLayout layout, uint32_t current, const DpPortSettings& s) {
  if (!valid_lanes(s.lanes)) [[unlikely]] return {};
  uint32_t pipe_bits = 0;
  if (!pipe_select(layout, s.pipe, &pipe_bits)) [[unlikely]] return {};
  uint32_t keep = reg::kDpDetected;
  if (is_port_a(layout)) keep |= reg::kEdpPllFreqMask.mask() | reg::kEdpPllEnable;
  uint32_t v = (current & keep) | reg::kDpPortWidthMask.place(s.lanes - 1) | (s.audio ? reg::kDpAudioOutputEnable : 0u);
  const uint32_t sync = (s.hsync_high ? reg::kDpSyncHsHigh : 0u) | (s.vsync_high ? reg::kDpSyncVsHigh : 0u);
  const uint32_t framing = s.enhanced_framing ? reg::kDpEnhancedFraming : 0u;
  if (layout == DpPortLayout::IvbPortA) {
    v |= sync | reg::kDpLinkTrainOffCpt | framing | pipe_bits;
  } else if (layout == DpPortLayout::Cpt) {
    v |= reg::kDpLinkTrainOffCpt;
  } else {
    const bool range_bit = layout == DpPortLayout::G4x || phy_levels(layout);
    v |= (range_bit && s.limited_range ? reg::kDpColorRange16235 : 0u) | sync | reg::kDpLinkTrainOff | framing | pipe_bits;
  }
  return v;
}

Optional<uint32_t> cpt_trans_dp_ctl(uint8_t port, uint32_t bpc, bool enhanced_framing, bool hsync_high, bool vsync_high) {
  if (port < kPortB || port > kPortD) [[unlikely]] return {};
  uint32_t bpc_bits = 0;
  switch (bpc) {
    case 8: bpc_bits = reg::kTransDpBpc8; break;
    case 10: bpc_bits = reg::kTransDpBpc10; break;
    case 6: bpc_bits = reg::kTransDpBpc6; break;
    case 12: bpc_bits = reg::kTransDpBpc12; break;
    default: return {};
  }
  return reg::kTransDpOutputEnable | reg::kTransDpPortSelMask.place(port - kPortB) | bpc_bits |
         (enhanced_framing ? reg::kTransDpEnhFraming : 0u) | (hsync_high ? reg::kTransDpHsyncActiveHigh : 0u) |
         (vsync_high ? reg::kTransDpVsyncActiveHigh : 0u);
}

DisplayStatus cpt_trans_dp_enable(const DisplayIo& io, uint8_t pipe, uint32_t value) {
  if (io.chip().pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kTransDpCtl, value, pipe);
  return DisplayStatus::Ok;
}

DisplayStatus cpt_trans_dp_disable(const DisplayIo& io, uint8_t pipe) {
  if (io.chip().pch != Pch::CougarPoint) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Port none, output off; the other fields are kept.
  io.modify(reg::kTransDpCtl, reg::kTransDpOutputEnable | reg::kTransDpPortSelMask.mask(), reg::kTransDpPortSelNone, pipe);
  return DisplayStatus::Ok;
}

// --- vblank

DisplayStatus wait_vblank_if_active(const DisplayIo& io, uint8_t pipe) {
  if (!has_frame_counter(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if ((io.read(reg::kTransconf, pipe) & reg::kTransconfStateEnable) == 0) return DisplayStatus::Ok;
  const uint32_t start = io.read(reg::kPipeFrmcountG4x, pipe);
  const uint64_t deadline = io.time().now_us() + kVblankWaitTimeoutUs;
  while (io.read(reg::kPipeFrmcountG4x, pipe) == start) {
    if (io.time().now_us() >= deadline) [[unlikely]] return DisplayStatus::Timeout;
    io.delay_us(100);
  }
  return DisplayStatus::Ok;
}

// --- eDP PLL

bool edp_pll_enabled(const DisplayIo& io) { return (io.read(reg::kDpA) & reg::kEdpPllEnable) != 0; }

DisplayStatus edp_pll_enable(const DisplayIo& io, uint8_t pipe, uint32_t link_khz) {
  const Platform p = io.platform();
  if (p != Platform::Ironlake && p != Platform::SandyBridge && p != Platform::IvyBridge) [[unlikely]] return DisplayStatus::WrongPlatform;
  if ((link_khz != 162000 && link_khz != 270000) || pipe >= io.map().pipes()) [[unlikely]] return DisplayStatus::InvalidArgument;
  uint32_t v = io.read(reg::kDpA);
  if ((v & reg::kDpPortEn) != 0 || (io.read(reg::kTransconf, pipe) & reg::kTransconfEnable) != 0) [[unlikely]] return DisplayStatus::WrongState;
  v = (v & ~reg::kEdpPllFreqMask.mask()) | (link_khz == 162000 ? reg::kEdpPllFreq162MHZ : reg::kEdpPllFreq270MHZ);
  io.write(reg::kDpA, v);
  io.post(reg::kDpA);
  io.delay_us(kEdpPllFrequencyDelayUs);
  // Ironlake hardware workaround: a vblank on the other pipe before the PLL starts.
  if (p == Platform::Ironlake) {
    if (const DisplayStatus s = wait_vblank_if_active(io, static_cast<uint8_t>(pipe ^ 1u)); s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  v |= reg::kEdpPllEnable;
  io.write(reg::kDpA, v);
  io.post(reg::kDpA);
  io.delay_us(kEdpPllEnableDelayUs);
  return DisplayStatus::Ok;
}

DisplayStatus edp_pll_disable(const DisplayIo& io) {
  const Platform p = io.platform();
  if (p != Platform::Ironlake && p != Platform::SandyBridge && p != Platform::IvyBridge) [[unlikely]] return DisplayStatus::WrongPlatform;
  io.write(reg::kDpA, io.read(reg::kDpA) & ~reg::kEdpPllEnable);
  io.post(reg::kDpA);
  io.delay_us(kEdpPllEnableDelayUs);
  return DisplayStatus::Ok;
}

// --- Valleyview/Cherryview PPS

Optional<uint8_t> VlvPpsAllocator::acquire(uint8_t port) {
  if (port != kPortB && port != kPortC) [[unlikely]] return {};
  for (uint8_t i = 0; i < 2; ++i) {
    if (owner_[i] == static_cast<int8_t>(port)) return i;
  }
  for (uint8_t i = 0; i < 2; ++i) {
    if (owner_[i] < 0) {
      owner_[i] = static_cast<int8_t>(port);
      return i;
    }
  }
  return {};
}

void VlvPpsAllocator::release(uint8_t port) {
  for (int8_t& owner : owner_) {
    if (owner == static_cast<int8_t>(port)) owner = -1;
  }
}

Optional<uint8_t> VlvPpsAllocator::instance_of(uint8_t port) const {
  for (uint8_t i = 0; i < 2; ++i) {
    if (owner_[i] == static_cast<int8_t>(port)) return i;
  }
  return {};
}

DisplayStatus vlv_pps_kick(const DisplayIo& io, uint8_t port, uint8_t pps_pipe, ChvPhyControl* control, ChvDpllMdShadow* shadow) {
  const Platform platform = io.platform();
  if (!is_vlv_or_chv(platform)) [[unlikely]] return DisplayStatus::WrongPlatform;
  const bool chv = platform == Platform::Cherryview;
  if ((port != kPortB && port != kPortC) || pps_pipe > 1 || (chv && (!control || !shadow))) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Optional<reg::Reg> port_reg = dp_port_register(io.chip(), port);
  if (!port_reg) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint32_t current = io.read(*port_reg);
  if ((current & reg::kDpPortEn) != 0) [[unlikely]] return DisplayStatus::WrongState;

  // The pipe's DPLL must run while the sequencer latches the port.
  const bool pll_running = (io.read(reg::kDpll, pps_pipe) & reg::kDpllVcoEnable) != 0;
  bool temporary = false, cl2 = false;
  if (!pll_running) {
    const Optional<PllDividers> dividers = dp_fixed_pll(platform, 162000, pll_reference_khz(platform));
    DpllConfig config;
    config.output = PllOutput::DisplayPort;
    config.pipe = pps_pipe;
    const Optional<DpllRegisters> values = dividers ? encode_dpll(io.chip(), *dividers, config) : Optional<DpllRegisters>{};
    if (!values) [[unlikely]] return DisplayStatus::InvalidArgument;
    if (chv && pps_pipe == kPipeB && (control->value() & override_enable_bit(0, 1)) == 0) {
      control->override_lanes(0, 1, override_mask(control->value(), 0, 1));
      control->write(io);
      cl2 = true;
    }
    const DisplayStatus started = chv ? chv_pll_enable(io, pps_pipe, *dividers, values->dpll_md, *shadow)
                                      : vlv_pll_enable(io, pps_pipe, *dividers, PllOutput::DisplayPort, 162000, values->dpll_md);
    if (started != DisplayStatus::Ok) [[unlikely]] {
      if (cl2) {
        control->release_lanes(0, 1);
        control->write(io);
      }
      return started;
    }
    temporary = true;
  }

  const uint32_t pipe_bits = chv ? reg::kDpPipeSelMaskChv.place(pps_pipe) : (pps_pipe == 1 ? reg::kDpPipeSelMask : 0u);
  const uint32_t value = (current & reg::kDpDetected) | reg::kDpPortWidthMask.place(0) | reg::kDpLinkTrainPat1 | pipe_bits;
  io.write(*port_reg, value);
  io.post(*port_reg);
  io.write(*port_reg, value | reg::kDpPortEn);
  io.post(*port_reg);
  io.write(*port_reg, value);
  io.post(*port_reg);

  DisplayStatus result = DisplayStatus::Ok;
  if (temporary) result = chv ? chv_pll_disable(io, pps_pipe) : vlv_pll_disable(io, pps_pipe);
  if (cl2) {
    control->release_lanes(0, 1);
    control->write(io);
  }
  return result;
}

// --- fallback

Optional<DpLinkConfig> dp_fallback_link(const DpLinkConfig& failed, const Dpcd::Capabilities& caps, uint32_t max_rate_khz,
                                        uint32_t pixel_clock_khz, uint32_t bits_per_pixel) {
  static constexpr uint32_t kRates[] = {540000, 270000, 162000};   // highest first
  if (bits_per_pixel == 0 || !valid_lanes(failed.lanes)) [[unlikely]] return {};
  const uint32_t sink_max = caps.max_link_rate_khz();
  const uint32_t top = sink_max < max_rate_khz ? sink_max : max_rate_khz;
  auto carries = [&](uint32_t lanes, uint32_t rate) { return uint64_t{lanes} * rate * 8 / bits_per_pixel >= pixel_clock_khz; };
  for (uint32_t rate : kRates) {
    if (rate < failed.rate_khz && rate <= top && carries(failed.lanes, rate)) {
      DpLinkConfig c;
      c.lanes = failed.lanes;
      c.rate_khz = rate;
      return c;
    }
  }
  if (failed.lanes > 1) {
    for (uint32_t rate : kRates) {
      if (rate > top) continue;
      if (!carries(failed.lanes / 2, rate)) return {};
      DpLinkConfig c;
      c.lanes = failed.lanes / 2;
      c.rate_khz = rate;
      return c;
    }
  }
  return {};
}

// --- the port

IntelDisplayLegacyDpPort::IntelDisplayLegacyDpPort(const DisplayIo& io, uint8_t port) : io_(io), port_(port) {
  const Optional<DpPortLayout> layout = dp_port_layout(io.chip(), port);
  const Optional<reg::Reg> r = dp_port_register(io.chip(), port);
  if (layout && r) {
    exists_ = true;
    layout_ = *layout;
    reg_ = *r;
  }
}

bool IntelDisplayLegacyDpPort::detected() const { return exists_ && (io_.read(reg_) & reg::kDpDetected) != 0; }
bool IntelDisplayLegacyDpPort::enabled() const { return exists_ && (io_.read(reg_) & reg::kDpPortEn) != 0; }

DisplayStatus IntelDisplayLegacyDpPort::prepare(const DpPortSettings& settings) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  const Optional<uint32_t> v = dp_port_value(layout_, io_.read(reg_), settings);
  if (!v) [[unlikely]] return DisplayStatus::InvalidArgument;
  value_ = *v;
  settings_ = settings;
  prepared_ = true;
  drive_ = DpDrive{};
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyDpPort::write_value() { io_.write(reg_, value_); }

DisplayStatus IntelDisplayLegacyDpPort::wait_lanes() {
  if (!phy_levels(layout_)) return DisplayStatus::Ok;
  const uint8_t expected = layout_ == DpPortLayout::Chv ? dpio_unused_lanes(settings_.lanes) : 0u;
  return vlv_wait_lanes_ready(io_, port_, expected);
}

void IntelDisplayLegacyDpPort::turn_off(const DpPanel& panel) {
  value_ &= ~reg::kDpPortEn;
  write_value();
  io_.post(reg_);
  if (panel.pps) (void)panel.pps->power_off();   // best effort: the error that led here is the one reported
}

DisplayStatus IntelDisplayLegacyDpPort::enable(IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link, const DpPanel& panel,
                                               DpLinkTrainer::Outcome* outcome) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!prepared_) [[unlikely]] return DisplayStatus::WrongState;
  if (link.lanes != settings_.lanes || (link.rate_khz != 162000 && link.rate_khz != 270000)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (is_port_a(layout_)) {
    const uint32_t now = io_.read(reg_);
    const uint32_t want = link.rate_khz == 162000 ? reg::kEdpPllFreq162MHZ : reg::kEdpPllFreq270MHZ;
    if ((now & reg::kEdpPllEnable) == 0 || (now & reg::kEdpPllFreqMask.mask()) != want) [[unlikely]] return DisplayStatus::WrongState;
  }
  // 1. Pattern 1 with level 0/0, written without and then with DP_PORT_EN.
  value_ = (value_ & ~(dp_pattern_mask(layout_) | dp_drive_mask(layout_) | reg::kDpPortEn)) | dp_pattern_bits(layout_, DpTrainPattern::Pattern1) |
           dp_drive_bits(layout_, DpDrive{});
  write_value();
  value_ |= reg::kDpPortEn;
  write_value();
  io_.post(reg_);
  // 2. eDP: VDD on, panel on, VDD off.
  if (panel.pps) {
    panel.pps->vdd_enable();
    const DisplayStatus on = panel.pps->power_on();
    panel.pps->vdd_disable();
    if (on != DisplayStatus::Ok) [[unlikely]] {
      turn_off(panel);
      return on;
    }
  }
  // 3. Valleyview/Cherryview: the lanes report ready.
  if (const DisplayStatus ready = wait_lanes(); ready != DisplayStatus::Ok) [[unlikely]] {
    turn_off(panel);
    return ready;
  }
  // 4. SET_POWER D0 and training (both in the trainer), ending with the normal pattern. Pattern 3 is a DDI feature (section 12.7).
  Dpcd::Capabilities source_caps = caps;
  source_caps.tps3 = false;
  const DpLinkTrainer::Outcome trained = DpLinkTrainer::train(aux, *this, source_caps, link.bandwidth_code(), link.lanes, link.rate_index);
  if (outcome) *outcome = trained;
  if (!trained.trained()) [[unlikely]] {
    turn_off(panel);
    return DisplayStatus::LinkFailed;
  }
  // 5. Backlight on.
  if (panel.pps) panel.pps->backlight_enable();
  if (panel.backlight) {
    if (const DisplayStatus s = panel.backlight->enable(panel.level); s != DisplayStatus::Ok) [[unlikely]] return s;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDpPort::disable(IDpcdAux* aux, const DpPanel& panel, bool* sink_powered_down) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (panel.backlight) panel.backlight->disable();
  if (panel.pps) {
    panel.pps->backlight_disable();
    panel.pps->vdd_enable();
  }
  bool told = false;
  if (aux) {
    const uint8_t d3 = Dpcd::kPowerD3;
    told = aux->dpcd_write(Dpcd::kSetPower, ConstByteView(&d3, 1));
  }
  if (sink_powered_down) *sink_powered_down = told;
  return panel.pps ? panel.pps->power_off() : DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDpPort::post_disable(const DpPanel& panel) {
  if (!exists_) [[unlikely]] return DisplayStatus::WrongPlatform;
  value_ = io_.read(reg_) & ~reg::kDpPortEn;
  write_value();
  io_.post(reg_);
  DisplayStatus result = DisplayStatus::Ok;
  // Ibex Peak: a port left selecting pipe B blocks the matching HDMI port on transcoder A until it was enabled on pipe A once.
  if (layout_ == DpPortLayout::Ibx && (value_ & reg::kDpPipeSelMask) != 0) {
    value_ = (value_ & ~(reg::kDpPipeSelMask | dp_pattern_mask(layout_))) | dp_pattern_bits(layout_, DpTrainPattern::Pattern1) | reg::kDpPortEn;
    write_value();
    io_.post(reg_);
    value_ &= ~reg::kDpPortEn;
    write_value();
    io_.post(reg_);
    result = wait_vblank_if_active(io_, kPipeA);
  }
  if (panel.pps) io_.delay_us(uint64_t{panel.pps->delays().power_down} * 100);
  if (is_port_a(layout_)) {
    const DisplayStatus s = edp_pll_disable(io_);
    if (result == DisplayStatus::Ok) result = s;
  }
  if (layout_ == DpPortLayout::Chv && prepared_) {
    const DisplayStatus s = chv_data_lane_soft_reset(io_, port_, settings_.lanes, true);
    if (result == DisplayStatus::Ok) result = s;
  }
  // Valleyview: the PHY lanes back to reset (section 12.21 "On disable").
  if (layout_ == DpPortLayout::Vlv && prepared_) {
    const DisplayStatus s = vlv_phy_post_disable(io_, port_);
    if (result == DisplayStatus::Ok) result = s;
  }
  return result;
}

// --- IDpSource

bool IntelDisplayLegacyDpPort::start_training() { return exists_ && (value_ & reg::kDpPortEn) != 0; }

bool IntelDisplayLegacyDpPort::set_pattern(uint8_t pattern) {
  DpTrainPattern p;
  if (pattern == Dpcd::kTrainingPattern1) {
    p = DpTrainPattern::Pattern1;
  } else if (pattern == Dpcd::kTrainingPattern2) {
    p = DpTrainPattern::Pattern2;
  } else [[unlikely]] {
    return false;   // pattern 3 exists on the DDI ports only
  }
  value_ = (value_ & ~dp_pattern_mask(layout_)) | dp_pattern_bits(layout_, p);
  write_value();
  io_.post(reg_);
  return true;
}

bool IntelDisplayLegacyDpPort::complete_training() {
  value_ = (value_ & ~dp_pattern_mask(layout_)) | dp_pattern_bits(layout_, DpTrainPattern::Normal);
  write_value();
  io_.post(reg_);
  return true;
}

bool IntelDisplayLegacyDpPort::set_drive(uint8_t lane_set) {
  drive_ = clamp_dp_drive(layout_, lane_set);
  if (layout_ == DpPortLayout::Vlv) {
    const Optional<VlvSignalLevel> level = vlv_dp_signal_level(drive_.swing, drive_.pre_emphasis);
    return level && vlv_set_signal_level(io_, port_, *level) == DisplayStatus::Ok;
  }
  if (layout_ == DpPortLayout::Chv) {
    const Optional<ChvSignalLevel> level = chv_dp_signal_level(drive_.swing, drive_.pre_emphasis);
    return level && chv_set_signal_level(io_, port_, settings_.lanes, *level) == DisplayStatus::Ok;
  }
  value_ = (value_ & ~dp_drive_mask(layout_)) | dp_drive_bits(layout_, drive_);
  write_value();
  io_.post(reg_);
  return true;
}

}  // namespace hardware::intel_display_legacy
