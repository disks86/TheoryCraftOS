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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Kms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Display.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Irq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDpTrain.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r600 {
namespace {

using amd_radeon::AtomCall;
using amd_radeon::AtomConnector;
namespace def = amd_radeon::atom::def;

bool atom_ok(AtomCall c) { return c == AtomCall::Ok || c == AtomCall::NotApplicable; }

bool dp_sink_type_is_dp(uint8_t type) { return type == def::kConnectorObjectIdDisplayport || type == def::kConnectorObjectIdEdp; }

// 12.3 "Enabling the block before DCE3": the stream code of the encoder an HDMI block takes its data from.
bool hdmi_stream_of(uint8_t encoder, AmdR600HdmiStream* out) {
  switch (encoder) {
    case def::kEncoderObjectIdInternalTmds1: case def::kEncoderObjectIdInternalKldscpTmds1: *out = AmdR600HdmiStream::Tmdsa; return true;
    case def::kEncoderObjectIdInternalLvtm1: case def::kEncoderObjectIdInternalKldscpLvtma: *out = AmdR600HdmiStream::Lvtma; return true;
    case def::kEncoderObjectIdInternalDvo1: case def::kEncoderObjectIdInternalKldscpDvo1: *out = AmdR600HdmiStream::Dvoa; return true;
    case def::kEncoderObjectIdInternalDdi: *out = AmdR600HdmiStream::Ddia; return true;
    default: return false;
  }
}

// Connectors that carry dual-link TMDS (RadeonKmsCore 12.10): DVI-I, DVI-D and HDMI type B.
bool dual_link_connector(AtomConnector c) { return c == AtomConnector::DviI || c == AtomConnector::DviD || c == AtomConnector::HdmiB; }

AmdR600Mode mode_of(const amd_atom::AtomMode& m) {
  AmdR600Mode r;
  r.clock_khz = m.clock_khz;
  r.hdisplay = m.hdisplay, r.hsync_start = m.hsync_start, r.hsync_end = m.hsync_end, r.htotal = m.htotal;
  r.vdisplay = m.vdisplay, r.vsync_start = m.vsync_start, r.vsync_end = m.vsync_end, r.vtotal = m.vtotal;
  r.nhsync = m.nhsync, r.nvsync = m.nvsync, r.csync = m.csync;
  r.preferred = true;
  return r;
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

const char* kms_status_name(AmdR600KmsStatus status) {
  switch (status) {
    case AmdR600KmsStatus::Ok: return "ok";
    case AmdR600KmsStatus::BadOutput: return "no such output";
    case AmdR600KmsStatus::BadCrtc: return "no such CRTC";
    case AmdR600KmsStatus::BadMode: return "mode not possible";
    case AmdR600KmsStatus::Unsupported: return "output not driven";
    case AmdR600KmsStatus::NoEncoder: return "no encoder for the sink";
    case AmdR600KmsStatus::NoPll: return "no pixel PLL free";
    case AmdR600KmsStatus::AtomFailed: return "command table failed";
    case AmdR600KmsStatus::BadSurface: return "frame buffer not possible";
    case AmdR600KmsStatus::NoLink: return "no DisplayPort link for the sink";
    case AmdR600KmsStatus::LinkFailed: return "DisplayPort link training failed";
  }
  return "unknown";
}

bool read_kms_config(const amd_atom::AmdAtomImage& image, AmdR600KmsConfig* out) {
  AmdR600KmsConfig c;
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
  c.gpu_backlight = (info.capability & def::kAtomBiosInfoBlControlledByGpu) != 0;
  // The LVDS panel (AtomBios.md 12.12) and its spread spectrum (15.3: PPLL_SS_Info by the panel's ucSS_Id).
  amd_atom::AtomLegacyLcd lcd;
  if (amd_atom::read_legacy_lcd(image, &lcd) == amd_atom::AtomError::None) {
    const AmdR600Mode native = mode_of(lcd.native);
    if (native.sane()) {
      c.has_panel = true;
      c.panel_mode = native;
      c.lcd_misc = lcd.misc;
      bool found = false;
      amd_atom::AtomSpreadSpectrum ss;
      if (lcd.ss_id != 0 && amd_atom::find_ppll_ss(image, lcd.ss_id, &found, &ss) == amd_atom::AtomError::None && found) {
        c.panel_ss = ss.percentage != 0;
        c.panel_spread = spread_of(ss);
      }
    }
  }
  *out = c;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The encoder hooks.

bool AmdR600Kms::Hooks::hpd_sense(uint8_t hpd) { return amd_r600::hpd_sense(kms_.mmio_, hpd); }

void AmdR600Kms::Hooks::program_fmt(const amd_radeon::AtomEncoderState& state) {
  // 12.2: truncation to the sink's depth (the reference driver's default is no dithering); panels are the ATOM tables'. DCE2 has no
  // FMT block and a depth of 10 bits or more needs no reduction: both answers leave the block as it is.
  const uint32_t bpc = state.bpc == 0 ? 8 : state.bpc;
  const bool panel = kms_.outputs_.outputs[output_].panel();
  (void)program_output_depth(kms_.mmio_, state.crtc, bpc, false, panel ? AmdR600OutputKind::Panel : AmdR600OutputKind::External);
}

bool AmdR600Kms::Hooks::train_link(amd_radeon::IAmdRadeonDpTables& tables) {
  if (aux_ == nullptr || train_ == nullptr) [[unlikely]] {
    link_failed_ = true;
    return false;
  }
  const DpLinkTrainer::Outcome outcome = amd_radeon::dp_train_link(*train_, *aux_, tables, kms_.mmio_.time());
  link_failed_ = !outcome.trained();
  return outcome.trained();
}

bool AmdR600Kms::Hooks::select_router_port() { return kms_.select_router(kms_.outputs_.outputs[output_], true); }

void AmdR600Kms::Hooks::audio_dpms(bool on) {
  if (audio_ == nullptr || !audio_->on || kms_.services_.audio == nullptr) return;
  kms_.note_audio(kms_.services_.audio->enable(audio_->block, audio_->stream, on));
}

void AmdR600Kms::Hooks::audio_mode_set() {
  if (audio_ == nullptr || !audio_->on || kms_.services_.audio == nullptr) return;
  AmdR600Audio& audio = *kms_.services_.audio;
  // 12.3: the codec follows the sinks with audio, the block is enabled with its stream, then the packets and infoframes.
  AmdR600AudioStatus status = audio.detect(audio_->block, audio_->sink_audio);
  if (status == AmdR600AudioStatus::Ok) status = audio.enable(audio_->block, audio_->stream, true);
  if (status == AmdR600AudioStatus::Ok) status = audio.mode_set(audio_->mode);
  kms_.note_audio(status);
}

void AmdR600Kms::Hooks::hdmi_disable() {
  if (audio_ == nullptr || !audio_->on || kms_.services_.audio == nullptr) return;
  AmdR600Audio& audio = *kms_.services_.audio;
  kms_.note_audio(audio.enable(audio_->block, audio_->stream, false));
  kms_.note_audio(audio.detect(audio_->block, false));
}

// ---------------------------------------------------------------------------------------------------------------------------------------

AmdR600Kms::AmdR600Kms(AmdR600Mmio& mmio, amd_radeon::IAmdRadeonAtomRunner& runner, allocators::IAllocator& allocator,
                       const AmdR600Outputs& outputs, const AmdR600KmsConfig& config, const AmdR600KmsServices& services)
    : mmio_(mmio), runner_(runner), allocator_(allocator), outputs_(outputs), config_(config), scratch_(mmio.radeon(), true),
      atom_crtc_(runner, mmio.radeon(), mmio.chip().radeon()),
      encoder_(runner, mmio.radeon(), mmio.chip().radeon(), scratch_, mmio.time()), i2c_(mmio.radeon(), &scratch_, nullptr),
      scanout0_(mmio.radeon(), scanout_shared_, 0), scanout1_(mmio.radeon(), scanout_shared_, 1), services_(services) {}

AmdR600Kms::~AmdR600Kms() { disable_hotplug(); }

void AmdR600Kms::initialize() {
  kernel::ScopedMutex guard(lock_);
  scratch_.initialize();
  // RadeonKmsCore 12.10 "Encoder init": the transmitter INIT of every DIG encoder, the external encoder's INIT where the generation has it.
  for (uint32_t i = 0; i < outputs_.count; ++i) {
    const AmdR600Output& o = outputs_.outputs[i];
    if (o.digital_encoder == 0) continue;
    if (!amd_radeon::atom_is_dig_encoder(o.digital_encoder) && o.ext_encoder == 0) continue;
    amd_radeon::AtomEncoderState s;
    s.encoder_object_id = o.digital_encoder;
    s.connector_object_id = o.connector_object_id;
    s.connector = o.connector;
    s.devices = o.digital_device;
    s.active_device = o.digital_device;
    s.link_b = o.link_b;
    s.hpd = o.hpd;
    s.ext_encoder_enum = o.ext_encoder != 0 ? o.ext_encoder_enum : 0;
    s.bridge_object_id = o.dp_bridge() ? o.ext_encoder : 0;
    if (o.dp_link()) s.encoder_mode = def::kAtomEncoderModeDp;
    const AtomCall call = encoder_.init(s);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
}

bool AmdR600Kms::select_router(const AmdR600Output& o, bool clock_data_path) {
  // 12.11 "DDC router": no router, or one without that mux, needs nothing.
  const amd_radeon::DdcRouter& r = o.ddc_router;
  if (!r.valid || !(clock_data_path ? r.cd_valid : r.ddc_valid)) return true;
  amd_radeon::AmdRadeonBitBangI2c bus(i2c_, o.router_bus);
  return amd_radeon::ddc_router_select(bus, r, clock_data_path);
}

bool AmdR600Kms::read_edid(II2cBus& bus, Sink& sink) {
  ByteBuffer edid(allocator_);
  if (!i2c_edid::read(bus, &edid) || edid.size() < i2c_edid::kBlockBytes) return false;
  const uint64_t keep = edid.size() < kEdidBytes ? edid.size() : kEdidBytes;
  (void)ByteView(sink.edid, kEdidBytes).copy_from(edid.view().first(keep));
  AmdR600EdidSink facts;
  if (!edid_sink(ConstByteView(sink.edid, keep), &facts)) [[unlikely]] {
    sink.edid_bytes = 0;   // a zero or broken EDID (the floating-bus symptom) is no sink
    return false;
  }
  sink.edid_bytes = static_cast<uint32_t>(keep);
  sink.digital = facts.digital;
  sink.hdmi = facts.hdmi;
  EdidAudio::parse(ConstByteView(sink.edid, keep), &sink.audio_info);
  sink.audio = facts.audio || sink.audio_info.sad_count != 0;
  return true;
}

IDpcdAux* AmdR600Kms::aux_for(uint32_t index, Optional<AmdR600DpAux>& slot) const {
  const AmdR600Output& o = outputs_.outputs[index];
  if (!o.dp_link() || !can_reach_dp(o)) return nullptr;
  const uint8_t pin = o.hpd == amd_radeon::kAtomNoHpd ? 0 : o.hpd;
  slot.emplace(*services_.aux, mmio_.time(), o.ddc.id, amd_radeon::atom_aux_hpd(mmio_.chip().radeon(), pin));
  return &slot.value();
}

void AmdR600Kms::detect_dp(uint32_t index, Sink& sink) {
  const AmdR600Output& o = outputs_.outputs[index];
  // 12.1: a DP connector's pin tells whether a sink is there (an eDP pin is the panel's power, an LVDS bridge has none).
  const bool panel = o.panel();
  if (!panel && o.hpd != amd_radeon::kAtomNoHpd && !amd_r600::hpd_sense(mmio_, o.hpd)) return;
  // 12.10: the sink type. A bridge is a DisplayPort sink itself; eDP is eDP. Without the table the sink is taken for DisplayPort and
  // the DPCD read decides.
  uint8_t type = def::kConnectorObjectIdDisplayport;
  if (o.connector == AtomConnector::Edp) {
    type = def::kConnectorObjectIdEdp;
  } else if (!o.dp_bridge()) {
    uint8_t found = 0;
    if (encoder_.dp_sink_type(o.ddc.id, &found) == AtomCall::Ok && found != 0) type = found;
  }
  sink.dp_sink_type = type;
  if (!dp_sink_type_is_dp(type)) {
    // A passive DP-to-DVI/HDMI adapter: the EDID over the DDC lines, driven as TMDS (12.11: DP connectors keep their DDC record).
    amd_radeon::AmdRadeonBitBangI2c bus(i2c_, o.ddc);
    if (read_edid(bus, sink)) {
      sink.connected = true;
      sink.digital = true;
    }
    return;
  }
  Optional<AmdR600DpAux> slot;
  IDpcdAux* aux = aux_for(index, slot);
  if (aux == nullptr) [[unlikely]] return;
  Dpcd::Capabilities caps;
  if (!Dpcd::read_capabilities(*aux, o.connector == AtomConnector::Edp, &caps)) return;   // no sink answers
  sink.caps = caps;
  sink.dp = true;
  uint8_t cap = 0;
  if (aux->dpcd_read(Dpcd::kEdpConfigurationCap, ByteView(&cap, 1))) sink.edp_config_cap = cap;
  if (o.dp_bridge()) {
    // 12.10: the bridge's DDC is set up (ExternalEncoderControl DDC_SETUP) before its monitor is probed over AUX.
    amd_radeon::AtomEncoderState s;
    s.encoder_object_id = o.digital_encoder;
    s.connector = o.connector;
    s.devices = o.digital_device;
    s.ext_encoder_enum = o.ext_encoder_enum;
    s.bridge_object_id = o.ext_encoder;
    s.encoder_mode = def::kAtomEncoderModeDp;
    // The table carries a link; before a mode there is none, so the bridge's own (Nutmeg: 2.7 GHz only) on the sink's lanes.
    s.dp_rate_khz = o.ext_encoder == def::kEncoderObjectIdNutmeg ? 270000 : caps.max_link_rate_khz();
    s.dp_lanes = caps.max_lanes;
    const AtomCall call = encoder_.external_ddc_setup(s);
    if (!atom_ok(call)) [[unlikely]] last_atom_ = call;
  }
  AmdR600DpAux& i2c = slot.value();
  const bool edid = read_edid(i2c, sink);
  // A bridge to VGA is a monitor only when one answers behind it; a DP sink, an eDP panel and a bridge to a panel are there already.
  const bool vga_bridge = o.dp_bridge() && o.connector != AtomConnector::Lvds;
  sink.connected = edid || !vga_bridge;
  sink.digital = true;
}

bool AmdR600Kms::detect(uint32_t index) {
  if (index >= outputs_.count) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  const AmdR600Output& o = outputs_.outputs[index];
  Sink& sink = sinks_[index];
  sink = Sink();
  if (o.connector == AtomConnector::Lvds && !o.dp_bridge()) {
    sink.connected = config_.has_panel;
    sink.digital = true;
  } else if (o.dp_link()) {
    if (can_reach_dp(o) && select_router(o, false)) detect_dp(index, sink);
    if (o.connector == AtomConnector::Lvds) sink.connected = sink.connected && config_.has_panel;
  } else {
    if (o.has_ddc && select_router(o, false)) {
      amd_radeon::AmdRadeonBitBangI2c bus(i2c_, o.ddc);
      sink.connected = read_edid(bus, sink);
    }
    if (!sink.connected && o.analog_encoder != 0) {
      amd_radeon::AtomEncoderState s;
      s.encoder_object_id = o.analog_encoder;
      s.connector = o.connector;
      s.devices = o.analog_device;
      s.active_device = o.analog_device;
      if (encoder_.dac_detect(s, o.analog_device) == amd_radeon::AtomDetect::Connected) sink.connected = true;
    }
    if (!sink.connected && o.digital_encoder != 0 && o.hpd != amd_radeon::kAtomNoHpd && amd_r600::hpd_sense(mmio_, o.hpd)) {
      sink.connected = true;
      sink.digital = true;
    }
    // An analog-only connector drives its sink through the DAC whatever the EDID's input bit says.
    if (o.digital_encoder == 0) sink.digital = false;
    if (o.analog_encoder == 0) sink.digital = sink.connected;
  }
  scratch_.set_connected(o.devices, sink.connected);
  return sink.connected;
}

bool AmdR600Kms::connected(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < outputs_.count && sinks_[index].connected;
}

bool AmdR600Kms::digital_sink(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  return index < outputs_.count && sinks_[index].digital;
}

Dpcd::Capabilities AmdR600Kms::dp_capabilities(uint32_t index) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= outputs_.count || !sinks_[index].dp) return Dpcd::Capabilities();
  return sinks_[index].caps;
}

uint32_t AmdR600Kms::copy_edid(uint32_t index, ByteView out) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= outputs_.count) [[unlikely]] return 0;
  const Sink& s = sinks_[index];
  const uint64_t n = out.size() < s.edid_bytes ? out.size() : s.edid_bytes;
  (void)out.copy_from(ConstByteView(s.edid, n));
  return s.edid_bytes;
}

AmdR600ModeCheck AmdR600Kms::check_mode(uint32_t index, const AmdR600Mode& mode) const {
  kernel::ScopedMutex guard(lock_);
  return check_locked(index, mode);
}

AmdR600ModeCheck AmdR600Kms::check_locked(uint32_t index, const AmdR600Mode& mode) const {
  if (index >= outputs_.count || !mode.sane()) [[unlikely]] return AmdR600ModeCheck::Invalid;
  const AmdR600Output& o = outputs_.outputs[index];
  const Sink& sink = sinks_[index];
  const uint32_t limit = mmio_.chip().radeon().max_framebuffer_dimension();
  if (mode.hdisplay > limit || mode.vdisplay > limit) return AmdR600ModeCheck::TooLarge;
  if (mode.clock_khz > config_.max_pixel_clock_khz) return AmdR600ModeCheck::ClockHigh;
  if (o.connector == AtomConnector::Lvds) {
    AmdR600Mode a = mode, b = config_.panel_mode;
    a.preferred = b.preferred = false;
    return config_.has_panel && a == b ? AmdR600ModeCheck::Ok : AmdR600ModeCheck::NotPanelMode;
  }
  if (sink.dp) {
    // 12.12 mode validation; no chip of this unit is DP 1.2 capable (DCE5 and later only).
    const bool dp12 = amd_radeon::dp12_capable(mmio_.chip().radeon(), 0, false);
    const bool nutmeg = o.ext_encoder == def::kEncoderObjectIdNutmeg;
    return amd_radeon::dp_mode_valid(sink.caps, mode.clock_khz, 8, nutmeg, dp12) == amd_radeon::DpModeStatus::Ok ? AmdR600ModeCheck::Ok
                                                                                                                 : AmdR600ModeCheck::ClockHigh;
  }
  const bool digital = sink.digital && o.digital_encoder != 0;
  if (digital && mode.clock_khz > kSingleLinkKhz && !dual_link_connector(o.connector)) return AmdR600ModeCheck::ClockHigh;
  if (digital && mode.clock_khz > 2 * kSingleLinkKhz) return AmdR600ModeCheck::ClockHigh;
  return AmdR600ModeCheck::Ok;
}

uint32_t AmdR600Kms::modes(uint32_t index, ArrayView<AmdR600Mode> out) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= outputs_.count) [[unlikely]] return 0;
  const AmdR600Output& o = outputs_.outputs[index];
  const Sink& s = sinks_[index];
  AmdR600Mode found[32];
  uint32_t n = 0;
  if (o.connector == AtomConnector::Lvds) {
    if (config_.has_panel && s.connected) found[n++] = config_.panel_mode;
  } else if (s.edid_bytes != 0) {
    n = edid_modes(ConstByteView(s.edid, s.edid_bytes), ArrayView<AmdR600Mode>(found, 32));
  }
  if (n == 0 && o.connector != AtomConnector::Lvds && s.connected) {
    for (const AmdR600Mode& m : fallback_modes()) found[n++] = m;
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < n && kept < out.size(); ++i)
    if (check_locked(index, found[i]) == AmdR600ModeCheck::Ok) out[kept++] = found[i];
  return kept;
}

uint32_t AmdR600Kms::others(uint32_t crtc, amd_radeon::PllUser* out) const {
  uint32_t n = 0;
  for (uint32_t c = 0; c < kCrtcCount; ++c) {
    if (c == crtc) continue;
    amd_radeon::PllUser& u = out[n++];
    u.crtc = c;
    u.enabled = crtcs_[c].enabled;
    u.dp = crtcs_[c].enabled && amd_radeon::atom_mode_is_dp(crtcs_[c].encoder.encoder_mode);
    u.clock_khz = crtcs_[c].mode.clock_khz;
    u.pll = crtcs_[c].pll;
  }
  return n;
}

AmdR600KmsStatus AmdR600Kms::build_encoder(uint32_t index, uint32_t crtc, const AmdR600Mode& mode, amd_radeon::RadeonPll pll,
                                           amd_radeon::AtomEncoderState* out, amd_radeon::RadeonDpLink* link) const {
  const AmdR600Output& o = outputs_.outputs[index];
  const Sink& sink = sinks_[index];
  const bool digital = o.digital_encoder != 0 && (o.analog_encoder == 0 || sink.digital || o.dp_link());
  const uint8_t encoder = digital ? o.digital_encoder : o.analog_encoder;
  if (encoder == 0) [[unlikely]] return AmdR600KmsStatus::NoEncoder;
  amd_radeon::AtomEncoderState s;
  s.encoder_object_id = encoder;
  s.connector_object_id = o.connector_object_id;
  s.connector = o.connector;
  s.devices = digital ? o.digital_device : o.analog_device;
  s.active_device = s.devices;
  amd_radeon::AtomEncoderModeInput in;
  in.connector = o.connector;
  in.encoder_object_id = encoder;
  in.dp_bridge = o.dp_bridge();
  in.digital = digital;
  // HDMI mode needs the HDMI block (12.3); DisplayPort audio is not driven (status file).
  const bool hdmi_audio = services_.audio != nullptr && digital && !sink.dp;
  in.audio = hdmi_audio ? amd_radeon::AudioPolicy::Auto : amd_radeon::AudioPolicy::Off;
  in.hdmi_sink = sink.hdmi;
  in.sink_has_audio = sink.audio;
  in.dp_sink_type = sink.dp_sink_type;
  s.encoder_mode = amd_radeon::atom_encoder_mode(mmio_.chip().radeon(), in);
  const bool dp = amd_radeon::atom_mode_is_dp(s.encoder_mode);
  *link = amd_radeon::RadeonDpLink();
  // A DisplayPort connector or bridge with no sink that answered its DPCD (and no passive adapter's monitor) has no link to set up.
  if (o.dp_link() && !sink.dp && (o.dp_bridge() || !sink.connected)) [[unlikely]] return AmdR600KmsStatus::NoLink;
  if (dp) {
    // 12.12: a DisplayPort link needs the sink's capabilities and a configuration that carries the mode.
    if (!sink.dp) [[unlikely]] return AmdR600KmsStatus::NoLink;
    *link = amd_radeon::dp_link_config(sink.caps, mode.clock_khz, 8, o.ext_encoder == def::kEncoderObjectIdNutmeg);
    if (link->lanes == 0) [[unlikely]] return AmdR600KmsStatus::NoLink;
    amd_radeon::DpBridge bridge = amd_radeon::DpBridge::None;
    if (o.ext_encoder == def::kEncoderObjectIdNutmeg) bridge = amd_radeon::DpBridge::Nutmeg;
    if (o.ext_encoder == def::kEncoderObjectIdTravis) bridge = amd_radeon::DpBridge::Travis;
    s.dp_rate_khz = link->rate;
    s.dp_lanes = link->lanes;
    s.panel_mode = static_cast<uint8_t>(amd_radeon::dp_panel_mode(mmio_.chip().radeon(), o.connector == AtomConnector::Edp, bridge,
                                                                  sink.edp_config_cap));
    s.dpcd_revision = sink.caps.revision;
  }
  s.link_b = digital && o.link_b;
  s.coherent = true;
  s.dual_link = digital && !dp && amd_radeon::atom_dual_link(o.connector, sink.dp, sink.hdmi, mode.clock_khz);
  s.pixel_clock_khz = mode.clock_khz;
  s.bpc = 8;
  s.hpd = o.hpd;
  s.crtc = crtc;
  s.pll_id = amd_radeon::atom_pll_id(pll);
  s.lcd_misc = o.connector == AtomConnector::Lvds ? config_.lcd_misc : 0;
  s.ext_encoder_enum = digital && o.ext_encoder != 0 ? o.ext_encoder_enum : 0;
  s.bridge_object_id = digital && o.dp_bridge() ? o.ext_encoder : 0;
  s.audio = s.encoder_mode == def::kAtomEncoderModeHdmi && hdmi_audio;
  *out = s;
  return AmdR600KmsStatus::Ok;
}

amd_radeon::DpTrainRequest AmdR600Kms::train_request(const Sink& sink, const amd_radeon::AtomEncoderState& state,
                                                     const amd_radeon::RadeonDpLink& link) {
  amd_radeon::DpTrainRequest r;
  r.chip = &mmio_.chip().radeon();
  r.sink = sink.caps;
  r.link = link;
  r.panel_mode = static_cast<amd_radeon::DpPanelMode>(state.panel_mode);
  // 12.12 step 0: DPEncoderService programs the pattern up to content revision 1. Without the table the DIG encoder actions are the
  // only path, which a revision above 1 selects.
  uint8_t frev = 0, crev = 0;
  r.service_content_revision = runner_.table_revision(amd_radeon::atom::cmd::kDPEncoderService, &frev, &crev) ? crev : 0xFF;
  return r;
}

void AmdR600Kms::plan_audio(uint32_t index, uint32_t crtc, const AmdR600Mode& mode, const amd_radeon::AtomEncoderState& state,
                            AudioPlan* plan) const {
  *plan = AudioPlan();
  if (!state.audio || services_.audio == nullptr || state.encoder_mode != def::kAtomEncoderModeHdmi) return;
  const AmdR600Chip& chip = mmio_.chip();
  uint32_t block = kNoAudioBlock;
  AmdR600HdmiStream stream = AmdR600HdmiStream::Tmdsa;
  if (chip.radeon().dce3()) {
    // DCE3: the HDMI block is the DIG encoder's.
    if (state.dig >= AmdR600Audio::kBlocks) return;
    block = state.dig;
  } else {
    // DCE2: either block can take any encoder's stream; LVTMA prefers block 1 (the second DIG of the DCE3 rule), others block 0,
    // each moving to the other block when a running CRTC holds it.
    if (!hdmi_stream_of(state.encoder_object_id, &stream)) return;
    uint32_t held = 0;
    for (uint32_t c = 0; c < kCrtcCount; ++c)
      if (c != crtc && crtcs_[c].enabled && crtcs_[c].audio_block < AmdR600Audio::kBlocks) held |= 1u << crtcs_[c].audio_block;
    const uint32_t preferred = stream == AmdR600HdmiStream::Lvtma ? 1 : 0;
    block = (held & (1u << preferred)) == 0 ? preferred : (held & (1u << (1 - preferred))) == 0 ? 1 - preferred : kNoAudioBlock;
    if (block == kNoAudioBlock) return;
  }
  const Sink& sink = sinks_[index];
  plan->on = true;
  plan->block = block;
  plan->stream = stream;
  plan->sink_audio = sink.audio;
  HdmiMode hm;
  hm.clock_khz = mode.clock_khz;
  hm.hdisplay = mode.hdisplay, hm.vdisplay = mode.vdisplay, hm.htotal = mode.htotal, hm.vtotal = mode.vtotal;
  Hdmi::avi_infoframe(hm, ByteView(plan->avi, sizeof plan->avi));
  AmdR600AudioMode& m = plan->mode;
  m.block = block;
  m.crtc = crtc;
  m.clock_khz = mode.clock_khz;
  m.sink_audio = sink.audio;
  m.dp = false;
  m.interlaced = false;
  m.avi = ConstByteView(plan->avi, sizeof plan->avi);
  m.sink = &sink.audio_info;
}

AmdR600KmsStatus AmdR600Kms::atom_fail(AtomCall call) {
  last_atom_ = call;
  return AmdR600KmsStatus::AtomFailed;
}

void AmdR600Kms::load_identity_lut(uint32_t crtc) {
  uint16_t ramp[amd_radeon::AmdRadeonScanout::kLutEntries];
  for (uint32_t i = 0; i < amd_radeon::AmdRadeonScanout::kLutEntries; ++i) ramp[i] = static_cast<uint16_t>(i << 8 | i);
  const ArrayView<const uint16_t> view(ramp, amd_radeon::AmdRadeonScanout::kLutEntries);
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  (void)scanout.load_lut(view, view, view);   // only a bad CRTC or view fails, and neither can happen here
}

AmdR600KmsStatus AmdR600Kms::set_mode(uint32_t index, uint32_t crtc, const AmdR600Mode& mode, const AmdR600Framebuffer& fb) {
  if (index >= outputs_.count) [[unlikely]] return AmdR600KmsStatus::BadOutput;
  if (crtc >= kCrtcCount || crtc >= atom_crtc_.crtc_count()) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  const AmdR600Output& o = outputs_.outputs[index];
  if (o.dp_link() && !can_reach_dp(o)) [[unlikely]] return AmdR600KmsStatus::Unsupported;
  if (check_locked(index, mode) != AmdR600ModeCheck::Ok) [[unlikely]] return AmdR600KmsStatus::BadMode;
  if (fb.width < mode.hdisplay || fb.height < mode.vdisplay || fb.pitch_pixels < fb.width ||
      fb.pitch_pixels % kScanoutPitchAlign != 0) [[unlikely]] {
    return AmdR600KmsStatus::BadSurface;
  }
  // The output leaves the CRTC it drives now, and whatever this CRTC drove is switched off.
  for (uint32_t c = 0; c < kCrtcCount; ++c) {
    if (crtcs_[c].enabled && (c == crtc || crtcs_[c].output == index)) {
      if (const AmdR600KmsStatus s = disable_locked(c); s != AmdR600KmsStatus::Ok) [[unlikely]] return s;
    }
  }
  amd_radeon::PllUser other[kCrtcCount];
  const uint32_t other_count = others(crtc, other);
  const ArrayView<const amd_radeon::PllUser> other_view(other, other_count);
  // The encoder state decides whether the link is DisplayPort (12.10), which the PLL choice (12.7) needs.
  amd_radeon::AtomEncoderState state;
  amd_radeon::RadeonDpLink link;
  if (const AmdR600KmsStatus s = build_encoder(index, crtc, mode, amd_radeon::RadeonPll::None, &state, &link); s != AmdR600KmsStatus::Ok)
      [[unlikely]] {
    return s;
  }
  const bool dp = amd_radeon::atom_mode_is_dp(state.encoder_mode);
  amd_radeon::PllRequest pick;
  pick.crtc = crtc;
  pick.dp = dp;
  pick.clock_khz = mode.clock_khz;
  amd_radeon::RadeonPll pll = amd_radeon::RadeonPll::None;
  if (!amd_radeon::choose_pll(mmio_.chip().radeon(), pick, other_view, &pll) || pll == amd_radeon::RadeonPll::None) [[unlikely]] {
    return AmdR600KmsStatus::NoPll;
  }
  state.pll_id = amd_radeon::atom_pll_id(pll);
  Optional<AmdR600DpAux> aux_slot;
  IDpcdAux* aux = dp ? aux_for(index, aux_slot) : nullptr;
  const amd_radeon::DpTrainRequest train = dp ? train_request(sinks_[index], state, link) : amd_radeon::DpTrainRequest();
  AudioPlan audio;   // filled once the DIG is known (after the encoder prepare)
  last_audio_ = AmdR600AudioStatus::Ok;   // what this mode set's HDMI block does
  Hooks hooks(*this, index, aux, dp ? &train : nullptr, &audio);
  const amd_radeon::AtomCrtcTiming timing = mode.timing();

  AtomCall call = encoder_.prepare(state, digs_, hooks);
  plan_audio(index, crtc, mode, state, &audio);
  if (atom_ok(call)) call = atom_crtc_.prepare(crtc, false);
  amd_radeon::AtomPllOutcome pll_out;
  if (atom_ok(call)) {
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
    r.dp_link_khz = dp ? link.rate : 0;
    r.ss_enabled = r.lcd && config_.panel_ss;
    r.ss = config_.panel_spread;
    call = amd_radeon::atom_set_pll(runner_, mmio_.radeon(), mmio_.chip().radeon(), r, config_.pixel_pll, other_view, &pll_out);
  }
  if (atom_ok(call)) call = atom_crtc_.set_mode_timing(crtc, timing, 0, 0, false);
  if (!atom_ok(call)) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return atom_fail(call);
  }
  amd_radeon::ScanoutSurface surface;
  surface.address = fb.address;
  surface.format = amd_radeon::ScanoutFormat::Rgb8888;
  surface.width = fb.width, surface.height = fb.height, surface.pitch_pixels = fb.pitch_pixels;
  surface.mode_width = mode.hdisplay, surface.mode_height = mode.vdisplay;
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  if (scanout.set_surface(surface, amd_radeon::AmdRadeonInfoFacts()) != amd_radeon::ScanoutStatus::Ok) [[unlikely]] {
    (void)atom_crtc_.dpms(crtc, false, false);
    (void)amd_radeon::atom_pll_off(runner_, mmio_.chip().radeon(), crtc, pll, other_view);
    scratch_.output_lock(false);
    digs_.release(state.dig);
    return AmdR600KmsStatus::BadSurface;
  }
  amd_radeon::AtomOverscan overscan;
  (void)amd_radeon::atom_overscan(amd_radeon::RmxType::Off, mode.hdisplay, mode.vdisplay, mode.hdisplay, mode.vdisplay, 0, 0, &overscan);
  call = atom_crtc_.set_scaling(crtc, overscan, amd_radeon::ScalerMode::Disable, 0);
  if (atom_ok(call)) call = encoder_.mode_set(state, false, hooks);
  if (atom_ok(call)) call = atom_crtc_.commit(crtc);
  if (atom_ok(call)) call = encoder_.commit(state, hooks, scratch_.backlight_level(), config_.gpu_backlight);
  Crtc& c = crtcs_[crtc];
  c.enabled = true;   // from here on the CRTC is the output's (a failure below is undone through disable_locked)
  c.output = index;
  c.pll = pll;
  c.mode = mode;
  c.fb = fb;
  c.encoder = state;
  c.link = link;
  c.audio_block = audio.on ? audio.block : kNoAudioBlock;
  c.stream = audio.stream;
  if (!atom_ok(call) || hooks.link_failed()) [[unlikely]] {
    const bool training = hooks.link_failed();
    (void)disable_locked(crtc);
    scratch_.output_lock(false);
    if (training) {
      last_atom_ = atom_ok(call) ? AtomCall::Failed : call;
      return AmdR600KmsStatus::LinkFailed;
    }
    return atom_fail(call);
  }
  load_identity_lut(crtc);
  last_atom_ = AtomCall::Ok;
  return AmdR600KmsStatus::Ok;
}

AmdR600KmsStatus AmdR600Kms::disable(uint32_t crtc) {
  if (crtc >= kCrtcCount) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  return disable_locked(crtc);
}

AmdR600KmsStatus AmdR600Kms::disable_locked(uint32_t crtc) {
  Crtc& c = crtcs_[crtc];
  if (!c.enabled) return AmdR600KmsStatus::Ok;
  Optional<AmdR600DpAux> aux_slot;
  IDpcdAux* aux = amd_radeon::atom_mode_is_dp(c.encoder.encoder_mode) ? aux_for(c.output, aux_slot) : nullptr;
  AudioPlan audio;
  audio.on = c.audio_block != kNoAudioBlock;
  audio.block = c.audio_block;
  audio.stream = c.stream;
  Hooks hooks(*this, c.output, aux, nullptr, &audio);
  AtomCall first = encoder_.disable(c.encoder, digs_, hooks, false);
  const AtomCall off = atom_crtc_.dpms(crtc, false, true);
  if (atom_ok(first)) first = off;
  c.enabled = false;   // the PLL rule looks at the other CRTCs only
  amd_radeon::PllUser other[kCrtcCount];
  const uint32_t n = others(crtc, other);
  const AtomCall pll = amd_radeon::atom_pll_off(runner_, mmio_.chip().radeon(), crtc, c.pll, ArrayView<const amd_radeon::PllUser>(other, n));
  if (atom_ok(first)) first = pll;
  c.output = kMaxOutputs;
  c.pll = amd_radeon::RadeonPll::None;
  c.link = amd_radeon::RadeonDpLink();
  c.audio_block = kNoAudioBlock;
  if (!atom_ok(first)) [[unlikely]] return atom_fail(first);
  return AmdR600KmsStatus::Ok;
}

AmdR600KmsStatus AmdR600Kms::flip(uint32_t crtc, uint64_t address) {
  if (crtc >= kCrtcCount) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  Crtc& c = crtcs_[crtc];
  if (!c.enabled) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  amd_radeon::AmdRadeonScanout& scanout = crtc == 0 ? scanout0_ : scanout1_;
  if (!scanout.flip(address, c.fb.pitch_pixels * 4, 4, false)) [[unlikely]] return AmdR600KmsStatus::BadSurface;
  c.fb.address = address;
  return AmdR600KmsStatus::Ok;
}

AmdR600KmsStatus AmdR600Kms::check_link(uint32_t crtc) {
  if (crtc >= kCrtcCount) [[unlikely]] return AmdR600KmsStatus::BadCrtc;
  kernel::ScopedMutex guard(lock_);
  return check_link_locked(crtc);
}

AmdR600KmsStatus AmdR600Kms::check_link_locked(uint32_t crtc) {
  Crtc& c = crtcs_[crtc];
  if (!c.enabled || !amd_radeon::atom_mode_is_dp(c.encoder.encoder_mode) || c.link.lanes == 0) return AmdR600KmsStatus::Ok;
  Optional<AmdR600DpAux> aux_slot;
  IDpcdAux* aux = aux_for(c.output, aux_slot);
  if (aux == nullptr) [[unlikely]] return AmdR600KmsStatus::Unsupported;
  if (!amd_radeon::dp_needs_retrain(*aux, c.link.lanes)) return AmdR600KmsStatus::Ok;
  // 12.12 "Training is re-run from the hot-plug interrupt work": the same steps with the tables of the running encoder.
  const amd_radeon::DpTrainRequest request = train_request(sinks_[c.output], c.encoder, c.link);
  amd_radeon::AmdRadeonAtomDpTables tables(encoder_, c.encoder);
  const DpLinkTrainer::Outcome outcome = amd_radeon::dp_train_link(request, *aux, tables, mmio_.time());
  if (!outcome.trained()) [[unlikely]] return AmdR600KmsStatus::LinkFailed;
  return AmdR600KmsStatus::Ok;
}

void AmdR600Kms::enable_hotplug(amd_radeon::AmdRadeonIrq& irq) {
  uint32_t pins = 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (hotplug_irq_ != nullptr) return;   // already enabled
    for (uint32_t i = 0; i < outputs_.count; ++i) {
      const AmdR600Output& o = outputs_.outputs[i];
      // 12.1: not for eDP and LVDS (their pin sequences the panel's power).
      if (o.panel() || o.hpd == amd_radeon::kAtomNoHpd || (pins & (1u << o.hpd)) != 0) continue;
      if (hpd_enable(mmio_, o.hpd, true)) pins |= 1u << o.hpd;
    }
    hotplug_irq_ = &irq;
    hotplug_pins_ = pins;
  }
  for (uint32_t p = 0; p < amd_radeon::irq::kMaxHpdPins; ++p)
    if ((pins & (1u << p)) != 0) irq.get(amd_radeon::irq_hpd(p));
}

void AmdR600Kms::disable_hotplug() {
  amd_radeon::AmdRadeonIrq* irq = nullptr;
  uint32_t pins = 0;
  {
    kernel::ScopedMutex guard(lock_);
    irq = hotplug_irq_;
    pins = hotplug_pins_;
    hotplug_irq_ = nullptr;
    hotplug_pins_ = 0;
    for (uint32_t p = 0; p < amd_radeon::irq::kMaxHpdPins; ++p)
      if ((pins & (1u << p)) != 0) (void)hpd_enable(mmio_, p, false);
  }
  if (irq == nullptr) return;
  for (uint32_t p = 0; p < amd_radeon::irq::kMaxHpdPins; ++p)
    if ((pins & (1u << p)) != 0) irq->put(amd_radeon::irq_hpd(p));
}

uint32_t AmdR600Kms::hotplug_pins() const {
  kernel::ScopedMutex guard(lock_);
  return hotplug_pins_;
}

uint32_t AmdR600Kms::hotplug(uint32_t pins) {
  uint32_t changed = 0;
  for (uint32_t i = 0; i < outputs_.count; ++i) {
    const AmdR600Output& o = outputs_.outputs[i];
    if (o.panel() || o.hpd == amd_radeon::kAtomNoHpd || (pins & (1u << o.hpd)) == 0) continue;
    const bool before = connected(i);
    const bool now = detect(i);
    if (before != now) changed |= 1u << i;
    if (!now) continue;
    kernel::ScopedMutex guard(lock_);
    for (uint32_t c = 0; c < kCrtcCount; ++c)
      if (crtcs_[c].enabled && crtcs_[c].output == i) (void)check_link_locked(c);   // a failed retrain leaves the CRTC as it is
  }
  return changed;
}

amd_radeon::RadeonDpLink AmdR600Kms::dp_link(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount && crtcs_[crtc].enabled ? crtcs_[crtc].link : amd_radeon::RadeonDpLink();
}

bool AmdR600Kms::hdmi_mode(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount && crtcs_[crtc].enabled && crtcs_[crtc].encoder.encoder_mode == def::kAtomEncoderModeHdmi;
}

uint32_t AmdR600Kms::audio_block(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount ? crtcs_[crtc].audio_block : kNoAudioBlock;
}

AmdR600AudioStatus AmdR600Kms::last_audio_status() const {
  kernel::ScopedMutex guard(lock_);
  return last_audio_;
}

bool AmdR600Kms::crtc_enabled(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount && crtcs_[crtc].enabled;
}

uint32_t AmdR600Kms::crtc_output(uint32_t crtc) const {
  kernel::ScopedMutex guard(lock_);
  return crtc < kCrtcCount ? crtcs_[crtc].output : kMaxOutputs;
}

bool AmdR600Kms::crtc_from_object(uint32_t object_id, uint32_t* index) {
  // Both CRTCs exist as objects from the start (whether they run or not); object ids are kCrtcObjectBase + the CRTC index.
  const uint32_t crtc = object_id - kCrtcObjectBase;
  if (object_id < kCrtcObjectBase || crtc >= kCrtcCount) return false;
  *index = crtc;
  return true;
}

}  // namespace hardware::amd_r600
