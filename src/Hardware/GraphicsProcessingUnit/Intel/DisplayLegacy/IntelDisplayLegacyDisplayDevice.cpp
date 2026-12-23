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
  PlanProbe(uint32_t outputs, PllOutput pll, Optional<DpLinkConfig> link, Optional<uint8_t> dp_port, bool enhanced, bool sdvo)
      : outputs_(outputs), pll_(pll), link_(link), dp_port_(dp_port), enhanced_(enhanced), sdvo_(sdvo) {}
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
  return c.info.kind == OutputKind::Lvds || c.info.kind == OutputKind::Edp || dvo_lvds(c) ||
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
      case OutputKind::Dsi: c.type = ConnectorType::Internal; set_name(c.name, "DSI", suffix); break;
    }
    if (!c.driven || info.kind == OutputKind::Sdvo || info.kind == OutputKind::Dvo || info.kind == OutputKind::Tv) continue;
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
    const bool on_screen = lit_ && i == primary_;
    if (!on_screen) {
      (void)detect(c);
      continue;
    }
    // The TV on the screen: its modes in the new standard (the connector load detection found stays), then the same size again.
    const uint32_t width = output_mode_.hdisplay, height = output_mode_.vdisplay;
    collect_modes(c);
    if (c.mode_count == 0) [[unlikely]] {
      c.connected = false;
      error_ = LegacyDisplayError::NoMode;
      return false;
    }
    const int32_t m = find_mode(c, width, height, 0);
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
  if (!outputs_.has(OutputKind::Lvds) && !outputs_.has(OutputKind::Edp)) return DisplayStatus::Ok;
  DisplayStatus status = DisplayStatus::Ok;
  uint8_t pipe = 0;
  uint8_t transcoder = 0;
  if (is_vlv_or_chv(p)) {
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
  // Step 7, then step 9's outputs with their buses.
  const DisplayStatus panel = setup_panel();
  if (panel != DisplayStatus::Ok) [[unlikely]] {
    engine_status_ = panel;
    error_ = LegacyDisplayError::Engine;
    return false;
  }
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
      if (r.pipe != firmware_pipe || r.mode.clock_khz == 0) continue;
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
  for (uint8_t i = 0; i < firmware_count; ++i) {
    const PipeReadout& r = firmware[i];
    if (!r.active || r.outputs == 0) continue;
    for (uint32_t k = 0; k < connector_count_; ++k) {
      const Connector& c = connectors_[k];
      if (!c.driven || !c.connected || c.mode_count == 0 || !(r.outputs & c.info.output_bit)) continue;
      const bool dp_kind = c.info.kind == OutputKind::DisplayPort || c.info.kind == OutputKind::Edp;
      if (is_ddi(io_.platform()) && c.info.kind != OutputKind::Vga && dp_kind != r.dp) continue;   // DP and HDMI share a DDI bit
      if (lit == kNoConnector || (is_panel(c) && !is_panel(connectors_[lit]))) {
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
      Dpcd::Capabilities caps;
      if (c.aux.has_value() && Dpcd::read_capabilities(c.aux.value(), c.info.kind == OutputKind::Edp, &caps) && caps.valid &&
          caps.revision != 0 && caps.max_lanes != 0) {
        c.caps = caps;
        c.connected = true;
        read_edid_over(c, c.aux.value());
        if (c.info.kind == OutputKind::Edp) setup_dpcd_backlight(c);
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
  if (c.info.kind == OutputKind::Lvds || c.info.kind == OutputKind::Edp) {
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
  if (c.info.kind == OutputKind::Lvds && is_gmch(io_.platform()) && pipes_.pipe_count() > 1) return 1;
  if (c.info.kind == OutputKind::Edp && vlv_pps_pipe_.has_value()) return vlv_pps_pipe_.value();
  return 0;
}

uint32_t IntelDisplayLegacyDisplayDevice::bpc_for(const Connector& c) const {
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
  if (!c.driven) [[unlikely]] return nullptr;
  const uint32_t level = brightness_level_;
  IntelDisplayLegacyBacklight* backlight = backlight_ready_ ? &backlight_.value() : nullptr;
  encoder_without_pwm_ = false;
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
    default: return nullptr;
  }
}

bool IntelDisplayLegacyDisplayDevice::light(const Request& request, bool take_over) {
  Connector& c = connectors_[request.connector];
  ScanoutMemory memory;
  uint32_t stride = 0;
  if (!scanout_for(request.mode.hdisplay, request.mode.vdisplay, &memory, &stride)) [[unlikely]] {
    error_ = LegacyDisplayError::NoScanout;
    return false;
  }
  psr_off();
  if (lit_) {
    // The previous picture's pipe goes off first (one display at a time); its status does not stop the new mode set.
    if (panel_lit()) dpcd_backlight_off();
    mode_set_status_ = pipes_.disable(pipe_);
    irq_.set_scanline_counter(pipe_, false);
    lit_ = false;
  }
  IModeSetEncoder* encoder = make_encoder(c, request);
  if (!encoder) [[unlikely]] {
    error_ = LegacyDisplayError::ModeSet;
    mode_set_status_ = DisplayStatus::InvalidArgument;
    return false;
  }
  PipeTarget target = target_of(request, memory, stride);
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
  // Section 12.7 step 6: a DisplayPort link that did not train is tried again at the next lower link the sink still carries the mode on.
  const bool dp_kind = c.info.kind == OutputKind::DisplayPort || c.info.kind == OutputKind::Edp;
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
  lit_ = true;
  pipe_ = request.pipe;
  // Section 12.13.4: the i965GM pixel counter is unusable under the TV encoder; timestamps and frame counts come from the scan line.
  irq_.set_scanline_counter(request.pipe, c.info.kind == OutputKind::Tv && tv_needs_scanline_counter(io_.platform()));
  primary_ = request.connector;
  output_mode_ = request.mode;
  restore_brightness();
  psr_on();
  set_framebuffer(memory.cpu.first(uint64_t{stride} * request.mode.vdisplay), request.mode.hdisplay, request.mode.vdisplay, stride, true);
  mark_all_dirty();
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
  for (uint32_t i = 0; i < mode_count_; ++i) {
    if (desktop_modes_[i].width == output_mode_.hdisplay && desktop_modes_[i].height == output_mode_.vdisplay) current_mode_ = i;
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
  if (index >= mode_count_ || !out) [[unlikely]] return false;
  *out = desktop_modes_[index];
  return true;
}

bool IntelDisplayLegacyDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || index >= mode_count_) [[unlikely]] return false;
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
    if (is_panel(c) || (lit_ && i == primary_)) continue;
    if (detect(c)) changed = true;
  }
  return changed;
}

bool IntelDisplayLegacyDisplayDevice::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  if (connector >= connector_count_) return false;
  return find_mode(connectors_[connector], width, height, 0) >= 0;
}

uint32_t IntelDisplayLegacyDisplayDevice::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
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
  if (connector >= connector_count_ || connector != primary_ || !lit_) return false;
  const Connector& c = connectors_[connector];
  uint32_t same = 0;
  for (uint32_t i = 0; i < c.mode_count; ++i) same += c.modes[i].hdisplay == output_mode_.hdisplay && c.modes[i].vdisplay == output_mode_.vdisplay;
  return same > 1;
}

bool IntelDisplayLegacyDisplayDevice::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_ || connector != primary_ || refresh_millihz == 0) [[unlikely]] return false;
  const Connector& c = connectors_[connector];
  const int32_t m = find_mode(c, output_mode_.hdisplay, output_mode_.vdisplay, refresh_millihz);
  if (m < 0) [[unlikely]] return false;
  if (same_timing(c.modes[m], output_mode_)) return true;
  Request request;
  request.connector = connector;
  request.pipe = pipe_;
  request.bpc = bpc_for(c);
  request.mode = c.modes[m];
  return light(request, false);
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
  lit_ = pipes_.pipe_in_use(pipe_);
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
  lit_ = pipes_.pipe_in_use(pipe_);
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
  } else if (backlight_ready_) {
    range = pwm_brightness_range(backlight_->max_level(), vbt_.backlight.min_level);
  }
  return range;
}

bool IntelDisplayLegacyDisplayDevice::brightness_available() const {
  return initialized_ && (dpcd_backlight_.has_value() || backlight_ready_) && brightness_range().adjustable();
}

bool IntelDisplayLegacyDisplayDevice::panel_lit() const {
  return lit_ && primary_ < connector_count_ && is_panel(connectors_[primary_]);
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
    const DisplayStatus status = dpcd_backlight_.has_value() ? dpcd_backlight_->set_level(level) : backlight_->set_level(level);
    if (status != DisplayStatus::Ok) [[unlikely]] return false;
  }
  // While the panel is dark the level waits for the next time it lights (restore_brightness, make_encoder).
  brightness_level_ = level;
  return true;
}

void IntelDisplayLegacyDisplayDevice::restore_brightness() {
  if (!panel_lit()) return;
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

void IntelDisplayLegacyDisplayDevice::psr_on() {
  if (!lit_ || primary_ >= connector_count_) return;
  Connector& c = connectors_[primary_];
  const bool edp_a = c.info.kind == OutputKind::Edp && is_ddi(io_.platform()) && c.info.port == 0 && c.aux.has_value();
  if (psr_.has_value()) psr_->after_transcoder_enable();
  if (!edp_a) return;
  PsrSink sink;
  if (!read_psr_sink(c.aux.value(), c.caps, &sink) || sink.version == 0) return;
  PsrRequest request;
  request.ddi_port = 0;
  request.mode = output_mode_;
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
  if (psr_.has_value() && psr_->enabled() && psr_->force_exit(pipe_) == DisplayStatus::Ok) ++psr_exits_;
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
    if ((events.hotplug_short & (1u << pin)) && lit_ && i == primary_ && c.aux.has_value()) {
      Dpcd::LinkStatus link;
      if (!Dpcd::read_link_status(c.aux.value(), &link)) continue;
      uint32_t lanes = 4;
      if (const Optional<DpLinkConfig> l = pipes_.encoder(pipe_) ? pipes_.encoder(pipe_)->dp_link() : Optional<DpLinkConfig>{}; l.has_value()) lanes = l->lanes;
      if (link.channel_eq_ok(lanes)) continue;
      Request request;
      request.connector = i;
      request.pipe = pipe_;
      request.bpc = bpc_for(c);
      request.mode = output_mode_;
      (void)light(request, false);
    }
  }
  return changed;
}

}  // namespace hardware::intel_display_legacy
