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

// The output path of AmdPolarisDisplayEngine: lighting one stream on a UNIPHY connector through the VBIOS tables (AtomBios.md 12.8,
// 12.10, 12.11, 15.3) with DisplayCore's clock-source rules (DisplayCore.md 12.7) and DP fallback (12.12).
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPixelClock.hpp"

namespace hardware::amd_polaris {

namespace atomc = amd_atom::legacy;
using amd_atom::AtomConnectorType;
using amd_atom::AtomDpLinkConfig;
using amd_atom::AtomError;
using amd_display::AmdDisplayStatus;
using amd_display::AmdDisplayVersion;
using amd_display::AmdVbiosEncoderMode;
using amd_display::AmdVbiosTransmitterAction;

namespace {

// DisplayCore.md 12.12's fallback order without the 128b/132b rates and HBR3 (DCE drives 8b/10b up to HBR2).
constexpr AtomDpLinkConfig kFallbackOrder[kDpLinkSettings] = {
    {540000, 4}, {540000, 2}, {270000, 4}, {162000, 4}, {540000, 1}, {270000, 2}, {162000, 2}, {270000, 1}, {162000, 1},
};
// The highest rate of a DCE source (HBR2).
constexpr uint32_t kDceMaxLinkRateKhz = 540000;

// AtomBios.md 12.8: lanes x rate (kHz) x 8 / bpp >= the pixel clock (kHz), bpp = 3 x bpc.
bool carries(const AtomDpLinkConfig& link, uint32_t pixel_clock_khz, uint8_t bpc) {
  const uint64_t bpp = bpc == 0 ? 24u : 3u * bpc;
  return uint64_t{link.lanes} * link.rate_khz * 8 >= uint64_t{pixel_clock_khz} * bpp;
}

amd_display::AmdDisplayClockSignal clock_signal(OutputSignal signal) {
  switch (signal) {
    case OutputSignal::DisplayPort: return amd_display::AmdDisplayClockSignal::DisplayPort;
    case OutputSignal::Edp: return amd_display::AmdDisplayClockSignal::Edp;
    case OutputSignal::Dvi:
    case OutputSignal::DviDualLink: return amd_display::AmdDisplayClockSignal::Dvi;
    case OutputSignal::Hdmi: return amd_display::AmdDisplayClockSignal::HdmiTmds;
  }
  return amd_display::AmdDisplayClockSignal::Dvi;
}

constexpr bool is_dp(OutputSignal signal) { return signal == OutputSignal::DisplayPort || signal == OutputSignal::Edp; }

// The VBIOS encoder mode and ATOM_ENCODER_MODE_* of a signal (AtomBios.md 12.10).
AmdVbiosEncoderMode vbios_mode(OutputSignal signal) {
  return is_dp(signal) ? AmdVbiosEncoderMode::DisplayPort : signal == OutputSignal::Hdmi ? AmdVbiosEncoderMode::Hdmi : AmdVbiosEncoderMode::Dvi;
}
uint8_t atom_mode_of(OutputSignal signal) {
  return static_cast<uint8_t>(is_dp(signal) ? atomc::ATOM_ENCODER_MODE_DP
                              : signal == OutputSignal::Hdmi ? atomc::ATOM_ENCODER_MODE_HDMI : atomc::ATOM_ENCODER_MODE_DVI);
}
// The symbol clock of a TMDS transmitter: the TMDS character clock (the pixel clock x bpc / 8 in HDMI deep colour).
uint32_t tmds_symbol_khz(uint32_t pixel_clock_khz, uint8_t bpc) {
  uint32_t tmds = pixel_clock_khz;
  return hdmi_tmds_clock_khz(pixel_clock_khz, bpc, &tmds) ? tmds : pixel_clock_khz;
}

// UNIPHY A..G as the PHY and link of AtomBios.md 12.10 (A/B UNIPHY0, C/D UNIPHY1, E/F UNIPHY2, G UNIPHY3 link A).
amd_atom::AtomPhyLink phy_of(uint8_t transmitter) {
  constexpr amd_atom::AtomPhy kPhys[] = {amd_atom::AtomPhy::Uniphy0, amd_atom::AtomPhy::Uniphy1, amd_atom::AtomPhy::Uniphy2,
                                         amd_atom::AtomPhy::Uniphy3};
  amd_atom::AtomPhyLink link;
  link.phy = kPhys[(transmitter / 2) & 3u];
  link.link_b = (transmitter % 2) != 0;
  return link;
}

// DPCD receiver capabilities read before training (DP 1.2: 0x000 to 0x00E).
constexpr uint32_t kCapsBytes = 15;
constexpr uint8_t kMaxLaneCountMask = 0x1F;

}  // namespace

const char* output_signal_name(OutputSignal signal) {
  switch (signal) {
    case OutputSignal::DisplayPort: return "DisplayPort";
    case OutputSignal::Edp: return "eDP";
    case OutputSignal::Dvi: return "DVI";
    case OutputSignal::DviDualLink: return "dual-link DVI";
    case OutputSignal::Hdmi: return "HDMI";
  }
  return "unknown";
}

DisplayEngineStatus output_signal(const DisplayConnector& connector, uint32_t pixel_clock_khz, const HdmiSinkInfo* sink, uint8_t bpc,
                                  OutputSignal* out) {
  if (pixel_clock_khz == 0) [[unlikely]] return DisplayEngineStatus::BadArgument;
  const bool hdmi_connector = connector.type == AtomConnectorType::HdmiA || connector.type == AtomConnectorType::HdmiB;
  if (sink != nullptr && sink->hdmi && hdmi_connector) {
    if (!connector.uniphy) [[unlikely]] return DisplayEngineStatus::NotSupported;
    uint32_t tmds = 0;
    if (!hdmi_tmds_clock_khz(pixel_clock_khz, bpc, &tmds)) [[unlikely]] return DisplayEngineStatus::BadArgument;
    if (!hdmi_sink_takes_bpc(*sink, bpc) || tmds > hdmi_sink_max_tmds_khz(*sink)) return DisplayEngineStatus::NotSupported;
    *out = OutputSignal::Hdmi;
    return DisplayEngineStatus::Done;
  }
  if (bpc != kOutputBpc) return DisplayEngineStatus::NotSupported;   // deep colour is HDMI mode's
  return output_signal(connector, pixel_clock_khz, out);
}

DisplayEngineStatus output_signal(const DisplayConnector& connector, uint32_t pixel_clock_khz, OutputSignal* out) {
  if (pixel_clock_khz == 0) [[unlikely]] return DisplayEngineStatus::BadArgument;
  if (!connector.uniphy) [[unlikely]] return DisplayEngineStatus::NotSupported;
  switch (connector.type) {
    case AtomConnectorType::DisplayPort:
      *out = OutputSignal::DisplayPort;
      return DisplayEngineStatus::Done;
    case AtomConnectorType::Edp:
      *out = OutputSignal::Edp;
      return DisplayEngineStatus::Done;
    case AtomConnectorType::HdmiA:
    case AtomConnectorType::HdmiB:
    case AtomConnectorType::DviI:
    case AtomConnectorType::DviD:
      if (pixel_clock_khz <= kTmdsSingleLinkMaxKhz) {
        *out = OutputSignal::Dvi;
        return DisplayEngineStatus::Done;
      }
      if (connector.dual_link && pixel_clock_khz <= kTmdsDualLinkMaxKhz) {
        *out = OutputSignal::DviDualLink;
        return DisplayEngineStatus::Done;
      }
      return DisplayEngineStatus::NotSupported;
    case AtomConnectorType::Lvds: case AtomConnectorType::Unknown: case AtomConnectorType::Vga: case AtomConnectorType::Composite:
    case AtomConnectorType::Svideo: case AtomConnectorType::Din9: case AtomConnectorType::DviA:
      break;
  }
  return DisplayEngineStatus::NotSupported;
}

bool output_pll(AmdDisplayVersion version, OutputSignal signal, uint8_t transmitter, uint32_t pixel_plls_in_use, uint8_t* pll) {
  const bool dce112 = version == AmdDisplayVersion::Dce112 || version == AmdDisplayVersion::Dce1122;
  if (is_dp(signal)) {
    *pll = static_cast<uint8_t>(dce112 ? atomc::ATOM_DP_DTO : atomc::ATOM_DCPLL);
    return true;
  }
  if (dce112) {
    if (transmitter > atomc::ATOM_COMBOPHY_PLL5 - atomc::ATOM_COMBOPHY_PLL0) [[unlikely]] return false;
    *pll = static_cast<uint8_t>(atomc::ATOM_COMBOPHY_PLL0 + transmitter);
    return true;
  }
  constexpr uint8_t kPixelPlls[] = {static_cast<uint8_t>(atomc::ATOM_PPLL1), static_cast<uint8_t>(atomc::ATOM_PPLL2)};
  for (const uint8_t candidate : kPixelPlls) {
    if ((pixel_plls_in_use & (1u << candidate)) != 0) continue;
    *pll = candidate;
    return true;
  }
  return false;
}

uint32_t dp_link_candidates(uint32_t pixel_clock_khz, uint8_t bpc, uint32_t sink_max_rate_khz, uint8_t sink_max_lanes,
                            ArrayView<AtomDpLinkConfig> out) {
  if (out.empty()) [[unlikely]] return 0;
  const uint32_t max_rate = sink_max_rate_khz < kDceMaxLinkRateKhz ? sink_max_rate_khz : kDceMaxLinkRateKhz;
  AtomDpLinkConfig first;
  if (amd_atom::dp_link_config(pixel_clock_khz, bpc, max_rate, sink_max_lanes, false, true, &first) != AtomError::None) return 0;
  uint32_t count = 0;
  out[count++] = first;
  bool after = false;
  for (const AtomDpLinkConfig& link : kFallbackOrder) {
    if (!after) {
      after = link.rate_khz == first.rate_khz && link.lanes == first.lanes;
      continue;
    }
    if (count == out.size()) break;
    const bool fits = link.rate_khz <= max_rate && link.lanes <= sink_max_lanes && carries(link, pixel_clock_khz, bpc);
    if (fits) out[count++] = link;
  }
  return count;
}

bool device_index_of(uint16_t device_tag, uint8_t* index) {
  // One ATOM_DEVICE_*_SUPPORT bit; bit n is ATOM_DEVICE_*_INDEX n (CRT1 = 0 .. DFP5 = 11).
  if (device_tag == 0 || (device_tag & (device_tag - 1)) != 0) [[unlikely]] return false;
  const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(device_tag));
  if (bit > atomc::ATOM_DEVICE_DFP5_INDEX) [[unlikely]] return false;
  *index = static_cast<uint8_t>(bit);
  return true;
}

// --- the job and its adapters ----------------------------------------------------------------------------------------------------------

struct AmdPolarisDisplayEngine::OutputJob {
  uint32_t index = 0;
  uint32_t crtc = 0;
  DisplayConnector connector;
  OutputSignal signal = OutputSignal::DisplayPort;
  amd_atom::AtomDigOutput output;
  AtomDpLinkConfig links[kDpLinkSettings];
  uint32_t link_count = 0;
  AtomDpLinkConfig link;
  amd_atom::AtomDpTrainingResult training;
  uint8_t dpcd_revision = 0;
  uint8_t pll = 0;
  uint8_t attempts = 0;
  uint32_t backlight = amd_display::kAmdBacklightFull;
  bool edp_powered = false;
  DisplayEngineStatus hook_status = DisplayEngineStatus::Done;   // what a void hook (the backlight) ran into
  // HDMI mode.
  uint8_t bpc = kOutputBpc;
  HdmiSinkInfo sink;
  bool interlaced = false;
  uint32_t pixel_clock_khz = 0;
  uint32_t endpoints_in_use = 0;                 // the Azalia endpoints other lit outputs hold
  uint8_t audio_endpoint = kNoAudioEndpoint;     // the one this output took
};

// The DPCD of the job's connector through the engine's AUX channel (the engine lock is not held by the caller).
class AmdPolarisDisplayEngine::OutputDpcd final : public amd_atom::IAtomDpcd {
 public:
  OutputDpcd(AmdPolarisDisplayEngine& engine, uint32_t connector) : engine_(engine), connector_(connector) {}
  [[nodiscard]] AtomError read(uint32_t address, ByteView out) override {
    return engine_.dpcd_access(connector_, address, out, ConstByteView()) == DisplayEngineStatus::Done ? AtomError::None : AtomError::AuxFailed;
  }
  [[nodiscard]] AtomError write(uint32_t address, ConstByteView data) override {
    if (data.empty()) [[unlikely]] return AtomError::BadArgument;
    return engine_.dpcd_access(connector_, address, ByteView(), data) == DisplayEngineStatus::Done ? AtomError::None : AtomError::AuxFailed;
  }

 private:
  AmdPolarisDisplayEngine& engine_;
  uint32_t connector_;
};

// The debounced HPD sense of the job's pin, under the engine lock for each read.
class AmdPolarisDisplayEngine::OutputHpd final : public amd_atom::IAtomHpdSense {
 public:
  OutputHpd(AmdPolarisDisplayEngine& engine, uint32_t pin) : engine_(engine), pin_(pin) {}
  bool hpd_asserted() override {
    kernel::ScopedMutex guard(engine_.mutex_);
    bool sense = false;
    if (!engine_.started_ || !engine_.hpd_.has_value()) [[unlikely]] return false;
    return engine_.hpd_.value().connected(pin_, &sense) == AmdDisplayStatus::Ok && sense;
  }

 private:
  AmdPolarisDisplayEngine& engine_;
  uint32_t pin_;
};

// What the enable and disable sequences do outside the tables: DP training (with the job's link), the panel backlight, the DP sink's
// power state.
class AmdPolarisDisplayEngine::OutputHooks final : public amd_atom::IAtomDigOutputHooks {
 public:
  OutputHooks(AmdPolarisDisplayEngine& engine, OutputJob& job) : engine_(engine), job_(job), dpcd_(engine, job.index) {}

  AtomError train_dp_link() override {
    job_.training = amd_atom::AtomDpTrainingResult{};
    ++job_.attempts;
    return engine_.vbios_.train_dp_link(job_.output, dpcd_, engine_.time_, job_.link, &job_.training);
  }
  void restore_backlight() override { set_backlight(job_.backlight); }
  void backlight_off() override {
    // Remember the level for the next enable (12.10.2), then turn it down.
    uint32_t level = 0;
    {
      kernel::ScopedMutex guard(engine_.mutex_);
      if (engine_.panels_[0].has_value() && engine_.panels_[0].value().level(&level) == AmdDisplayStatus::Ok && level != 0) {
        job_.backlight = level;
      }
    }
    set_backlight(0);
  }
  AtomError dp_sink_power_down() override { return amd_atom::dp_sink_power(dpcd_, job_.dpcd_revision, false); }

 private:
  void set_backlight(uint32_t level) {
    kernel::ScopedMutex guard(engine_.mutex_);
    if (!engine_.panels_[0].has_value()) [[unlikely]] {
      job_.hook_status = DisplayEngineStatus::NotStarted;
      return;
    }
    amd_display::AmdDisplayPanel& panel = engine_.panels_[0].value();
    // 12.10.3: with ABM running the level goes through the DMCU; otherwise straight to the PWM.
    const bool abm = engine_.report_.dmcu_running && engine_.dmcu_.has_value();
    const AmdDisplayStatus s = abm ? panel.abm_set_backlight(engine_.dmcu_.value(), level, 0) : panel.set_level(level);
    if (s != AmdDisplayStatus::Ok) [[unlikely]] job_.hook_status = from_display_status(s);
  }

  AmdPolarisDisplayEngine& engine_;
  OutputJob& job_;
  OutputDpcd dpcd_;
};

// --- the engine's calls ----------------------------------------------------------------------------------------------------------------

DisplayEngineStatus AmdPolarisDisplayEngine::output_state(uint32_t connector, DisplayOutputState* out) const {
  kernel::ScopedMutex guard(mutex_);
  *out = DisplayOutputState{};
  if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
  if (connector >= connector_count_) [[unlikely]] return DisplayEngineStatus::BadArgument;
  *out = outputs_[connector];
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::enable_output(uint32_t connector, uint32_t crtc, const DisplayOutputMode& mode,
                                                           const amd_display::AmdDceSurface& surface, const HdmiSinkInfo* sink, uint8_t bpc) {
  kernel::ScopedMutex outputs(output_mutex_);
  OutputJob job;
  job.index = connector;
  job.crtc = crtc;
  job.bpc = bpc;
  job.interlaced = mode.timing.interlaced;
  job.pixel_clock_khz = mode.pixel_clock_khz;
  if (sink != nullptr) job.sink = *sink;
  uint32_t plls_in_use = 0;
  AmdDisplayVersion version = AmdDisplayVersion::Unknown;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
    if (connector >= connector_count_ || !crtc_exists(crtc) || outputs_[connector].active) [[unlikely]] return DisplayEngineStatus::BadArgument;
    for (uint32_t i = 0; i < connector_count_; ++i) {
      const DisplayOutputState& other = outputs_[i];
      if (!other.active) continue;
      if (other.crtc == crtc) [[unlikely]] return DisplayEngineStatus::BadArgument;
      if (!is_dp(other.signal) && other.pll < 32) plls_in_use |= 1u << other.pll;
      if (other.audio_endpoint < 32) job.endpoints_in_use |= 1u << other.audio_endpoint;
    }
    if ((active_crtcs_ & (1u << crtc)) != 0) [[unlikely]] return DisplayEngineStatus::BadArgument;   // a scan-out without an output
    job.connector = connectors_[connector];
    version = identity_.version;
    if (saved_backlight_[connector] != 0) job.backlight = saved_backlight_[connector];
  }
  if (const DisplayEngineStatus s = output_signal(job.connector, mode.pixel_clock_khz, sink, bpc, &job.signal); s != DisplayEngineStatus::Done)
      [[unlikely]] {
    return s;
  }
  // An eDP panel is powered through its HPD pin (12.10); a DP sink is reached over AUX on the connector's DDC line.
  if (job.signal == OutputSignal::Edp && !job.connector.has_hpd) [[unlikely]] return DisplayEngineStatus::NotSupported;
  if (is_dp(job.signal) && !job.connector.has_ddc) [[unlikely]] return DisplayEngineStatus::NotSupported;
  if (!output_pll(version, job.signal, job.connector.transmitter.transmitter, plls_in_use, &job.pll)) [[unlikely]] {
    return DisplayEngineStatus::NotSupported;
  }
  const DisplayEngineStatus status = enable_output_locked(job, mode, surface);
  if (status != DisplayEngineStatus::Done) [[unlikely]] return status;
  DisplayOutputState state;
  state.active = true;
  state.crtc = static_cast<uint8_t>(crtc);
  state.signal = job.signal;
  state.pll = job.pll;
  state.pixel_clock_khz = mode.pixel_clock_khz;
  state.lanes = job.output.encoder.lanes;
  state.link_rate_khz = is_dp(job.signal) ? job.link.rate_khz : 0;
  state.lane_set = job.training.lane_set;
  state.training_attempts = job.attempts;
  state.panel_mode = job.output.encoder.panel_mode;
  state.dpcd_revision = job.dpcd_revision;
  state.backlight = job.signal == OutputSignal::Edp ? job.backlight : 0;
  state.bpc = job.bpc;
  state.audio_endpoint = job.audio_endpoint;
  kernel::ScopedMutex guard(mutex_);
  outputs_[connector] = state;
  return DisplayEngineStatus::Done;
}

DisplayEngineStatus AmdPolarisDisplayEngine::edp_power(OutputJob& job, bool on) {
  amd_atom::AtomTransmitterArgs tx;
  if (!vbios_.transmitter_args(job.connector.transmitter, on ? AmdVbiosTransmitterAction::PanelPowerOn : AmdVbiosTransmitterAction::PanelPowerOff,
                               &tx)) [[unlikely]] {
    return DisplayEngineStatus::BadArgument;
  }
  if (on) {
    // 12.10.1: what is left of T12 since the last power off.
    kernel::ScopedMutex guard(mutex_);
    if (!panels_[0].has_value()) [[unlikely]] return DisplayEngineStatus::NotStarted;
    panels_[0].value().wait_before_power_on();
  }
  OutputHpd hpd(*this, job.connector.hpd);
  const AtomError e = vbios_.edp_panel_power(tx, on, hpd, time_);
  if (!on) {
    kernel::ScopedMutex guard(mutex_);
    if (panels_[0].has_value()) panels_[0].value().note_power_off();
  }
  job.edp_powered = on && e == AtomError::None;
  if (e == AtomError::Timeout) [[unlikely]] return DisplayEngineStatus::Timeout;
  return e == AtomError::None ? DisplayEngineStatus::Done : DisplayEngineStatus::Failed;
}

DisplayEngineStatus AmdPolarisDisplayEngine::enable_output_locked(OutputJob& job, const DisplayOutputMode& mode,
                                                                  const amd_display::AmdDceSurface& surface) {
  const bool dp = is_dp(job.signal);
  const DisplayConnector& c = job.connector;
  OutputDpcd dpcd(*this, job.index);
  DisplayEngineStatus status = DisplayEngineStatus::Done;

  // 1. eDP: the panel powered before its AUX is used. DP: the receiver capabilities, the link settings and the panel mode.
  if (job.signal == OutputSignal::Edp) {
    if ((status = edp_power(job, true)) != DisplayEngineStatus::Done) [[unlikely]] {
      // POWER_ON ran (or failed part way): the panel is turned off again whatever its HPD did.
      (void)edp_power(job, false);
      return status;
    }
  }
  uint8_t panel_mode = static_cast<uint8_t>(atomc::DP_PANEL_MODE_EXTERNAL_DP_MODE);
  if (dp) {
    uint8_t caps[kCapsBytes] = {};
    if (dpcd.read(amd_atom::dpcd::kRevision, ByteView(caps, kCapsBytes)) != AtomError::None) [[unlikely]] {
      status = DisplayEngineStatus::Failed;
    } else {
      job.dpcd_revision = caps[amd_atom::dpcd::kRevision];
      job.link_count = dp_link_candidates(mode.pixel_clock_khz, kOutputBpc, amd_atom::dp_link_rate_khz(caps[amd_atom::dpcd::kMaxLinkRate]),
                                          static_cast<uint8_t>(caps[amd_atom::dpcd::kMaxLaneCount] & kMaxLaneCountMask),
                                          ArrayView<AtomDpLinkConfig>(job.links, kDpLinkSettings));
      if (job.link_count == 0) [[unlikely]] status = DisplayEngineStatus::NotSupported;
      panel_mode = amd_atom::dp_panel_mode(amd_atom::AtomDpBridge::None, job.signal == OutputSignal::Edp,
                                           caps[amd_atom::dpcd::kEdpConfigurationCap]);
      // 12.8: internal DP2 mode also tells the sink (EDP_CONFIGURATION_SET = 1).
      if (status == DisplayEngineStatus::Done && panel_mode == atomc::DP_PANEL_MODE_INTERNAL_DP2_MODE) {
        const uint8_t one = 1;
        if (dpcd.write(amd_atom::dpcd::kEdpConfigurationSet, ConstByteView(&one, 1)) != AtomError::None) [[unlikely]] status = DisplayEngineStatus::Failed;
      }
    }
    if (status != DisplayEngineStatus::Done) [[unlikely]] {
      if (job.edp_powered) (void)edp_power(job, false);
      return status;
    }
    job.link = job.links[0];
  }

  // 2. The pixel clock: DisplayCore.md 12.7 says what the VBIOS is asked for on this version (and whether spread spectrum goes off first).
  amd_display::AmdPixelClockPlan plan;
  {
    kernel::ScopedMutex guard(mutex_);
    amd_display::AmdDisplayPixelClock clocks(map_.value(), time_, identity_.version);
    const AmdDisplayStatus s = clocks.select_source(job.crtc, clock_signal(job.signal), mode.pixel_clock_khz * 10, job.bpc,
                                                    amd_display::AmdPixelEncoding::Rgb, 0, amd_display::AmdDtbclkDtoRequest{}, &plan);
    if (s != AmdDisplayStatus::Ok) [[unlikely]] status = from_display_status(s);
  }
  if (status == DisplayEngineStatus::Done && plan.spread_spectrum_off_first && vbios_.spread_spectrum_off(job.pll, false) != AtomError::None)
      [[unlikely]] {
    status = DisplayEngineStatus::Failed;
  }
  const AmdVbiosEncoderMode encoder_mode = vbios_mode(job.signal);
  if (status == DisplayEngineStatus::Done && plan.vbios_pixel_clock) {
    amd_display::AmdVbiosPixelClock clock;
    clock.otg = static_cast<uint8_t>(job.crtc);
    clock.pll = job.pll;
    clock.transmitter = c.transmitter.transmitter;
    // SetPixelClock crev 7 (the only one this unit runs) takes the pixel clock and scales it itself by its deep-colour ratio
    // (AtomBios.md 12.10), so the HDMI deep-colour clock DisplayCore's plan asks for is not passed: the plain pixel clock is.
    clock.clock_100hz = job.signal == OutputSignal::Hdmi ? mode.pixel_clock_khz * 10 : plan.vbios_clock_100hz;
    clock.bpc = job.bpc;
    clock.mode = encoder_mode;
    clock.dvi_dual_link = job.signal == OutputSignal::DviDualLink;
    if (!vbios_.set_pixel_clock(clock)) [[unlikely]] status = DisplayEngineStatus::Failed;
  }
  // 3. The CRTC's source, then its timing, surface and enable.
  const uint8_t atom_mode = atom_mode_of(job.signal);
  if (status == DisplayEngineStatus::Done && vbios_.select_crtc_source(job.crtc, c.transmitter.dig, atom_mode, job.bpc) != AtomError::None)
      [[unlikely]] {
    status = DisplayEngineStatus::Failed;
  }
  if (status != DisplayEngineStatus::Done) [[unlikely]] {
    if (job.edp_powered) (void)edp_power(job, false);
    return status;
  }
  if ((status = program_scanout(job.crtc, mode.timing, surface)) != DisplayEngineStatus::Done) [[unlikely]] {
    if (job.edp_powered) (void)edp_power(job, false);
    return status;
  }

  // 4. The DIG output.
  amd_atom::AtomDigEncoderArgs& enc = job.output.encoder;
  enc.pixel_clock_khz = mode.pixel_clock_khz;
  enc.encoder_mode = atom_mode;
  enc.panel_mode = panel_mode;
  enc.dig = c.transmitter.dig;
  enc.bpc = job.bpc;
  enc.phy = phy_of(c.transmitter.transmitter);
  enc.hpd_pin = c.has_hpd ? c.hpd : amd_atom::kNoHpd;
  job.output.dp = dp;
  job.output.edp = job.signal == OutputSignal::Edp;
  job.output.lcd = job.output.edp;
  status = light_dig(job);
  if (status != DisplayEngineStatus::Done) [[unlikely]] {
    (void)disable_scanout(job.crtc);
    if (job.edp_powered) (void)edp_power(job, false);
    return status;
  }

  // 5. The connection bits.
  uint8_t device = 0;
  if (device_index_of(c.device_tag, &device) && !vbios_.set_device_state(device, true, true)) [[unlikely]] {
    OutputHooks hooks(*this, job);
    (void)vbios_.disable_dig_output(job.output, hooks);
    (void)disable_scanout(job.crtc);
    return DisplayEngineStatus::Failed;
  }

  // 6. HDMI mode: the stream's packets and its audio endpoint.
  if (job.signal == OutputSignal::Hdmi) {
    if ((status = light_hdmi(job)) != DisplayEngineStatus::Done) [[unlikely]] {
      OutputHooks hooks(*this, job);
      (void)vbios_.disable_dig_output(job.output, hooks);
      (void)disable_scanout(job.crtc);
      if (device_index_of(c.device_tag, &device)) (void)vbios_.set_device_state(device, true, false);
      return status;
    }
  }
  return DisplayEngineStatus::Done;
}

namespace {
DisplayEngineStatus from_hdmi_status(HdmiStatus s) {
  switch (s) {
    case HdmiStatus::Done: return DisplayEngineStatus::Done;
    case HdmiStatus::BadArgument: return DisplayEngineStatus::BadArgument;
    case HdmiStatus::MissingRegister: return DisplayEngineStatus::NotSupported;
    case HdmiStatus::NoEndpoint: return DisplayEngineStatus::NotSupported;
  }
  return DisplayEngineStatus::Failed;
}
}  // namespace

// The HDMI stream attributes, then the audio endpoint for a sink with audio: the first connected endpoint no other output holds. With
// none free the stream stays lit without audio (the sink plays video only, as with a sink that has no audio). A failed endpoint is
// switched off again and the stream's packets are taken down by the caller's undo.
DisplayEngineStatus AmdPolarisDisplayEngine::light_hdmi(OutputJob& job) {
  kernel::ScopedMutex guard(mutex_);
  if (!map_.has_value()) [[unlikely]] return DisplayEngineStatus::NotStarted;
  AmdPolarisHdmi hdmi(map_.value(), identity_);
  HdmiStreamSetup setup;
  setup.dig = job.connector.transmitter.dig;
  setup.crtc = job.crtc;
  setup.pll = job.pll;
  setup.pixel_clock_khz = job.pixel_clock_khz;
  setup.bpc = job.bpc;
  const bool audio = job.sink.audio();
  uint32_t endpoint = kNoAudioEndpoint;
  if (audio) {
    const uint32_t count = hdmi.endpoint_count();
    for (uint32_t e = 0; e < count; ++e) {
      if ((job.endpoints_in_use & (1u << e)) != 0 || !hdmi.endpoint_connected(e)) continue;
      endpoint = e;
      break;
    }
  }
  const bool with_audio = endpoint != kNoAudioEndpoint;
  if (const HdmiStatus s = hdmi.enable_stream(setup, with_audio); s != HdmiStatus::Done) [[unlikely]] {
    (void)hdmi.disable_stream(setup);
    return from_hdmi_status(s);
  }
  if (!with_audio) return DisplayEngineStatus::Done;
  if (const HdmiStatus s = hdmi.enable_audio(setup, endpoint, job.sink, job.interlaced); s != HdmiStatus::Done) [[unlikely]] {
    (void)hdmi.disable_audio(endpoint);
    (void)hdmi.disable_stream(setup);
    return from_hdmi_status(s);
  }
  job.audio_endpoint = static_cast<uint8_t>(endpoint);
  return DisplayEngineStatus::Done;
}

// The HDMI packets and the endpoint of a lit HDMI output off, before its DIG goes dark.
void AmdPolarisDisplayEngine::dark_hdmi(const DisplayConnector& connector, const DisplayOutputState& state) {
  kernel::ScopedMutex guard(mutex_);
  if (!map_.has_value()) [[unlikely]] return;
  AmdPolarisHdmi hdmi(map_.value(), identity_);
  HdmiStreamSetup setup;
  setup.dig = connector.transmitter.dig;
  setup.crtc = state.crtc;
  setup.pll = state.pll;
  setup.pixel_clock_khz = state.pixel_clock_khz;
  setup.bpc = state.bpc;
  if (state.audio_endpoint != kNoAudioEndpoint) (void)hdmi.disable_audio(state.audio_endpoint);
  (void)hdmi.disable_stream(setup);
}

// The DIG enable sequence with the job's link (the first candidate), retried over the remaining candidates when a DP link does not train
// (DisplayCore.md 12.12 step 6). An eDP panel was powered by enable_output_locked, so the sequence's own power-up is not repeated; the
// disable sequence between attempts leaves the panel powered.
DisplayEngineStatus AmdPolarisDisplayEngine::light_dig(OutputJob& job) {
  const bool dp = job.output.dp;
  const uint32_t tries = dp ? (job.link_count < kDpTrainingAttempts ? job.link_count : kDpTrainingAttempts) : 1;
  OutputHooks hooks(*this, job);
  OutputHpd hpd(*this, job.connector.hpd);
  for (uint32_t attempt = 0; attempt < tries; ++attempt) {
    if (attempt != 0) time_.delay_us(kDpRetryDelayStepUs * attempt);
    if (dp) job.link = job.links[attempt];
    amd_atom::AtomDigEncoderArgs& enc = job.output.encoder;
    enc.lanes = dp ? job.link.lanes : amd_atom::link_lane_count(enc.encoder_mode, job.signal == OutputSignal::DviDualLink, 0);
    enc.dp_link_rate_khz = dp ? job.link.rate_khz : 0;
    amd_display::AmdVbiosTransmitter t = job.connector.transmitter;
    t.mode = vbios_mode(job.signal);
    t.lanes = enc.lanes;
    t.symbol_clock_khz = dp ? job.link.rate_khz : tmds_symbol_khz(enc.pixel_clock_khz, job.bpc);
    if (!vbios_.transmitter_args(t, AmdVbiosTransmitterAction::Enable, &job.output.transmitter)) [[unlikely]] return DisplayEngineStatus::BadArgument;
    // The power-up of an eDP panel already ran (enable_output_locked).
    job.output.edp = false;
    job.hook_status = DisplayEngineStatus::Done;
    const AtomError e = vbios_.enable_dig_output(job.output, hooks, hpd, time_);
    job.output.edp = job.signal == OutputSignal::Edp;
    if (e == AtomError::None && job.hook_status == DisplayEngineStatus::Done) return DisplayEngineStatus::Done;
    // Undo this attempt; the panel stays powered while attempts remain.
    const bool edp = job.output.edp;
    job.output.edp = false;
    (void)vbios_.disable_dig_output(job.output, hooks);
    job.output.edp = edp;
    if (e == AtomError::None) [[unlikely]] return job.hook_status;   // the backlight failed
    if (e != AtomError::LinkTrainingFailed) [[unlikely]] return e == AtomError::Timeout ? DisplayEngineStatus::Timeout : DisplayEngineStatus::Failed;
  }
  return DisplayEngineStatus::Failed;
}

DisplayEngineStatus AmdPolarisDisplayEngine::disable_output(uint32_t connector) {
  kernel::ScopedMutex outputs(output_mutex_);
  return disable_output_locked(connector);
}

DisplayEngineStatus AmdPolarisDisplayEngine::read_sink_edid(uint32_t connector, ByteBuffer* out) {
  kernel::ScopedMutex outputs(output_mutex_);
  OutputJob job;
  job.index = connector;
  IPolarisChannelTables* tables = nullptr;
  if (const DisplayEngineStatus s = connector_copy(connector, &job.connector, &tables); s != DisplayEngineStatus::Done) [[unlikely]] return s;
  bool lit = false;
  {
    kernel::ScopedMutex guard(mutex_);
    lit = outputs_[connector].active;
  }
  // Not an eDP panel, or one that is lit (powered): the plain read.
  if (job.connector.type != AtomConnectorType::Edp || lit) return read_edid(connector, out);
  if (!job.connector.has_hpd || !job.connector.has_ddc) [[unlikely]] return DisplayEngineStatus::NotSupported;
  if (const DisplayEngineStatus s = edp_power(job, true); s != DisplayEngineStatus::Done) [[unlikely]] {
    (void)edp_power(job, false);   // POWER_ON ran (or failed part way): off again whatever the HPD did
    return s;
  }
  const DisplayEngineStatus read = read_edid(connector, out);
  const DisplayEngineStatus off = edp_power(job, false);
  return read != DisplayEngineStatus::Done ? read : off;
}

DisplayEngineStatus AmdPolarisDisplayEngine::disable_output_locked(uint32_t connector) {
  OutputJob job;
  DisplayOutputState state;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) [[unlikely]] return DisplayEngineStatus::NotStarted;
    if (connector >= connector_count_ || !outputs_[connector].active) [[unlikely]] return DisplayEngineStatus::BadArgument;
    state = outputs_[connector];
    job.connector = connectors_[connector];
  }
  job.index = connector;
  job.crtc = state.crtc;
  job.signal = state.signal;
  job.dpcd_revision = state.dpcd_revision;
  job.backlight = state.backlight != 0 ? state.backlight : amd_display::kAmdBacklightFull;
  const bool dp = is_dp(state.signal);
  if (state.signal == OutputSignal::Hdmi) dark_hdmi(job.connector, state);
  amd_atom::AtomDigEncoderArgs& enc = job.output.encoder;
  enc.pixel_clock_khz = state.pixel_clock_khz;
  enc.encoder_mode = atom_mode_of(state.signal);
  enc.panel_mode = state.panel_mode;
  enc.lanes = state.lanes;
  enc.dp_link_rate_khz = state.link_rate_khz;
  enc.dig = job.connector.transmitter.dig;
  enc.bpc = state.bpc;
  enc.phy = phy_of(job.connector.transmitter.transmitter);
  enc.hpd_pin = job.connector.has_hpd ? job.connector.hpd : amd_atom::kNoHpd;
  amd_display::AmdVbiosTransmitter t = job.connector.transmitter;
  t.mode = vbios_mode(state.signal);
  t.lanes = state.lanes;
  t.symbol_clock_khz = dp ? state.link_rate_khz : tmds_symbol_khz(state.pixel_clock_khz, state.bpc);
  DisplayEngineStatus first = DisplayEngineStatus::Done;
  const auto keep = [&first](DisplayEngineStatus s) {
    if (first == DisplayEngineStatus::Done) first = s;
  };
  if (!vbios_.transmitter_args(t, AmdVbiosTransmitterAction::Disable, &job.output.transmitter)) [[unlikely]] {
    keep(DisplayEngineStatus::BadArgument);
  } else {
    job.output.dp = dp;
    job.output.edp = state.signal == OutputSignal::Edp;
    job.output.lcd = job.output.edp;
    OutputHooks hooks(*this, job);
    job.hook_status = DisplayEngineStatus::Done;
    if (vbios_.disable_dig_output(job.output, hooks) != AtomError::None) [[unlikely]] keep(DisplayEngineStatus::Failed);
    keep(job.hook_status);
    if (job.output.edp) {
      kernel::ScopedMutex guard(mutex_);
      if (panels_[0].has_value()) panels_[0].value().note_power_off();
    }
  }
  keep(disable_scanout(state.crtc));
  uint8_t device = 0;
  if (device_index_of(job.connector.device_tag, &device)) {
    // The sink stays connected as far as the BIOS is concerned until its HPD says otherwise; only the active bit drops.
    bool connected = true;
    if (job.connector.has_hpd) {
      kernel::ScopedMutex guard(mutex_);
      bool sense = false;
      if (hpd_.has_value() && hpd_.value().connected(job.connector.hpd, &sense) == AmdDisplayStatus::Ok) connected = sense;
    }
    if (!vbios_.set_device_state(device, connected, false)) [[unlikely]] keep(DisplayEngineStatus::Failed);
  }
  kernel::ScopedMutex guard(mutex_);
  outputs_[connector] = DisplayOutputState{};
  if (state.signal == OutputSignal::Edp) saved_backlight_[connector] = job.backlight;
  return first;
}

void AmdPolarisDisplayEngine::disable_all_outputs() {
  for (uint32_t i = 0; i < kMaxDisplayConnectors; ++i) {
    bool active = false;
    {
      kernel::ScopedMutex guard(mutex_);
      active = started_ && i < connector_count_ && outputs_[i].active;
    }
    if (active) (void)disable_output_locked(i);
  }
}

}  // namespace hardware::amd_polaris
