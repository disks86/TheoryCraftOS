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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyCrt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbtTables.hpp"
#include "Hardware/Monitor/Edid.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_legacy {

namespace {

using LegacyMode = intel_display_legacy::DisplayMode;

// VESA DMT timings (the DMT standard) for monitors that give no detailed timing of the size: 640x480, 800x600 and 1024x768 at 60 Hz.
struct DmtMode {
  uint32_t clock_khz;
  uint16_t h[4], v[4];
  bool hpos, vpos;
};
constexpr DmtMode kDmtModes[] = {
    {65000, {1024, 1048, 1184, 1344}, {768, 771, 777, 806}, false, false},
    {40000, {800, 840, 968, 1056}, {600, 601, 605, 628}, true, true},
    {25175, {640, 656, 752, 800}, {480, 490, 492, 525}, false, false},
};

LegacyMode dmt_mode(const DmtMode& d) {
  LegacyMode m;
  m.clock_khz = d.clock_khz;
  m.hdisplay = d.h[0];
  m.hsync_start = d.h[1];
  m.hsync_end = d.h[2];
  m.htotal = d.h[3];
  m.vdisplay = d.v[0];
  m.vsync_start = d.v[1];
  m.vsync_end = d.v[2];
  m.vtotal = d.v[3];
  m.hsync_positive = d.hpos;
  m.vsync_positive = d.vpos;
  return m;
}

bool same_timing(const LegacyMode& a, const LegacyMode& b) {
  return a.hdisplay == b.hdisplay && a.vdisplay == b.vdisplay && a.htotal == b.htotal && a.vtotal == b.vtotal &&
         a.hsync_start == b.hsync_start && a.vsync_start == b.vsync_start && a.interlace == b.interlace &&
         fuzzy_clock_match(a.clock_khz, b.clock_khz);
}

// A copy of a C string into a fixed buffer.
template <uint32_t N>
void set_name(char (&out)[N], const char* prefix, char suffix) {
  uint32_t i = 0;
  for (; prefix[i] != 0 && i + 3 < N; ++i) out[i] = prefix[i];
  if (suffix != 0) {
    out[i++] = '-';
    out[i++] = suffix;
  }
  out[i] = 0;
}

// An encoder that only answers the plan's questions (outputs, PLL use, the DisplayPort link) so that a mode can be validated against
// the platform's sequence without building or touching the real output. Its steps refuse: it is never handed to a sequence.
class PlanProbe final : public IModeSetEncoder {
 public:
  PlanProbe(uint32_t outputs, PllOutput pll, Optional<DpLinkConfig> link, Optional<uint8_t> dp_port, bool enhanced, bool sdvo,
            bool mst = false)
      : outputs_(outputs), pll_(pll), link_(link), dp_port_(dp_port), enhanced_(enhanced), sdvo_(sdvo), mst_(mst) {}
  // An MST stream: the slots of IntelDisplayLegacyDdiMstEncoder (the PBN of the mode on the port's link).
  Optional<uint32_t> dp_mst_slots(const DisplayMode& mode, uint32_t bpc) const override {
    if (!mst_ || !link_.has_value()) return {};
    return mst_slots(mst_pbn(mode.clock_khz, bpc * 3), link_->rate_khz, link_->lanes);
  }
  bool sdvo_timing() const override { return sdvo_; }
  uint32_t outputs() const override { return outputs_; }
  PllOutput pll_output() const override { return pll_; }
  Optional<DpLinkConfig> dp_link() const override { return link_; }
  Optional<uint8_t> dp_port() const override { return dp_port_; }
  bool dp_enhanced_framing() const override { return enhanced_; }
  DisplayStatus pre_enable(const EncoderContext&) override { return DisplayStatus::WrongState; }
  DisplayStatus enable(const EncoderContext&) override { return DisplayStatus::WrongState; }
  DisplayStatus disable(const EncoderContext&) override { return DisplayStatus::WrongState; }
  DisplayStatus post_disable(const EncoderContext&) override { return DisplayStatus::WrongState; }

 private:
  uint32_t outputs_;
  PllOutput pll_;
  Optional<DpLinkConfig> link_;
  Optional<uint8_t> dp_port_;
  bool enhanced_;
  bool sdvo_;
  bool mst_;
};

PllOutput pll_output_of(OutputKind kind) {
  switch (kind) {
    case OutputKind::Vga: return PllOutput::Analog;
    case OutputKind::Lvds: return PllOutput::Lvds;
    case OutputKind::Hdmi: return PllOutput::Hdmi;
    case OutputKind::Edp:
    case OutputKind::DisplayPort: return PllOutput::DisplayPort;
    case OutputKind::Sdvo: return PllOutput::Sdvo;
    case OutputKind::Dvo: return PllOutput::Dvo;
    case OutputKind::Tv: return PllOutput::Tv;
    case OutputKind::Dsi: return PllOutput::Dsi;
  }
  return PllOutput::Analog;
}

}  // namespace

const char* legacy_display_error_name(LegacyDisplayError error) {
  switch (error) {
    case LegacyDisplayError::None: return "none";
    case LegacyDisplayError::BadConfig: return "bad configuration";
    case LegacyDisplayError::Engine: return "display engine bring-up failed";
    case LegacyDisplayError::NoScanout: return "no scan-out memory";
    case LegacyDisplayError::NoDisplay: return "no display connected";
    case LegacyDisplayError::NoMode: return "no such mode";
    case LegacyDisplayError::ModeSet: return "mode set failed";
    case LegacyDisplayError::Suspend: return "suspend or resume failed";
  }
  return "?";
}

namespace {

InterruptConfig interrupt_config(const DisplayDeviceConfig& c) {
  InterruptConfig i;
  i.gt = c.gt;
  i.gmch_gt_bits = c.gmch_gt_bits;
  i.asle = c.asle;
  return i;
}

}  // namespace

IntelDisplayLegacyDisplayDevice::IntelDisplayLegacyDisplayDevice(const DisplayDeviceConfig& config)
    : config_(config),
      vbt_(config.vbt ? *config.vbt : vbt_defaults(config.chip.platform)),
      map_(config_.chip),
      sideband_(*config.registers, *config.time, config.cstate_guard),
      io_(*config.registers, *config.time, config_.chip, map_, &sideband_),
      irq_(io_, interrupt_config(config)),
      pipes_(io_, PipesConfig{&irq_, &chv_phy_, &chv_dpll_md_, config.pineview_latency, nullptr}),
      tv_standard_(config.tv_standard) {}

IntelDisplayLegacyDisplayDevice::~IntelDisplayLegacyDisplayDevice() {
  if (installed_) irq_.uninstall();
}

// --- Bring-up

bool IntelDisplayLegacyDisplayDevice::is_panel(const Connector& c) const {
  return c.info.kind == OutputKind::Lvds || c.info.kind == OutputKind::Edp || c.info.kind == OutputKind::Dsi || dvo_lvds(c) ||
         (c.info.kind == OutputKind::Sdvo && sdvo_output_kind(c.sdvo_output) == SdvoOutputKind::Lvds);
}

bool IntelDisplayLegacyDisplayDevice::dvo_lvds(const Connector& c) const {
  return c.info.kind == OutputKind::Dvo && c.dvo_chip != nullptr && c.dvo_chip->type() == DvoType::Lvds;
}

void IntelDisplayLegacyDisplayDevice::build_connectors() {
  const Chip& chip = io_.chip();
  const Platform p = chip.platform;
  const bool ddi = is_ddi(p);
  const bool vlv = is_vlv_or_chv(p);
  const uint32_t rawclk = engine_->clocks().rawclk_khz;
  const uint32_t cdclk = engine_->clocks().cdclk_khz;
  connector_count_ = 0;
  uint8_t counts[9] = {};
  for (const OutputInfo& info : outputs_.view()) {
    if (connector_count_ >= kMaxOutputs) [[unlikely]] break;
    Connector& c = connectors_[connector_count_++];
    c.info = info;
    const uint8_t n = ++counts[static_cast<uint8_t>(info.kind)];
    const char suffix = static_cast<char>('0' + (n < 10 ? n : 9));
    switch (info.kind) {
      case OutputKind::Vga:
        c.type = ConnectorType::Vga;
        set_name(c.name, "VGA", suffix);
        c.driven = true;
        break;
      case OutputKind::Lvds:
        c.type = ConnectorType::Internal;
        set_name(c.name, "LVDS", suffix);
        c.driven = true;
        break;
      case OutputKind::Edp:
        c.type = ConnectorType::Internal;
        set_name(c.name, "eDP", suffix);
        // The CPU port A of Ironlake to Ivy Bridge, DDI A, and port B or C of Valleyview/Cherryview with the panel power sequencer
        // bound to it (setup_panel, section 12.16; without the binding the panel cannot be powered).
        c.driven = !vlv || (vlv_pps_pipe_.has_value() && vlv_pps_port_ == info.port);
        break;
      case OutputKind::DisplayPort:
        c.type = ConnectorType::DisplayPort;
        set_name(c.name, "DP", suffix);
        c.driven = true;
        break;
      case OutputKind::Hdmi:
        c.type = ConnectorType::Hdmi;
        set_name(c.name, "HDMI", suffix);
        c.driven = true;
        break;
      case OutputKind::Sdvo:
        c.type = ConnectorType::Dvi;
        set_name(c.name, "SDVO", suffix);
        build_sdvo(c);
        break;
      case OutputKind::Dvo:
        c.type = ConnectorType::Dvi;
        set_name(c.name, "DVO", static_cast<char>('A' + (info.port < 3 ? info.port : 2)));   // named by the port (DVOA to DVOC)
        build_dvo(c);
        break;
      case OutputKind::Tv: {
        c.type = ConnectorType::Composite;
        set_name(c.name, "TV", suffix);
        // Section 12.13.4: the encoder's fuses, the VBT and the TV_DAC state-change bit (one encoder per chip).
        if (!tv_.has_value()) tv_.emplace(io_);
        bool present = false;
        c.driven = pipes_.gmch() != nullptr && tv_->probe(vbt_tv_present(vbt_), &present) == DisplayStatus::Ok && present;
        break;
      }
      case OutputKind::Dsi: {
        c.type = ConnectorType::Internal;
        set_name(c.name, "DSI", suffix);
        // Section 12.22: the panel of block 52, on the output of its first port (a dual link's second port is part of the same panel).
        const uint8_t bit = info.port == 0 ? kDsiPortA : kDsiPortC;
        const uint8_t first = (dsi_config_.ports & kDsiPortA) ? kDsiPortA : kDsiPortC;
        c.driven = dsi_ready_ && bit == first;
        break;
      }
    }
    if (!c.driven || info.kind == OutputKind::Sdvo || info.kind == OutputKind::Dvo || info.kind == OutputKind::Tv ||
        info.kind == OutputKind::Dsi) {
      continue;
    }
    if (info.ddc_pin != 0 && gmbus_pin_present(chip, static_cast<GmbusPin>(info.ddc_pin))) {
      c.ddc.emplace(io_, static_cast<GmbusPin>(info.ddc_pin));
    }
    if (info.kind == OutputKind::DisplayPort || info.kind == OutputKind::Edp) {
      IntelDisplayLegacyPps* pps = info.kind == OutputKind::Edp && pps_.has_value() ? &pps_.value() : nullptr;
      c.aux.emplace(io_, info.aux_port, rawclk, cdclk, pps);
      if (!c.aux->exists()) [[unlikely]] {
        c.aux.reset();
        c.driven = false;
        continue;
      }
      if (ddi) c.ddi_dp.emplace(io_);
      else c.dp_port.emplace(io_, info.port);
      if (c.dp_port.has_value() && !c.dp_port->exists()) [[unlikely]] c.driven = false;
    }
    if (info.kind == OutputKind::Hdmi && !ddi) {
      c.hdmi_port.emplace(io_, info.port);
      if (!c.hdmi_port->exists()) [[unlikely]] c.driven = false;
    }
  }
}

void IntelDisplayLegacyDisplayDevice::build_sdvo(Connector& c) {
  // Section 12.13: the SDVO B/C ports of Gen3/Gen4/G4x and the PCH SDVO B port of Ibex Peak and Cougar Point. The chip sits on the SDVO
  // control pin (GMBUS pin 5, or the VBT's I2C pin) at 0x70 (port B) or 0x72 (port C), or the VBT's target address.
  const Chip& chip = io_.chip();
  const uint8_t port = c.info.port;
  if (port < 1 || port > 2) [[unlikely]] return;
  c.sdvo_port.emplace(io_, port);
  if (!c.sdvo_port->exists()) [[unlikely]] {
    c.sdvo_port.reset();
    return;
  }
  const VbtSdvoMapping& mapping = vbt_.sdvo[port - 1];
  GmbusPin pin = GmbusPin::DpB;
  if (mapping.valid && mapping.i2c_pin != 0 && mapping.i2c_pin <= static_cast<uint8_t>(GmbusPin::DpD) &&
      gmbus_pin_present(chip, static_cast<GmbusPin>(mapping.i2c_pin))) {
    pin = static_cast<GmbusPin>(mapping.i2c_pin);
  }
  if (!gmbus_pin_present(chip, pin)) [[unlikely]] {
    c.sdvo_port.reset();
    return;
  }
  const uint8_t address = mapping.valid && mapping.target_addr != 0 ? mapping.target_addr : (port == 1 ? sdvo::kAddressPortB : sdvo::kAddressPortC);
  // The control bus is bit-banged through the pin's GPIO pair: GMBUS transfers to SDVO chips fail (a fact of the reference driver,
  // see the status file), and the protocol's register writes would be merged into GMBUS index cycles.
  c.sdvo_control.emplace(io_, pin);
  c.sdvo_control->set_bit_banging(true);
  c.sdvo_chip.emplace(c.sdvo_control.value(), *config_.time, address);
  c.driven = true;
}

void IntelDisplayLegacyDisplayDevice::detect_sdvo(Connector& c) {
  if (!c.sdvo_chip.has_value()) [[unlikely]] return;
  IntelDisplayLegacySdvoChip& chip = c.sdvo_chip.value();
  c.sdvo_output = 0;
  // The chip's outputs and input clock range, once it answers (a chip that does not is no monitor).
  if (c.sdvo_outputs == 0) {
    SdvoCaps caps;
    if (chip.get_caps(&caps) != SdvoResult::Ok || caps.output_flags == 0) [[unlikely]] return;
    uint32_t min_khz = 0, max_khz = 0;
    if (chip.get_input_pixel_clock_range(&min_khz, &max_khz) != SdvoResult::Ok || max_khz <= min_khz) [[unlikely]] return;
    c.sdvo_outputs = caps.output_flags;
    c.sdvo_clock_min_khz = min_khz;
    c.sdvo_clock_max_khz = max_khz;
    // The monitor's DDC behind the chip: the VBT's bus (the high nibble of its DDC pin byte), else one bus per output the chip has
    // (one output DDC1, two DDC2, three or more DDC3), as the reference driver guesses.
    const VbtSdvoMapping& mapping = vbt_.sdvo[c.info.port - 1];
    uint32_t bits = static_cast<uint32_t>(__builtin_popcount(caps.output_flags));
    bits = bits > 3 ? 3 : bits;
    uint8_t bus = static_cast<uint8_t>(1u << bits);
    if (mapping.valid && (mapping.ddc_pin >> 4) != 0 && (mapping.ddc_pin >> 4) <= 3) bus = static_cast<uint8_t>(1u << (mapping.ddc_pin >> 4));
    c.sdvo_ddc.emplace(chip, bus);
    setup_sdvo_hotplug(c);
  }
  uint16_t attached = 0;
  if (chip.get_attached_displays(&attached) != SdvoResult::Ok) [[unlikely]] return;
  attached = static_cast<uint16_t>(attached & c.sdvo_outputs);
  // A digital output first, then an analog one, then a panel; TV outputs are not offered here (status file).
  constexpr uint16_t kOrder[] = {static_cast<uint16_t>(sdvo::kOutputTmds0), static_cast<uint16_t>(sdvo::kOutputTmds1),
                                 static_cast<uint16_t>(sdvo::kOutputRgb0),  static_cast<uint16_t>(sdvo::kOutputRgb1),
                                 static_cast<uint16_t>(sdvo::kOutputLvds0), static_cast<uint16_t>(sdvo::kOutputLvds1)};
  for (uint16_t bit : kOrder) {
    if (attached & bit) {
      c.sdvo_output = bit;
      break;
    }
  }
  if (c.sdvo_output == 0) return;
  read_edid_over(c, c.sdvo_ddc.value());
  const SdvoOutputKind kind = sdvo_output_kind(c.sdvo_output);
  if (kind == SdvoOutputKind::Lvds) {
    // An SDVO LVDS panel: its mode from the VBT (blocks 22 and 23), else from the EDID behind the chip; without either it has no mode.
    c.type = ConnectorType::Internal;
    c.connected = vbt_.sdvo_panel.has_mode || c.edid_bytes != 0;
    return;
  }
  const bool tmds = kind == SdvoOutputKind::Tmds;
  c.type = tmds ? ConnectorType::Dvi : ConnectorType::Vga;
  // A TMDS monitor needs its EDID (the chip reports the receiver's presence, the modes come from the EDID); an analog one may have none
  // (the DMT modes).
  c.connected = !tmds || c.edid_bytes != 0;
}

void IntelDisplayLegacyDisplayDevice::setup_sdvo_hotplug(Connector& c) {
  // The chip signals an attach change of the outputs set with SET_ACTIVE_HOT_PLUG on the port's SDVO hotplug pin (PORT_HOTPLUG_EN bits
  // 26/25, SDEIIR SDVO B, section 12.18). Facts of the reference driver (status file): only TMDS outputs are set to signal, and the
  // i945G/GM pin is not used (VGA noise raises false events there); without a pin the connector is polled.
  c.sdvo_hotplug = 0;
  const Platform p = io_.platform();
  if (p == Platform::I945G || p == Platform::I945GM) return;
  const uint8_t pin = static_cast<uint8_t>(c.info.port == 1 ? kHotplugSdvoB : kHotplugSdvoC);
  if ((irq_.hotplug_pins_supported() & (1u << pin)) == 0) return;
  uint16_t support = 0;
  if (c.sdvo_chip->get_hot_plug_support(&support) != SdvoResult::Ok) return;   // a chip without the command: polled
  const uint16_t want = static_cast<uint16_t>(support & c.sdvo_outputs & (sdvo::kOutputTmds0 | sdvo::kOutputTmds1));
  if (want == 0) return;
  if (c.sdvo_chip->set_active_hot_plug(want) != SdvoResult::Ok) [[unlikely]] return;
  c.sdvo_hotplug = want;
  // A chip that first answered after the bring-up: its pin joins the others.
  if (installed_) apply_hotplug_pins();
}

void IntelDisplayLegacyDisplayDevice::apply_hotplug_pins() {
  uint16_t pins = 0;
  for (uint32_t i = 0; i < connector_count_; ++i) pins = static_cast<uint16_t>(pins | (1u << hotplug_pin(connectors_[i])));
  pins = static_cast<uint16_t>(pins & irq_.hotplug_pins_supported());
  (void)irq_.set_hotplug_pins(pins);   // a pin the platform lacks is masked above; polling covers a refusal
}

DisplayStatus IntelDisplayLegacyDisplayDevice::rebind_vlv_pps() {
  // Section 12.16 after a register loss: the engine wrote the sequencer's delays and port select back; the latch of the port went with
  // the power. A lit eDP port latched it again when it came on; an unlit one is kicked before the next AUX use.
  if (!vlv_pps_pipe_.has_value() || !pps_.has_value()) return DisplayStatus::Ok;
  return kick_vlv_pps();
}

void IntelDisplayLegacyDisplayDevice::restore_sdvo_hotplug() {
  for (uint32_t i = 0; i < connector_count_; ++i) {
    Connector& c = connectors_[i];
    if (c.info.kind != OutputKind::Sdvo || c.sdvo_hotplug == 0 || !c.sdvo_chip.has_value()) continue;
    // A chip that does not take it again: polled from now on (refresh_connectors), its pin left enabled but quiet.
    if (c.sdvo_chip->set_active_hot_plug(c.sdvo_hotplug) != SdvoResult::Ok) [[unlikely]] c.sdvo_hotplug = 0;
  }
}

void IntelDisplayLegacyDisplayDevice::build_dvo(Connector& c) {
  // Section 12.13.3, once for the chip: the probe table in its order on the two control buses (bit-banged, DPLL_DVO_2X_MODE meanwhile).
  // The first chip that answers is the board's one DVO encoder; the connector of its port drives it.
  const Chip& chip = io_.chip();
  if (!dvo_probed_) {
    dvo_probed_ = true;
    if (!gmbus_pin_present(chip, GmbusPin::DpB) || !gmbus_pin_present(chip, GmbusPin::Ssc)) [[unlikely]] return;
    dvo_dpb_.emplace(io_, GmbusPin::DpB);
    dvo_ssc_.emplace(io_, GmbusPin::Ssc);
    dvo_dpb_bus_.emplace(dvo_dpb_.value());
    dvo_ssc_bus_.emplace(dvo_ssc_.value());
    IntelDisplayLegacyDvoDevices& devices = dvo_devices_.emplace(io_, dvo_dpb_bus_.value(), dvo_ssc_bus_.value());
    bool found = false;
    if (devices.probe(&found) != DisplayStatus::Ok || !found) [[unlikely]] {
      dvo_devices_.reset();
      return;
    }
    // The chip stays on bit-banging: the document's reason for the probe (GMBUS NAK handling) holds for every later access too.
    (devices.spec()->pin == GmbusPin::Ssc ? dvo_ssc_.value() : dvo_dpb_.value()).set_bit_banging(true);
  }
  if (!dvo_devices_.has_value() || dvo_devices_->spec() == nullptr || dvo_devices_->spec()->port != c.info.port) return;
  c.dvo_chip = dvo_devices_->chip();
  c.driven = c.dvo_chip != nullptr;
  if (!c.driven) [[unlikely]] return;
  if (c.dvo_chip->type() == DvoType::Tmds) {
    // The monitor's DDC is on GMBUS_PIN_DPC.
    if (gmbus_pin_present(chip, GmbusPin::DpC)) c.ddc.emplace(io_, GmbusPin::DpC);
    c.type = ConnectorType::Dvi;
  } else {
    // An LVDS chip's panel runs the mode the firmware drives through the port (read before step 9 switches the firmware's pipes off).
    c.type = ConnectorType::Internal;
    c.dvo_fixed = dvo_firmware_mode(io_, c.info.port, readout_clocks());
  }
}

void IntelDisplayLegacyDisplayDevice::detect_dvo(Connector& c) {
  if (c.dvo_chip == nullptr) [[unlikely]] return;
  bool attached = false;
  if (c.dvo_chip->detect(&attached) != DisplayStatus::Ok || !attached) return;   // a chip that stops answering: no monitor
  // A TMDS monitor's EDID (none: the DMT modes); an LVDS chip's panel is always there.
  if (c.dvo_chip->type() == DvoType::Tmds && c.ddc.has_value()) read_edid_over(c, c.ddc.value());
  c.connected = true;
}

void IntelDisplayLegacyDisplayDevice::detect_tv(Connector& c) {
  // Section 12.13.4: load detection on the pipe that drives the TV, else on a free pipe lit for the duration with a plan of the
  // standard (any source size; 640x480 is offered by every standard). No free pipe: not detectable now, reported disconnected.
  IntelDisplayLegacyGmchModeSet* gmch = pipes_.gmch();
  if (!tv_.has_value() || gmch == nullptr) [[unlikely]] return;
  const tv::TvMode& mode = tv_mode(tv_standard_);
  TvSettings settings;
  settings.standard = tv_standard_;
  settings.connector = mode.component_only ? TvConnector::Component : TvConnector::Composite;
  LegacyMode probe = tv_native_mode(mode);
  probe.hdisplay = 640;
  probe.vdisplay = 480;
  const Optional<TvPlan> plan = plan_tv(io_.platform(), settings, probe);
  if (!plan.has_value()) [[unlikely]] return;
  c.tv.reset();
  IntelDisplayLegacyTvEncoder& encoder = c.tv.emplace(tv_.value(), plan.value());
  Optional<TvConnector> found;
  const DisplayStatus status = detect_tv_connector(*gmch, encoder, &irq_, &found);
  c.tv.reset();
  if (status != DisplayStatus::Ok || !found.has_value()) return;
  c.tv_connector = found.value();
  c.type = found.value() == TvConnector::Component ? ConnectorType::Component : ConnectorType::Composite;
  c.connected = true;
}

Optional<TvPlan> IntelDisplayLegacyDisplayDevice::tv_plan_for(const Connector& c, const LegacyMode& mode) const {
  for (uint32_t i = 0; i < c.mode_count; ++i) {
    if (!same_timing(c.modes[i], mode)) continue;
    TvSettings settings;
    settings.standard = tv_standard_;
    settings.connector = c.tv_connector;
    return plan_tv(io_.platform(), settings, c.tv_requested[i]);
  }
  return {};
}

void IntelDisplayLegacyDisplayDevice::collect_tv_modes(Connector& c) {
  // The source sizes a TV connector offers (the TV standard has one timing; the encoder scales the source into it, 12.13.4 step 4):
  // each requested at the standard's refresh, kept as the pipe mode its plan gives when the pipe can run it. The preferred one is the
  // largest that fits the picture area inside the default margins (no downscaling), else the first offered.
  struct Size {
    uint16_t width, height;
  };
  constexpr Size kSizes[] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1920, 1080}};
  const tv::TvMode& tv = tv_mode(tv_standard_);
  const LegacyMode native = tv_native_mode(tv);
  TvSettings settings;
  settings.standard = tv_standard_;
  settings.connector = c.tv_connector;
  const uint32_t area_width = native.hdisplay > settings.margins.left + settings.margins.right
                                  ? native.hdisplay - settings.margins.left - settings.margins.right : 0;
  const uint32_t area_height = native.vdisplay > settings.margins.top + settings.margins.bottom
                                   ? native.vdisplay - settings.margins.top - settings.margins.bottom : 0;
  uint64_t best_area = 0;
  for (const Size& size : kSizes) {
    if (c.mode_count >= kLegacyConnectorModes) [[unlikely]] break;
    LegacyMode requested = native;
    requested.hdisplay = size.width;
    requested.vdisplay = size.height;
    const Optional<TvPlan> plan = plan_tv(io_.platform(), settings, requested);
    if (!plan.has_value()) continue;
    if (!mode_drivable(c, pipe_for(c), plan->pipe_mode)) continue;
    c.modes[c.mode_count] = plan->pipe_mode;
    c.tv_requested[c.mode_count] = requested;
    const uint64_t area = uint64_t{size.width} * size.height;
    if (size.width <= area_width && size.height <= area_height && area > best_area) {
      best_area = area;
      c.preferred = c.mode_count;
    }
    ++c.mode_count;
  }
}

bool IntelDisplayLegacyDisplayDevice::set_tv_standard(TvStandard standard) {
  kernel::ScopedMutex lock(mutex_);
  if (static_cast<uint8_t>(standard) >= kTvStandardCount || !tv_standard_supported(io_.platform(), standard)) [[unlikely]] return false;
  if (standard == tv_standard_) return true;
  tv_standard_ = standard;
  if (!initialized_) return true;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    Connector& c = connectors_[i];
    if (c.info.kind != OutputKind::Tv || !c.driven) continue;
    const Optional<uint8_t> head = head_of(i);
    if (!head.has_value()) {
      (void)detect(c);
      continue;
    }
    // The TV on the screen: its modes in the new standard (the connector load detection found stays), then the same size again.
    const uint32_t width = heads_[head.value()].mode.hdisplay, height = heads_[head.value()].mode.vdisplay;
    collect_modes(c);
    if (c.mode_count == 0) [[unlikely]] {
      c.connected = false;
      error_ = LegacyDisplayError::NoMode;
      return false;
    }
    const int32_t m = find_mode(c, width, height, 0);
    if (layout_) {
      // In a layout the TV keeps its rectangle: the same size or nothing (its pipe goes dark).
      if (m < 0) [[unlikely]] {
        psr_off();
        dark_head(head.value());
        psr_on();
        error_ = LegacyDisplayError::NoMode;
        return false;
      }
      if (!relight_head(head.value(), c.modes[m])) [[unlikely]] return false;
      continue;
    }
    Request request;
    request.connector = i;
    request.pipe = pipe_for(c);
    request.bpc = bpc_for(c);
    request.mode = c.modes[m >= 0 ? static_cast<uint32_t>(m) : c.preferred];
    if (!light(request, false)) [[unlikely]] return false;
    build_desktop_modes();
  }
  return true;
}

void IntelDisplayLegacyDisplayDevice::build_avi(Connector& c, const LegacyMode& mode) {
  HdmiMode m;
  m.clock_khz = mode.clock_khz;
  m.hdisplay = mode.hdisplay;
  m.vdisplay = mode.vdisplay;
  m.htotal = mode.htotal;
  m.vtotal = mode.vtotal;
  m.interlaced = mode.interlace;
  Hdmi::avi_infoframe(m, ByteView(c.avi, sizeof c.avi));
}

uint8_t IntelDisplayLegacyDisplayDevice::choose_vlv_pps(uint8_t port) const {
  // Section 12.16: the sequencer of the pipe the firmware runs the port on, else the one whose port select already names the port (the
  // firmware bound it), else pipe A's (the board has one eDP port, so no other port holds it).
  const Optional<reg::Reg> port_reg = dp_port_register(io_.chip(), port);
  if (port_reg.has_value()) {
    const uint32_t value = io_.read(port_reg.value());
    if ((value & reg::kDpPortEn) != 0) {
      const uint32_t pipe = io_.platform() == Platform::Cherryview ? reg::kDpPipeSelMaskChv.take(value)
                                                                    : ((value & reg::kDpPipeSelMask) != 0 ? 1u : 0u);
      if (pipe < 2) return static_cast<uint8_t>(pipe);
    }
  }
  for (uint8_t instance = 0; instance < 2; ++instance) {
    if (reg::kPanelPortSelectMask.take(io_.read(reg::kPpOnDelays, instance)) == port) return instance;
  }
  return 0;
}

DisplayStatus IntelDisplayLegacyDisplayDevice::kick_vlv_pps() {
  // The kick needs the port off; a port the firmware left on has its sequencer latched already (it drives the panel through it).
  const Optional<reg::Reg> port_reg = dp_port_register(io_.chip(), vlv_pps_port_);
  if (!port_reg.has_value() || !vlv_pps_pipe_.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  if ((io_.read(port_reg.value()) & reg::kDpPortEn) != 0) return DisplayStatus::Ok;
  return vlv_pps_kick(io_, vlv_pps_port_, vlv_pps_pipe_.value(), &chv_phy_, &chv_dpll_md_);
}

DisplayStatus IntelDisplayLegacyDisplayDevice::setup_vlv_edp_pps(uint8_t* pipe) {
  // Section 12.16 on Valleyview/Cherryview: before the first use (the AUX of the detection needs VDD) one of the two sequencers is
  // picked for the eDP port, its delays and port select programmed, and the kick makes it latch the port. The eDP output then always
  // runs on that sequencer's pipe (pipe_for), so the binding holds for every mode set.
  uint8_t port = 0;
  for (const OutputInfo& info : outputs_.view()) {
    if (info.kind == OutputKind::Edp) {
      port = info.port;
      break;
    }
  }
  if (port != kPortB && port != kPortC) [[unlikely]] return DisplayStatus::InvalidArgument;
  const uint8_t instance = choose_vlv_pps(port);
  pps_.emplace(io_, instance);
  const PpsDelays delays = choose_edp_delays(vbt_.edp.pps, pps_->read_delays());
  DisplayStatus status = pps_->program(port == kPortB ? PpsPort::DpB : PpsPort::DpC, delays, engine_->clocks().rawclk_khz);
  vlv_pps_port_ = port;
  vlv_pps_pipe_ = instance;
  if (status == DisplayStatus::Ok) status = kick_vlv_pps();
  if (status != DisplayStatus::Ok) [[unlikely]] {
    // The panel cannot be powered through an unbound sequencer: the eDP connector is not driven; the other outputs go on.
    pps_.reset();
    vlv_pps_pipe_.reset();
    return status;
  }
  *pipe = instance;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDisplayDevice::setup_panel() {
  // Section 7.1 step 7: the panel power sequencer (one on these parts' panel paths, Valleyview/Cherryview the one bound to the eDP
  // port) and the backlight PWM.
  const Platform p = io_.platform();
  const bool lvds_or_edp = outputs_.has(OutputKind::Lvds) || outputs_.has(OutputKind::Edp);
  // A DSI panel whose VBT names the display PWM (12.22.3): the Valleyview/Cherryview PWM of the panel's pipe, no sequencer (the panel's
  // power comes from its sequences and GPIOs).
  const bool dsi_pwm = !lvds_or_edp && dsi_ready_ &&
                       dsi_backlight_kind(vbt_.bdb_version, vbt_.backlight.control_type) == DsiBacklightKind::DisplayPwm;
  if (!lvds_or_edp && !dsi_pwm) return DisplayStatus::Ok;
  DisplayStatus status = DisplayStatus::Ok;
  uint8_t pipe = 0;
  uint8_t transcoder = 0;
  if (dsi_pwm) {
    pipe = dsi_config_.ports == kDsiPortC ? 1 : 0;
    transcoder = pipe;
  } else if (is_vlv_or_chv(p)) {
    panel_status_ = setup_vlv_edp_pps(&pipe);
    if (panel_status_ != DisplayStatus::Ok) [[unlikely]] return DisplayStatus::Ok;   // recorded; the eDP connector is not driven
    transcoder = pipe;
  } else if (outputs_.has(OutputKind::Lvds)) {
    pps_.emplace(io_, 0);
    lvds_.emplace(io_);
    // The LVDS delays are the firmware's (the VBT carries none on these parts that the unit reads).
    status = pps_->adopt_lvds_firmware_values();
    pipe = is_gmch(p) ? 1 : 0;
    transcoder = pipe;
  } else {
    pps_.emplace(io_, 0);
    const PpsDelays delays = choose_edp_delays(vbt_.edp.pps, pps_->read_delays());
    status = pps_->program(PpsPort::DpA, delays, engine_->clocks().rawclk_khz);
    transcoder = is_ddi(p) ? static_cast<uint8_t>(kTranscoderEdp) : 0;
  }
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (!vbt_.backlight.present) return DisplayStatus::Ok;
  backlight_.emplace(io_, config_.pci, config_.device);
  BacklightSetup setup;
  setup.pipe = pipe;
  setup.transcoder = transcoder;
  setup.pwm_hz = vbt_.backlight.pwm_hz != 0 ? vbt_.backlight.pwm_hz : kDefaultPwmHz;
  setup.active_low = vbt_.backlight.active_low;
  setup.combination = backlight_->combination_left_on();
  setup.clocks.cdclk_khz = engine_->clocks().cdclk_khz;
  setup.clocks.rawclk_khz = engine_->clocks().rawclk_khz;
  const DisplayStatus backlight = backlight_->setup(setup);
  backlight_ready_ = backlight == DisplayStatus::Ok;
  if (!backlight_ready_) [[unlikely]] backlight_.reset();   // the panel still lights, without backlight control
  return DisplayStatus::Ok;
}

bool IntelDisplayLegacyDisplayDevice::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (initialized_) return true;
  error_ = LegacyDisplayError::None;
  if (!config_.allocator || !config_.host || !pipes_.valid()) [[unlikely]] {
    error_ = LegacyDisplayError::BadConfig;
    return false;
  }
  const Chip& chip = io_.chip();
  // Section 1.5 and 8 first: the outputs decide the PCH reference clock inputs of step 6. The straps and fuses of the PCH platforms
  // need no power well; on Haswell/Broadwell and Valleyview/Cherryview the list is read again after the power-up.
  outputs_ = enumerate_outputs(chip, fused_capabilities(chip, read_fuses(*config_.registers, chip)), read_fuses(*config_.registers, chip),
                               read_port_straps(io_), vbt_);
  EngineConfig e;
  e.pci = config_.pci;
  e.vga_ports = config_.vga_ports;
  e.chv_phy = &chv_phy_;
  e.interrupts = &irq_;
  e.pipes = pipes_.lifecycle();
  e.clock_gating.fdi_rx_polarity_reversed = vbt_.fdi_rx_polarity_inverted;
  e.dref.has_panel = outputs_.has(OutputKind::Lvds) || outputs_.has(OutputKind::Edp);
  e.dref.panel_uses_ssc = vbt_.lvds_use_ssc;
  e.dref.has_cpu_edp = outputs_.has(OutputKind::Edp, 0);
  e.dref.ck505 = vbt_.display_clock_mode;
  e.vga_present = outputs_.has(OutputKind::Vga);
  engine_.emplace(io_, e);
  engine_status_ = engine_->initialize();
  if (engine_status_ != DisplayStatus::Ok) [[unlikely]] {
    error_ = LegacyDisplayError::Engine;
    return false;
  }
  outputs_ = enumerate_outputs(chip, fused_capabilities(chip, engine_->fuses()), engine_->fuses(), read_port_straps(io_), vbt_);
  // Step 7, then step 9's outputs with their buses (the DSI panel's VBT blocks first: its backlight may use the display PWM).
  setup_dsi();
  const DisplayStatus panel = setup_panel();
  if (panel != DisplayStatus::Ok) [[unlikely]] {
    engine_status_ = panel;
    error_ = LegacyDisplayError::Engine;
    return false;
  }
  setup_dsi_backlight();
  engine_->save_panel_registers();
  build_connectors();
  IntelDisplayLegacyCrtDetect crt(io_);
  (void)crt.reset();   // the ADPA hotplug configuration (PCH, Valleyview); nothing on GMCH
  for (uint32_t i = 0; i < connector_count_; ++i) (void)detect(connectors_[i]);
  // The brightness the panel starts at: the DPCD's current level when the panel reports one, else the maximum.
  if (dpcd_backlight_.has_value()) {
    const BrightnessRange range = brightness_range();
    const uint32_t current = dpcd_backlight_->current_level();
    const bool usable = !dpcd_backlight_->driven_by_pin() && current != 0 && current >= range.min && current <= range.max;
    brightness_level_ = usable ? current : range.max;
  } else if (dsi_backlight_.has_value()) {
    brightness_level_ = dsi_backlight_->max_level();
  } else if (backlight_ready_) {
    brightness_level_ = backlight_->max_level();
  }

  // Step 9: the firmware's pipes.
  const ReadoutClocks clocks = readout_clocks();
  PipeReadout firmware[kMaxPipes];
  uint8_t firmware_count = 0;
  for (uint8_t pipe = 0; pipe < pipes_.pipe_count(); ++pipe) {
    PipeReadout r;
    if (read_pipe(io_, pipe, clocks, &r) == DisplayStatus::Ok) firmware[firmware_count++] = r;
  }
  // Section 12.22: the panel's board GPIOs taken over in the state the firmware left (the panel on when a port of it is device-ready).
  if (dsi_runner_.has_value()) (void)dsi_runner_->take_over(dsi_firmware_pipe(firmware, firmware_count).has_value());   // the power-on
                                                                                                                        // sequence sets them again
  uint8_t firmware_pipe = 0xFF;
  const Optional<uint32_t> primary = choose_primary(firmware, firmware_count, &firmware_pipe);
  // Step 10: interrupts and hotplug (before the mode set, whose vblank events need them installed).
  irq_.install();
  installed_ = true;
  apply_hotplug_pins();
  if (!primary.has_value()) [[unlikely]] {
    for (uint8_t i = 0; i < firmware_count; ++i) (void)pipes_.switch_off_firmware_pipe(firmware[i].pipe, clocks);
    irq_.uninstall();
    installed_ = false;
    error_ = LegacyDisplayError::NoDisplay;
    return false;
  }
  Connector& c = connectors_[primary.value()];
  Request request;
  request.connector = primary.value();
  request.pipe = pipe_for(c);
  request.bpc = bpc_for(c);
  request.mode = c.modes[c.preferred];
  bool keep = false;
  if (firmware_pipe != 0xFF) {
    // Fastboot: the mode the firmware runs on the connector, on its pipe.
    for (uint8_t i = 0; i < firmware_count; ++i) {
      const PipeReadout& r = firmware[i];
      if (r.pipe != firmware_pipe) continue;
      if (c.info.kind == OutputKind::Dsi) {
        // Section 12.22: a DSI pipe is never adopted (the readout sees neither the port nor the DSI PLL, and gives the pipe mode, not
        // the panel's): the take-over runs the output's disable steps on the firmware's pipe and lights the panel mode there.
        if (!dsi_plan_for(c.modes[c.preferred], r.pipe).has_value()) break;
        request.pipe = r.pipe;
        keep = true;
        break;
      }
      if (r.mode.clock_khz == 0) continue;
      // A TV pipe runs the plan of a source mode, an SDVO panel's pipe the chip's input timing: the readout gives back neither output
      // mode (12.13.2, 12.13.4), so they are lit again from their own modes.
      if (c.info.kind == OutputKind::Tv || (c.info.kind == OutputKind::Sdvo && sdvo_output_kind(c.sdvo_output) == SdvoOutputKind::Lvds)) break;
      if (!mode_drivable(c, r.pipe, r.mode)) break;
      if (c.info.kind == OutputKind::Edp && vlv_pps_pipe_.has_value() && r.pipe != vlv_pps_pipe_.value()) break;   // 12.16
      request.pipe = r.pipe;
      request.mode = r.mode;
      if (r.bpc != 0) request.bpc = r.bpc;
      keep = true;
      add_mode(c, r.mode, false);
    }
  }
  // Every other pipe the firmware lit goes off (step 9).
  for (uint8_t i = 0; i < firmware_count; ++i) {
    if (keep && firmware[i].pipe == request.pipe) continue;
    if (!firmware[i].active) continue;
    (void)pipes_.switch_off_firmware_pipe(firmware[i].pipe, clocks);
  }
  // Step 11: the watermarks come with the mode set.
  if (!light(request, keep)) [[unlikely]] {
    irq_.uninstall();
    installed_ = false;
    return false;
  }
  build_desktop_modes();
  initialized_ = true;
  return true;
}

void IntelDisplayLegacyDisplayDevice::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (installed_) irq_.uninstall();
  installed_ = false;
}

ReadoutClocks IntelDisplayLegacyDisplayDevice::readout_clocks() const {
  ReadoutClocks clocks;
  clocks.dref_khz = pll_reference_khz(io_.platform());
  clocks.ssc_khz = vbt_.lvds_ssc_khz != 0 ? vbt_.lvds_ssc_khz : clocks.dref_khz;
  return clocks;
}

Optional<uint32_t> IntelDisplayLegacyDisplayDevice::choose_primary(const PipeReadout* firmware, uint8_t firmware_count,
                                                                   uint8_t* firmware_pipe) const {
  // The connector the firmware lit (a panel first), else the panel, else the first connected monitor.
  // A plain index with a "none" value rather than an Optional: GCC's -Wmaybe-uninitialized misreads the Optional's storage here.
  constexpr uint32_t kNoConnector = 0xFFFFFFFFu;
  uint32_t lit = kNoConnector;
  // The readout does not see DSI ports: a DSI panel is the firmware's when a port of it is device-ready (on that pipe).
  const Optional<uint8_t> dsi_pipe = dsi_firmware_pipe(firmware, firmware_count);
  for (uint8_t i = 0; i < firmware_count; ++i) {
    const PipeReadout& r = firmware[i];
    const bool dsi_here = dsi_pipe.has_value() && dsi_pipe.value() == r.pipe;
    if (!r.active || (r.outputs == 0 && !dsi_here)) continue;
    for (uint32_t k = 0; k < connector_count_; ++k) {
      const Connector& c = connectors_[k];
      const bool shown = c.info.kind == OutputKind::Dsi ? dsi_here : (r.outputs & c.info.output_bit) != 0;
      if (!c.driven || !c.connected || c.mode_count == 0 || !shown || is_mst_stream(c)) continue;
      const bool dp_kind = c.info.kind == OutputKind::DisplayPort || c.info.kind == OutputKind::Edp;
      if (is_ddi(io_.platform()) && c.info.kind != OutputKind::Vga && dp_kind != r.dp) continue;   // DP and HDMI share a DDI bit
      // A panel before other monitors, and a lit DSI panel before every other output: it must go through its own take-over.
      const bool dsi_first = c.info.kind == OutputKind::Dsi && lit != kNoConnector && connectors_[lit].info.kind != OutputKind::Dsi;
      if (lit == kNoConnector || (is_panel(c) && !is_panel(connectors_[lit])) || dsi_first) {
        lit = k;
        *firmware_pipe = r.pipe;
      }
    }
  }
  if (lit != kNoConnector) return lit;
  for (uint32_t k = 0; k < connector_count_; ++k) {
    const Connector& c = connectors_[k];
    if (c.driven && c.connected && c.mode_count != 0 && is_panel(c)) return k;
  }
  for (uint32_t k = 0; k < connector_count_; ++k) {
    const Connector& c = connectors_[k];
    if (c.driven && c.connected && c.mode_count != 0) return k;
  }
  return {};
}

// --- Detection

void IntelDisplayLegacyDisplayDevice::read_edid_over(Connector& c, II2cBus& bus) {
  ByteBuffer edid(*config_.allocator);
  c.edid_bytes = 0;
  if (!i2c_edid::read(bus, &edid)) return;
  const ConstByteView data = edid.view();
  const uint64_t take = data.size() < kLegacyEdidBytes ? data.size() : kLegacyEdidBytes;
  ByteView(c.edid, kLegacyEdidBytes).first(take).copy_from(data.first(take));
  c.edid_bytes = static_cast<uint32_t>(take);
}

bool IntelDisplayLegacyDisplayDevice::detect(Connector& c) {
  const bool was = c.connected;
  const uint32_t old_modes = c.mode_count;
  const uint32_t old_edid = c.edid_bytes;
  c.connected = false;
  c.hdmi_sink = false;
  c.edid_bytes = 0;
  c.caps = Dpcd::Capabilities{};
  if (!c.driven) {
    c.mode_count = 0;
    return was;
  }
  switch (c.info.kind) {
    case OutputKind::Vga: {
      IntelDisplayLegacyCrtDetect crt(io_);
      bool hot = false;
      const DisplayStatus status = crt.detect_hotplug(&hot);
      if (c.ddc.has_value()) read_edid_over(c, c.ddc.value());
      // With a hotplug detect its answer counts (an EDID needs no DAC load); without one a monitor that answers DDC is there.
      c.connected = status == DisplayStatus::Ok ? (hot || c.edid_bytes != 0) : c.edid_bytes != 0;
      break;
    }
    case OutputKind::Hdmi:
      if (c.ddc.has_value()) read_edid_over(c, c.ddc.value());
      c.connected = c.edid_bytes != 0;
      break;
    case OutputKind::DisplayPort:
    case OutputKind::Edp: {
      if (is_mst_stream(c)) {
        detect_mst_stream(c);
        break;
      }
      Dpcd::Capabilities caps;
      if (c.aux.has_value() && Dpcd::read_capabilities(c.aux.value(), c.info.kind == OutputKind::Edp, &caps) && caps.valid &&
          caps.revision != 0 && caps.max_lanes != 0) {
        c.caps = caps;
        // A branch device: its monitors are the stream connectors; the port's own connector shows nothing.
        if (detect_mst_port(c)) break;
        c.connected = true;
        read_edid_over(c, c.aux.value());
        if (c.info.kind == OutputKind::Edp) setup_dpcd_backlight(c);
      } else if (c.mst.has_value() && c.mst->streams() == 0) {
        // The branch device went away with no stream on it: its stream connectors report nothing from now on.
        c.mst.reset();
      }
      break;
    }
    case OutputKind::Sdvo: detect_sdvo(c); break;
    case OutputKind::Dvo: detect_dvo(c); break;
    case OutputKind::Tv: detect_tv(c); break;
    case OutputKind::Lvds:
      // The panel is there whenever the board has it (the strap and the VBT said so); its EDID, when it has one, on the panel pin.
      if (c.ddc.has_value()) read_edid_over(c, c.ddc.value());
      c.connected = true;
      break;
    case OutputKind::Dsi:
      // Section 12.22: the panel of block 52 is there whenever it is driven (a DSI panel has no EDID; its mode is the VBT's).
      c.connected = true;
      break;
    default: break;
  }
  if (c.edid_bytes != 0) {
    EdidInfo info;
    if (parse_edid(ConstByteView(c.edid, c.edid_bytes), &info) && info.valid) c.hdmi_sink = info.hdmi;
  }
  if (c.info.kind == OutputKind::Sdvo && c.hdmi_sink && c.type == ConnectorType::Dvi) c.type = ConnectorType::Hdmi;
  collect_modes(c);
  if (c.mode_count == 0) c.connected = false;
  return was != c.connected || old_modes != c.mode_count || old_edid != c.edid_bytes;
}

void IntelDisplayLegacyDisplayDevice::add_mode(Connector& c, const LegacyMode& mode, bool preferred) {
  for (uint32_t i = 0; i < c.mode_count; ++i) {
    if (same_timing(c.modes[i], mode)) {
      if (preferred) c.preferred = i;
      return;
    }
  }
  if (c.mode_count >= kLegacyConnectorModes) return;
  if (!mode_drivable(c, pipe_for(c), mode)) return;
  c.modes[c.mode_count] = mode;
  if (preferred || c.mode_count == 0) c.preferred = c.mode_count;
  ++c.mode_count;
}

void IntelDisplayLegacyDisplayDevice::collect_modes(Connector& c) {
  c.mode_count = 0;
  c.preferred = 0;
  if (!c.driven) return;
  if (c.info.kind == OutputKind::Tv) {
    collect_tv_modes(c);
    return;
  }
  if (dvo_lvds(c)) {
    // An LVDS chip's panel: the mode the firmware drove; without one the DMT modes the chip takes (the NS2501 has values for exactly
    // those three, the IVCH and CH7017 scale to their panel).
    if (c.dvo_fixed.has_value()) {
      add_mode(c, c.dvo_fixed.value(), true);
      return;
    }
    for (const DmtMode& d : kDmtModes) add_mode(c, dmt_mode(d), false);
    return;
  }
  if (c.info.kind == OutputKind::Lvds || c.info.kind == OutputKind::Edp || c.info.kind == OutputKind::Dsi) {
    // A panel runs its fixed mode (section 8: the VBT's), else the first detailed timing of its EDID, else what the firmware lit.
    if (vbt_.panel.has_mode) add_mode(c, vbt_.panel.fixed_mode, true);
  }
  if (c.info.kind == OutputKind::Sdvo && sdvo_output_kind(c.sdvo_output) == SdvoOutputKind::Lvds && vbt_.sdvo_panel.has_mode) {
    add_mode(c, vbt_.sdvo_panel.fixed_mode, true);
  }
  // The detailed timings of the EDID: the four descriptors of the base block (the first is the preferred mode), then those of the
  // CTA extensions (from the offset in byte 2).
  const ConstByteView edid(c.edid, c.edid_bytes);
  bool first = c.mode_count == 0;
  if (c.edid_bytes >= 128) {
    for (uint32_t offset = 54; offset + 18 <= 126; offset += 18) {
      const Optional<LegacyMode> mode = vbt_decode_dtd(edid.subview(offset, 18), nullptr, nullptr);
      if (mode.has_value()) {
        add_mode(c, mode.value(), first);
        first = false;
      }
    }
    for (uint32_t block = 1; (block + 1) * 128 <= c.edid_bytes; ++block) {
      const ConstByteView ext = edid.subview(block * 128, 128);
      if (ext[0] != 0x02) continue;   // only CTA extensions carry DTDs here
      const uint32_t start = ext[2];
      if (start < 4) continue;
      for (uint32_t offset = start; offset + 18 <= 127; offset += 18) {
        const Optional<LegacyMode> mode = vbt_decode_dtd(ext.subview(offset, 18), nullptr, nullptr);
        if (mode.has_value()) add_mode(c, mode.value(), false);
      }
    }
  }
  if (is_panel(c)) return;
  // The DMT modes the EDID names without a timing (established/standard timings), or every one of them for a monitor without EDID.
  EdidInfo info;
  const bool parsed = c.edid_bytes != 0 && parse_edid(edid, &info) && info.valid;
  for (const DmtMode& d : kDmtModes) {
    const bool named = parsed && info.find_timing(d.h[0], d.v[0], 60000) >= 0;
    if (!parsed || named) add_mode(c, dmt_mode(d), false);
  }
}

uint8_t IntelDisplayLegacyDisplayDevice::pipe_for(const Connector& c) const {
  // LVDS on pipe B on the GMCH parts (Gen2/Gen3 only have the panel fitter there, section 5.5); the Valleyview/Cherryview eDP panel on
  // the pipe of its power sequencer (section 12.16); everything else on pipe A.
  const Optional<uint8_t> fixed = required_pipe(c);
  return fixed.has_value() ? fixed.value() : 0;
}

uint32_t IntelDisplayLegacyDisplayDevice::bpc_for(const Connector& c) const {
  if (c.info.kind == OutputKind::Dsi) return dsi_config_.format == DsiPixelFormat::Rgb888 ? 8 : 6;   // the plan's pipe_bpc
  if (c.info.kind == OutputKind::Edp && vbt_.edp.bpp == 18) return 6;
  return 8;
}

Optional<DpLinkConfig> IntelDisplayLegacyDisplayDevice::link_for(const Connector& c, const LegacyMode& mode, uint32_t bpc) const {
  if (c.info.kind != OutputKind::DisplayPort && c.info.kind != OutputKind::Edp) return {};
  if (!c.caps.valid) return {};
  // Section 12.6/12.8: the ports of G4x, the PCH platforms and Valleyview/Cherryview reach 2.7 Gbit/s, DDI 5.4 Gbit/s.
  const uint32_t source_max = is_ddi(io_.platform()) ? 540000u : 270000u;
  Dpcd::Capabilities caps = c.caps;
  const uint8_t source_code = static_cast<uint8_t>(source_max / 27000u);
  caps.max_link_rate_code = caps.max_link_rate_code < source_code ? caps.max_link_rate_code : source_code;
  if (c.info.kind == OutputKind::Edp) caps.edp_rate_count = 0;   // the rate table needs DP_LINK_RATE_SET, which these sources lack
  const DpLinkConfig link = DpLinkConfig::choose(caps, mode.clock_khz, bpc * 3);
  if (link.lanes == 0 || link.rate_khz == 0) [[unlikely]] return {};
  return link;
}

bool IntelDisplayLegacyDisplayDevice::mode_drivable(const Connector& c, uint8_t pipe, const LegacyMode& mode) const {
  const Chip& chip = io_.chip();
  const uint32_t bpc = bpc_for(c);
  if (is_mst_stream(c)) {
    // Section 12.24: the port's trained link, the slots the mode needs on it (at most 63), the stream's own transcoder.
    const Connector& parent = connectors_[c.mst_parent];
    if (!parent.mst.has_value() || !parent.mst->probed() || mode.interlace) return false;
    const DpLinkConfig link = parent.mst->link();
    if (!mst_slots(mst_pbn(mode.clock_khz, bpc * 3), link.rate_khz, link.lanes).has_value()) return false;
    const PlanProbe probe(kOutputDdiA << c.info.port, PllOutput::DisplayPort, link, Optional<uint8_t>(c.info.port), true, false, true);
    Request r;
    r.connector = static_cast<uint32_t>(&c - connectors_);
    r.pipe = pipe;
    r.mode = mode;
    r.bpc = bpc;
    PipeTarget target = target_of(r, ScanoutMemory{}, 0);
    target.has_plane = false;
    return pipes_.check(target, probe) == PipePlanCheck::Ok;
  }
  if (c.info.kind == OutputKind::Dsi) {
    // Section 12.22: the DSI plan of the panel mode on the pipe (link clock, DSI PLL, D-PHY), then the pipe at the plan's pipe mode.
    const Optional<DsiPlan> plan = dsi_plan_for(mode, pipe);
    if (!plan.has_value()) return false;
    const uint32_t outputs = ((plan->config.ports & kDsiPortA) ? kOutputDsiA : 0u) | ((plan->config.ports & kDsiPortC) ? kOutputDsiC : 0u);
    const PlanProbe probe(outputs, PllOutput::Dsi, {}, {}, false, false);
    Request r;
    r.connector = static_cast<uint32_t>(&c - connectors_);
    r.pipe = pipe;
    r.mode = plan->pipe_mode;
    r.bpc = plan->pipe_bpc;
    PipeTarget target = target_of(r, ScanoutMemory{}, 0);
    target.has_plane = false;
    return pipes_.check(target, probe) == PipePlanCheck::Ok;
  }
  switch (c.info.kind) {
    case OutputKind::Vga:
      if (crt_mode_valid(chip, mode.clock_khz, mode.hdisplay, bpc) != CrtModeCheck::Ok) return false;
      break;
    case OutputKind::Hdmi:
      if (hdmi_mode_valid(chip, mode.clock_khz, bpc) != HdmiModeCheck::Ok) return false;
      break;
    case OutputKind::Sdvo:
      // The chip's input pixel clock range (GET_INPUT_PIXEL_CLOCK_RANGE); interlaced modes are not offered through SDVO. A panel is
      // checked at its own mode (the pipe runs the chip's preferred input timing of the same size, computed at the mode set).
      if (mode.clock_khz < c.sdvo_clock_min_khz || mode.clock_khz > c.sdvo_clock_max_khz || mode.interlace) return false;
      break;
    case OutputKind::Dvo:
      // The chip's own limits (section 12.13.3); interlaced modes are not offered through DVO.
      if (c.dvo_chip == nullptr || !c.dvo_chip->mode_valid(mode) || mode.interlace) return false;
      break;
    default: break;
  }
  const Optional<DpLinkConfig> link = link_for(c, mode, bpc);
  if ((c.info.kind == OutputKind::DisplayPort || c.info.kind == OutputKind::Edp) && !link.has_value()) return false;
  const Optional<uint8_t> dp_port =
      link.has_value() ? Optional<uint8_t>(c.info.port) : Optional<uint8_t>{};
  const PlanProbe probe(c.info.output_bit, pll_output_of(c.info.kind), link, dp_port, c.caps.enhanced_framing,
                        c.info.kind == OutputKind::Sdvo);
  Request r;
  // The connector's own index: target_of() reads its kind (the SDVO multiplier, the TV clock, the LVDS reference).
  r.connector = static_cast<uint32_t>(&c - connectors_);
  r.pipe = pipe;
  r.mode = mode;
  r.bpc = bpc;
  PipeTarget target = target_of(r, ScanoutMemory{}, 0);
  target.has_plane = false;
  return pipes_.check(target, probe) == PipePlanCheck::Ok;
}

uint8_t IntelDisplayLegacyDisplayDevice::hotplug_pin(const Connector& c) const {
  switch (c.info.kind) {
    case OutputKind::Vga: return kHotplugCrt;
    case OutputKind::Hdmi:
    case OutputKind::DisplayPort:
      if (c.info.port >= 1 && c.info.port <= 3) return static_cast<uint8_t>(kHotplugB + (c.info.port - 1));
      return kHotplugPins;
    case OutputKind::Sdvo:
      if (c.sdvo_hotplug == 0) return kHotplugPins;
      return static_cast<uint8_t>(c.info.port == 1 ? kHotplugSdvoB : kHotplugSdvoC);
    default: return kHotplugPins;   // panels do not hotplug; the rest are not driven
  }
}

// --- DisplayPort MST (12.24)

bool IntelDisplayLegacyDisplayDevice::detect_mst_port(Connector& c) {
  // Ports B to D of Haswell/Broadwell only (A is eDP, E is FDI); the sink says it is a branch in MSTM_CAP (probe() reads it).
  const uint32_t index = static_cast<uint32_t>(&c - connectors_);
  const bool port_ok = c.info.kind == OutputKind::DisplayPort && is_ddi(io_.platform()) && c.info.port >= kPortB && c.info.port <= kPortD;
  if (!port_ok || !c.aux.has_value() || c.caps.revision < 0x12) {
    c.mst.reset();
    return false;
  }
  DisplayStatus status = DisplayStatus::Ok;
  if (c.mst.has_value() && c.mst->streams() != 0) {
    // Streams run: the branch's ports are looked at again, the port and its link stay as they are.
    status = c.mst->link_address(&c.topology);
  } else {
    // The port's link for every stream: all the sink's lanes at its highest rate up to the DDI limit of 5.4 Gbit/s (12.8).
    DpLinkConfig link;
    link.lanes = c.caps.max_lanes;
    const uint32_t rate = uint32_t{c.caps.max_link_rate_code} * 27000u;
    link.rate_khz = rate < 540000u ? rate : 540000u;
    DdiDpSettings settings;
    settings.port = c.info.port;
    settings.lanes = link.lanes;
    settings.enhanced_framing = true;
    settings.reversal = c.info.lane_reversal;
    settings.a_4_lanes = engine_->fuses().ddi_a_4_lanes;
    c.mst.reset();
    c.mst.emplace(io_, c.aux.value(), c.caps, link, settings);
    status = c.mst->probe(&c.topology);
  }
  if (status != DisplayStatus::Ok) {
    // NotAvailable: an SST sink, the ordinary case. Any other failure: driven as SST (the reference falls back the same way).
    // A LINK_ADDRESS that fails while streams run leaves the lit streams as they are (the output on the screen is not probed
    // again); the others report nothing until the hub answers.
    if (c.mst->streams() == 0) c.mst.reset();
    for (uint32_t k = 0; k < connector_count_; ++k) {
      if (connectors_[k].mst_parent == index && !head_of(k).has_value()) connectors_[k].connected = false;
    }
    return c.mst.has_value();
  }
  add_mst_streams(index);
  return true;
}

void IntelDisplayLegacyDisplayDevice::add_mst_streams(uint32_t parent) {
  // One connector per output port of the branch, named after the port's connector and the branch port ("DP-1-8"), appended to the
  // list (the stream connectors are detected after their parent in every walk over the list). No room left: the port is not offered.
  const Connector& p = connectors_[parent];
  for (uint32_t i = 0; i < p.topology.port_count && i < mst::kMaxPorts; ++i) {
    const MstPort& port = p.topology.ports[i];
    if (port.input) continue;
    bool known = false;
    for (uint32_t k = 0; k < connector_count_ && !known; ++k) {
      known = connectors_[k].mst_parent == parent && connectors_[k].branch_port == port.number;
    }
    if (known || connector_count_ >= kMaxOutputs) continue;
    Connector& c = connectors_[connector_count_];
    c.info = p.info;
    c.info.ddc_pin = 0;
    c.type = ConnectorType::DisplayPort;
    c.driven = true;
    c.mst_parent = parent;
    c.branch_port = port.number;
    uint32_t n = 0;
    for (; p.name[n] != 0 && n + 4 < sizeof c.name; ++n) c.name[n] = p.name[n];
    c.name[n++] = '-';
    if (port.number >= 10) c.name[n++] = static_cast<char>('0' + port.number / 10);
    c.name[n++] = static_cast<char>('0' + port.number % 10);
    c.name[n] = 0;
    ++connector_count_;   // counted once it is whole (connector_count() reads it without the lock)
  }
}

void IntelDisplayLegacyDisplayDevice::detect_mst_stream(Connector& c) {
  // The branch port's peer from the last LINK_ADDRESS: a plugged SST sink or legacy converter is a monitor; a branch behind it is not
  // offered (only the first branch is addressed: status file). The monitor's EDID comes over REMOTE_I2C_READ; without one, the DMT
  // modes.
  Connector& parent = connectors_[c.mst_parent];
  if (!parent.mst.has_value() || !parent.mst->probed()) return;
  const MstPort* port = nullptr;
  for (uint32_t i = 0; i < parent.topology.port_count && i < mst::kMaxPorts; ++i) {
    const MstPort& p = parent.topology.ports[i];
    if (!p.input && p.number == c.branch_port) port = &p;
  }
  if (port == nullptr || !port->plugged || (port->peer != MstPeer::SstSink && port->peer != MstPeer::LegacyConverter)) return;
  c.remote_ddc.reset();
  read_edid_over(c, c.remote_ddc.emplace(parent.mst.value(), c.branch_port));
  c.connected = true;
}

void IntelDisplayLegacyDisplayDevice::retrain_mst_port(uint32_t parent) {
  Request requests[kMaxPipes];
  Head shown[kMaxPipes];
  uint32_t count = 0;
  psr_off();
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    const Head& h = heads_[pipe];
    if (!h.lit || h.connector >= connector_count_ || connectors_[h.connector].mst_parent != parent) continue;
    shown[count] = h;
    requests[count].connector = h.connector;
    requests[count].pipe = pipe;
    requests[count].mode = h.mode;
    requests[count].bpc = h.bpc;
    ++count;
  }
  for (uint32_t i = 0; i < count; ++i) dark_head(requests[i].pipe);
  for (uint32_t i = 0; i < count; ++i) {
    if (light_head(requests[i], false, shown[i].x, shown[i].y) && requests[i].pipe == pipe_) output_mode_ = requests[i].mode;
  }
  restore_brightness();
  psr_on();
  mark_all_dirty();
}

// --- Mode set

PipeTarget IntelDisplayLegacyDisplayDevice::target_of(const Request& request, const ScanoutMemory& scanout, uint32_t stride) const {
  const Connector& c = connectors_[request.connector < connector_count_ ? request.connector : 0];
  PipeTarget t;
  t.pipe = request.pipe;
  t.mode = request.mode;
  t.bpc = request.bpc;
  t.dither = request.bpc < 8;
  t.cdclk_khz = engine_->clocks().cdclk_khz;
  if (c.info.kind == OutputKind::Edp && is_ddi(io_.platform()) && c.info.port == 0) t.transcoder = kTranscoderEdp;
  if (c.info.kind == OutputKind::Edp) t.msa_timing_delay = vbt_.edp.msa_timing_delay;
  // Section 12.13: SET_CLOCK_RATE_MULT, the PLL running at the pixel clock times the multiplier.
  if (c.info.kind == OutputKind::Sdvo) t.pixel_multiplier = sdvo_pixel_multiplier(request.mode.clock_khz);
  // Section 12.13.4 step 5: the PLL runs at the TV mode's clock, 24 bpp.
  if (c.info.kind == OutputKind::Tv) {
    t.port_clock_khz = tv_mode(tv_standard_).clock;
    t.bpc = 8;
    t.dither = false;
  }
  if (c.info.kind == OutputKind::Lvds) {
    if (vbt_.lvds_use_ssc && vbt_.lvds_ssc_khz != 0) {
      t.reference = PllReference::LvdsSsc;
      t.reference_khz = vbt_.lvds_ssc_khz;
    }
    t.lvds_dual_link = lvds_.has_value() && lvds_->dual_channel(request.mode.clock_khz, -1);
  }
  t.has_plane = true;
  t.plane.plane = request.pipe;
  t.plane.pipe = request.pipe;
  t.plane.format = PixelFormat::Xrgb8888;
  t.plane.tiling = Tiling::Linear;
  t.plane.surface = scanout.ggtt;
  t.plane.stride = stride;
  t.plane.width = request.mode.hdisplay;
  t.plane.height = request.mode.vdisplay;
  t.plane.vtd = config_.vtd;
  return t;
}

bool IntelDisplayLegacyDisplayDevice::scanout_for(uint32_t width, uint32_t height, ScanoutMemory* out, uint32_t* stride) {
  ScanoutMemory memory;
  if (!config_.host->scanout(&memory)) [[unlikely]] return false;
  // Section 9: a stride of a multiple of 64 bytes, the surface at the plane's alignment.
  const uint64_t pitch = (uint64_t{width} * 4u + 63u) & ~uint64_t{63};
  const uint32_t alignment = primary_surface_alignment(io_.platform(), Tiling::Linear, false, config_.vtd);
  if (pitch > max_primary_stride(io_.platform(), PixelFormat::Xrgb8888, Tiling::Linear)) [[unlikely]] return false;
  if (alignment != 0 && (memory.ggtt & (alignment - 1)) != 0) [[unlikely]] return false;
  if (height != 0 && pitch > memory.cpu.size() / height) [[unlikely]] return false;
  *out = memory;
  *stride = static_cast<uint32_t>(pitch);
  return true;
}

IModeSetEncoder* IntelDisplayLegacyDisplayDevice::make_encoder(Connector& c, const Request& request) {
  const Platform p = io_.platform();
  const bool ddi = is_ddi(p);
  c.crt.reset();
  c.hsw_crt.reset();
  c.hdmi.reset();
  c.ddi_hdmi.reset();
  c.dp.reset();
  c.ddi_dp_encoder.reset();
  c.lvds.reset();
  c.sdvo.reset();
  c.dvo.reset();
  c.tv.reset();
  c.mst_encoder.reset();
  c.dsi.reset();
  if (!c.driven) [[unlikely]] return nullptr;
  if (is_mst_stream(c)) {
    Connector& parent = connectors_[c.mst_parent];
    if (!parent.mst.has_value() || !parent.mst->probed()) [[unlikely]] return nullptr;
    return &c.mst_encoder.emplace(parent.mst.value(), c.branch_port);
  }
  const uint32_t level = brightness_level_;
  IntelDisplayLegacyBacklight* backlight = backlight_ready_ ? &backlight_.value() : nullptr;
  if (is_panel(c)) encoder_without_pwm_ = false;   // the panel's encoder decides it; another monitor's leaves it as it is
  switch (c.info.kind) {
    case OutputKind::Vga:
      if (ddi) return &c.hsw_crt.emplace(io_, vbt_.fdi_rx_polarity_inverted);
      return &c.crt.emplace(io_);
    case OutputKind::Hdmi: {
      c.frames = InfoframeSet{};
      if (c.hdmi_sink) {
        // The AVI infoframe of the mode (CEA-861), the one packet an HDMI sink requires.
        build_avi(c, request.mode);
        c.frames.avi = ConstByteView(c.avi, sizeof c.avi);
      }
      if (ddi) {
        DdiHdmiSettings s;
        s.port = c.info.port;
        s.transcoder = request.pipe;
        s.pipe = request.pipe;
        s.dvi = !c.hdmi_sink;
        s.bpc = request.bpc;
        s.reversal = c.info.lane_reversal;
        s.vbt_level_shift = c.info.hdmi_level_shift == kVbtNoValue ? -1 : c.info.hdmi_level_shift;
        return &c.ddi_hdmi.emplace(io_, s, c.hdmi_sink ? &c.frames : nullptr);
      }
      HdmiPortSettings s;
      s.pipe = request.pipe;
      s.hdmi_sink = c.hdmi_sink;
      s.bpc = request.bpc;
      s.port_clock_khz = request.mode.clock_khz;
      return &c.hdmi.emplace(io_, c.hdmi_port.value(), c.info.port, s, c.hdmi_sink ? &c.frames : nullptr, &irq_);
    }
    case OutputKind::DisplayPort:
    case OutputKind::Edp: {
      const Optional<DpLinkConfig> link = link_for(c, request.mode, request.bpc);
      if (!link.has_value()) [[unlikely]] return nullptr;
      DpPanel panel;
      if (c.info.kind == OutputKind::Edp) {
        panel.pps = pps_.has_value() ? &pps_.value() : nullptr;
        // With the DPCD backlight the device enables it after the mode set (12.17.1), the GPU PWM with it where the panel needs one.
        encoder_without_pwm_ = dpcd_backlight_.has_value();
        panel.backlight = encoder_without_pwm_ ? nullptr : backlight;
        panel.level = level;
      }
      if (ddi) {
        DdiDpSettings s;
        s.port = c.info.port;
        s.transcoder = c.info.kind == OutputKind::Edp && c.info.port == 0 ? static_cast<uint8_t>(kTranscoderEdp) : request.pipe;
        s.pipe = request.pipe;
        s.lanes = link->lanes;
        s.enhanced_framing = c.caps.enhanced_framing;
        s.reversal = c.info.lane_reversal;
        s.a_4_lanes = engine_->fuses().ddi_a_4_lanes;
        s.edp_low_swing = c.info.kind == OutputKind::Edp && vbt_.edp.low_vswing;
        s.bpc = request.bpc;
        return &c.ddi_dp_encoder.emplace(c.ddi_dp.value(), c.aux.value(), c.caps, link.value(), s, panel);
      }
      DpPortSettings s;
      s.pipe = request.pipe;
      s.lanes = link->lanes;
      s.enhanced_framing = c.caps.enhanced_framing;
      return &c.dp.emplace(io_, c.dp_port.value(), c.info.port, c.aux.value(), c.caps, link.value(), panel, s);
    }
    case OutputKind::Lvds: {
      if (!lvds_.has_value() || !pps_.has_value()) [[unlikely]] return nullptr;
      LvdsSettings s;
      s.pipe = request.pipe;
      s.dual_channel = lvds_->dual_channel(request.mode.clock_khz, -1);
      s.panel_fitter = false;
      return &c.lvds.emplace(lvds_.value(), pps_.value(), backlight, s, level);
    }
    case OutputKind::Sdvo: {
      if (!c.sdvo_chip.has_value() || !c.sdvo_port.has_value() || c.sdvo_output == 0) [[unlikely]] return nullptr;
      SdvoOutputSettings s;
      s.output = c.sdvo_output;
      if (sdvo_output_kind(c.sdvo_output) == SdvoOutputKind::Tmds && c.hdmi_sink) {
        // Section 12.13.1: HDMI encode with the AVI infoframe in the chip's buffer.
        s.hdmi = true;
        build_avi(c, request.mode);
        s.avi = ConstByteView(c.avi, sizeof c.avi);
      }
      return &c.sdvo.emplace(io_, c.sdvo_port.value(), c.sdvo_chip.value(), s, &irq_);
    }
    case OutputKind::Dvo:
      if (c.dvo_chip == nullptr) [[unlikely]] return nullptr;
      return &c.dvo.emplace(io_, c.info.port, *c.dvo_chip);
    case OutputKind::Tv: {
      if (!tv_.has_value()) [[unlikely]] return nullptr;
      const Optional<TvPlan> plan = tv_plan_for(c, request.mode);
      if (!plan.has_value()) [[unlikely]] return nullptr;
      return &c.tv.emplace(tv_.value(), plan.value());
    }
    case OutputKind::Dsi: {
      // Section 12.22: the plan of the panel mode on the pipe, the VBT sequences (none without block 53) and the panel's backlight at
      // the kept level (the output turns it on after the panel and off before it).
      const Optional<DsiPlan> plan = dsi_plan_for(request.mode, request.pipe);
      if (!plan.has_value()) [[unlikely]] return nullptr;
      DsiOutputSetup setup;
      setup.sequences = dsi_runner_.has_value() ? &dsi_runner_.value() : nullptr;
      if (dsi_backlight_.has_value()) {
        (void)dsi_backlight_->set_level(level);   // off: only kept (Ok)
        setup.backlight = &dsi_backlight_.value();
      }
      return &c.dsi.emplace(io_, plan.value(), setup);
    }
    default: return nullptr;
  }
}

bool IntelDisplayLegacyDisplayDevice::light(const Request& request, bool take_over) {
  ScanoutMemory memory;
  uint32_t stride = 0;
  if (!scanout_for(request.mode.hdisplay, request.mode.vdisplay, &memory, &stride)) [[unlikely]] {
    error_ = LegacyDisplayError::NoScanout;
    return false;
  }
  psr_off();
  // The pictures shown before go off first (one display); their status does not stop the new mode set.
  dark_all();
  scanout_ = memory;
  stride_ = stride;
  layout_ = false;
  if (!light_head(request, take_over, 0, 0)) [[unlikely]] return false;
  primary_ = request.connector;
  pipe_ = request.pipe;
  output_mode_ = request.mode;
  restore_brightness();
  psr_on();
  set_framebuffer(memory.cpu.first(uint64_t{stride} * request.mode.vdisplay), request.mode.hdisplay, request.mode.vdisplay, stride, true);
  mark_all_dirty();
  error_ = LegacyDisplayError::None;
  return true;
}

bool IntelDisplayLegacyDisplayDevice::light_head(const Request& request, bool take_over, uint16_t x, uint16_t y) {
  Connector& c = connectors_[request.connector];
  IModeSetEncoder* encoder = make_encoder(c, request);
  if (!encoder) [[unlikely]] {
    error_ = LegacyDisplayError::ModeSet;
    mode_set_status_ = DisplayStatus::InvalidArgument;
    return false;
  }
  if (c.dsi.has_value()) {
    // Section 7.5: a Valleyview DSI panel needs CDCLK 320000 or more, raised before the target takes its clock.
    const DisplayStatus raised = raise_cdclk_for_dsi(request.pipe, c.dsi->plan().pipe_mode);
    if (raised != DisplayStatus::Ok) [[unlikely]] {
      error_ = LegacyDisplayError::ModeSet;
      mode_set_status_ = raised;
      return false;
    }
  }
  PipeTarget target = target_of(request, scanout_, stride_);
  target.plane.src_x = x;
  target.plane.src_y = y;
  if (c.dsi.has_value()) {
    // The pipe runs the plan's pipe mode (the panel mode at the DSI PLL's pipe clock) at the plan's depth.
    target.mode = c.dsi->plan().pipe_mode;
    target.bpc = c.dsi->plan().pipe_bpc;
    target.dither = target.bpc < 8;
  }
  if (c.info.kind == OutputKind::Sdvo && sdvo_output_kind(c.sdvo_output) == SdvoOutputKind::Lvds) {
    // Section 12.13.2 steps 1 and 2 (the panel path takes the same steps): the chip's preferred input timing for the panel mode is the
    // pipe mode, at the multiplier of its clock. The plane shows the panel's size, so the chip must keep the active size.
    intel_display_legacy::DisplayMode pipe_mode;
    const DisplayStatus computed = c.sdvo->compute(request.mode, &pipe_mode);
    const bool same_size = pipe_mode.hdisplay == request.mode.hdisplay && pipe_mode.vdisplay == request.mode.vdisplay;
    if (computed != DisplayStatus::Ok || !same_size) [[unlikely]] {
      error_ = LegacyDisplayError::ModeSet;
      mode_set_status_ = computed != DisplayStatus::Ok ? computed : DisplayStatus::InvalidArgument;
      return false;
    }
    target.mode = pipe_mode;
    target.pixel_multiplier = c.sdvo->pixel_multiplier();
  }
  TakeoverResult result;
  plan_check_ = PipePlanCheck::Ok;
  DisplayStatus status = take_over ? pipes_.take_over(target, *encoder, readout_clocks(), &result, &plan_check_)
                                   : pipes_.enable(target, *encoder, {}, &plan_check_);
  taken_over_ = take_over && status == DisplayStatus::Ok && result.adopted;
  takeover_mismatch_ = take_over ? result.mismatch : 0;
  // Section 12.7 step 6: a DisplayPort link that did not train is tried again at the next lower link the sink still carries the mode on
  // (an MST stream rides the link its port trained once: it has no fallback of its own).
  const bool dp_kind = (c.info.kind == OutputKind::DisplayPort || c.info.kind == OutputKind::Edp) && !is_mst_stream(c);
  for (uint32_t attempt = 0; status == DisplayStatus::LinkFailed && dp_kind && attempt < 4; ++attempt) {
    const Optional<DpLinkConfig> failed = encoder->dp_link();
    if (!failed.has_value()) break;
    const uint32_t source_max = is_ddi(io_.platform()) ? 540000u : 270000u;
    const Optional<DpLinkConfig> next = dp_fallback_link(failed.value(), c.caps, source_max, request.mode.clock_khz, request.bpc * 3);
    if (!next.has_value()) break;
    // Rebuild the encoder at the smaller link: the caps are narrowed so that the encoder's own choice lands on it.
    Dpcd::Capabilities narrowed = c.caps;
    narrowed.max_lanes = static_cast<uint8_t>(next->lanes);
    narrowed.max_link_rate_code = static_cast<uint8_t>(next->rate_khz / 27000u);
    const Dpcd::Capabilities saved = c.caps;
    c.caps = narrowed;
    encoder = make_encoder(c, request);
    c.caps = saved;
    if (!encoder) [[unlikely]] break;
    status = pipes_.enable(target, *encoder, {}, &plan_check_);
  }
  mode_set_status_ = status;
  if (status != DisplayStatus::Ok) [[unlikely]] {
    error_ = LegacyDisplayError::ModeSet;
    return false;
  }
  Head& head = heads_[request.pipe];
  head.lit = true;
  head.connector = request.connector;
  head.mode = request.mode;
  head.bpc = request.bpc;
  head.x = x;
  head.y = y;
  // Section 12.13.4: the i965GM pixel counter is unusable under the TV encoder; timestamps and frame counts come from the scan line.
  irq_.set_scanline_counter(request.pipe, c.info.kind == OutputKind::Tv && tv_needs_scanline_counter(io_.platform()));
  return true;
}

void IntelDisplayLegacyDisplayDevice::dark_head(uint8_t pipe) {
  if (pipe >= kMaxPipes || !heads_[pipe].lit) return;
  Head& head = heads_[pipe];
  if (head.connector < connector_count_ && is_panel(connectors_[head.connector])) dpcd_backlight_off();
  mode_set_status_ = pipes_.disable(pipe);
  irq_.set_scanline_counter(pipe, false);
  head.lit = false;
}

void IntelDisplayLegacyDisplayDevice::dark_all() {
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) dark_head(pipe);
}

bool IntelDisplayLegacyDisplayDevice::relight_head(uint8_t pipe, const LegacyMode& mode) {
  if (pipe >= kMaxPipes || !heads_[pipe].lit) [[unlikely]] return false;
  const Head head = heads_[pipe];
  psr_off();
  dark_head(pipe);
  Request request;
  request.connector = head.connector;
  request.pipe = pipe;
  request.mode = mode;
  request.bpc = head.bpc;
  const bool ok = light_head(request, false, head.x, head.y);
  if (ok && pipe == pipe_) output_mode_ = mode;
  restore_brightness();
  psr_on();
  mark_all_dirty();
  if (ok) error_ = LegacyDisplayError::None;
  return ok;
}

Optional<uint8_t> IntelDisplayLegacyDisplayDevice::required_pipe(const Connector& c) const {
  if (c.info.kind == OutputKind::Lvds && is_gmch(io_.platform()) && pipes_.pipe_count() > 1) return uint8_t{1};
  if (c.info.kind == OutputKind::Edp && vlv_pps_pipe_.has_value()) return vlv_pps_pipe_.value();
  return dsi_required_pipe(c);
}

Optional<uint8_t> IntelDisplayLegacyDisplayDevice::dsi_required_pipe(const Connector& c) const {
  // Section 12.22 (plan_dsi): port A drives pipe A's picture, port C pipe B's; a dual link runs on either.
  if (c.info.kind != OutputKind::Dsi || !dsi_ready_) return {};
  if (dsi_config_.ports == kDsiPortA) return uint8_t{0};
  if (dsi_config_.ports == kDsiPortC) return uint8_t{1};
  return {};
}

Optional<DsiPlan> IntelDisplayLegacyDisplayDevice::dsi_plan_for(const LegacyMode& mode, uint8_t pipe) const {
  if (!dsi_ready_) return {};
  return plan_dsi(io_.chip(), dsi_config_, mode, pipe);
}

Optional<uint8_t> IntelDisplayLegacyDisplayDevice::dsi_firmware_pipe(const PipeReadout* firmware, uint8_t firmware_count) const {
  // A port of the panel left device-ready by the firmware: the panel is on, on the pipe its port drives (a dual link: the active one
  // of pipes A and B that the readout sees no other output on).
  if (!dsi_ready_) return {};
  bool ready = false;
  for (uint8_t port = 0; port < 2; ++port) {
    if (dsi_config_.ports & (1u << port)) ready = ready || (io_.read(dsi::kMipiDeviceReady, port) & dsi::kDeviceReady) != 0;
  }
  if (!ready) return {};
  const Optional<uint8_t> fixed = dsi_config_.ports == kDsiPortA ? Optional<uint8_t>(uint8_t{0})
                                  : dsi_config_.ports == kDsiPortC ? Optional<uint8_t>(uint8_t{1})
                                                                   : Optional<uint8_t>{};
  if (fixed.has_value()) return fixed;
  for (uint8_t i = 0; i < firmware_count; ++i) {
    if (firmware[i].active && firmware[i].pipe < 2 && firmware[i].outputs == 0) return firmware[i].pipe;
  }
  return {};
}

DisplayStatus IntelDisplayLegacyDisplayDevice::raise_cdclk_for_dsi(uint8_t pipe, const LegacyMode& pipe_mode) {
  if (io_.platform() != Platform::Valleyview || engine_->clocks().cdclk_khz >= 320000) return DisplayStatus::Ok;
  // The pipes that stay lit keep their own minimum (choose_cdclk takes the largest); the CDCLK only goes up here.
  PipeDemand demands[kMaxPipes];
  uint32_t count = 0;
  for (uint8_t p = 0; p < kMaxPipes; ++p) {
    const Head& h = heads_[p];
    if (!h.lit || p == pipe || h.connector >= connector_count_) continue;
    demands[count].pixel_rate_khz = h.mode.clock_khz;
    demands[count].dsi = connectors_[h.connector].info.kind == OutputKind::Dsi;
    ++count;
  }
  demands[count].pixel_rate_khz = pipe_mode.clock_khz;
  demands[count].dsi = true;
  ++count;
  return engine_->change_cdclk(ArrayView<const PipeDemand>(demands, count));
}

void IntelDisplayLegacyDisplayDevice::setup_dsi() {
  // Section 12.22 and 8: block 52 for the DSI child's panel, block 53 for its sequences (the Valleyview/Cherryview fix-up applied).
  dsi_ready_ = false;
  dsi_runner_.reset();
  dsi_config_status_ = DsiConfigStatus::NoDsiChild;
  dsi_sequences_status_ = DsiSequencesStatus::NoBlock;
  if (!is_vlv_or_chv(io_.platform()) || !outputs_.has(OutputKind::Dsi)) return;
  Vbt vbt;
  if (config_.vbt_image.size() == 0 || Vbt::open(config_.vbt_image, &vbt) != VbtStatus::Ok) [[unlikely]] {
    dsi_config_status_ = DsiConfigStatus::BadVbt;
    return;
  }
  dsi_config_status_ = parse_dsi_config(vbt, vbt_, &dsi_config_);
  if (dsi_config_status_ != DsiConfigStatus::Ok) [[unlikely]] return;
  ConstByteView block;
  if (!vbt.find_block(static_cast<uint8_t>(vbt::kBdbMipiSequence), &block)) [[unlikely]] {
    dsi_config_status_ = DsiConfigStatus::BadVbt;
    return;
  }
  dsi_sequences_status_ = DsiSequences::parse(block, vbt_.panel.type, &dsi_sequences_);
  if (dsi_sequences_status_ == DsiSequencesStatus::Ok) {
    (void)dsi_sequences_.fixup(!dsi_config_.command_mode);   // true when it split the init-OTP sequence
    DsiSequenceSetup setup;
    setup.ports = dsi_config_.ports;
    setup.board = dsi_config_.board;
    setup.i2c = config_.dsi_i2c;
    setup.pmic = config_.dsi_pmic;
    setup.gpio = config_.dsi_gpio;
    dsi_runner_.emplace(io_, dsi_sequences_, setup);
  } else if (dsi_sequences_status_ != DsiSequencesStatus::NoBlock) [[unlikely]] {
    return;   // sequences that do not parse cannot power the panel: it is not driven
  }
  dsi_ready_ = true;
}

void IntelDisplayLegacyDisplayDevice::setup_dsi_backlight() {
  // Section 12.22.3: the control type of block 43 picks the PMIC PWM, the LPSS PWM, DCS brightness or the display PWM.
  dsi_backlight_.reset();
  if (!dsi_ready_) return;
  dsi_backlight_kind_ = dsi_backlight_kind(vbt_.bdb_version, vbt_.backlight.control_type);
  DsiPanelBacklightSetup setup;
  setup.kind = dsi_backlight_kind_;
  setup.pwm_hz = vbt_.backlight.pwm_hz != 0 ? vbt_.backlight.pwm_hz : kDefaultPwmHz;
  setup.active_low = vbt_.backlight.active_low;
  setup.min_level_255 = vbt_.backlight.min_level;
  switch (dsi_backlight_kind_) {
    case DsiBacklightKind::PmicPwm:
      if (config_.dsi_pmic == nullptr) return;   // no PMIC: the panel lights without brightness control
      setup.pmic = &dsi_pmic_pwm_.emplace(*config_.dsi_pmic);
      break;
    case DsiBacklightKind::LpssPwm:
      if (config_.lpss_pwm == nullptr || config_.time == nullptr) return;
      setup.lpss = &dsi_lpss_pwm_.emplace(*config_.lpss_pwm, *config_.time, io_.platform());
      break;
    case DsiBacklightKind::Dcs:
      setup.dcs = &dsi_dcs_.emplace(dsi_fifo_.emplace(io_), dsi_config_.dcs_backlight_ports, dsi_config_.dcs_cabc_ports,
                                    dsi_config_.dcs_precision_bits);
      break;
    case DsiBacklightKind::DisplayPwm:
      // The PWM setup_panel() prepared on the panel's pipe (none: an LVDS or eDP panel owns it, or the VBT names no PWM).
      if (!backlight_ready_ || outputs_.has(OutputKind::Lvds) || outputs_.has(OutputKind::Edp)) return;
      setup.display = &backlight_.value();
      break;
  }
  dsi_backlight_.emplace(setup);
  if (dsi_backlight_->max_level() <= dsi_backlight_->min_level()) [[unlikely]] dsi_backlight_.reset();
}

Optional<uint8_t> IntelDisplayLegacyDisplayDevice::head_of(uint32_t connector) const {
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    if (heads_[pipe].lit && heads_[pipe].connector == connector) return pipe;
  }
  return {};
}

uint32_t IntelDisplayLegacyDisplayDevice::lit_heads() const {
  uint32_t n = 0;
  for (const Head& head : heads_) n += head.lit;
  return n;
}

bool IntelDisplayLegacyDisplayDevice::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width,
                                                   uint32_t desktop_height) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || placements == nullptr || count == 0 || count > pipes_.pipe_count() || count > kMaxPipes) [[unlikely]] {
    error_ = LegacyDisplayError::NoMode;
    return false;
  }
  if (desktop_width == 0 || desktop_height == 0 || desktop_width > 0xFFFF || desktop_height > 0xFFFF) [[unlikely]] {
    error_ = LegacyDisplayError::NoMode;
    return false;
  }
  // Every placement checked before anything changes.
  Request requests[kMaxPipes];
  for (uint32_t i = 0; i < count; ++i) {
    const ScanoutPlacement& p = placements[i];
    if (p.connector >= connector_count_ || !connectors_[p.connector].connected || !connectors_[p.connector].driven) [[unlikely]] {
      error_ = LegacyDisplayError::NoDisplay;
      return false;
    }
    for (uint32_t j = 0; j < i; ++j) {
      if (placements[j].connector == p.connector) [[unlikely]] {
        error_ = LegacyDisplayError::NoMode;
        return false;
      }
    }
    if (p.width == 0 || p.height == 0 || p.x >= desktop_width || p.y >= desktop_height || p.width > desktop_width - p.x ||
        p.height > desktop_height - p.y) [[unlikely]] {
      error_ = LegacyDisplayError::NoMode;
      return false;
    }
    const Connector& c = connectors_[p.connector];
    const int32_t m = find_mode(c, p.width, p.height, 0);
    if (m < 0) [[unlikely]] {
      error_ = LegacyDisplayError::NoMode;
      return false;
    }
    requests[i].connector = p.connector;
    requests[i].mode = c.modes[m];
    requests[i].bpc = bpc_for(c);
  }
  // Two outputs that must run on the same pipe cannot be shown together.
  for (uint32_t i = 0; i < count; ++i) {
    const Optional<uint8_t> a = required_pipe(connectors_[requests[i].connector]);
    for (uint32_t j = 0; a.has_value() && j < i; ++j) {
      const Optional<uint8_t> b = required_pipe(connectors_[requests[j].connector]);
      if (b.has_value() && b.value() == a.value()) [[unlikely]] {
        error_ = LegacyDisplayError::ModeSet;
        return false;
      }
    }
  }
  ScanoutMemory memory;
  uint32_t stride = 0;
  if (!scanout_for(desktop_width, desktop_height, &memory, &stride)) [[unlikely]] {
    error_ = LegacyDisplayError::NoScanout;
    return false;
  }
  // What runs now, to light again when the new layout cannot be ("nothing changes").
  Head old_heads[kMaxPipes];
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) old_heads[pipe] = heads_[pipe];
  const ScanoutMemory old_scanout = scanout_;
  const uint32_t old_stride = stride_;
  const bool old_layout = layout_;
  const uint32_t old_width = width(), old_height = height();
  psr_off();
  dark_all();
  scanout_ = memory;
  stride_ = stride;
  // The outputs bound to a pipe first, then the others on the lowest free pipe whose plan takes them (the plan sees the pipes already
  // lit: the PCH PLLs and FDI lanes they hold).
  bool ok = true;
  uint32_t used = 0;
  for (uint32_t pass = 0; pass < 2 && ok; ++pass) {
    for (uint32_t i = 0; i < count && ok; ++i) {
      Request& r = requests[i];
      const Connector& c = connectors_[r.connector];
      const Optional<uint8_t> fixed = required_pipe(c);
      if (fixed.has_value() != (pass == 0)) continue;
      bool lit = false;
      for (uint8_t pipe = 0; pipe < pipes_.pipe_count() && !lit; ++pipe) {
        if ((used & (1u << pipe)) != 0 || (fixed.has_value() && fixed.value() != pipe)) continue;
        if (!fixed.has_value() && !mode_drivable(c, pipe, r.mode)) continue;
        r.pipe = pipe;
        lit = light_head(r, false, static_cast<uint16_t>(placements[i].x), static_cast<uint16_t>(placements[i].y));
        if (lit) used |= 1u << pipe;
      }
      if (!lit) [[unlikely]] {
        if (error_ == LegacyDisplayError::None) error_ = LegacyDisplayError::ModeSet;
        ok = false;
      }
    }
  }
  if (!ok) [[unlikely]] {
    const LegacyDisplayError error = error_;
    const DisplayStatus status = mode_set_status_;
    const PipePlanCheck check = plan_check_;
    psr_off();
    dark_all();
    scanout_ = old_scanout;
    stride_ = old_stride;
    layout_ = old_layout;
    for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
      const Head& h = old_heads[pipe];
      if (!h.lit) continue;
      Request r;
      r.connector = h.connector;
      r.pipe = pipe;
      r.mode = h.mode;
      r.bpc = h.bpc;
      (void)light_head(r, false, h.x, h.y);   // best effort: what was shown before
    }
    restore_brightness();
    psr_on();
    if (old_width != 0) set_framebuffer(old_scanout.cpu.first(uint64_t{old_stride} * old_height), old_width, old_height, old_stride, true);
    mark_all_dirty();
    error_ = error;
    mode_set_status_ = status;
    plan_check_ = check;
    return false;
  }
  primary_ = requests[0].connector;
  pipe_ = requests[0].pipe;
  output_mode_ = requests[0].mode;
  layout_ = true;
  restore_brightness();
  psr_on();
  set_framebuffer(memory.cpu.first(uint64_t{stride} * desktop_height), desktop_width, desktop_height, stride, true);
  clear(0);
  mark_all_dirty();
  build_desktop_modes();
  error_ = LegacyDisplayError::None;
  return true;
}

uint32_t IntelDisplayLegacyDisplayDevice::refresh_of(const LegacyMode& mode) {
  const uint64_t total = uint64_t{mode.htotal} * mode.vtotal;
  if (total == 0) return 0;
  uint64_t millihz = (uint64_t{mode.clock_khz} * 1000000u + total / 2) / total;
  if (mode.interlace) millihz *= 2;
  return static_cast<uint32_t>(millihz);
}

void IntelDisplayLegacyDisplayDevice::build_desktop_modes() {
  mode_count_ = 0;
  current_mode_ = 0;
  if (primary_ >= connector_count_) return;
  const Connector& c = connectors_[primary_];
  // The sizes of the primary monitor, the preferred one first, each once.
  auto add = [this](const LegacyMode& m) {
    for (uint32_t i = 0; i < mode_count_; ++i) {
      if (desktop_modes_[i].width == m.hdisplay && desktop_modes_[i].height == m.vdisplay) return;
    }
    if (mode_count_ >= kLegacyMaxModes) return;
    desktop_modes_[mode_count_] = hardware::DisplayMode{m.hdisplay, m.vdisplay};
    desktop_refresh_[mode_count_] = refresh_of(m);
    ++mode_count_;
  };
  if (c.mode_count != 0) add(c.modes[c.preferred]);
  for (uint32_t i = 0; i < c.mode_count; ++i) add(c.modes[i]);
  add(output_mode_);
  uint32_t shown_width = output_mode_.hdisplay, shown_height = output_mode_.vdisplay;
  if (layout_) {
    // The picture of a layout is a size of its own (set_mode() of another size goes back to the primary alone).
    shown_width = width();
    shown_height = height();
    bool have = false;
    for (uint32_t i = 0; i < mode_count_; ++i) have |= desktop_modes_[i].width == shown_width && desktop_modes_[i].height == shown_height;
    if (!have) {
      if (mode_count_ >= kLegacyMaxModes) mode_count_ = kLegacyMaxModes - 1;   // the last size gives way to the picture's
      desktop_modes_[mode_count_] = hardware::DisplayMode{shown_width, shown_height};
      desktop_refresh_[mode_count_] = 0;
      ++mode_count_;
    }
  }
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (desktop_modes_[i].width == shown_width && desktop_modes_[i].height == shown_height) current_mode_ = i;
  }
}

int32_t IntelDisplayLegacyDisplayDevice::find_mode(const Connector& c, uint32_t width, uint32_t height, uint32_t refresh_millihz) const {
  // The preferred mode when it has the size; else the first of the size (closest refresh when one is asked for).
  if (c.mode_count == 0) return -1;
  const LegacyMode& preferred = c.modes[c.preferred];
  if (refresh_millihz == 0 && preferred.hdisplay == width && preferred.vdisplay == height) return static_cast<int32_t>(c.preferred);
  int32_t best = -1;
  uint32_t best_distance = UINT32_MAX;
  for (uint32_t i = 0; i < c.mode_count; ++i) {
    const LegacyMode& m = c.modes[i];
    if (m.hdisplay != width || m.vdisplay != height) continue;
    if (refresh_millihz == 0) return static_cast<int32_t>(i);
    const uint32_t r = refresh_of(m);
    const uint32_t distance = r > refresh_millihz ? r - refresh_millihz : refresh_millihz - r;
    if (distance < best_distance) {
      best_distance = distance;
      best = static_cast<int32_t>(i);
    }
  }
  return best;
}

bool IntelDisplayLegacyDisplayDevice::mode_info(uint32_t index, hardware::DisplayMode* out) const {
  kernel::ScopedMutex lock(mutex_);
  if (index >= mode_count_ || !out) [[unlikely]] return false;
  *out = desktop_modes_[index];
  return true;
}

bool IntelDisplayLegacyDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || index >= mode_count_) [[unlikely]] return false;
  if (layout_ && desktop_modes_[index].width == width() && desktop_modes_[index].height == height()) return true;   // the layout's picture
  const Connector& c = connectors_[primary_];
  const int32_t m = find_mode(c, desktop_modes_[index].width, desktop_modes_[index].height, 0);
  Request request;
  request.connector = primary_;
  request.pipe = pipe_for(c);
  request.bpc = bpc_for(c);
  request.mode = m >= 0 ? c.modes[m] : output_mode_;
  if (m < 0 && (output_mode_.hdisplay != desktop_modes_[index].width || output_mode_.vdisplay != desktop_modes_[index].height)) [[unlikely]] {
    error_ = LegacyDisplayError::NoMode;
    return false;
  }
  if (!light(request, false)) [[unlikely]] return false;
  current_mode_ = index;
  return true;
}

// --- IMonitorSource

bool IntelDisplayLegacyDisplayDevice::connector_info(uint32_t connector, ConnectorInfo* out) const {
  kernel::ScopedMutex lock(mutex_);   // refresh_connectors() and service() rewrite the connectors
  if (connector >= connector_count_ || !out) [[unlikely]] return false;
  const Connector& c = connectors_[connector];
  ConnectorInfo info;
  info.connected = c.connected;
  info.type = c.type;
  for (uint32_t i = 0; i + 1 < sizeof info.name && c.name[i] != 0; ++i) info.name[i] = c.name[i];
  if (c.connected && c.mode_count != 0) {
    info.preferred_width = c.modes[c.preferred].hdisplay;
    info.preferred_height = c.modes[c.preferred].vdisplay;
  }
  *out = info;
  return true;
}

uint32_t IntelDisplayLegacyDisplayDevice::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  if (connector >= connector_count_) [[unlikely]] return 0;
  const Connector& c = connectors_[connector];
  if (!c.connected || c.edid_bytes == 0) return 0;
  const uint64_t n = out.size() < c.edid_bytes ? out.size() : c.edid_bytes;
  out.first(n).copy_from(ConstByteView(c.edid, c.edid_bytes).first(n));
  return static_cast<uint32_t>(n);
}

bool IntelDisplayLegacyDisplayDevice::refresh_connectors() {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) return false;
  bool changed = false;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    Connector& c = connectors_[i];
    // The panel and the output on the screen are not probed again (a probe of a lit VGA DAC or panel AUX disturbs the picture).
    if (is_panel(c) || head_of(i).has_value()) continue;
    if (detect(c)) changed = true;
  }
  return changed;
}

bool IntelDisplayLegacyDisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  kernel::ScopedMutex lock(mutex_);
  if (connector >= connector_count_) return false;
  return find_mode(connectors_[connector], width, height, 0) >= 0;
}

uint32_t IntelDisplayLegacyDisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  kernel::ScopedMutex lock(mutex_);
  if (connector >= connector_count_ || !out) return 0;
  const Connector& c = connectors_[connector];
  uint32_t n = 0;
  for (uint32_t i = 0; i < c.mode_count && n < capacity; ++i) {
    MonitorMode m;
    m.width = c.modes[i].hdisplay;
    m.height = c.modes[i].vdisplay;
    m.refresh_millihz = refresh_of(c.modes[i]);
    m.interlaced = c.modes[i].interlace;
    m.preferred = i == c.preferred;
    out[n++] = m;
  }
  return n;
}

bool IntelDisplayLegacyDisplayDevice::can_set_refresh(uint32_t connector) const {
  kernel::ScopedMutex lock(mutex_);
  if (connector >= connector_count_) return false;
  const Optional<uint8_t> head = head_of(connector);
  if (!head.has_value()) return false;
  const Connector& c = connectors_[connector];
  const LegacyMode& shown = heads_[head.value()].mode;
  uint32_t same = 0;
  for (uint32_t i = 0; i < c.mode_count; ++i) same += c.modes[i].hdisplay == shown.hdisplay && c.modes[i].vdisplay == shown.vdisplay;
  return same > 1;
}

bool IntelDisplayLegacyDisplayDevice::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || connector >= connector_count_ || refresh_millihz == 0) [[unlikely]] return false;
  const Optional<uint8_t> head = head_of(connector);
  if (!head.has_value()) [[unlikely]] return false;
  const Connector& c = connectors_[connector];
  const LegacyMode shown = heads_[head.value()].mode;
  const int32_t m = find_mode(c, shown.hdisplay, shown.vdisplay, refresh_millihz);
  if (m < 0) [[unlikely]] return false;
  if (same_timing(c.modes[m], shown)) return true;
  // The same size at another refresh: the picture and the other monitors stay as they are.
  return relight_head(head.value(), c.modes[m]);
}

bool IntelDisplayLegacyDisplayDevice::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || connector >= connector_count_) [[unlikely]] return false;
  const Connector& c = connectors_[connector];
  if (!c.connected) [[unlikely]] return false;
  const int32_t m = find_mode(c, width, height, 0);
  if (m < 0) [[unlikely]] {
    error_ = LegacyDisplayError::NoMode;
    return false;
  }
  Request request;
  request.connector = connector;
  request.pipe = pipe_for(c);
  request.bpc = bpc_for(c);
  request.mode = c.modes[m];
  if (!light(request, false)) [[unlikely]] return false;
  build_desktop_modes();
  return true;
}

// --- Power and interrupts

DisplayStatus IntelDisplayLegacyDisplayDevice::suspend() {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return DisplayStatus::WrongState;
  psr_off();
  if (panel_lit()) dpcd_backlight_off();
  engine_status_ = engine_->suspend();
  installed_ = false;
  if (engine_status_ != DisplayStatus::Ok) [[unlikely]] error_ = LegacyDisplayError::Suspend;
  return engine_status_;
}

DisplayStatus IntelDisplayLegacyDisplayDevice::resume() {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return DisplayStatus::WrongState;
  engine_status_ = engine_->resume();
  installed_ = engine_->initialized() && !engine_->suspended();
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) heads_[pipe].lit = heads_[pipe].lit && pipes_.pipe_in_use(pipe);
  if (engine_status_ != DisplayStatus::Ok) [[unlikely]] {
    error_ = LegacyDisplayError::Suspend;
    return engine_status_;
  }
  restore_sdvo_hotplug();
  if (const DisplayStatus bound = rebind_vlv_pps(); bound != DisplayStatus::Ok) [[unlikely]] {
    engine_status_ = bound;
    error_ = LegacyDisplayError::Suspend;
    return bound;
  }
  restore_brightness();
  psr_on();
  mark_all_dirty();
  return engine_status_;
}

DisplayStatus IntelDisplayLegacyDisplayDevice::recover_after_reset(DisplayReset reset) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return DisplayStatus::WrongState;
  // The reset lost the PSR state with the rest of the display (15.6): the object forgets it, the sink is told on the way.
  psr_off();
  engine_status_ = engine_->recover_after_reset(reset);
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) heads_[pipe].lit = heads_[pipe].lit && pipes_.pipe_in_use(pipe);
  if (engine_status_ != DisplayStatus::Ok) [[unlikely]] {
    error_ = LegacyDisplayError::Suspend;
    return engine_status_;
  }
  restore_sdvo_hotplug();
  if (const DisplayStatus bound = rebind_vlv_pps(); bound != DisplayStatus::Ok) [[unlikely]] {
    engine_status_ = bound;
    error_ = LegacyDisplayError::Suspend;
    return bound;
  }
  restore_brightness();
  psr_on();
  return engine_status_;
}

// --- Brightness

void IntelDisplayLegacyDisplayDevice::setup_dpcd_backlight(Connector& c) {
  // Section 12.17.1: once, at the first detection of the eDP panel (its DPCD and EDID are read then).
  if (dpcd_backlight_tried_ || !c.aux.has_value()) return;
  dpcd_backlight_tried_ = true;
  const auto type = static_cast<VbtBacklightType>(vbt_.backlight.control_type);
  if (!try_vesa_backlight(type, c.caps.edp_revision, false)) return;
  EdpBacklightSetup setup;
  setup.pwm_hz = vbt_.backlight.pwm_hz;
  if (const Optional<LuminanceRange> lum = edid_luminance_range(ConstByteView(c.edid, c.edid_bytes)); lum.has_value()) {
    setup.has_luminance_range = true;
    setup.min_nits = lum->min_nits;
    setup.max_nits = lum->max_nits;
  }
  IntelDisplayLegacyBacklight* pwm = backlight_ready_ ? &backlight_.value() : nullptr;
  IntelDisplayLegacyDpcdBacklight& bl = dpcd_backlight_.emplace(c.aux.value(), pwm);
  // Not usable (refused, an AUX failure), a panel that needs the GPU PWM the board does not set up, or no range to adjust: the PWM.
  const bool ok = bl.init(setup) == DisplayStatus::Ok;
  const bool needs_pwm = !bl.caps().aux_enable && !bl.caps().luminance_set;
  if (!ok || (needs_pwm && pwm == nullptr) || bl.max_level() <= bl.min_level()) [[unlikely]] dpcd_backlight_.reset();
}

BrightnessRange IntelDisplayLegacyDisplayDevice::brightness_range() const {
  BrightnessRange range;
  if (dpcd_backlight_.has_value()) {
    range.min = dpcd_backlight_->min_level();
    range.max = dpcd_backlight_->max_level();
  } else if (dsi_backlight_.has_value()) {
    range.min = dsi_backlight_->min_level();
    range.max = dsi_backlight_->max_level();
  } else if (backlight_ready_) {
    range = pwm_brightness_range(backlight_->max_level(), vbt_.backlight.min_level);
  }
  return range;
}

bool IntelDisplayLegacyDisplayDevice::brightness_available() const {
  return initialized_ && (dpcd_backlight_.has_value() || dsi_backlight_.has_value() || backlight_ready_) && brightness_range().adjustable();
}

bool IntelDisplayLegacyDisplayDevice::panel_lit() const {
  for (const Head& head : heads_) {
    if (head.lit && head.connector < connector_count_ && is_panel(connectors_[head.connector])) return true;
  }
  return false;
}

hardware::IBacklight* IntelDisplayLegacyDisplayDevice::backlight() {
  kernel::ScopedMutex lock(mutex_);
  return brightness_available() ? &brightness_ : nullptr;
}

bool IntelDisplayLegacyDisplayDevice::brightness_percent_of(uint8_t* out) {
  kernel::ScopedMutex lock(mutex_);
  if (!out || !brightness_available()) [[unlikely]] return false;
  *out = brightness_percent(brightness_range(), brightness_level_);
  return true;
}

bool IntelDisplayLegacyDisplayDevice::set_brightness_percent(uint8_t percent) {
  kernel::ScopedMutex lock(mutex_);
  if (!brightness_available()) [[unlikely]] return false;
  const uint32_t level = intel_display_legacy::brightness_level(brightness_range(), percent);
  if (panel_lit()) {
    const DisplayStatus status = dpcd_backlight_.has_value() ? dpcd_backlight_->set_level(level)
                                 : dsi_backlight_.has_value() ? dsi_backlight_->set_level(level)
                                                              : backlight_->set_level(level);
    if (status != DisplayStatus::Ok) [[unlikely]] return false;
  }
  // While the panel is dark the level waits for the next time it lights (restore_brightness, make_encoder).
  brightness_level_ = level;
  return true;
}

void IntelDisplayLegacyDisplayDevice::restore_brightness() {
  if (!panel_lit()) return;
  if (dsi_backlight_.has_value()) {
    // The DSI output turned the backlight on at the kept level after the panel; a level set since is applied here.
    (void)dsi_backlight_->set_level(brightness_level_);   // a PWM provider that fails keeps the panel at its old level
    return;
  }
  if (dpcd_backlight_.has_value()) {
    if (dpcd_backlight_->enable(brightness_level_) == DisplayStatus::Ok) return;
    // The DPCD backlight did not come on: the panel's PWM takes over at the same percentage (12.17).
    const uint8_t percent = brightness_percent(brightness_range(), brightness_level_);
    dpcd_backlight_.reset();
    if (!backlight_ready_) [[unlikely]] return;
    brightness_level_ = intel_display_legacy::brightness_level(brightness_range(), percent);
  }
  if (!backlight_ready_) return;
  // The encoder enabled the PWM at the level of its mode set; one built for the DPCD backlight did not enable it at all.
  (void)(encoder_without_pwm_ ? backlight_->enable(brightness_level_) : backlight_->set_level(brightness_level_));
}

void IntelDisplayLegacyDisplayDevice::dpcd_backlight_off() {
  if (dpcd_backlight_.has_value()) {
    (void)dpcd_backlight_->disable();   // best effort: the panel power goes off next
    return;
  }
  if (encoder_without_pwm_ && backlight_ready_) backlight_->disable();
}

void IntelDisplayLegacyDisplayDevice::psr_off() {
  if (!psr_.has_value()) return;
  (void)psr_->disable();   // best effort: the sink's PSR enable is cleared on the way; a stuck exit does not stop the mode set
  // Section 12.23 workaround: the maximum sleep time 0 while the eDP link trains; psr_on() restores it.
  psr_->before_link_training();
}

Optional<uint8_t> IntelDisplayLegacyDisplayDevice::psr_head() const {
  // The pipe that shows the eDP panel of DDI A (PSR's only place, 12.23).
  for (uint8_t pipe = 0; pipe < kMaxPipes; ++pipe) {
    const Head& head = heads_[pipe];
    if (!head.lit || head.connector >= connector_count_) continue;
    const Connector& c = connectors_[head.connector];
    if (c.info.kind == OutputKind::Edp && is_ddi(io_.platform()) && c.info.port == 0 && c.aux.has_value()) return pipe;
  }
  return {};
}

void IntelDisplayLegacyDisplayDevice::psr_on() {
  if (psr_.has_value()) psr_->after_transcoder_enable();
  const Optional<uint8_t> pipe = psr_head();
  if (!pipe.has_value()) return;
  Connector& c = connectors_[heads_[pipe.value()].connector];
  PsrSink sink;
  if (!read_psr_sink(c.aux.value(), c.caps, &sink) || sink.version == 0) return;
  PsrRequest request;
  request.ddi_port = 0;
  request.mode = heads_[pipe.value()].mode;
  request.haswell_ult = io_.chip().ult;
  request.settings = psr_settings_from_vbt(vbt_.psr);
  request.sink = sink;
  const Optional<PsrPlan> plan = plan_psr(io_.chip(), request);
  if (!plan.has_value()) return;   // the sink's setup time does not fit this mode (or the like): the panel runs without PSR
  if (!psr_.has_value()) psr_.emplace(io_, c.aux.value());
  (void)psr_->enable(plan.value(), false);   // a sink that refuses PSR: the panel runs without it
}

void IntelDisplayLegacyDisplayDevice::present() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (!take_dirty(&x, &y, &w, &h)) return;
  // Section 12.23: the hardware does not see CPU writes to the front buffer; a CURSURFLIVE write makes the panel leave self refresh.
  const Optional<uint8_t> pipe = psr_head();
  if (pipe.has_value() && psr_.has_value() && psr_->enabled() && psr_->force_exit(pipe.value()) == DisplayStatus::Ok) ++psr_exits_;
}

bool IntelDisplayLegacyDisplayDevice::handle_interrupt() { return irq_.handle(); }

bool IntelDisplayLegacyDisplayDevice::service() {
  const DisplayEvents events = irq_.take_events();
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || (events.hotplug_long == 0 && events.hotplug_short == 0)) return false;
  bool changed = false;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    Connector& c = connectors_[i];
    const uint8_t pin = hotplug_pin(c);
    if (pin >= kHotplugPins) continue;
    if (events.hotplug_long & (1u << pin)) {
      if (detect(c)) changed = true;
      continue;
    }
    // A short pulse (IRQ_HPD) on the DisplayPort sink on the screen: section 12.18, retrain when the link lost lock.
    // A short pulse on an MST port: the link under its streams (the sideband replies are polled, up requests are not enabled).
    if ((events.hotplug_short & (1u << pin)) && c.mst.has_value() && c.mst->streams() != 0 && c.aux.has_value()) {
      Dpcd::LinkStatus link;
      if (Dpcd::read_link_status(c.aux.value(), &link) && !link.channel_eq_ok(c.mst->link().lanes)) retrain_mst_port(i);
      continue;
    }
    const Optional<uint8_t> head = head_of(i);
    if ((events.hotplug_short & (1u << pin)) && head.has_value() && c.aux.has_value()) {
      Dpcd::LinkStatus link;
      if (!Dpcd::read_link_status(c.aux.value(), &link)) continue;
      uint32_t lanes = 4;
      IModeSetEncoder* encoder = pipes_.encoder(head.value());
      if (const Optional<DpLinkConfig> l = encoder ? encoder->dp_link() : Optional<DpLinkConfig>{}; l.has_value()) lanes = l->lanes;
      if (link.channel_eq_ok(lanes)) continue;
      (void)relight_head(head.value(), heads_[head.value()].mode);
    }
  }
  return changed;
}

}  // namespace hardware::intel_display_legacy
