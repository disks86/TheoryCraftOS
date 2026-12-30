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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenKms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDpTrain.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPllChoice.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_evergreen {
namespace {

using amd_radeon::AtomCall;
using amd_radeon::AtomConnector;
namespace def = amd_radeon::atom::def;

bool atom_ok(AtomCall c) { return c == AtomCall::Ok || c == AtomCall::NotApplicable; }

// Connectors that carry dual-link TMDS (RadeonKmsCore 12.10): DVI-I, DVI-D and HDMI type B.
bool dual_link_connector(AtomConnector c) { return c == AtomConnector::DviI || c == AtomConnector::DviD || c == AtomConnector::HdmiB; }
// Connectors without a digital or without an analog half.
bool analog_only(AtomConnector c) { return c == AtomConnector::Vga || c == AtomConnector::DviA; }
bool digital_only(AtomConnector c) {
  return c == AtomConnector::DviD || c == AtomConnector::HdmiA || c == AtomConnector::HdmiB || c == AtomConnector::DisplayPort ||
         c == AtomConnector::Edp || c == AtomConnector::Lvds;
}

amd_radeon::RadeonSpreadSpectrum spread_of(const amd_atom::AtomSpreadSpectrum& s) {
  amd_radeon::RadeonSpreadSpectrum r;
  r.percentage = s.percentage;
  r.percentage_divider = s.percentage_divider;
  r.type = s.type;
  r.step = s.step, r.delay = s.delay, r.range = s.range;
  r.refdiv = s.recommended_ref_div;
  r.rate = s.rate_in_khz ? s.rate * 100 : s.rate;   // RadeonSpreadSpectrum keeps 10 Hz units
  return r;
}

}  // namespace

const char* kms_status_name(KmsStatus status) {
  switch (status) {
    case KmsStatus::Ok: return "ok";
    case KmsStatus::BadOutput: return "no such output";
    case KmsStatus::BadCrtc: return "no such CRTC";
    case KmsStatus::BadMode: return "mode not possible";
    case KmsStatus::Unsupported: return "output not driven";
    case KmsStatus::NotConnected: return "nothing connected";
    case KmsStatus::NoEncoder: return "no encoder for the sink";
    case KmsStatus::NoPll: return "no pixel PLL free";
    case KmsStatus::NoLink: return "DisplayPort link not possible";
    case KmsStatus::AtomFailed: return "command table failed";
    case KmsStatus::BadSurface: return "frame buffer not possible";
  }
  return "unknown";
}

bool read_kms_config(const amd_atom::AmdAtomImage& image, const AmdEvergreenChip& chip, AmdEvergreenKmsConfig* out) {
  AmdEvergreenKmsConfig c;
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) != amd_atom::AtomError::None) [[unlikely]] return false;
  amd_atom::AtomLegacyClocks clocks;
  if (amd_atom::legacy_clocks(info, &clocks) != amd_atom::AtomError::None) [[unlikely]] return false;
  if (clocks.pixel.reference == 0) [[unlikely]] return false;   // no divider search is possible without the reference
  amd_radeon::PllLimits& p = c.pixel_pll;
  p.reference_freq = clocks.pixel.reference;
  p.pll_in_min = clocks.pixel.min_input, p.pll_in_max = clocks.pixel.max_input;
  p.pll_out_min = clocks.pixel.min_output, p.pll_out_max = clocks.pixel.max_output;
  p.lcd_pll_out_min = clocks.pixel.lcd_min_output, p.lcd_pll_out_max = clocks.pixel.lcd_max_output;
  amd_radeon::apply_divider_ranges(amd_radeon::PllKind::Avivo, &p);
  c.max_pixel_clock_khz = clocks.max_pixel_clock * 10;
  c.default_dispclk_10khz = clocks.default_display_clock;
  c.dp_external_clock = clocks.dp_external_clock;
  c.dp_vco_10khz = dp_vco_of(chip, clocks.default_display_clock_raw);
  c.firmware_capability = info.capability;
  c.gpu_backlight = (info.capability & def::kAtomBiosInfoBlControlledByGpu) != 0;
  // The panel (AtomBios.md 12.12): a native mode below 320x240 is no panel (Platform 5).
  amd_atom::AtomLegacyLcd lcd;
  if (amd_atom::read_legacy_lcd(image, &lcd) == amd_atom::AtomError::None) {
    const DisplayTiming native = timing_of(lcd.native);
    if (native.sane() && native.hdisplay >= kMinPanelWidth && native.vdisplay >= kMinPanelHeight) {
      c.has_panel = true;
      c.panel_mode = native;
      c.lcd_misc = lcd.misc;
      c.lcd_ss_id = lcd.ss_id;
    }
  }
  // RadeonKmsCore 12.8 step 8: the DCPLL's spread from ASIC_InternalSS_Info, at the default display clock (DCE4 discrete and DCE5; the
  // DCE4.1 and DCE6.1 IGPs have no DCPLL).
  if (chip.radeon().dce4() && !chip.igp() && c.default_dispclk_10khz != 0) {
    bool found = false;
    amd_atom::AtomSpreadSpectrum ss;
    if (amd_atom::find_internal_ss(image, amd_atom::AtomSsClock::Dcpll, c.default_dispclk_10khz, c.firmware_capability, &found, &ss) ==
            amd_atom::AtomError::None &&
        found && ss.percentage != 0) {
      c.dcpll_ss = true;
      c.dcpll_spread = spread_of(ss);
    }
  }
  *out = c;
  return true;
}

uint32_t dp_vco_of(const AmdEvergreenChip& chip, uint32_t raw_default_dispclk) {
  constexpr uint32_t kDce6MinDispclk = 53900, kDce6Dispclk = 60000;   // 10 kHz
  if (!chip.radeon().dce6()) return 0;
  return raw_default_dispclk < kDce6MinDispclk ? kDce6Dispclk : raw_default_dispclk;
}

uint32_t sink_bpc(const AmdEvergreenChip& chip, const SinkDepth& s, uint32_t mode_clock_khz, bool deep_colour) {
  // RadeonKmsCore.Platform.md 5, "bits per colour".
  uint32_t bpc = 8;
  switch (s.connector) {
    case AtomConnector::DviI:
    case AtomConnector::HdmiB:
      if (s.digital && s.hdmi && s.edid_bpc != 0) bpc = s.edid_bpc;
      break;
    case AtomConnector::DviD:
    case AtomConnector::HdmiA:
      if (s.hdmi && s.edid_bpc != 0) bpc = s.edid_bpc;
      break;
    case AtomConnector::DisplayPort:
      if ((s.dp_sink || s.hdmi) && s.edid_bpc != 0) bpc = s.edid_bpc;
      break;
    case AtomConnector::Edp:
    case AtomConnector::Lvds:
      if (s.edid_bpc != 0) {
        bpc = s.edid_bpc;
      } else if (chip.dce41() || chip.dce5()) {
        bpc = (s.lcd_misc & def::kAtomPanelMisc888rgb) != 0 ? 8 : 6;
      }
      break;
    default:
      break;
  }
  if (s.hdmi) {
    if (bpc > 12) bpc = 12;
    if (s.max_tmds_khz > 0) {
      const uint64_t clock = mode_clock_khz;
      if (bpc == 12 && clock * 3 / 2 > s.max_tmds_khz) bpc = s.deep_colour_30 && clock * 5 / 4 <= s.max_tmds_khz ? 10 : 8;
      if (bpc == 10 && clock * 5 / 4 > s.max_tmds_khz) bpc = 8;
    } else if (bpc > 8) {
      bpc = 8;   // deep colour needs the sink's maximum TMDS clock
    }
  }
  if (!deep_colour && bpc > 8) bpc = 8;
  return bpc;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The encoder hooks.

bool AmdEvergreenKms::Hooks::hpd_sense(uint8_t hpd) {
  bool connected = false;
  return amd_evergreen::hpd_sense(kms_.hw_, hpd, &connected) && connected;
}

IDpcdAux* AmdEvergreenKms::Hooks::dpcd() { return kms_.links_.aux(output_); }

bool AmdEvergreenKms::Hooks::train_link(amd_radeon::IAmdRadeonDpTables& tables) {
  IDpcdAux* aux = kms_.links_.aux(output_);
  if (aux == nullptr || state == nullptr) [[unlikely]] return false;
  training_tried = true;
  amd_radeon::DpTrainRequest r;
  r.chip = &kms_.radeon_;
  r.sink = kms_.sinks_[output_].caps;
  r.link.lanes = state->dp_lanes;
  r.link.rate = state->dp_rate_khz;
  r.panel_mode = static_cast<amd_radeon::DpPanelMode>(state->panel_mode);
  const DpLinkTrainer::Outcome outcome = amd_radeon::dp_train_link(r, *aux, tables, kms_.hw_.time);
  trained = outcome.trained();
  return trained;
}

bool AmdEvergreenKms::Hooks::select_router_port() {
  const AmdEvergreenOutput& o = kms_.outputs_.outputs[output_];
  if (!o.router_usable() || !o.ddc_router.cd_valid) return true;
  II2cBus* bus = kms_.links_.router(output_);
  return bus != nullptr && amd_radeon::ddc_router_select(*bus, o.ddc_router, true);
}

void AmdEvergreenKms::Hooks::program_fmt(const amd_radeon::AtomEncoderState& s) {
  // 12.2: truncation to the sink's depth (no dithering: the reference driver's default); the ATOM tables set panels up, and an analog
  // output has no FMT stage. A skipped output or an unknown depth leaves the block as it is by design.
  FmtOutput f;
  f.bpc = s.bpc;
  f.skip = kms_.outputs_.outputs[output_].panel() || amd_evergreen::encoder_is_analog(s.encoder_object_id);
  (void)amd_evergreen::program_fmt(kms_.hw_, s.crtc, f);
}

void AmdEvergreenKms::Hooks::audio_dpms(bool on) {
  if (kms_.audio_ == nullptr || state == nullptr || state->dig == amd_radeon::kAtomNoDig) return;
  const Sink& sink = kms_.sinks_[output_];
  const bool dp = amd_radeon::atom_mode_is_dp(state->encoder_mode);
  const AudioStatus status = dp ? kms_.audio_->dp_enable(state->dig, on, sink.audio, state->dp_rate_khz)
                                : kms_.audio_->hdmi_enable(state->dig, on, sink.audio);
  if (status != AudioStatus::Ok) [[unlikely]] ++kms_.audio_errors_;
}

void AmdEvergreenKms::Hooks::audio_mode_set() {
  if (kms_.audio_ == nullptr || state == nullptr || state->dig == amd_radeon::kAtomNoDig) return;
  const Sink& sink = kms_.sinks_[output_];
  AmdEvergreenAudioMode m;
  m.encoder = state->dig;
  m.crtc = state->crtc;
  m.dp = amd_radeon::atom_mode_is_dp(state->encoder_mode);
  m.sink_audio = sink.audio;
  m.clock_khz = state->pixel_clock_khz;
  m.dp_clock_khz = state->dp_rate_khz;
  m.dp_vco_frequency = kms_.config_.dp_vco_10khz;
  m.bpc = state->bpc;
  if (kms_.audio_->detect(state->dig, sink.audio) != AudioStatus::Ok) [[unlikely]] ++kms_.audio_errors_;
  if (kms_.audio_->mode_set(m, sink.audio_info) != AudioStatus::Ok) [[unlikely]] ++kms_.audio_errors_;
}

void AmdEvergreenKms::Hooks::hdmi_disable() {
  if (kms_.audio_ == nullptr || state == nullptr || state->dig == amd_radeon::kAtomNoDig) return;
  if (kms_.audio_->hdmi_enable(state->dig, false, false) != AudioStatus::Ok) [[unlikely]] ++kms_.audio_errors_;
  if (kms_.audio_->detect(state->dig, false) != AudioStatus::Ok) [[unlikely]] ++kms_.audio_errors_;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdEvergreenKms::AmdEvergreenKms(AmdEvergreenHardware& hw, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator,
                                 const amd_atom::AmdAtomImage& image, IAmdEvergreenDisplayLinks& links, AmdEvergreenAudio* audio,
                                 const AmdEvergreenOutputs& outputs, const AmdEvergreenKmsConfig& config)
    : hw_(hw), runner_(runner), allocator_(allocator), image_(image), links_(links), audio_(audio), outputs_(outputs), config_(config), radeon_(hw.chip.radeon()),
      crtcs_(hw.chip.crtc_count() < kMaxCrtcs ? hw.chip.crtc_count() : kMaxCrtcs), scratch_(hw.windows, true),
      atom_crtc_(runner, hw.windows, radeon_), encoder_(runner, hw.windows, radeon_, scratch_, hw.time) {}

void AmdEvergreenKms::initialize() {
  kernel::ScopedMutex guard(lock_);
  scratch_.initialize();
  // RadeonKmsCore 12.8 step 8: the display-engine clock with the DCPLL spread (DCE4 discrete and DCE5; the table call is the IGPs' too).
  if (config_.default_dispclk_10khz != 0) {
    const AtomCall call = amd_radeon::atom_disp_eng_pll_init(runner_, hw_.windows, radeon_, config_.default_dispclk_10khz,
                                                             config_.dcpll_ss ? &config_.dcpll_spread : nullptr);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
  for (uint32_t i = 0; i < outputs_.count; ++i) {
    const AmdEvergreenOutput& o = outputs_.outputs[i];
    sinks_[i] = Sink();
    // 12.3: the pin's sense and its polarity; a panel's pin stays off (its interrupt would follow the panel power).
    if (o.hpd != amd_radeon::kAtomNoHpd) {
      if (!hpd_init(hw_, o.hpd, o.panel())) [[unlikely]] last_atom_ = AtomCall::BadArgument;
      if (!o.panel()) (void)hpd_set_polarity(hw_, o.hpd);   // only a bad pin fails, and hpd_init refused it already
    }
    // RadeonKmsCore 12.10 "Encoder init": the transmitter INIT of every DIG encoder (the others have no INIT action) and the
    // ENCODER_INIT of every external encoder (RadeonKmsCore runs it on DCE4.1 and DCE6.1, the IGPs these bridges sit on).
    const bool dig = o.digital_encoder != 0 && amd_radeon::atom_is_dig_encoder(o.digital_encoder);
    const bool external = o.bridge != OutputBridge::None && o.bridge_usable();
    if (!dig && !external) continue;
    amd_radeon::AtomEncoderState s = panel_state(i);
    if (external) {
      s.ext_encoder_enum = o.bridge_enum;
      s.bridge_object_id = o.dp_bridge() ? o.bridge_encoder : 0;
      s.encoder_mode = o.dp_bridge() ? static_cast<uint8_t>(def::kAtomEncoderModeDp) : s.encoder_mode;
    }
    const AtomCall call = encoder_.init(s);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
}

void AmdEvergreenKms::shutdown() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t c = 0; c < crtcs_; ++c) {
    crtc_state_[c].suspended = false;
    (void)disable_locked(c, false);   // a failed table leaves that CRTC to the next start's ASIC_Init
  }
  for (uint32_t i = 0; i < outputs_.count; ++i) {
    if (outputs_.outputs[i].hpd != amd_radeon::kAtomNoHpd) (void)hpd_fini(hw_, outputs_.outputs[i].hpd);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Detection.

bool AmdEvergreenKms::read_edid(II2cBus* bus, Sink& sink) {
  sink.edid_bytes = 0;
  if (bus == nullptr) return false;
  ByteBuffer edid(allocator_);
  if (!i2c_edid::read(*bus, &edid) || edid.size() < i2c_edid::kBlockBytes) return false;
  const uint64_t keep = edid.size() < kEdidBytes ? edid.size() : kEdidBytes;
  (void)ByteView(sink.edid, kEdidBytes).copy_from(edid.view().first(keep));
  EdidSinkFacts facts;
  if (!edid_sink_facts(ConstByteView(sink.edid, keep), &facts)) return false;   // a zero or broken EDID (a floating bus) is no sink
  sink.edid_bytes = static_cast<uint32_t>(keep);
  sink.digital = facts.digital;
  sink.hdmi = facts.hdmi;
  sink.audio = facts.audio;
  sink.deep_colour_30 = facts.deep_colour_30;
  sink.bpc = facts.bpc;
  sink.max_tmds_khz = facts.max_tmds_khz;
  EdidAudio::parse(ConstByteView(sink.edid, keep), &sink.audio_info);
  return true;
}

amd_radeon::AtomEncoderState AmdEvergreenKms::panel_state(uint32_t output) const {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  amd_radeon::AtomEncoderState s;
  s.encoder_object_id = o.digital_encoder;
  s.connector_object_id = o.connector_object_id;
  s.connector = o.connector;
  s.devices = o.digital_device;
  s.active_device = o.digital_device;
  s.link_b = o.link_b;
  s.hpd = o.hpd;
  return s;
}

amd_radeon::AtomEncoderState AmdEvergreenKms::bridge_state(uint32_t output, const Dpcd::Capabilities& caps) const {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  amd_radeon::AtomEncoderState s = panel_state(output);
  s.ext_encoder_enum = o.bridge_enum;
  if (!o.dp_bridge()) return s;
  s.bridge_object_id = o.bridge_encoder;
  s.encoder_mode = static_cast<uint8_t>(def::kAtomEncoderModeDp);
  // The tables check the DP link of every action but INIT; DDC_SETUP and DACLOAD_DETECTION do not use it, so the bridge's widest link
  // goes with them (a Nutmeg always runs at 2.7 Gbit/s; 5.4 Gbit/s only from a DP 1.2 source).
  uint32_t rate = 162000, lanes = 1;
  if (caps.valid) {
    lanes = caps.max_lanes >= 4 ? 4u : caps.max_lanes >= 2 ? 2u : 1u;
    const bool dp12 = amd_radeon::dp12_capable(radeon_, config_.default_dispclk_10khz, o.hbr2);
    rate = caps.max_link_rate_code >= 0x14 && dp12 ? 540000u : caps.max_link_rate_code >= 0x0A ? 270000u : 162000u;
  }
  s.dp_rate_khz = o.bridge == OutputBridge::Nutmeg ? 270000u : rate;
  s.dp_lanes = lanes;
  return s;
}

bool AmdEvergreenKms::bridge_ddc_setup(uint32_t output, const Dpcd::Capabilities& caps) {
  // AtomBios.md 12.10: DDC_SETUP is an action of ExternalEncoderControl 2.3; the earlier forms have no such action (and frev 1 takes no
  // parameters at all), so nothing is run for them.
  amd_radeon::AtomRevision rev;
  if (amd_radeon::atom_revision(runner_, amd_radeon::atom::cmd::kExternalEncoderControl, &rev) != AtomCall::Ok || rev.frev != 2 ||
      rev.crev != 3) {
    return true;
  }
  const AtomCall call = encoder_.external_ddc_setup(bridge_state(output, caps));
  if (!atom_ok(call)) [[unlikely]] {
    ++bridge_errors_;
    last_atom_ = call;
    return false;
  }
  return true;
}

void AmdEvergreenKms::detect_bridge(uint32_t output, bool force, Sink& fresh) {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  // The bridge takes DisplayPort whatever is behind it; its DPCD gives the link and the panel mode.
  fresh.dp = true;
  IDpcdAux* aux = links_.aux(output);
  if (aux != nullptr && Dpcd::read_capabilities(*aux, false, &fresh.caps) && fresh.caps.valid) {
    uint8_t config = 0;
    if (aux->dpcd_read(0x00D, ByteView(&config, 1))) fresh.edp_config = config;   // DP_EDP_CONFIGURATION_CAP
  } else {
    fresh.caps = Dpcd::Capabilities();   // no link: the mode checks refuse every mode (NoLink)
  }
  // Platform 5: the monitor's EDID over the bridge's AUX channel, after the bridge has been told to pass DDC through.
  if (bridge_ddc_setup(output, fresh.caps)) (void)read_edid(links_.aux_i2c(output), fresh);
  if (o.connector == AtomConnector::Lvds) {
    // A panel behind a Travis: the BIOS panel, or the panel's EDID.
    fresh.connected = config_.has_panel || fresh.edid_bytes != 0;
    fresh.digital = true;
    return;
  }
  fresh.connected = fresh.edid_bytes != 0;
  // No EDID: on a forced probe, the bridge's own load detection on the VGA side (RadeonKmsCore 12.10 "Analog detection").
  if (!fresh.connected && force && (o.devices & def::kAtomDeviceCrtSupport) != 0) {
    fresh.connected = encoder_.bridge_detect(bridge_state(output, fresh.caps), o.devices) == amd_radeon::AtomDetect::Connected;
    fresh.digital = false;
  }
}

II2cBus* AmdEvergreenKms::routed_ddc(uint32_t output) {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  if (o.router_usable() && o.ddc_router.ddc_valid) {
    // The router's DDC path for this connector first; a switch that fails would read another connector's monitor.
    II2cBus* bus = links_.router(output);
    if (bus == nullptr || !amd_radeon::ddc_router_select(*bus, o.ddc_router, false)) [[unlikely]] {
      ++router_errors_;
      return nullptr;
    }
  }
  return links_.ddc(output);
}

bool AmdEvergreenKms::detect_locked(uint32_t output, bool force) {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  Sink& sink = sinks_[output];
  const bool was = sink.connected;
  bool pin = false;
  const bool has_pin = o.hpd != amd_radeon::kAtomNoHpd && hpd_sense(hw_, o.hpd, &pin);
  // Platform 5: a pin that agrees with the cached state of a probe that is not forced answers alone.
  if (!force && has_pin && !o.panel() && pin == was && o.connector != AtomConnector::DviI) return was;
  Sink fresh;
  if (o.dp_bridge() && o.bridge_usable()) {
    detect_bridge(output, force, fresh);
    sink = fresh;
    scratch_.set_connected(o.devices, sink.connected);
    return sink.connected;
  }
  switch (o.connector) {
    case AtomConnector::Lvds:
      fresh.connected = config_.has_panel;
      fresh.digital = true;
      if (fresh.connected && o.has_ddc) (void)read_edid(routed_ddc(output), fresh);   // the panel's EDID, if it has one, for its depth
      fresh.digital = true;
      break;
    case AtomConnector::Edp: {
      // The panel answers its AUX channel only with its power on: on for the probe, off after it (a running eDP keeps its power).
      const amd_radeon::AtomEncoderState s = panel_state(output);
      Hooks hooks(*this, output);
      bool running = false;
      for (uint32_t c = 0; c < crtcs_; ++c) running |= crtc_state_[c].enabled && crtc_state_[c].output == output;
      if (!running) (void)encoder_.edp_panel_power(s, true, hooks);   // a panel that does not come up fails the DPCD read below
      IDpcdAux* aux = links_.aux(output);
      if (aux != nullptr && Dpcd::read_capabilities(*aux, true, &fresh.caps) && fresh.caps.valid) {
        fresh.connected = true;
        fresh.dp = true;
        fresh.digital = true;
        uint8_t config = 0;
        if (aux->dpcd_read(0x00D, ByteView(&config, 1))) fresh.edp_config = config;   // DP_EDP_CONFIGURATION_CAP
        (void)read_edid(links_.aux_i2c(output), fresh);
        fresh.digital = true;
      }
      if (!running) (void)encoder_.edp_panel_power(s, false, hooks);
      break;
    }
    case AtomConnector::DisplayPort: {
      if (has_pin && !pin) break;   // nothing on the pin: no AUX traffic
      IDpcdAux* aux = links_.aux(output);
      if (aux != nullptr && Dpcd::read_capabilities(*aux, false, &fresh.caps) && fresh.caps.valid) {
        fresh.connected = true;
        fresh.dp = true;
        fresh.digital = true;
        (void)read_edid(links_.aux_i2c(output), fresh);
        fresh.digital = true;
      } else if (read_edid(routed_ddc(output), fresh)) {
        // A passive DVI/HDMI adapter: TMDS through the DP connector, the EDID on the DDC line.
        fresh.connected = true;
        fresh.digital = true;
      }
      break;
    }
    default: {
      // VGA, DVI and HDMI. A digital connector with a pin that says nothing is there is left alone (DVI-I still tries its analog half).
      const bool skip_ddc = has_pin && !pin && digital_only(o.connector);
      if (!skip_ddc && o.has_ddc && read_edid(routed_ddc(output), fresh)) {
        fresh.connected = true;
        // A DDC line shared by an analog and a digital connector: each takes only its own kind of sink.
        if (o.shared_ddc && ((analog_only(o.connector) && fresh.digital) || (digital_only(o.connector) && !fresh.digital))) {
          fresh = Sink();
        }
      }
      // DAC load detection (on by default for VGA, DVI-A and DVI-I on these chips, Platform 5): on a forced probe, and for the analog
      // half of a DVI-I whose digital half found nothing.
      if (!fresh.connected && o.analog_encoder != 0 && (force || o.connector == AtomConnector::DviI)) {
        amd_radeon::AtomEncoderState s;
        s.encoder_object_id = o.analog_encoder;
        s.connector = o.connector;
        s.devices = o.analog_device;
        s.active_device = o.analog_device;
        if (encoder_.dac_detect(s, o.analog_device) == amd_radeon::AtomDetect::Connected) {
          fresh.connected = true;
          fresh.digital = false;
        }
      }
      if (!fresh.connected && has_pin && pin && o.digital_encoder != 0 && !analog_only(o.connector)) {
        fresh.connected = true;   // a sink on the pin whose EDID did not read: driven with the fallback modes
        fresh.digital = true;
      }
      if (o.digital_encoder == 0) fresh.digital = false;   // an analog connector drives its sink through the DAC
      if (o.analog_encoder == 0) fresh.digital = fresh.connected;
      break;
    }
  }
  sink = fresh;
  scratch_.set_connected(o.devices, sink.connected);
  return sink.connected;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Modes.

uint32_t AmdEvergreenKms::bpc_locked(uint32_t output, uint32_t clock_khz) const {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  const Sink& s = sinks_[output];
  SinkDepth d;
  d.connector = o.connector;
  d.digital = s.digital;
  d.hdmi = s.hdmi;
  d.dp_sink = s.dp;
  d.edid_bpc = s.bpc;
  d.max_tmds_khz = s.max_tmds_khz;
  d.deep_colour_30 = s.deep_colour_30;
  d.lcd_misc = config_.lcd_misc;
  return sink_bpc(hw_.chip, d, clock_khz, config_.deep_colour);
}

ModeCheck AmdEvergreenKms::check_mode(uint32_t output, const DisplayTiming& mode) const {
  kernel::ScopedMutex guard(lock_);
  return check_locked(output, mode);
}

ModeCheck AmdEvergreenKms::check_locked(uint32_t output, const DisplayTiming& mode) const {
  if (output >= outputs_.count || !mode.sane()) [[unlikely]] return ModeCheck::Invalid;
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  const Sink& s = sinks_[output];
  const uint32_t limit = radeon_.max_framebuffer_dimension();
  if (mode.hdisplay > limit || mode.vdisplay > limit) return ModeCheck::TooLarge;
  if (mode.clock_khz > config_.max_pixel_clock_khz) return ModeCheck::ClockHigh;
  if (o.panel() && config_.has_panel && o.connector == AtomConnector::Lvds) {
    if (!mode.same(config_.panel_mode)) return ModeCheck::NotPanelMode;
    if (!s.dp) return ModeCheck::Ok;   // a panel behind a Travis must also fit the bridge's link
  }
  if (s.dp) {
    const bool dp12 = amd_radeon::dp12_capable(radeon_, config_.default_dispclk_10khz, o.hbr2);
    const amd_radeon::DpModeStatus st = amd_radeon::dp_mode_valid(s.caps, mode.clock_khz, bpc_locked(output, mode.clock_khz),
                                                                  o.bridge == OutputBridge::Nutmeg, dp12);
    if (st == amd_radeon::DpModeStatus::ClockHigh) return ModeCheck::ClockHigh;
    if (st != amd_radeon::DpModeStatus::Ok) return ModeCheck::NoLink;
    return ModeCheck::Ok;
  }
  const bool digital = s.digital && o.digital_encoder != 0;
  if (digital) {
    // TMDS: single link to 165 MHz; dual link on DVI and HDMI B to twice that; an HDMI sink's own limit when it gives one.
    if (mode.clock_khz > kSingleLinkKhz && (!dual_link_connector(o.connector) || s.hdmi)) {
      if (!(s.hdmi && s.max_tmds_khz != 0 && mode.clock_khz <= s.max_tmds_khz)) return ModeCheck::ClockHigh;
    }
    if (mode.clock_khz > 2 * kSingleLinkKhz && !(s.hdmi && s.max_tmds_khz != 0 && mode.clock_khz <= s.max_tmds_khz)) {
      return ModeCheck::ClockHigh;
    }
  }
  return ModeCheck::Ok;
}

uint32_t AmdEvergreenKms::modes(uint32_t output, ArrayView<DisplayTiming> out) const {
  kernel::ScopedMutex guard(lock_);
  if (output >= outputs_.count) [[unlikely]] return 0;
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  const Sink& s = sinks_[output];
  if (!s.connected) return 0;
  DisplayTiming found[32];
  uint32_t n = 0;
  if (o.connector == AtomConnector::Lvds && config_.has_panel) {
    found[n++] = config_.panel_mode;
  } else if (s.edid_bytes != 0) {
    n = edid_timings(ConstByteView(s.edid, s.edid_bytes), ArrayView<DisplayTiming>(found, 32));
  }
  if (n == 0 && o.connector == AtomConnector::Edp && config_.has_panel) found[n++] = config_.panel_mode;
  if (n == 0) {
    for (const DisplayTiming& m : fallback_timings()) found[n++] = m;
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n && kept < out.size(); ++i)
    if (check_locked(output, found[i]) == ModeCheck::Ok) out[kept++] = found[i];
  return kept;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Mode setting.

uint32_t AmdEvergreenKms::others(uint32_t crtc, amd_radeon::PllUser* out) const {
  uint32_t n = 0;
  for (uint32_t c = 0; c < crtcs_; ++c) {
    if (c == crtc) continue;
    amd_radeon::PllUser& u = out[n++];
    u.crtc = c;
    u.enabled = crtc_state_[c].enabled;
    u.dp = crtc_state_[c].enabled && amd_radeon::atom_mode_is_dp(crtc_state_[c].encoder.encoder_mode);
    u.clock_khz = crtc_state_[c].mode.clock_khz;
    u.pll = crtc_state_[c].pll;
  }
  return n;
}

bool AmdEvergreenKms::build_encoder(uint32_t output, uint32_t crtc, const DisplayTiming& mode, amd_radeon::RadeonPll pll,
                                    amd_radeon::AtomEncoderState* out) const {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  const Sink& sink = sinks_[output];
  // A DP bridge is driven by the digital encoder whatever sits behind it (a VGA monitor's EDID says analog).
  const bool digital = o.digital_encoder != 0 && (o.analog_encoder == 0 || sink.digital || o.dp_bridge());
  const bool external = digital && o.bridge != OutputBridge::None && o.bridge_usable();
  const uint8_t encoder = digital ? o.digital_encoder : o.analog_encoder;
  if (encoder == 0) [[unlikely]] return false;
  amd_radeon::AtomEncoderState s;
  s.encoder_object_id = encoder;
  s.connector_object_id = o.connector_object_id;
  s.connector = o.connector;
  s.devices = digital ? o.digital_device : o.analog_device;
  s.active_device = s.devices;
  amd_radeon::AtomEncoderModeInput in;
  in.connector = o.connector;
  in.encoder_object_id = encoder;
  in.digital = digital;
  in.dp_bridge = external && o.dp_bridge();
  in.audio = audio_ != nullptr ? amd_radeon::AudioPolicy::Auto : amd_radeon::AudioPolicy::Off;
  in.hdmi_sink = sink.hdmi;
  in.sink_has_audio = sink.audio;
  if (o.displayport()) {
    in.dp_sink_type = static_cast<uint8_t>(o.connector == AtomConnector::Edp ? def::kConnectorObjectIdEdp
                                           : sink.dp                         ? def::kConnectorObjectIdDisplayport
                                           : sink.hdmi                       ? def::kConnectorObjectIdHdmiTypeA
                                                                             : def::kConnectorObjectIdSingleLinkDviD);
  }
  s.encoder_mode = amd_radeon::atom_encoder_mode(radeon_, in);
  s.link_b = digital && o.link_b;
  s.coherent = true;
  s.dual_link = digital && !amd_radeon::atom_mode_is_dp(s.encoder_mode) &&
                amd_radeon::atom_dual_link(o.connector, sink.dp, sink.hdmi, mode.clock_khz);
  s.ext_encoder_enum = external ? o.bridge_enum : 0;
  s.bridge_object_id = external && o.dp_bridge() ? o.bridge_encoder : 0;
  s.pixel_clock_khz = mode.clock_khz;
  s.bpc = bpc_locked(output, mode.clock_khz);
  s.hpd = o.hpd;
  s.crtc = crtc;
  s.pll_id = amd_radeon::atom_pll_id(pll);
  s.dp_extclk = config_.dp_external_clock != 0;
  s.lcd_misc = o.panel() ? config_.lcd_misc : 0;
  s.dpcd_revision = sink.caps.revision;
  s.audio = audio_ != nullptr && sink.audio;
  if (amd_radeon::atom_mode_is_dp(s.encoder_mode)) {
    // 12.12: the lanes and rate that carry the mode (HBR2 only from a DP 1.2 source), and the panel mode.
    Dpcd::Capabilities caps = sink.caps;
    const bool dp12 = amd_radeon::dp12_capable(radeon_, config_.default_dispclk_10khz, o.hbr2);
    if (!dp12 && caps.max_link_rate_code > 0x0A) caps.max_link_rate_code = 0x0A;
    const bool nutmeg = s.bridge_object_id != 0 && o.bridge == OutputBridge::Nutmeg;
    const amd_radeon::RadeonDpLink link = amd_radeon::dp_link_config(caps, mode.clock_khz, s.bpc, nutmeg);
    if (link.lanes == 0) [[unlikely]] return false;
    s.dp_lanes = link.lanes;
    s.dp_rate_khz = link.rate;
    const amd_radeon::DpBridge bridge = s.bridge_object_id == 0          ? amd_radeon::DpBridge::None
                                        : o.bridge == OutputBridge::Nutmeg ? amd_radeon::DpBridge::Nutmeg
                                                                           : amd_radeon::DpBridge::Travis;
    s.panel_mode = static_cast<uint8_t>(amd_radeon::dp_panel_mode(radeon_, o.connector == AtomConnector::Edp, bridge, sink.edp_config));
  }
  *out = s;
  return true;
}

bool AmdEvergreenKms::spread_for(const amd_radeon::AtomEncoderState& s, uint32_t clock_khz, amd_radeon::RadeonSpreadSpectrum* out) const {
  // RadeonKmsCore 12.8: which table names the spread of this output, then its entry.
  const amd_radeon::SsLookup l = amd_radeon::atom_ss_lookup(radeon_, s.encoder_mode, clock_khz, s.dp_rate_khz,
                                                            (s.active_device & def::kAtomDeviceLcdSupport) != 0 ? config_.lcd_ss_id : 0);
  bool found = false;
  amd_atom::AtomSpreadSpectrum ss;
  amd_atom::AtomError e = amd_atom::AtomError::None;
  if (l.table == amd_radeon::SsTable::AsicInternal) {
    e = amd_atom::find_internal_ss(image_, static_cast<amd_atom::AtomSsClock>(l.id), l.clock_10khz, config_.firmware_capability, &found, &ss);
  } else if (l.table == amd_radeon::SsTable::Ppll) {
    e = amd_atom::find_ppll_ss(image_, static_cast<uint8_t>(l.id), &found, &ss);
  } else {
    return false;
  }
  if (e != amd_atom::AtomError::None || !found || ss.percentage == 0) return false;
  *out = spread_of(ss);
  return true;
}

KmsStatus AmdEvergreenKms::atom_fail(AtomCall call) {
  last_atom_ = call;
  return KmsStatus::AtomFailed;
}

void AmdEvergreenKms::load_identity_lut(uint32_t crtc) {
  uint16_t ramp[amd_radeon::AmdRadeonScanout::kLutEntries];
  for (uint32_t i = 0; i < amd_radeon::AmdRadeonScanout::kLutEntries; ++i) ramp[i] = static_cast<uint16_t>(i << 8 | i);
  const ArrayView<const uint16_t> view(ramp, amd_radeon::AmdRadeonScanout::kLutEntries);
  amd_radeon::AmdRadeonScanout scanout(hw_.windows, scanout_shared_, crtc);
  (void)scanout.load_lut(view, view, view);   // only a bad CRTC or view fails, and neither can happen here
}

KmsStatus AmdEvergreenKms::set_mode(uint32_t output, uint32_t crtc, const DisplayTiming& mode, const ScanoutBuffer& fb) {
  if (output >= outputs_.count) [[unlikely]] return KmsStatus::BadOutput;
  if (crtc >= crtcs_) [[unlikely]] return KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  return set_mode_locked(output, crtc, mode, fb);
}

KmsStatus AmdEvergreenKms::set_mode_locked(uint32_t output, uint32_t crtc, const DisplayTiming& mode, const ScanoutBuffer& fb) {
  const AmdEvergreenOutput& o = outputs_.outputs[output];
  if (!o.drivable()) [[unlikely]] return KmsStatus::Unsupported;
  if (!sinks_[output].connected) [[unlikely]] return KmsStatus::NotConnected;
  if (check_locked(output, mode) != ModeCheck::Ok) [[unlikely]] return KmsStatus::BadMode;
  if (fb.width < mode.hdisplay || fb.height < mode.vdisplay || fb.pitch_pixels < fb.width || fb.pitch_pixels % kScanoutPitchAlign != 0 ||
      (fb.address & 0xFF) != 0) [[unlikely]] {
    return KmsStatus::BadSurface;
  }
  // The output leaves the CRTC it drives now, and whatever this CRTC drove is switched off.
  for (uint32_t c = 0; c < crtcs_; ++c) {
    if (crtc_state_[c].enabled && (c == crtc || crtc_state_[c].output == output)) {
      if (const KmsStatus s = disable_locked(c, false); s != KmsStatus::Ok) [[unlikely]] return s;
    }
  }
  amd_radeon::PllUser other[kMaxCrtcs];
  const uint32_t other_count = others(crtc, other);
  const ArrayView<const amd_radeon::PllUser> other_view(other, other_count);
  // The encoder first (it decides DP or TMDS), then the PLL of 12.7 for it.
  amd_radeon::AtomEncoderState state;
  if (!build_encoder(output, crtc, mode, amd_radeon::RadeonPll::None, &state)) [[unlikely]] {
    return sinks_[output].dp ? KmsStatus::NoLink : KmsStatus::NoEncoder;
  }
  const bool dp = amd_radeon::atom_mode_is_dp(state.encoder_mode);
  amd_radeon::PllRequest pick;
  pick.crtc = crtc;
  pick.dp = dp;
  pick.external_dp_clock = config_.dp_external_clock != 0;
  pick.uniphy_a_link_a = state.encoder_object_id == def::kEncoderObjectIdInternalUniphy && !state.link_b;
  pick.clock_khz = dp ? state.dp_rate_khz : mode.clock_khz;
  amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
  if (!amd_radeon::choose_pll(radeon_, pick, other_view, &pll)) [[unlikely]] return KmsStatus::NoPll;
  // Only a DP output with the board's external clock runs without a pixel PLL of its own.
  if (pll == amd_radeon::RadeonPll::None && !(dp && pick.external_dp_clock)) [[unlikely]] return KmsStatus::NoPll;
  state.pll_id = amd_radeon::atom_pll_id(pll);
  Hooks hooks(*this, output);
  hooks.state = &state;
  const amd_radeon::AtomCrtcTiming timing = mode.crtc_timing();

  AtomCall call = encoder_.prepare(state, digs_, hooks);
  if (atom_ok(call)) call = atom_crtc_.prepare(crtc, false);
  amd_radeon::AtomPllOutcome pll_out;
  if (atom_ok(call) && pll != amd_radeon::RadeonPll::None) {
    amd_radeon::AtomPllRequest r;
    r.crtc = crtc;
    r.pll = pll;
    r.mode_clock_khz = mode.clock_khz;
    r.encoder_mode = state.encoder_mode;
    r.encoder_object_id = state.encoder_object_id;
    r.bridge_object_id = state.bridge_object_id;
    r.lcd = (state.active_device & def::kAtomDeviceLcdSupport) != 0;
    r.dfp = (state.active_device & def::kAtomDeviceDfpSupport) != 0;
    r.coherent = state.coherent;
    r.dual_link = state.dual_link;
    r.bpc = state.bpc;
    r.dp_link_khz = state.dp_rate_khz;
    r.ss_enabled = spread_for(state, mode.clock_khz, &r.ss);
    call = amd_radeon::atom_set_pll(runner_, hw_.windows, radeon_, r, config_.pixel_pll, other_view, &pll_out);
  }
  if (atom_ok(call)) call = atom_crtc_.set_mode_timing(crtc, timing, 0, 0, false);
  if (!atom_ok(call)) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    if (pll != amd_radeon::RadeonPll::None) (void)amd_radeon::atom_pll_off(runner_, radeon_, crtc, pll, other_view);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return atom_fail(call);
  }
  amd_radeon::ScanoutSurface surface;
  surface.address = fb.address;
  surface.format = amd_radeon::ScanoutFormat::Rgb8888;
  surface.width = fb.width, surface.height = fb.height, surface.pitch_pixels = fb.pitch_pixels;
  surface.mode_width = mode.hdisplay, surface.mode_height = mode.vdisplay;
  amd_radeon::AmdRadeonScanout scanout(hw_.windows, scanout_shared_, crtc);
  if (scanout.set_surface(surface, amd_radeon::AmdRadeonInfoFacts()) != amd_radeon::ScanoutStatus::Ok) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    if (pll != amd_radeon::RadeonPll::None) (void)amd_radeon::atom_pll_off(runner_, radeon_, crtc, pll, other_view);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return KmsStatus::BadSurface;
  }
  amd_radeon::AtomOverscan overscan;
  (void)amd_radeon::atom_overscan(amd_radeon::RmxType::Off, mode.hdisplay, mode.vdisplay, mode.hdisplay, mode.vdisplay, 0, 0, &overscan);
  call = atom_crtc_.set_scaling(crtc, overscan, amd_radeon::ScalerMode::Disable, 0);
  if (atom_ok(call)) call = encoder_.mode_set(state, false, hooks);
  if (atom_ok(call)) call = atom_crtc_.commit(crtc);
  // The CRTC is the output's from here on (a failure below is undone through disable_locked), so that the bandwidth update below and
  // the PLL rule see it.
  Crtc& c = crtc_state_[crtc];
  c.enabled = true;
  c.suspended = false;
  c.output = output;
  c.pll = pll;
  c.mode = mode;
  c.fb = fb;
  c.encoder = state;
  c.bpc = state.bpc;
  // 12.5: the line buffer and watermarks for the new set of CRTCs, before the encoder starts sending pixels.
  if (atom_ok(call)) update_bandwidth();
  if (atom_ok(call)) call = encoder_.commit(state, hooks, scratch_.backlight_level(), config_.gpu_backlight);
  c.encoder = state;
  link_trained_ = hooks.trained;
  if (dp && hooks.training_tried && !hooks.trained) [[unlikely]] {
    // The sink never locked (the encoder's DPMS on reports it as a failed step): nothing shows. The CRTC is switched off again, so
    // that the caller can pick another mode.
    (void)disable_locked(crtc, false);
    scratch_.output_lock(false);
    return KmsStatus::NoLink;
  }
  if (!atom_ok(call)) [[unlikely]] {
    (void)disable_locked(crtc, false);
    scratch_.output_lock(false);
    return atom_fail(call);
  }
  load_identity_lut(crtc);
  last_atom_ = AtomCall::Ok;
  return KmsStatus::Ok;
}

KmsStatus AmdEvergreenKms::disable(uint32_t crtc) {
  if (crtc >= crtcs_) [[unlikely]] return KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  crtc_state_[crtc].suspended = false;
  return disable_locked(crtc, false);
}

KmsStatus AmdEvergreenKms::disable_locked(uint32_t crtc, bool keep) {
  Crtc& c = crtc_state_[crtc];
  if (!c.enabled) return KmsStatus::Ok;
  Hooks hooks(*this, c.output);
  hooks.state = &c.encoder;
  AtomCall first = encoder_.disable(c.encoder, digs_, hooks, false);
  const AtomCall off = atom_crtc_.dpms(crtc, false, true);
  if (atom_ok(first)) first = off;
  c.enabled = false;   // the PLL rule looks at the other CRTCs only
  amd_radeon::PllUser other[kMaxCrtcs];
  const uint32_t n = others(crtc, other);
  if (c.pll != amd_radeon::RadeonPll::None) {
    const AtomCall pll = amd_radeon::atom_pll_off(runner_, radeon_, crtc, c.pll, ArrayView<const amd_radeon::PllUser>(other, n));
    if (atom_ok(first)) first = pll;
  }
  c.pll = amd_radeon::RadeonPll::None;
  if (keep) {
    c.suspended = true;   // the output, mode and surface stay for resume()
  } else {
    c.output = kMaxOutputs;
  }
  update_bandwidth();
  if (!atom_ok(first)) [[unlikely]] return atom_fail(first);
  return KmsStatus::Ok;
}

KmsStatus AmdEvergreenKms::flip(uint32_t crtc, uint64_t address) {
  if (crtc >= crtcs_) [[unlikely]] return KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  Crtc& c = crtc_state_[crtc];
  if (!c.enabled) [[unlikely]] return KmsStatus::BadCrtc;
  amd_radeon::AmdRadeonScanout scanout(hw_.windows, scanout_shared_, crtc);
  if (!scanout.flip(address, c.fb.pitch_pixels * 4, 4, false)) [[unlikely]] return KmsStatus::BadSurface;
  c.fb.address = address;
  return KmsStatus::Ok;
}

void AmdEvergreenKms::release_firmware_crtcs() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t c = 0; c < crtcs_; ++c) {
    if (crtc_state_[c].enabled) continue;
    const AtomCall call = atom_crtc_.dpms(c, false, true);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
  update_bandwidth();
}

void AmdEvergreenKms::suspend() {
  kernel::ScopedMutex guard(lock_);
  for (uint32_t c = 0; c < crtcs_; ++c) {
    if (crtc_state_[c].enabled) (void)disable_locked(c, true);   // a failed table: the suspend's power-down ends the scan-out anyway
  }
}

KmsStatus AmdEvergreenKms::resume() {
  initialize();
  kernel::ScopedMutex guard(lock_);
  KmsStatus first = KmsStatus::Ok;
  for (uint32_t c = 0; c < crtcs_; ++c) {
    Crtc& state = crtc_state_[c];
    if (!state.suspended) continue;
    state.suspended = false;
    const uint32_t output = state.output;
    state.output = kMaxOutputs;
    if (output >= outputs_.count) [[unlikely]] continue;
    // The sink may have changed while the machine slept: it is probed again, and a mode it no longer takes is not set.
    if (!detect_locked(output, true)) {
      if (first == KmsStatus::Ok) first = KmsStatus::NotConnected;
      continue;
    }
    const KmsStatus s = set_mode_locked(output, c, state.mode, state.fb);
    if (s != KmsStatus::Ok && first == KmsStatus::Ok) [[unlikely]] first = s;
  }
  return first;
}

bool AmdEvergreenKms::crtc_enabled(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < crtcs_ && crtc_state_[crtc].enabled;
}

uint32_t AmdEvergreenKms::crtc_output(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < crtcs_ && crtc_state_[crtc].enabled ? crtc_state_[crtc].output : kMaxOutputs;
}

uint32_t AmdEvergreenKms::active_crtcs() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t mask = 0;
  for (uint32_t c = 0; c < crtcs_; ++c) mask |= crtc_state_[c].enabled ? 1u << c : 0;
  return mask;
}

uint32_t AmdEvergreenKms::min_vblank_us() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t best = 0xFFFFFFFFu;
  for (uint32_t c = 0; c < crtcs_; ++c) {
    if (!crtc_state_[c].enabled) continue;
    const DisplayTiming& t = crtc_state_[c].mode;
    if (t.clock_khz == 0 || t.vtotal < t.vdisplay) [[unlikely]] continue;   // a running mode is sane(); nothing to measure otherwise
    const uint64_t us = uint64_t{static_cast<uint32_t>(t.vtotal - t.vdisplay)} * t.htotal * 1000 / t.clock_khz;
    const uint32_t v = us > 0xFFFFFFFEu ? 0xFFFFFFFEu : static_cast<uint32_t>(us);
    best = v < best ? v : best;
  }
  return best;
}

void AmdEvergreenKms::watermark_modes_locked(ArrayView<WatermarkMode> out) const {
  for (uint32_t c = 0; c < out.size(); ++c) {
    WatermarkMode m;
    if (c < crtcs_ && crtc_state_[c].enabled) {
      const DisplayTiming& t = crtc_state_[c].mode;
      m.enabled = true;
      m.pixel_clock_khz = t.clock_khz;
      m.htotal = t.htotal;
      m.hdisplay = t.hdisplay;
    }
    out[c] = m;
  }
}

void AmdEvergreenKms::watermark_modes(ArrayView<WatermarkMode> out) const {
  kernel::ScopedMutex guard(lock_);
  watermark_modes_locked(out);
}

void AmdEvergreenKms::set_clocks(const WatermarkClocks& high, const WatermarkClocks& low) {
  kernel::ScopedMutex guard(lock_);
  high_ = high;
  low_ = low;
  update_bandwidth();
}

void AmdEvergreenKms::update_bandwidth() {
  if (high_.sclk_khz == 0 || high_.mclk_khz == 0) return;   // no clocks given yet: the caller's set_clocks() runs it
  WatermarkMode modes[BandwidthReport::kMaxCrtcs];
  const uint32_t n = crtcs_ < BandwidthReport::kMaxCrtcs ? crtcs_ : BandwidthReport::kMaxCrtcs;
  watermark_modes_locked(ArrayView<WatermarkMode>(modes, n));
  BandwidthReport report;
  if (!amd_evergreen::bandwidth_update(hw_, ArrayView<const WatermarkMode>(modes, n), high_, low_, false, &report)) [[unlikely]] {
    dmif_done_ = false;
    return;
  }
  dmif_done_ = report.dmif_done;
}

bool AmdEvergreenKms::detect(uint32_t output, bool force) {
  if (output >= outputs_.count) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  return detect_locked(output, force);
}

bool AmdEvergreenKms::connected(uint32_t output) const {
  kernel::ScopedMutex guard(lock_);
  return output < outputs_.count && sinks_[output].connected;
}

bool AmdEvergreenKms::digital_sink(uint32_t output) const {
  kernel::ScopedMutex guard(lock_);
  return output < outputs_.count && sinks_[output].digital;
}

uint32_t AmdEvergreenKms::copy_edid(uint32_t output, ByteView out) const {
  kernel::ScopedMutex guard(lock_);
  if (output >= outputs_.count) [[unlikely]] return 0;
  const Sink& s = sinks_[output];
  const uint64_t n = out.size() < s.edid_bytes ? out.size() : s.edid_bytes;
  (void)out.copy_from(ConstByteView(s.edid, n));
  return s.edid_bytes;
}

}  // namespace hardware::amd_evergreen
