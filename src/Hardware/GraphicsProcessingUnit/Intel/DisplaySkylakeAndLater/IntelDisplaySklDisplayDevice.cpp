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


#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_skl {

namespace {

using power::Domain;

constexpr uint32_t kPitchAlign = 64;                 // PLANE_STRIDE of a linear surface counts 64-byte units (12.2.1)
constexpr uint64_t kVblankWaitUs = 100'000, kVblankPollUs = 100;
constexpr uint64_t kPollPeriodUs = 10'000'000;      // hot-plug polling: every 10 s (15.3)
constexpr uint32_t kNoConnector = ~0u;

// 9.1: the surface alignment of a linear plane: 256 KiB on versions 9-11, 4 KiB from 12.
uint64_t surface_alignment(const DisplayInfo& info) { return info.version >= 12 ? 4096u : 256u * 1024u; }

bool same_size(const ModeTiming& m, uint32_t w, uint32_t h) { return m.hdisplay == w && m.vdisplay == h; }

}  // namespace

const char* skl_display_error_name(SklDisplayError error) {
  switch (error) {
    case SklDisplayError::None: return "none";
    case SklDisplayError::Core: return "the display core did not initialise";
    case SklDisplayError::Takeover: return "the firmware's state could not be read or kept";
    case SklDisplayError::NoScanout: return "no usable scan-out memory";
    case SklDisplayError::NoDisplay: return "nothing to show on";
    case SklDisplayError::NoMode: return "the monitor has no such mode";
    case SklDisplayError::Output: return "the mode set failed";
    case SklDisplayError::Suspend: return "suspend or resume failed";
  }
  return "?";
}

IntelDisplaySklDisplayDevice::IntelDisplaySklDisplayDevice(const IntelDisplaySklDeviceConfig& c)
    : config_(c),
      raw_(*c.registers),
      time_(*c.time),
      info_(c.info),
      pch_(c.pch),
      host_(*c.host),
      wakelock_(raw_, time_, wakelock_default(info_)),
      r_(raw_, wakelock_),
      pcode_(r_, time_),
      dekel_(r_),
      msgbus_(r_, time_, info_.version),
      dc_(raw_, time_, info_, wakelock_, *this, dc_caps(info_).default_level),
      wells_(r_, time_, info_, pcode_, dekel_, dc_, *this),
      dbuf_(r_, time_, info_),
      pm_demand_(r_, time_, info_),
      cdclk_(r_, time_, info_, pcode_, &dbuf_, *this),
      combo_(r_, info_),
      gating_(r_, info_, pch_),
      dmc_(*c.allocator, r_, info_),
      core_(r_, time_, info_, pch_, CoreParts{dc_, wells_, cdclk_, dbuf_, pm_demand_, combo_, gating_, &dmc_}),
      suspend_(r_, info_, pch_, SuspendParts{core_, dc_, wells_, gating_}, *this),
      bxt_phy_(r_, time_, info_),
      hotplug_(r_, info_, pch_),
      irq_(r_, info_, pch_, hotplug_, *this, host_.gt_interrupts()),
      aux_(r_, time_, info_, *this),
      gmbus_(r_, time_, info_, pch_, gating_, *this),
      vbt_(*c.allocator, info_, pch_),
      transcoder_(r_, time_, info_),
      planes_(r_, info_, pch_),
      pll_(r_, time_, info_, &dekel_),
      ddi_(r_, time_, info_, &dekel_),
      levels_(r_, info_, &dekel_),
      hdmi_(ddi_, levels_, time_, info_),
      dip_(r_, info_),
      cx0_(r_, time_, info_, msgbus_, this),
      lt_(r_, time_, info_, msgbus_, this),
      tc_power_(wells_),
      typec_(r_, time_, info_, pch_, tc_power_),
      memory_(r_, pcode_, info_),
      pps0_(r_, time_, info_, pch_, 0),
      pps1_(r_, time_, info_, pch_, 1),
      vblank_(r_, time_, info_) {
  wm_.info = info_;
  IntelDisplaySklCx0Phy* cx0 = info_.version >= 14 && info_.version < 35 ? &cx0_ : nullptr;
  IntelDisplaySklLtPhy* lt = info_.version >= 35 ? &lt_ : nullptr;
  for (Optional<IntelDisplaySklOutput>& output : outputs_) {
    output.emplace(SklOutputParts{r_, time_, info_, wells_, transcoder_, planes_, pll_, ddi_, levels_, hdmi_, combo_, dip_, cdclk_, dbuf_,
                                  pm_demand_, vbt_, wm_, cx0, lt, &dmc_, info_.version >= 11 ? &typec_ : nullptr, nullptr, nullptr});
  }
}

IntelDisplaySklDisplayDevice::~IntelDisplaySklDisplayDevice() {
  if (irq_attached_) host_.detach_interrupt();
}

// ------------------------------------------------------------------ start-up

void IntelDisplaySklDisplayDevice::start_panels() {
  // 8.6.5 / 8.6.7: the panel type, its block 27/40/42/43 data (the PPS delays, the backlight).
  const uint32_t edp = edp_connector();
  if (edp == kNoConnector) return;
  PanelTypeInputs inputs;
  inputs.second_panel = false;
  const PanelTypeResult type = select_panel_type(vbt_, inputs);
  panel_valid_ = vbt_parse_panel(vbt_, info_, type.type, &panel_);
  PpsDelays delays;
  if (panel_valid_) delays = PpsDelays{panel_.t1_t3, panel_.t8, panel_.t9, panel_.t10, panel_.t11_t12};
  IntelDisplaySklPps* pps = pps_of(connectors_[edp].c);
  if (pps != nullptr && pps->exists()) (void)pps->init(delays, false, rawclk_khz_);   // a dead PPS shows as a panel that does not light
  BacklightConfig bl;
  if (panel_valid_) {
    bl.controller = panel_.backlight_controller;
    bl.pwm_hz = panel_.backlight_pwm_hz;
    bl.active_low = panel_.backlight_active_low;
    bl.min_brightness = panel_.backlight_min_brightness;
  }
  backlight_.emplace(r_, info_, pch_, bl, rawclk_khz_);
  if (!backlight_->setup()) backlight_.reset();   // no controller, or a PWM the clock cannot make: the panel runs without one
  for (Optional<IntelDisplaySklOutput>& output : outputs_) output->set_panel(pps, backlight_.has_value() ? &*backlight_ : nullptr);
}

bool IntelDisplaySklDisplayDevice::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (started_) return true;
  // 8.2: the DMC (none, or an image that does not parse: the display runs without DC states).
  if (!config_.dmc.empty() && !dmc_.fused_off()) (void)dmc_.take_image(config_.dmc);
  // 8.6: the VBT, else the defaults of 8.6.6.
  if (config_.vbt.empty() || vbt_.take(config_.vbt) != VbtError::None) vbt_.use_defaults();
  // 12.9.4: the memory configuration (the BW buddy of 7.1 step 10 and the watermark latencies need it).
  DramInfo dram;
  if (memory_.read_dram(&dram) != MemoryStatus::Ok) dram = DramInfo{};
  // 7.1 and 8.4.
  CoreInitOptions options;
  options.resume = dmc_.ready();   // step 13 loads the program
  options.pica = info_.version >= 20 && typec_.tc_count() != 0;
  options.dram = dram.type;
  options.dram_channels = dram.channels;
  CoreInitResult result;
  core_status_ = core_.init(options, &result);
  if (core_status_ != CoreStatus::Ok) [[unlikely]] return fail(SklDisplayError::Core);
  if (cdclk_.read_out(&cdclk_expected_) != CdclkStatus::Ok) [[unlikely]] return fail(SklDisplayError::Core);
  dbuf_expected_ = result.dbuf_slices;
  // 12.9.2: the latency table.
  WmLatency latency;
  if (memory_.read_latency(&latency) == MemoryStatus::Ok) finish_latency(info_, dram, &latency);
  else latency = WmLatency{};   // all levels unusable but level 0 at the read latency (finish_latency's rule below)
  if (latency.levels == 0) {
    latency.levels = wm_levels(info_);
    latency.us[0] = wm_read_latency_us(info_);
  }
  wm_.latency = latency;
  uint16_t sagv = 0;
  wm_.sagv_block_us = memory_.read_sagv_block_time(&sagv) == MemoryStatus::Ok ? sagv : 0;
  wm_.ipc = wm_ipc_allowed(info_, dram);
  wm_set_ipc(r_, wm_.ipc);
  // 12.4: the PLL manager (the PHYs own the PLLs from 14).
  if (info_.version < 14 && !pll_.init()) [[unlikely]] return fail(SklDisplayError::Core);
  if (pch_ != PchType::None && cdclk_.program_rawclk(pch_, &rawclk_khz_) != CdclkStatus::Ok) rawclk_khz_ = 0;
  find_connectors();
  start_panels();
  // 12.7: the Type-C ports as the firmware left them (the legacy flag from the VBT: a child on the port that is not a Type-C one).
  for (uint8_t tc = 0; tc < typec_.tc_count(); ++tc) {
    bool legacy = false;
    for (const VbtChild& child : vbt_.children()) legacy |= child.port == typec_.port_of(tc) && !child.type_c && !child.thunderbolt;
    typec_.set_vbt_legacy(tc, legacy);
    (void)typec_.readout(tc);   // an unreachable FIA leaves the port disconnected
  }
  // 16.2 Wa_14022081154 at PLL sanitize.
  if (workaround_applies(info_, pch_, Workaround::Wa14022081154)) (void)c10_pll_sanitize();
  // 7.2.
  if (!take_over_firmware()) [[unlikely]] return false;
  // 14.1 / 14.3.
  irq_.postinstall(uint8_t(active_pipes() | 1u), interrupt_config());
  irq_.enable_hotplug(hotplug_pins());
  irq_attached_ = host_.attach_interrupt(*this);
  polling_ = !irq_attached_;
  for (uint32_t i = 0; i < connector_count_; ++i) (void)detect(i);
  if (!taken_over_) {
    // Nothing lit: the first connected monitor (eDP first: find_connectors() lists it first) at its preferred timing.
    bool shown = false;
    for (uint32_t i = 0; i < connector_count_ && !shown; ++i) {
      const Connector& k = connectors_[i];
      if (!k.connected || k.timing_count == 0) continue;
      const uint32_t pick = k.preferred < k.timing_count ? k.preferred : 0;
      if (show(i, k.timings[pick])) {
        primary_ = i;
        shown = true;
      }
    }
    if (!shown) [[unlikely]] {
      if (error_ == SklDisplayError::None) error_ = SklDisplayError::NoDisplay;
      return false;
    }
  }
  build_modes();
  started_ = true;
  return true;
}

void IntelDisplaySklDisplayDevice::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (irq_attached_) host_.detach_interrupt();
  irq_attached_ = false;
}

void IntelDisplaySklDisplayDevice::find_connectors() {
  SklConnector built[kSklMaxConnectors];
  const uint32_t n = skl_build_connectors(info_, pch_, vbt_.children(), ArrayView<SklConnector>(built, kSklMaxConnectors));
  // eDP first: it is the primary display of a laptop.
  connector_count_ = 0;
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t i = 0; i < n; ++i) {
      if ((built[i].kind == SklOutputKind::Edp) != (pass == 0)) continue;
      Connector& k = connectors_[connector_count_++];
      k.aux.reset();
      k.ddc.reset();
      k.connected = false;
      k.edid_bytes = 0;
      k.timing_count = 0;
      k.preferred = 0xFFFFFFFFu;
      k.hdmi = SklHdmiSink{};
      k.sink = DpSinkCaps{};
      k.sink_valid = false;
      k.c = built[i];
      k.drive = built[i].kind;
      // The defaults of 8.6.6 name no DDC pin: the pin pair wired to the port (12.16.1).
      if (!vbt_.present() && k.c.gmbus_pin == 0 && k.c.kind != SklOutputKind::Edp) k.c.gmbus_pin = skl_default_gmbus_pin(info_, pch_, k.c.port);
      if (k.c.is_dp() && aux_.has_channel(k.c.aux_channel)) k.aux.emplace(aux_, time_, k.c.aux_channel);
      if (k.c.gmbus_pin != 0 && gmbus_.pin_valid(k.c.gmbus_pin)) k.ddc.emplace(gmbus_, k.c.gmbus_pin);
    }
  }
}

bool IntelDisplaySklDisplayDevice::detect(uint32_t index) {
  Connector& k = connectors_[index];
  const bool was = k.connected;
  const uint32_t old_bytes = k.edid_bytes;
  ByteBuffer edid(*config_.allocator);
  bool got = false;
  SklOutputKind drive = k.c.kind;
  if (k.c.is_dp() && k.aux.has_value()) got = i2c_edid::read(*k.aux, &edid);
  if (!got && k.ddc.has_value() && (!k.c.is_dp() || k.c.dual_mode)) {
    got = i2c_edid::read(*k.ddc, &edid);
    if (got && k.c.is_dp()) drive = SklOutputKind::Hdmi;   // a DP++ port with a TMDS sink (refined from the EDID below)
  }
  if (!got && k.c.kind == SklOutputKind::Edp && config_.opregion != nullptr) got = config_.opregion->panel_edid(edid);   // 8.6.5 mailbox 5
  k.edid_bytes = 0;
  k.timing_count = 0;
  k.preferred = 0xFFFFFFFFu;
  k.hdmi = SklHdmiSink{};
  if (got) {
    const ConstByteView v = edid.view();
    const uint32_t bytes = v.size() < kSklEdidBytes ? uint32_t(v.size()) : kSklEdidBytes;
    ByteView(k.edid, kSklEdidBytes).first(bytes).copy_from(v.first(bytes));
    k.edid_bytes = bytes;
    k.timing_count = skl_edid_timings(ConstByteView(k.edid, bytes), ArrayView<SklEdidTiming>(k.timings, kSklConnectorTimings), &k.preferred);
    k.hdmi = skl_edid_hdmi(ConstByteView(k.edid, bytes));
    // A TMDS sink without the HDMI vendor block is DVI (no infoframes, no scrambling).
    if (drive == SklOutputKind::Hdmi && !k.hdmi.hdmi) drive = SklOutputKind::Dvi;
  }
  // eDP without an EDID timing: the VBT's panel timing (8.6.7).
  if (k.c.kind == SklOutputKind::Edp && k.timing_count == 0 && panel_valid_ && panel_.has_timing) {
    k.timings[0].mode = skl_mode_from_dtd(panel_.timing);
    k.timings[0].hsync_high = panel_.timing.hsync_positive;
    k.timings[0].vsync_high = panel_.timing.vsync_positive;
    k.timing_count = 1;
    k.preferred = 0;
  }
  k.drive = drive;
  k.sink_valid = false;
  if ((drive == SklOutputKind::Dp || drive == SklOutputKind::Edp) && k.aux.has_value()) {
    k.sink_valid = read_sink_caps(*k.aux, drive == SklOutputKind::Edp, &k.sink);
  }
  // Connected: a monitor answered, or a pipe drives the connector (a panel may have no EDID).
  bool driven = false;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) driven |= output_connector_[pipe] == index;
  k.connected = got || k.sink_valid || driven || (k.c.kind == SklOutputKind::Edp && k.timing_count != 0);
  return was != k.connected || old_bytes != k.edid_bytes;
}

// ------------------------------------------------------------------ the firmware's display (7.2)

bool IntelDisplaySklDisplayDevice::plan_from_firmware(uint8_t pipe, uint32_t* connector, SklOutputPlan* out) {
  const FirmwarePipe& fp = firmware_.pipe[pipe];
  if (!fp.active || fp.joiner != JoinerRole::None || fp.transcoder >= kTakeoverTranscoders) return false;
  const FirmwareTranscoder& ft = firmware_.transcoder[fp.transcoder];
  const DdiFunction& f = ft.function;
  uint32_t index = kNoConnector;
  for (uint32_t i = 0; i < connector_count_; ++i)
    if (connectors_[i].c.port == f.port) index = i;
  // A port no VBT child names: a plan is still made, so that the pipe can be switched off before a mode set of ours (retire()).
  SklConnector unnamed;
  unnamed.port = f.port;
  unnamed.kind = f.mode == DdiMode::Hdmi ? SklOutputKind::Hdmi : f.mode == DdiMode::Dvi ? SklOutputKind::Dvi : SklOutputKind::Dp;
  unnamed.tc = port_to_tc(info_, f.port);
  unnamed.hpd_pin = kHpdNone;
  const SklConnector& named = index != kNoConnector ? connectors_[index].c : unnamed;
  SklOutputPlan p;
  switch (f.mode) {
    case DdiMode::Hdmi: p.drive = SklOutputKind::Hdmi; break;
    case DdiMode::Dvi: p.drive = SklOutputKind::Dvi; break;
    case DdiMode::DpSst: p.drive = named.kind == SklOutputKind::Edp ? SklOutputKind::Edp : SklOutputKind::Dp; break;
    default: return false;   // MST and 128b/132b streams are not taken over (status file)
  }
  const FirmwarePort* port = firmware_.find_port(f.port);
  if (port == nullptr || port->port_clock == 0) return false;   // the clock is not known: the mode cannot be restored later
  IntelDisplaySklTakeover takeover(r_, info_, TakeoverParts{transcoder_, planes_, dbuf_});
  if (!takeover.modeset_config(firmware_, pipe, &p.modeset)) return false;
  p.modeset.mode = decode_timings(info_, ft.timings);
  if (p.modeset.mode.hdisplay == 0 || p.modeset.mode.vdisplay == 0 || p.modeset.mode.htotal == 0) return false;
  p.connector = named;
  p.pipe = pipe;
  p.transcoder = fp.transcoder;
  p.port_clock = port->port_clock;
  p.bpc = f.bpc != 0 ? f.bpc : 8;
  p.lanes = f.lanes != 0 ? f.lanes : 4;
  p.hsync_high = f.hsync_high, p.vsync_high = f.vsync_high;
  const bool dp = p.drive == SklOutputKind::Dp || p.drive == SklOutputKind::Edp;
  // The pixel clock: HDMI/DVI from the character rate and bpc; DP from the link M/N (pixel = link M / link N x link symbol clock).
  uint64_t pixel = 0;
  if (dp) pixel = ft.m_n.link_n != 0 ? uint64_t(p.port_clock) * ft.m_n.link_m / ft.m_n.link_n : 0;
  else pixel = uint64_t(p.port_clock) * 8u / p.bpc;
  if (pixel == 0) return false;
  p.modeset.mode.clock_khz = uint32_t(pixel);
  p.hdmi_scrambling = !dp && p.port_clock > 340000;
  p.hdmi_infoframes = p.drive == SklOutputKind::Hdmi;
  if (index != kNoConnector) p.sink = connectors_[index].sink;
  *connector = index;
  *out = p;
  return true;
}

bool IntelDisplaySklDisplayDevice::take_over_firmware() {
  IntelDisplaySklTakeover takeover(r_, info_,
                                   TakeoverParts{transcoder_, planes_, dbuf_, &cdclk_, info_.version < 14 ? &pll_ : nullptr, &wells_,
                                                 info_.version >= 14 && info_.version < 35 ? &cx0_ : nullptr, info_.version >= 35 ? &lt_ : nullptr});
  takeover_status_ = takeover.read(&firmware_);
  if (takeover_status_ != TakeoverStatus::Ok) [[unlikely]] return fail(SklDisplayError::Takeover);
  takeover_status_ = takeover.keep(firmware_);
  if (takeover_status_ != TakeoverStatus::Ok) [[unlikely]] return fail(SklDisplayError::Takeover);
  if (cdclk_.read_out(&cdclk_expected_) != CdclkStatus::Ok) [[unlikely]] return fail(SklDisplayError::Takeover);
  const uint8_t lit = firmware_.active_pipes();
  if (lit == 0) return true;
  // The framebuffer is the first lit pipe's source size; every lit pipe shows it from its top-left corner.
  uint8_t first = uint8_t(__builtin_ctz(lit));
  const uint32_t width = firmware_.pipe[first].src_width, height = firmware_.pipe[first].src_height;
  uint32_t pitch = 0;
  if (!scanout_for(width, height, &pitch)) [[unlikely]] return fail(SklDisplayError::NoScanout);
  // First every lit pipe's plan, so that each adopted pipe's DBUF range is its share of the whole lit set (12.9.5): the weights of all
  // of them are known before the first range is written. A pipe without a plan (MST, a joiner, an unknown clock) runs on as the
  // firmware set it (status file) and keeps a share by its source width.
  SklOutputPlan plans[4];
  uint32_t indices[4] = {kNoConnector, kNoConnector, kNoConnector, kNoConnector};
  bool planned[4] = {};
  SklPipeWidths widths;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (!((lit >> pipe) & 1u)) continue;
    planned[pipe] = plan_from_firmware(pipe, &indices[pipe], &plans[pipe]);
    const uint32_t w = planned[pipe] ? plans[pipe].modeset.mode.hdisplay : firmware_.pipe[pipe].src_width;
    widths.w[pipe] = uint16_t(w == 0 ? 1u : w > 0xFFFFu ? 0xFFFFu : w);
  }
  uint8_t adopted = 0;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (!planned[pipe]) continue;
    SklOutputPlan& plan = plans[pipe];
    const uint32_t index = indices[pipe];
    plan.surface = scanout_.ggtt;
    plan.fb_width = width, plan.fb_height = height, plan.pitch = pitch;
    const bool tc_held = plan.connector.tc != 0xFF && info_.version >= 11 && typec_.mode(plan.connector.tc) != TcMode::Disconnected;
    if (index != kNoConnector) {
      const OutputStatus s = outputs_[pipe]->adopt(plan, links_of(connectors_[index]), tc_held, uint8_t(lit & ~(1u << pipe)), widths);
      if (s == OutputStatus::Ok) {
        output_connector_[pipe] = index;
        if (adopted == 0) primary_ = index;
        adopted = uint8_t(adopted | (1u << pipe));
        continue;
      }
      output_status_ = s;
    }
    // Not kept: off, so that the mode set of ours that follows starts from a dark pipe.
    (void)outputs_[pipe]->retire(plan, tc_held);
  }
  dbuf_settled();
  mbus_unjoin(adopted != 0 ? uint8_t(__builtin_ctz(adopted)) : uint8_t(0xFF));
  if (adopted == 0) return true;   // nothing could be adopted: a full mode set follows
  set_framebuffer(scanout_.cpu, width, height, pitch, true);
  clear(0);
  taken_over_ = true;
  update_fbc();
  return true;
}

bool IntelDisplaySklDisplayDevice::scanout_for(uint32_t width, uint32_t height, uint32_t* pitch) {
  if (width == 0 || height == 0 || width > 0x4000u || height > 0x4000u) [[unlikely]] return false;
  if (!host_.scanout(&scanout_)) [[unlikely]] return false;
  const uint32_t p = (width * 4u + kPitchAlign - 1u) & ~(kPitchAlign - 1u);
  if (uint64_t(p) * height > scanout_.cpu.size()) [[unlikely]] return false;
  if ((scanout_.ggtt & (surface_alignment(info_) - 1u)) != 0 || scanout_.ggtt > 0xFFFFFFFFu) [[unlikely]] return false;
  *pitch = p;
  return true;
}

SklOutputLinks IntelDisplaySklDisplayDevice::links_of(Connector& k) {
  SklOutputLinks links;
  links.aux = k.aux.has_value() ? static_cast<IDpcdAux*>(&*k.aux) : nullptr;
  links.ddc = k.ddc.has_value() ? static_cast<II2cBus*>(&*k.ddc) : nullptr;
  if (links.ddc == nullptr && k.aux.has_value()) links.ddc = &*k.aux;   // SCDC of a DP++ adaptor goes over I2C-over-AUX
  return links;
}

// ------------------------------------------------------------------ mode sets

bool IntelDisplaySklDisplayDevice::choose_timing(uint32_t index, uint32_t width, uint32_t height, uint32_t refresh_millihz,
                                                 SklEdidTiming* out) const {
  const Connector& k = connectors_[index];
  int32_t best = -1;
  uint32_t best_refresh = 0;
  for (uint32_t i = 0; i < k.timing_count; ++i) {
    const ModeTiming& m = k.timings[i].mode;
    if (!same_size(m, width, height)) continue;
    const uint32_t hz = skl_refresh_millihz(m);
    if (refresh_millihz != 0) {
      // Within 0.5 Hz of the asked rate.
      const uint32_t diff = hz > refresh_millihz ? hz - refresh_millihz : refresh_millihz - hz;
      if (diff <= 500) {
        best = int32_t(i);
        break;
      }
      continue;
    }
    if (i == k.preferred) {
      best = int32_t(i);
      break;
    }
    if (best < 0 || hz > best_refresh) best = int32_t(i), best_refresh = hz;
  }
  if (best < 0) return false;
  *out = k.timings[best];
  return true;
}

uint8_t IntelDisplaySklDisplayDevice::active_pipes() const {
  uint8_t pipes = 0;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) pipes = uint8_t(pipes | (outputs_[pipe]->active() ? 1u << pipe : 0u));
  return pipes;
}

void IntelDisplaySklDisplayDevice::stop_all() {
  fbc_off();
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (outputs_[pipe]->active()) outputs_[pipe]->disable();
    output_connector_[pipe] = kNoConnector;
  }
  taken_over_ = false;
  // 12.9.5: the slices no pipe needs any more go off once the planes are off (S1 stays on with the display core).
  if (info_.version >= 11 && (dbuf_.enabled_slices() & ~kDbufS1) != 0) (void)dbuf_.set_slices(kDbufS1);
  dbuf_expected_ = dbuf_.enabled_slices();
}

void IntelDisplaySklDisplayDevice::mbus_unjoin(uint8_t running_pipe) {
  // 12.9.5: the device's commits use the buses un-joined (each pipe on the slice table without joining). A bus the firmware joined is
  // un-joined after the DDB update and the DBOX writes, then the pipe that ran on it gets a vblank.
  if (info_.version < 13 || info_.platform == Platform::Dg2) return;
  if ((r_.read32(reg::kMbusCtl) & reg::kMbusJoin.mask()) == 0) return;
  dbuf_.mbus_unjoin();
  if (running_pipe < 4) wait_vblank(running_pipe);
}

void IntelDisplaySklDisplayDevice::dbuf_settled() {
  // 12.9.5: the DBOX credits of every active pipe for the set that now runs (each pipe wrote its own for the set it was lit in), and
  // the slices the DC-exit check expects (15.2).
  dbuf_.program_dbox(active_pipes(), false);
  dbuf_expected_ = dbuf_.enabled_slices();
}

bool IntelDisplaySklDisplayDevice::light(const uint32_t* connectors, SklOutputPlan* plans, uint32_t count, bool all_or_nothing) {
  // The final set first: the DBUF weights and the CD clock for all of it, before the first pipe lights (12.9.5, 12.8).
  uint8_t set = 0;
  SklPipeWidths widths;
  for (uint32_t i = 0; i < count; ++i) {
    set = uint8_t(set | (1u << plans[i].pipe));
    widths.w[plans[i].pipe] = uint16_t(plans[i].modeset.mode.hdisplay);
  }
  mbus_unjoin(0xFF);   // no pipe runs
  output_status_ = skl_layout_cdclk(cdclk_, info_, ArrayView<const SklOutputPlan>(plans, count));
  if (output_status_ != OutputStatus::Ok) [[unlikely]] return fail(SklDisplayError::Output);
  bool ok = true;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t pipe = plans[i].pipe;
    Connector& k = connectors_[connectors[i]];
    const OutputStatus status = outputs_[pipe]->enable(plans[i], links_of(k), uint8_t(set & ~(1u << pipe)), widths);
    if (status != OutputStatus::Ok) [[unlikely]] {
      output_status_ = status;
      ok = false;
      if (all_or_nothing) break;
      continue;
    }
    output_connector_[pipe] = connectors[i];
    k.connected = true;
  }
  if (!ok && all_or_nothing) [[unlikely]] {
    for (uint32_t i = 0; i < count; ++i) {
      const uint8_t pipe = plans[i].pipe;
      if (outputs_[pipe]->active()) outputs_[pipe]->disable();
      output_connector_[pipe] = kNoConnector;
    }
  }
  dbuf_settled();
  if (!ok) [[unlikely]] return fail(SklDisplayError::Output);
  return true;
}

bool IntelDisplaySklDisplayDevice::show(uint32_t index, const SklEdidTiming& timing) {
  Connector& k = connectors_[index];
  const ModeTiming& m = timing.mode;
  uint32_t pitch = 0;
  if (!scanout_for(m.hdisplay, m.vdisplay, &pitch)) [[unlikely]] return fail(SklDisplayError::NoScanout);
  SklOutputPlan plan;
  output_status_ = skl_output_plan(info_, k.c, k.drive, m, timing.hsync_high, timing.vsync_high, k.sink_valid ? &k.sink : nullptr, k.hdmi, kPipeA, &plan);
  if (output_status_ != OutputStatus::Ok) [[unlikely]] return fail(SklDisplayError::Output);
  // One display: every lit pipe goes off, then pipe A lights the connector.
  stop_all();
  plan.surface = scanout_.ggtt;
  plan.fb_width = m.hdisplay, plan.fb_height = m.vdisplay, plan.pitch = pitch;
  if (!light(&index, &plan, 1, true)) [[unlikely]] return false;
  set_framebuffer(scanout_.cpu, m.hdisplay, m.vdisplay, pitch, true);
  clear(0);
  update_fbc();
  return true;
}

bool IntelDisplaySklDisplayDevice::supports_multiple_displays() const {
  uint32_t pipes = 0;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) pipes += info_.has_pipe(pipe) ? 1u : 0u;
  return pipes > 1;
}

bool IntelDisplaySklDisplayDevice::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width,
                                                uint32_t desktop_height) {
  kernel::ScopedMutex lock(mutex_);
  if (placements == nullptr || count == 0 || count > 4) [[unlikely]] return fail(SklDisplayError::NoMode);
  // Every placement checked before anything changes: a connected monitor, each connector once, the rectangle inside the desktop at a
  // size the monitor has, a pipe of its own (in pipe order), a plan the port can carry, scan-out memory for the whole desktop.
  uint32_t connectors[4] = {};
  SklOutputPlan plans[4];
  uint8_t pipe = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const ScanoutPlacement& pl = placements[i];
    if (pl.connector >= connector_count_ || !connectors_[pl.connector].connected) [[unlikely]] return fail(SklDisplayError::NoDisplay);
    for (uint32_t j = 0; j < i; ++j)
      if (connectors[j] == pl.connector) [[unlikely]] return fail(SklDisplayError::NoMode);
    if (pl.width == 0 || pl.height == 0 || pl.x >= desktop_width || pl.y >= desktop_height || pl.width > desktop_width - pl.x ||
        pl.height > desktop_height - pl.y) [[unlikely]] {
      return fail(SklDisplayError::NoMode);
    }
    SklEdidTiming t;
    if (!choose_timing(pl.connector, pl.width, pl.height, 0, &t)) [[unlikely]] return fail(SklDisplayError::NoMode);
    while (pipe < 4 && !info_.has_pipe(pipe)) ++pipe;
    if (pipe >= 4) [[unlikely]] return fail(SklDisplayError::NoMode);   // more monitors than pipes
    const Connector& k = connectors_[pl.connector];
    output_status_ = skl_output_plan(info_, k.c, k.drive, t.mode, t.hsync_high, t.vsync_high, k.sink_valid ? &k.sink : nullptr, k.hdmi, pipe,
                                     &plans[i]);
    if (output_status_ != OutputStatus::Ok) [[unlikely]] return fail(SklDisplayError::Output);
    for (uint32_t j = 0; j < i; ++j)
      if (plans[j].transcoder == plans[i].transcoder) [[unlikely]] return fail(SklDisplayError::Output);
    plans[i].fb_x = pl.x, plans[i].fb_y = pl.y;
    connectors[i] = pl.connector;
    ++pipe;
  }
  uint32_t pitch = 0;
  if (!scanout_for(desktop_width, desktop_height, &pitch)) [[unlikely]] return fail(SklDisplayError::NoScanout);
  for (uint32_t i = 0; i < count; ++i) {
    plans[i].surface = scanout_.ggtt;
    plans[i].fb_width = desktop_width, plans[i].fb_height = desktop_height, plans[i].pitch = pitch;
  }
  // What runs now, to put back if the new layout cannot be lit ("nothing changes").
  uint32_t old_connectors[4] = {};
  SklOutputPlan old_plans[4];
  uint32_t old_count = 0;
  for (uint8_t p = 0; p < 4; ++p) {
    if (!outputs_[p]->active() || output_connector_[p] == kNoConnector) continue;
    old_connectors[old_count] = output_connector_[p];
    old_plans[old_count++] = outputs_[p]->plan();
  }
  const uint32_t old_width = width(), old_height = height(), old_pitch = pitch_bytes();
  const bool old_taken = taken_over_;
  stop_all();
  if (!light(connectors, plans, count, true)) [[unlikely]] {
    const SklDisplayError error = error_;
    const OutputStatus status = output_status_;
    if (old_count != 0) {
      for (uint32_t i = 0; i < old_count; ++i) old_plans[i].surface = scanout_.ggtt;
      if (light(old_connectors, old_plans, old_count, false)) {
        set_framebuffer(scanout_.cpu, old_width, old_height, old_pitch, true);
        mark_all_dirty();
        taken_over_ = old_taken;
        update_fbc();
      }
    }
    error_ = error;
    output_status_ = status;
    return false;
  }
  set_framebuffer(scanout_.cpu, desktop_width, desktop_height, pitch, true);
  clear(0);
  primary_ = connectors[0];
  build_modes();
  update_fbc();
  return true;
}

void IntelDisplaySklDisplayDevice::build_modes() {
  mode_count_ = 0;
  current_mode_ = 0;
  if (primary_ >= connector_count_) return;
  const Connector& k = connectors_[primary_];
  for (uint32_t i = 0; i < k.timing_count && mode_count_ < kSklMaxModes; ++i) {
    const ModeTiming& m = k.timings[i].mode;
    bool seen = false;
    for (uint32_t j = 0; j < mode_count_; ++j) seen |= modes_[j].width == m.hdisplay && modes_[j].height == m.vdisplay;
    if (seen) continue;
    SklEdidTiming pick;
    if (!choose_timing(primary_, m.hdisplay, m.vdisplay, 0, &pick)) continue;
    modes_[mode_count_].width = m.hdisplay;
    modes_[mode_count_].height = m.vdisplay;
    mode_timings_[mode_count_] = pick;
    ++mode_count_;
  }
  // The size shown now, when the EDID does not list it (a firmware mode on a panel without EDID).
  bool listed = false;
  for (uint32_t j = 0; j < mode_count_; ++j) {
    if (modes_[j].width == width() && modes_[j].height == height()) {
      current_mode_ = j;
      listed = true;
    }
  }
  if (!listed && width() != 0 && mode_count_ < kSklMaxModes) {
    modes_[mode_count_].width = width();
    modes_[mode_count_].height = height();
    // Its timing only when pipe A alone shows the whole picture; otherwise none (set_mode() refuses the entry: a desktop over several
    // monitors is changed through apply_layout()).
    mode_timings_[mode_count_] = SklEdidTiming{};
    const uint32_t pipe_shown = output_connector_[0] == primary_ && active_pipes() == 1u ? 0u : 4u;
    if (pipe_shown < 4 && outputs_[pipe_shown]->active()) {
      mode_timings_[mode_count_].mode = outputs_[pipe_shown]->plan().modeset.mode;
      mode_timings_[mode_count_].hsync_high = outputs_[pipe_shown]->plan().hsync_high;
      mode_timings_[mode_count_].vsync_high = outputs_[pipe_shown]->plan().vsync_high;
    }
    current_mode_ = mode_count_++;
  }
}

bool IntelDisplaySklDisplayDevice::mode_info(uint32_t index, DisplayMode* out) const {
  if (index >= mode_count_ || out == nullptr) [[unlikely]] return false;
  *out = modes_[index];
  return true;
}

bool IntelDisplaySklDisplayDevice::set_mode(uint32_t index) {
  kernel::ScopedMutex lock(mutex_);
  if (index >= mode_count_) [[unlikely]] return fail(SklDisplayError::NoMode);
  if (index == current_mode_ && width() == modes_[index].width && height() == modes_[index].height) return true;
  if (mode_timings_[index].mode.clock_khz == 0) [[unlikely]] return fail(SklDisplayError::NoMode);
  if (!show(primary_, mode_timings_[index])) [[unlikely]] return false;
  current_mode_ = index;
  return true;
}

uint32_t IntelDisplaySklDisplayDevice::pipe_connector(uint8_t pipe) const {
  return pipe < 4 && outputs_[pipe]->active() ? output_connector_[pipe] : kNoConnector;
}

// ------------------------------------------------------------------ IMonitorSource

bool IntelDisplaySklDisplayDevice::connector_info(uint32_t index, ConnectorInfo* out) const {
  if (index >= connector_count_ || out == nullptr) [[unlikely]] return false;
  const Connector& k = connectors_[index];
  ConnectorInfo info;
  info.connected = k.connected;
  info.type = k.c.type;
  for (uint32_t i = 0; i + 1 < sizeof(info.name) && k.c.name[i] != 0; ++i) info.name[i] = k.c.name[i];
  if (k.preferred < k.timing_count) {
    info.preferred_width = k.timings[k.preferred].mode.hdisplay;
    info.preferred_height = k.timings[k.preferred].mode.vdisplay;
  }
  *out = info;
  return true;
}

uint32_t IntelDisplaySklDisplayDevice::read_edid(uint32_t index, ByteView out) {
  kernel::ScopedMutex lock(mutex_);
  if (index >= connector_count_) [[unlikely]] return 0;
  const Connector& k = connectors_[index];
  const uint32_t n = k.edid_bytes < out.size() ? k.edid_bytes : uint32_t(out.size());
  out.first(n).copy_from(ConstByteView(k.edid, n));
  return n;
}

bool IntelDisplaySklDisplayDevice::refresh_connectors() {
  kernel::ScopedMutex lock(mutex_);
  bool changed = false;
  for (uint32_t i = 0; i < connector_count_; ++i) changed |= detect(i);
  if (changed) build_modes();
  return changed;
}

bool IntelDisplaySklDisplayDevice::mode_available(uint32_t index, uint32_t w, uint32_t h) const {
  if (index >= connector_count_) [[unlikely]] return false;
  SklEdidTiming t;
  if (!choose_timing(index, w, h, 0, &t)) return false;
  const Connector& k = connectors_[index];
  SklOutputPlan plan;
  return skl_output_plan(info_, k.c, k.drive, t.mode, t.hsync_high, t.vsync_high, k.sink_valid ? &k.sink : nullptr, k.hdmi, kPipeA, &plan) ==
         OutputStatus::Ok;
}

uint32_t IntelDisplaySklDisplayDevice::device_modes(uint32_t index, MonitorMode* out, uint32_t capacity) const {
  if (index >= connector_count_ || out == nullptr) [[unlikely]] return 0;
  const Connector& k = connectors_[index];
  uint32_t n = 0;
  for (uint32_t i = 0; i < k.timing_count && n < capacity; ++i) {
    out[n].width = k.timings[i].mode.hdisplay;
    out[n].height = k.timings[i].mode.vdisplay;
    out[n].refresh_millihz = skl_refresh_millihz(k.timings[i].mode);
    out[n].interlaced = false;
    out[n].preferred = i == k.preferred;
    ++n;
  }
  return n;
}

bool IntelDisplaySklDisplayDevice::can_set_refresh(uint32_t index) const { return index < connector_count_ && connectors_[index].timing_count > 1; }

bool IntelDisplaySklDisplayDevice::set_refresh(uint32_t index, uint32_t refresh_millihz) {
  kernel::ScopedMutex lock(mutex_);
  if (index >= connector_count_) [[unlikely]] return false;
  SklEdidTiming t;
  if (!choose_timing(index, width(), height(), refresh_millihz, &t)) [[unlikely]] return fail(SklDisplayError::NoMode);
  return show(index, t);
}

bool IntelDisplaySklDisplayDevice::set_display_mode(uint32_t index, uint32_t w, uint32_t h) {
  kernel::ScopedMutex lock(mutex_);
  if (index >= connector_count_) [[unlikely]] return false;
  SklEdidTiming t;
  if (!choose_timing(index, w, h, 0, &t)) [[unlikely]] return fail(SklDisplayError::NoMode);
  if (!show(index, t)) [[unlikely]] return false;
  primary_ = index;
  build_modes();
  return true;
}

// ------------------------------------------------------------------ FBC (12.16.3)

void IntelDisplaySklDisplayDevice::update_fbc() {
  fbc_off();
  IFbcStolenMemory* stolen = host_.fbc_stolen_memory();
  if (stolen == nullptr) return;
  uint8_t pipe = 0xFF;
  for (uint8_t p = 0; p < 4 && pipe == 0xFF; ++p)
    if (outputs_[p]->active() && ((info_.fbc_mask >> p) & 1u) && outputs_[p]->plan().fb_x == 0 && outputs_[p]->plan().fb_y == 0) pipe = p;
  if (pipe == 0xFF) return;
  const SklOutputPlan& plan = outputs_[pipe]->plan();
  fbc_.emplace(r_, info_, *stolen, pipe, nullptr);
  FbcPlane fp;
  fp.pipe = pipe;
  fp.plane = 0;
  fp.width = plan.modeset.mode.hdisplay < plan.fb_width ? plan.modeset.mode.hdisplay : plan.fb_width;
  fp.height = plan.modeset.mode.vdisplay < plan.fb_height ? plan.modeset.mode.vdisplay : plan.fb_height;
  fp.stride_bytes = plan.pitch;
  FbcConditions conditions;
  if (fbc_->enable(fp, conditions) != FbcStatus::Ok) {
    fbc_.reset();   // refused or no stolen memory: the plane runs uncompressed
    return;
  }
  fbc_on_ = true;
  fbc_pipe_ = pipe;
}

void IntelDisplaySklDisplayDevice::fbc_off() {
  if (fbc_.has_value()) fbc_->disable();
  fbc_.reset();
  fbc_on_ = false;
  fbc_pipe_ = 0xFF;
}

void IntelDisplaySklDisplayDevice::present() {
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (!take_dirty(&x, &y, &w, &h) || !fbc_on_) return;
  // The CPU wrote the front buffer behind the hardware's back: the compressed copy must be rebuilt (only the dirty lines on 30+).
  if (info_.version >= 30) fbc_->set_dirty_rect(y, y + h);
  fbc_->nuke();
}

void IntelDisplaySklDisplayDevice::take_over_for_panic() {
  // No locks: the panic path draws into the front buffer, which FBC would keep showing stale.
  if (fbc_.has_value()) (void)fbc_->deactivate();
}

// ------------------------------------------------------------------ IPanelOutput

uint32_t IntelDisplaySklDisplayDevice::edp_connector() const {
  for (uint32_t i = 0; i < connector_count_; ++i)
    if (connectors_[i].c.kind == SklOutputKind::Edp) return i;
  return kNoConnector;
}

IntelDisplaySklPps* IntelDisplaySklDisplayDevice::pps_of(const SklConnector& c) {
  // A second eDP panel on port B uses the second sequencer (12.16.4).
  if (c.port == kPortB && pps1_.exists()) return &pps1_;
  return pps0_.exists() ? &pps0_ : nullptr;
}

bool IntelDisplaySklDisplayDevice::has_panel_output() const { return edp_connector() != kNoConnector; }

bool IntelDisplaySklDisplayDevice::panel_lit() const {
  const uint32_t edp = edp_connector();
  if (edp == kNoConnector) return false;
  for (uint8_t pipe = 0; pipe < 4; ++pipe)
    if (outputs_[pipe]->active() && output_connector_[pipe] == edp) return true;
  return false;
}

bool IntelDisplaySklDisplayDevice::can_light_panel() const {
  if (!has_panel_output()) return false;
  if (panel_lit()) return true;
  return active_pipes() == 0;   // busy with another output: several displays at once are not done
}

PanelLightStatus IntelDisplaySklDisplayDevice::light_panel() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t edp = edp_connector();
  if (edp == kNoConnector) {
    panel_word_ = "no built-in panel output";
    return PanelLightStatus::NoPanel;
  }
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (outputs_[pipe]->active() && output_connector_[pipe] == edp) {
      panel_word_ = "lit";
      return PanelLightStatus::Ok;
    }
  }
  if (active_pipes() != 0) [[unlikely]] {
    panel_word_ = "the display drives another output";
    return PanelLightStatus::Busy;
  }
  (void)detect(edp);   // AUX powers the panel's VDD for the EDID read (aux_begin)
  const Connector& k = connectors_[edp];
  if (k.timing_count == 0) [[unlikely]] {
    panel_word_ = "the panel gave no EDID";
    return PanelLightStatus::NoEdid;
  }
  const SklEdidTiming& t = k.timings[k.preferred < k.timing_count ? k.preferred : 0];
  if (!show(edp, t)) [[unlikely]] {
    const IntelDisplaySklOutput& o = *outputs_[kPipeA];
    if (output_status_ == OutputStatus::LinkTooSlow || output_status_ == OutputStatus::BadMode) {
      panel_word_ = "no mode of the panel fits the output";
      return PanelLightStatus::NoMode;
    }
    if (o.dp_status() == DpPortStatus::PanelPower) {
      panel_word_ = "the panel's power did not come on";
      return PanelLightStatus::PowerFailed;
    }
    if (o.dp_status() == DpPortStatus::Training) {
      panel_word_ = "the eDP link did not train";
      return PanelLightStatus::LinkTraining;
    }
    panel_word_ = "the mode set failed";
    return PanelLightStatus::ModeSet;
  }
  primary_ = edp;
  build_modes();
  panel_word_ = "lit";
  return PanelLightStatus::Ok;
}

void IntelDisplaySklDisplayDevice::release_panel() {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t edp = edp_connector();
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    if (!outputs_[pipe]->active() || output_connector_[pipe] != edp) continue;
    if (fbc_pipe_ == pipe) fbc_off();
    outputs_[pipe]->disable();   // backlight off, transcoder, link, panel power off with its delays (12.16.4)
    output_connector_[pipe] = kNoConnector;
    panel_word_ = "released";
  }
}

const char* IntelDisplaySklDisplayDevice::panel_status() const { return panel_word_; }

// ------------------------------------------------------------------ suspend and resume (15.3)

SuspendStatus IntelDisplaySklDisplayDevice::suspend() {
  kernel::ScopedMutex lock(mutex_);
  SuspendOptions options;
  options.s0ix = config_.s0ix;
  suspend_status_ = suspend_.suspend(options);
  if (suspend_status_ != SuspendStatus::Ok) [[unlikely]] error_ = SklDisplayError::Suspend;
  return suspend_status_;
}

SuspendStatus IntelDisplaySklDisplayDevice::resume() {
  kernel::ScopedMutex lock(mutex_);
  CoreInitOptions init;
  init.resume = dmc_.ready();
  init.pica = info_.version >= 20 && typec_.tc_count() != 0;
  CoreStatus core = CoreStatus::Ok;
  suspend_status_ = suspend_.resume(init, &core);
  core_status_ = core;
  if (suspend_status_ != SuspendStatus::Ok) [[unlikely]] error_ = SklDisplayError::Suspend;
  return suspend_status_;
}

void IntelDisplaySklDisplayDevice::disable_outputs() {
  fbc_off();
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    Saved& s = saved_[pipe];
    s.active = outputs_[pipe]->active();
    if (!s.active) continue;
    s.connector = output_connector_[pipe];
    s.plan = outputs_[pipe]->plan();
    outputs_[pipe]->disable();
  }
}

bool IntelDisplaySklDisplayDevice::restore_outputs() {
  // The core came back with the CD clock it chose; the PLL manager and the planes start from nothing (12.1.3 full mode sets).
  if (cdclk_.read_out(&cdclk_expected_) != CdclkStatus::Ok) [[unlikely]] return false;
  dbuf_expected_ = dbuf_.enabled_slices();
  if (info_.version < 14 && !pll_.init()) [[unlikely]] return false;
  bool ok = true;
  uint32_t connectors[4] = {};
  SklOutputPlan plans[4];
  uint32_t count = 0;
  for (uint8_t pipe = 0; pipe < 4; ++pipe) {
    Saved& s = saved_[pipe];
    if (!s.active) continue;
    s.active = false;
    output_connector_[pipe] = kNoConnector;
    // The host may have moved the scan-out memory across the suspend.
    uint32_t pitch = 0;
    if (s.connector >= connector_count_ || !scanout_for(s.plan.fb_width, s.plan.fb_height, &pitch) || pitch != s.plan.pitch) [[unlikely]] {
      ok = false;
      continue;
    }
    s.plan.surface = scanout_.ggtt;
    connectors[count] = s.connector;
    plans[count++] = s.plan;
  }
  // Every saved output together (the DBUF split of the whole set); one that does not come back leaves the others lit.
  if (count != 0 && !light(connectors, plans, count, false)) [[unlikely]] ok = false;
  if (active_pipes() != 0) {
    set_framebuffer(scanout_.cpu, width(), height(), pitch_bytes(), true);
    mark_all_dirty();
    update_fbc();
  }
  return ok;
}

void IntelDisplaySklDisplayDevice::flush_work() {
  if (pps0_.exists()) pps0_.run_deferred(true);
  if (pps1_.exists()) pps1_.run_deferred(true);
}

void IntelDisplaySklDisplayDevice::interrupts_off() {
  hotplug_.disable_detection();
  irq_.reset(irq_.powered_pipes());
}

void IntelDisplaySklDisplayDevice::interrupts_on() {
  irq_.postinstall(uint8_t(active_pipes() | 1u), interrupt_config());
  irq_.enable_hotplug(hotplug_pins());
}

void IntelDisplaySklDisplayDevice::type_c_early_disconnect() {
  // After disable_outputs() no output holds a port: release what is still connected (a read-out's references).
  for (uint8_t tc = 0; tc < typec_.tc_count(); ++tc) {
    bool in_use = false;
    for (uint8_t pipe = 0; pipe < 4; ++pipe)
      in_use |= outputs_[pipe]->active() && outputs_[pipe]->plan().connector.tc == tc;
    if (!in_use && typec_.mode(tc) != TcMode::Disconnected) (void)typec_.disconnect(tc);
  }
}

void IntelDisplaySklDisplayDevice::opregion_adapter_state(bool runtime_suspended) {
  // 8.6.5 SBCB 7: D1 while runtime suspended, D0 when back.
  if (config_.opregion != nullptr) (void)config_.opregion->notify_adapter_power(runtime_suspended ? 1u : 0u);
}

bool IntelDisplaySklDisplayDevice::c10_pll_sanitize() {
  // 16.2 Wa_14022081154: a C10 PLL that is off is run once with the eDP RBR 4-lane state.
  pll_tables::C10State state;
  if (!c10_state(PllOutput::Edp, 162000, &state)) [[unlikely]] return false;
  bool ok = true;
  for (uint8_t port = 0; port < kPortCount; ++port) {
    if (!info_.has_port(port) || !cx0_.is_c10(port)) continue;
    Cx0PllReadout readout;
    if (cx0_.readout(port, &readout) != Cx0Status::Ok) [[unlikely]] {
      ok = false;
      continue;
    }
    if (readout.pll_enabled) continue;
    Cx0PortConfig config;
    config.port = port;
    config.output = PllOutput::Edp;
    config.port_clock = 162000;
    config.lanes = 4;
    Cx0PllState pll;
    pll.c10 = state;
    if (cx0_.enable_pll(config, pll) != Cx0Status::Ok) [[unlikely]] ok = false;
    if (cx0_.disable_pll(port, PllOutput::Edp) != Cx0Status::Ok) [[unlikely]] ok = false;
  }
  return ok;
}

// ------------------------------------------------------------------ interrupts

InterruptConfig IntelDisplaySklDisplayDevice::interrupt_config() const { return InterruptConfig{}; }   // no DSI command-mode panel here

uint32_t IntelDisplaySklDisplayDevice::hotplug_pins() const {
  uint32_t pins = 0;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    const SklConnector& c = connectors_[i].c;
    if (c.kind != SklOutputKind::Edp && c.hpd_pin < kHpdCount) pins |= 1u << c.hpd_pin;   // eDP has no hot-plug (its HPD is the panel's IRQ)
  }
  return pins;
}

bool IntelDisplaySklDisplayDevice::display_interrupt() { return irq_.handle(); }

void IntelDisplaySklDisplayDevice::hotplug(uint32_t long_pins, uint32_t short_pins, uint32_t storm_pins) {
  (void)storm_pins;   // those pins are polled from now on by the storm filter's re-enable
  __atomic_fetch_or(&hotplug_pending_, long_pins | short_pins, __ATOMIC_RELAXED);
  __atomic_fetch_add(&hotplug_events_, 1u, __ATOMIC_RELAXED);
  if (config_.events != nullptr) config_.events->hotplug(long_pins, short_pins, storm_pins);
}

void IntelDisplaySklDisplayDevice::fifo_underrun(uint8_t pipe, const UnderrunDebug& debug) {
  suspend_.fifo_underrun(pipe, fbc_pipe_ == pipe && fbc_.has_value() ? &*fbc_ : nullptr);
  if (config_.events != nullptr) config_.events->fifo_underrun(pipe, debug);
}

void IntelDisplaySklDisplayDevice::service() {
  (void)irq_.process(time_.now_us());
  const uint32_t pins = __atomic_exchange_n(&hotplug_pending_, 0u, __ATOMIC_RELAXED);
  kernel::ScopedMutex lock(mutex_);
  bool changed = false;
  for (uint32_t i = 0; i < connector_count_; ++i) {
    const uint8_t pin = connectors_[i].c.hpd_pin;
    if (polling_ || (pin < kHpdCount && ((pins >> pin) & 1u))) changed |= detect(i);
  }
  if (changed) build_modes();
}

// ------------------------------------------------------------------ hooks of the layers

void IntelDisplaySklDisplayDevice::vga_disable() { (void)disable_vga_plane(r_, time_, info_, config_.vga); }

bool IntelDisplaySklDisplayDevice::dpio_common_power(uint8_t phy, bool on) {
  // The Broxton/Gemini Lake DPIO common lane wells initialise / uninitialise their PHY (15.1, 12.6.2).
  return bxt_phy_.power_well(phy, on) == BxtPhyStatus::Ok;
}

bool IntelDisplaySklDisplayDevice::dpio_common_enabled(uint8_t phy) { return bxt_phy_.well_enabled(phy); }

bool IntelDisplaySklDisplayDevice::aux_drives_edp(uint8_t aux_ch) {
  for (uint32_t i = 0; i < connector_count_; ++i)
    if (connectors_[i].c.kind == SklOutputKind::Edp && connectors_[i].c.aux_channel == aux_ch) return true;
  return false;
}

bool IntelDisplaySklDisplayDevice::verify_after_dc_exit() {
  // 15.2 disable step 3.
  CdclkConfig now;
  if (cdclk_.read_out(&now) != CdclkStatus::Ok || !(now == cdclk_expected_)) [[unlikely]] return false;
  if (dbuf_.enabled_slices() != dbuf_expected_) [[unlikely]] return false;
  if (info_.platform == Platform::Broxton || info_.platform == Platform::GeminiLake) {
    for (uint8_t phy = 0; phy < bxt_phy_.phy_count(); ++phy)
      if (bxt_phy_.is_enabled(phy) && !bxt_phy_.verify(phy)) [[unlikely]] return false;
  }
  if (info_.version >= 11) (void)combo_.init_all(1u << kPhyA);
  return true;
}

void IntelDisplaySklDisplayDevice::pps_reset_all() {
  // Broxton/Gemini Lake before DC9: the sequencers' state is lost (12.16.4); a later panel_on() re-arms them.
  if (pps0_.exists()) pps0_.run_deferred(true);
  if (pps1_.exists()) pps1_.run_deferred(true);
}

void IntelDisplaySklDisplayDevice::pps_unlock() {
  // Broxton/Gemini Lake after DC9: the sequencers come back with the delays programmed again.
  const uint32_t edp = edp_connector();
  if (edp == kNoConnector) return;
  IntelDisplaySklPps* pps = pps_of(connectors_[edp].c);
  PpsDelays delays;
  if (panel_valid_) delays = PpsDelays{panel_.t1_t3, panel_.t8, panel_.t9, panel_.t10, panel_.t11_t12};
  if (pps != nullptr) (void)pps->init(delays, false, rawclk_khz_);
}

void IntelDisplaySklDisplayDevice::wait_vblank(uint8_t pipe) {
  const uint32_t start = vblank_.counter(pipe);
  const uint64_t deadline = time_.now_us() + kVblankWaitUs;
  while (vblank_.counter(pipe) == start && time_.now_us() < deadline) time_.delay_us(kVblankPollUs);
}

bool IntelDisplaySklDisplayDevice::aux_begin(uint8_t channel, bool block_dc) {
  const uint8_t tc = port_to_tc(info_, channel);
  const bool tbt = tc != 0xFF && info_.version >= 11 && typec_.mode(tc) == TcMode::Tbt;
  Domain aux;
  const bool has_aux = skl_aux_domain(info_, channel, tbt, &aux);
  if (has_aux && wells_.get(aux) != PowerWellStatus::Ok) [[unlikely]] return false;
  if (block_dc && wells_.get(Domain::DcOff) != PowerWellStatus::Ok) [[unlikely]] {
    if (has_aux) (void)wells_.put(aux);
    return false;
  }
  if (aux_drives_edp(channel)) {
    const uint32_t edp = edp_connector();
    IntelDisplaySklPps* pps = pps_of(connectors_[edp].c);
    if (pps != nullptr && pps->vdd_get() != PpsStatus::Ok) [[unlikely]] {
      if (block_dc) (void)wells_.put(Domain::DcOff);
      if (has_aux) (void)wells_.put(aux);
      return false;
    }
  }
  return true;
}

void IntelDisplaySklDisplayDevice::aux_end(uint8_t channel, bool block_dc) {
  if (aux_drives_edp(channel)) {
    IntelDisplaySklPps* pps = pps_of(connectors_[edp_connector()].c);
    if (pps != nullptr) pps->vdd_put();
  }
  if (block_dc) (void)wells_.put(Domain::DcOff);
  const uint8_t tc = port_to_tc(info_, channel);
  const bool tbt = tc != 0xFF && info_.version >= 11 && typec_.mode(tc) == TcMode::Tbt;
  Domain aux;
  if (skl_aux_domain(info_, channel, tbt, &aux)) (void)wells_.put(aux);
}

bool IntelDisplaySklDisplayDevice::gmbus_power(bool on) {
  if (on) return wells_.get(Domain::Gmbus) == PowerWellStatus::Ok;
  (void)wells_.put(Domain::Gmbus);
  return true;
}

bool IntelDisplaySklDisplayDevice::transaction_begin(uint8_t port) {
  (void)port;
  return wells_.get(Domain::DcOff) == PowerWellStatus::Ok;   // 6.3: DC5/DC6 blocked for the whole PHY sequence
}

void IntelDisplaySklDisplayDevice::transaction_end(uint8_t port) {
  (void)port;
  (void)wells_.put(Domain::DcOff);
}

bool IntelDisplaySklDisplayDevice::clock_change(uint8_t port, uint32_t port_clock, bool before) {
  // 12.8 on 14+: the voltage the new DDI clock needs went to the punit through PM demand before the commit (IntelDisplaySklOutput::
  // enable); the CD clock is not changed around the PHY's PLL. Nothing remains to switch here.
  (void)port, (void)port_clock, (void)before;
  return true;
}

}  // namespace hardware::intel_display_skl
