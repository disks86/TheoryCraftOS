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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdMonitor.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDlg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace hardware::amd_navi1x {

namespace {

using amd_atom::AtomConnectorType;
using amd_display::AmdDisplaySignal;
using S = amd_display::AmdDisplayStatus;
using amd_fw::SmuStatus;

constexpr uint32_t kDispclkMarginPercent = 115;   // DISPCLK at least 115 % of the pixel clock (the spread and ramping margins)
constexpr uint32_t kDp24Bpp = 24;

// The VESA DMT modes every digital sink takes (DMT 1.0 r13: 1024x768, 800x600 and 640x480 at 60 Hz), largest first.
constexpr CrtcMode kDmtModes[] = {
    {65000, 1024, 1048, 1184, 1344, 768, 771, 777, 806, true, true, false, false, false},
    {40000, 800, 840, 968, 1056, 600, 601, 605, 628, false, false, false, false, false},
    {25175, 640, 656, 752, 800, 480, 490, 492, 525, true, true, false, false, false},
};

bool is_dp(AtomConnectorType t) { return t == AtomConnectorType::DisplayPort; }
bool is_panel(AtomConnectorType t) { return t == AtomConnectorType::Edp || t == AtomConnectorType::Lvds; }
bool is_hdmi(AtomConnectorType t) { return t == AtomConnectorType::HdmiA || t == AtomConnectorType::HdmiB; }

ConnectorType connector_kind(AtomConnectorType t) {
  switch (t) {
    case AtomConnectorType::DisplayPort: return ConnectorType::DisplayPort;
    case AtomConnectorType::HdmiA: case AtomConnectorType::HdmiB: return ConnectorType::Hdmi;
    case AtomConnectorType::DviI: case AtomConnectorType::DviD: case AtomConnectorType::DviA: return ConnectorType::Dvi;
    case AtomConnectorType::Edp: case AtomConnectorType::Lvds: return ConnectorType::Internal;
    default: return ConnectorType::Unknown;
  }
}

const char* name_prefix(AtomConnectorType t) {
  switch (t) {
    case AtomConnectorType::DisplayPort: return "DP";
    case AtomConnectorType::HdmiA: case AtomConnectorType::HdmiB: return "HDMI";
    case AtomConnectorType::DviI: case AtomConnectorType::DviD: case AtomConnectorType::DviA: return "DVI";
    case AtomConnectorType::Edp: return "eDP";
    case AtomConnectorType::Lvds: return "LVDS";
    default: return "Unknown";
  }
}

// "<prefix>-<number>" into `out` (always terminated; cut to fit).
void format_name(const char* prefix, uint32_t number, ArrayView<char> out) {
  if (out.empty()) return;
  uint64_t at = 0;
  const auto put = [&out, &at](char c) {
    if (at + 1 < out.size()) out[at++] = c;
  };
  for (const char* p = prefix; *p != '\0'; ++p) put(*p);
  put('-');
  char digits[10];
  uint32_t n = 0;
  do {
    digits[n++] = static_cast<char>('0' + number % 10);
    number /= 10;
  } while (number != 0 && n < sizeof(digits));
  while (n > 0) put(digits[--n]);
  out[at] = '\0';
}

amd_display::AmdDisplayClockSignal clock_signal_of(AmdDisplaySignal s) {
  switch (s) {
    case AmdDisplaySignal::Hdmi: return amd_display::AmdDisplayClockSignal::HdmiTmds;
    case AmdDisplaySignal::Dvi: return amd_display::AmdDisplayClockSignal::Dvi;
    case AmdDisplaySignal::Edp: return amd_display::AmdDisplayClockSignal::Edp;
    default: return amd_display::AmdDisplayClockSignal::DisplayPort;
  }
}

S from_clock(amd_display::ClockStatus status) {
  switch (status) {
    case amd_display::ClockStatus::Ok: return S::Ok;
    case amd_display::ClockStatus::NotSupported: return S::NotSupported;
    case amd_display::ClockStatus::MissingRegister: return S::MissingRegister;
    case amd_display::ClockStatus::BadArgument: return S::BadArgument;
    case amd_display::ClockStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

}  // namespace

const char* screen_status_name(ScreenStatus status) {
  switch (status) {
    case ScreenStatus::kOk: return "ok";
    case ScreenStatus::kDetached: return "no running display engine";
    case ScreenStatus::kNoDisplay: return "no display";
    case ScreenStatus::kOutOfMemory: return "out of memory";
    case ScreenStatus::kNoBoundingBox: return "no bounding box";
    case ScreenStatus::kReference: return "DCHUB reference clock";
    case ScreenStatus::kPlan: return "mode refused by the scan-out plan";
    case ScreenStatus::kClocks: return "clocks";
    case ScreenStatus::kWatermarks: return "watermarks";
    case ScreenStatus::kDlg: return "DLG/TTU values";
    case ScreenStatus::kAux: return "AUX";
    case ScreenStatus::kTraining: return "DP link training";
    case ScreenStatus::kStream: return "stream";
    case ScreenStatus::kUnsupported: return "panel links are not driven";
  }
  return "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- adapters

// 7.3's hooks for one light: the failing step's screen status is kept for last_status().
class AmdNavi1xScreen::StreamHooks final : public amd_display::IAmdDisplayStreamHooks {
 public:
  StreamHooks(AmdNavi1xScreen& screen, uint32_t connector, const Mode& mode) : screen_(screen), connector_(connector), mode_(mode) {}
  S raise_clocks() override {
    failure_ = screen_.raise_clocks(mode_);
    return failure_ == ScreenStatus::kOk ? S::Ok : S::Failed;
  }
  S train_link() override {
    failure_ = screen_.train(connector_, mode_);
    return failure_ == ScreenStatus::kOk ? S::Ok : S::Failed;
  }
  S lower_clocks() override { return S::Ok; }   // one display: nothing to lower
  ScreenStatus failure() const { return failure_; }

 private:
  AmdNavi1xScreen& screen_;
  uint32_t connector_;
  const Mode& mode_;
  ScreenStatus failure_ = ScreenStatus::kOk;
};

// The video BIOS's SETUP_VSEMPH as DisplayCore's transmitter: the table takes one lane-set byte for all lanes, so differing lanes fail.
class AmdNavi1xScreen::Transmitter final : public amd_display::IAmdDisplayTransmitter {
 public:
  Transmitter(IAmdNavi1xDisplayLinkControl& control, const amd_display::AmdVbiosTransmitter& t) : control_(control), t_(t) {}
  bool set_voltage_and_preemphasis(ConstByteView lane_set, ConstByteView post_cursor2) override {
    (void)post_cursor2;   // post-cursor 2 is a DP 1.2 TPS3/HBR2 option the 8b/10b trainer does not request (DPCD 0x10C left alone)
    if (lane_set.empty()) [[unlikely]] return false;
    for (const uint8_t v : lane_set) {
      if (v != lane_set[0]) [[unlikely]] return false;
    }
    return control_.set_drive(t_, lane_set[0]);
  }

 private:
  IAmdNavi1xDisplayLinkControl& control_;
  amd_display::AmdVbiosTransmitter t_;
};

// The DDC line of an HDMI or DVI link through the video BIOS.
class AmdNavi1xScreen::DdcBus final : public II2cBus {
 public:
  DdcBus(IAmdNavi1xDisplayLinkControl& control, uint8_t ddc_id) : control_(control), ddc_id_(ddc_id) {}
  bool transfer(ArrayView<Message> messages) override { return control_.ddc_transfer(ddc_id_, messages); }

 private:
  IAmdNavi1xDisplayLinkControl& control_;
  uint8_t ddc_id_;
};

// ------------------------------------------------------------------------------------------------------------------- attach

AmdNavi1xScreen::AmdNavi1xScreen(allocators::IAllocator& allocator, driver::ITimeSource& time, const char* name)
    : allocator_(allocator), time_(time), name_(name), shadow_(allocator) {}

bool AmdNavi1xScreen::attach(const ScreenAttachment& a) {
  kernel::ScopedMutex guard(mutex_);
  if (attached_locked()) put_out_locked();
  attachment_ = ScreenAttachment{};
  stream_ = UniquePointer<amd_display::AmdDisplayStream>();
  aux_ = UniquePointer<amd_display::AmdDisplayAux>();
  const bool valid = a.engine != nullptr && a.vbios != nullptr && a.links_control != nullptr && a.links != nullptr &&
                     a.links->count <= kMaxDisplayLinks && a.dccg_reference_khz != 0 && a.dentist_vco_khz != 0 &&
                     a.memory.surface.size() >= kScanoutSurfaceBytes && (a.memory.surface_mc & 0xFF) == 0;
  if (!valid || !a.engine->running()) [[unlikely]] {
    last_ = ScreenStatus::kDetached;
    return false;
  }
  if (!a.engine->bounding_box()) [[unlikely]] {
    last_ = ScreenStatus::kNoBoundingBox;
    return false;
  }
  AmdNavi1xDisplayEngine& engine = *a.engine;
  const amd_display::AmdDisplayIdentity& identity = engine.identity();
  amd_display::AmdDisplayHubbub hubbub(engine.registers(), time_, identity.version);
  uint32_t dchub = 0;
  if (hubbub.reference_clock(a.dccg_reference_khz, &dchub) != S::Ok || dchub == 0) [[unlikely]] {
    last_ = ScreenStatus::kReference;
    return false;
  }
  stream_ = UniquePointer<amd_display::AmdDisplayStream>::make(allocator_, engine.registers(), time_, identity, *a.vbios);
  aux_ = UniquePointer<amd_display::AmdDisplayAux>::make(allocator_, engine.registers(), time_, identity.version);
  if (!stream_ || !aux_) [[unlikely]] {
    stream_ = UniquePointer<amd_display::AmdDisplayStream>();
    aux_ = UniquePointer<amd_display::AmdDisplayAux>();
    last_ = ScreenStatus::kOutOfMemory;
    return false;
  }
  attachment_ = a;
  dchub_reference_khz_ = dchub;
  aux_ready_ = 0;
  connector_count_ = a.links->count;
  last_ = ScreenStatus::kOk;
  (void)refresh_locked();
  if (!relight_) return true;
  // Lit before the detach: the same connector and mode when the sink still offers it, else the primary sink's first usable mode.
  relight_ = false;
  const int32_t again = primary_ < connector_count_ ? find_mode(primary_, lit_width_, lit_height_) : -1;
  if (again >= 0 && light(primary_, static_cast<uint32_t>(again))) return true;
  const uint32_t c = choose_primary();
  if (c >= kMaxDisplayLinks) [[unlikely]] {
    primary_ = kMaxDisplayLinks;
    last_ = ScreenStatus::kNoDisplay;
    return false;
  }
  for (uint32_t m = 0; m < sinks_[c].mode_count; ++m) {
    if (light(c, m)) return true;
  }
  return false;
}

void AmdNavi1xScreen::detach() {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_locked()) return;
  const bool was_lit = lit_;
  put_out_locked();
  relight_ = was_lit;
  stream_ = UniquePointer<amd_display::AmdDisplayStream>();
  aux_ = UniquePointer<amd_display::AmdDisplayAux>();
  attachment_ = ScreenAttachment{};
  aux_ready_ = 0;
  last_ = ScreenStatus::kDetached;
}

bool AmdNavi1xScreen::attached() const {
  kernel::ScopedMutex guard(mutex_);
  return attached_locked();
}

bool AmdNavi1xScreen::initialize() {
  kernel::ScopedMutex guard(mutex_);
  if (lit_) return true;
  if (!attached_locked()) [[unlikely]] {
    last_ = ScreenStatus::kDetached;
    return false;
  }
  (void)refresh_locked();
  const uint32_t c = choose_primary();
  if (c >= kMaxDisplayLinks) [[unlikely]] {
    last_ = ScreenStatus::kNoDisplay;
    return false;
  }
  for (uint32_t m = 0; m < sinks_[c].mode_count; ++m) {
    if (light(c, m)) return true;
  }
  return false;
}

// ------------------------------------------------------------------------------------------------------------------- probing

bool AmdNavi1xScreen::aux_ready(uint32_t c) {
  const DisplayLink& link = attachment_.links->links[c];
  if (!link.has_aux) [[unlikely]] return false;
  if ((aux_ready_ & (1u << c)) != 0) return true;
  if (aux_->init(link.aux, link.transmitter.hpd, link.transmitter.dig) != S::Ok) [[unlikely]] return false;
  aux_ready_ |= 1u << c;
  return true;
}

amd_display::AmdDisplaySignal AmdNavi1xScreen::signal_of(uint32_t c) const {
  const AtomConnectorType type = attachment_.links->links[c].connector;
  if (is_dp(type)) return AmdDisplaySignal::DisplayPort;
  if (type == AtomConnectorType::Edp) return AmdDisplaySignal::Edp;
  if (is_hdmi(type) && sinks_[c].hdmi) return AmdDisplaySignal::Hdmi;
  return AmdDisplaySignal::Dvi;   // DVI, and an HDMI connector with a DVI sink
}

void AmdNavi1xScreen::probe_sink(uint32_t c) {
  Sink& sink = sinks_[c];
  sink = Sink{};
  const DisplayLink& link = attachment_.links->links[c];
  bool sensed = true;   // without an HPD pin the EDID decides
  if (link.has_hpd) {
    amd_display::AmdDisplayHpd hpd(attachment_.engine->registers());
    if (hpd.connected(link.transmitter.hpd, &sensed) != S::Ok) [[unlikely]] sensed = false;
    if (!sensed) return;
  }
  ByteBuffer edid(allocator_);
  bool have_edid = false;
  if (is_dp(link.connector) || link.connector == AtomConnectorType::Edp) {
    if (is_dp(link.connector) && aux_ready(c)) {
      amd_display::AmdDisplayAuxChannel channel(*aux_, link.aux);
      sink.dp = Dpcd::read_capabilities(channel, false, &sink.caps) && sink.caps.valid;
      have_edid = i2c_edid::read(channel, &edid);
    }
  } else if (link.has_ddc && !is_panel(link.connector)) {
    DdcBus bus(*attachment_.links_control, link.ddc_id);
    have_edid = i2c_edid::read(bus, &edid);
  }
  sink.connected = link.has_hpd || have_edid;
  if (!sink.connected) return;
  if (have_edid) {
    const ConstByteView bytes = edid.view().at_most(kScreenEdidBytes);
    (void)ByteView(sink.edid, sizeof(sink.edid)).first(bytes.size()).copy_from(bytes);
    sink.edid_bytes = static_cast<uint32_t>(bytes.size());
    MonitorInfo info;
    sink.hdmi = is_hdmi(link.connector) && parse_monitor_info(ConstByteView(sink.edid, sink.edid_bytes), &info) && info.is_hdmi;
  }
  build_modes(c);
}

bool AmdNavi1xScreen::fill_mode(uint32_t c, const CrtcMode& crtc, Mode* out) {
  const Sink& sink = sinks_[c];
  const AmdDisplaySignal signal = signal_of(c);
  *out = Mode{};
  out->crtc = crtc;
  const uint32_t pix = crtc.pixel_clock_khz;
  if (signal == AmdDisplaySignal::DisplayPort) {
    if (!sink.dp) return false;
    const DpLinkConfig config = DpLinkConfig::choose(sink.caps, pix, kDp24Bpp);
    if (config.lanes == 0 || config.rate_index != DpLinkConfig::kNoRateIndex) return false;
    out->lanes = static_cast<uint8_t>(config.lanes);
    out->link_rate_code = config.bandwidth_code();
  } else if (signal == AmdDisplaySignal::Hdmi) {
    if (pix > kScreenHdmiMaxKhz) return false;
  } else if (signal == AmdDisplaySignal::Dvi) {
    if (pix > kScreenDviMaxKhz) return false;
  } else {
    return false;   // eDP: panel power sequencing is not driven
  }
  // DISPCLK: the lowest DENTIST clock at or above the margin over the pixel clock, within the top clock state.
  const DisplayBoundingBox& box = *attachment_.engine->bounding_box();
  if (box.num_states == 0) [[unlikely]] return false;
  const uint32_t top = box.states[box.num_states - 1].dispclk_khz;
  const uint64_t target = (uint64_t{pix} * kDispclkMarginPercent + 99) / 100;
  if (target > top) return false;
  const uint32_t did = amd_display::amd_display_dentist_did(attachment_.dentist_vco_khz, static_cast<uint32_t>(target));
  const uint32_t dispclk = amd_display::amd_display_dentist_clock_khz(attachment_.dentist_vco_khz, did);
  if (dispclk < target || dispclk > top) return false;
  out->dispclk_khz = dispclk;
  ScanoutClocks clocks;
  clocks.pixel_khz = pix;
  clocks.refclk_khz = dchub_reference_khz_;
  clocks.dispclk_khz = dispclk;
  clocks.dppclk_khz = dispclk;
  plan_status_ = scanout_plan(attachment_.engine->identity().version, box, crtc, signal, clocks, &out->plan);
  if (plan_status_ != ScanoutStatus::kOk) return false;
  if (uint64_t{out->plan.pitch} * kScanoutBytesPerPixel * crtc.v_display > attachment_.memory.surface.size()) return false;
  amd_display::AmdDisplayLineBuffer lb;
  lb.viewport_width = crtc.h_display;
  lb.destination_width = crtc.h_display;
  return amd_display::amd_display_lb_memory_config(attachment_.engine->identity().version, lb, &out->lb_config) == S::Ok;
}

void AmdNavi1xScreen::build_modes(uint32_t c) {
  Sink& sink = sinks_[c];
  sink.mode_count = 0;
  sink.preferred = false;
  const AtomConnectorType type = attachment_.links->links[c].connector;
  if (is_panel(type)) return;
  const ConstByteView edid(sink.edid, sink.edid_bytes);
  for (uint32_t i = 0; i < 4 && sink.edid_bytes != 0 && sink.mode_count < kScreenMaxModes; ++i) {
    CrtcMode crtc;
    if (!edid_detailed_timing(edid, i, &crtc)) continue;
    if (find_mode(c, crtc.h_display, crtc.v_display) >= 0) continue;   // one mode per size
    if (!fill_mode(c, crtc, &sink.modes[sink.mode_count])) continue;
    if (i == 0) sink.preferred = true;
    ++sink.mode_count;
  }
  if (sink.mode_count != 0) return;
  for (const CrtcMode& crtc : kDmtModes) {
    if (sink.mode_count < kScreenMaxModes && fill_mode(c, crtc, &sink.modes[sink.mode_count])) ++sink.mode_count;
  }
}

bool AmdNavi1xScreen::refresh_locked() {
  __atomic_store_n(&hotplug_, false, __ATOMIC_RELEASE);
  if (!attached_locked()) [[unlikely]] return false;
  bool changed = false;
  for (uint32_t c = 0; c < connector_count_; ++c) {
    const bool was = sinks_[c].connected;
    uint8_t before[kScreenEdidBytes];
    const uint32_t before_bytes = sinks_[c].edid_bytes;
    (void)ByteView(before, sizeof(before)).copy_from(ConstByteView(sinks_[c].edid, sizeof(sinks_[c].edid)));
    probe_sink(c);
    const Sink& now = sinks_[c];
    const bool same_edid = before_bytes == now.edid_bytes && ConstByteView(before, before_bytes).equals(ConstByteView(now.edid, now.edid_bytes));
    changed |= was != now.connected || !same_edid;
  }
  // The lit sink was pulled out, or no longer offers the lit mode: its output goes dark.
  if (lit_) {
    const int32_t m = find_mode(primary_, lit_width_, lit_height_);
    if (!sinks_[primary_].connected || m < 0) {
      put_out_locked();
      primary_ = kMaxDisplayLinks;
      current_ = 0;
    } else {
      current_ = static_cast<uint32_t>(m);
    }
  }
  return changed;
}

uint32_t AmdNavi1xScreen::choose_primary() const {
  for (uint32_t c = 0; c < connector_count_; ++c) {
    if (sinks_[c].connected && sinks_[c].mode_count != 0) return c;
  }
  return kMaxDisplayLinks;
}

int32_t AmdNavi1xScreen::find_mode(uint32_t c, uint32_t width, uint32_t height) const {
  if (c >= connector_count_) return -1;
  const Sink& sink = sinks_[c];
  for (uint32_t i = 0; i < sink.mode_count; ++i) {
    if (sink.modes[i].crtc.h_display == width && sink.modes[i].crtc.v_display == height) return static_cast<int32_t>(i);
  }
  return -1;
}

// ------------------------------------------------------------------------------------------------------------------- lighting

void AmdNavi1xScreen::build_config(uint32_t c, const Mode& mode, amd_display::AmdDisplayStreamPlane* plane,
                                   amd_display::AmdDisplayStreamConfig* out) const {
  const DisplayLink& link = attachment_.links->links[c];
  const AmdDisplaySignal signal = mode.plan.timing.signal;
  const bool dp = signal == AmdDisplaySignal::DisplayPort;
  const uint32_t width = mode.crtc.h_display, height = mode.crtc.v_display;

  amd_display::AmdDisplayStreamPlane p;
  p.pipe = kScreenOtg;
  p.opp_index = 0;
  p.surface.format = amd_display::AmdDisplaySurfaceFormat::Argb8888;
  p.surface.pitch = mode.plan.pitch;
  p.surface.viewport = {0, 0, width, height};
  p.address.luma = attachment_.memory.surface_mc;
  p.scaler.mode = amd_display::AmdDisplayScalerMode::DsclBypass;
  p.scaler.recout = {0, 0, width, height};
  p.scaler.mpc_width = width;
  p.scaler.mpc_height = height;
  p.scaler.lb_memory_config = mode.lb_config;
  p.blend.alpha_mode = 2;          // global alpha only: the x byte of the surface is not an alpha
  p.blend.global_alpha = 0xFF;
  p.dppclk_khz = mode.dispclk_khz;
  p.dppclk_reference_khz = mode.dispclk_khz;
  *plane = p;

  amd_display::AmdDisplayStreamConfig cfg;
  cfg.otg = kScreenOtg;
  cfg.opps[0] = kScreenOtg;
  cfg.opp_count = 1;
  cfg.timing = mode.plan.timing;
  cfg.sync = mode.plan.sync;
  cfg.clock_signal = clock_signal_of(signal);
  cfg.pixel_clock_100hz = mode.crtc.pixel_clock_khz * 10;
  cfg.bpc = kScreenBpc;
  // DCN 2.0 (12.7): the VBIOS programs the DP DTO or the PHY's PLL.
  cfg.pll = static_cast<uint8_t>(dp ? amd_atom::fw::ATOM_DP_DTO : amd_atom::fw::ATOM_COMBOPHY_PLL0 + link.transmitter.transmitter);
  cfg.format.bpc = kScreenBpc;
  cfg.black = amd_display::AmdDisplayBlackSpace::RgbFull;
  cfg.link.dig = link.transmitter.dig;
  cfg.link.stream_encoder = link.transmitter.dig;
  cfg.link.transmitter = link.transmitter.transmitter;
  cfg.link.hpd = link.transmitter.hpd;
  cfg.link.lanes = dp ? mode.lanes : link.transmitter.lanes;
  cfg.link.link_rate_code = dp ? mode.link_rate_code : 0;
  cfg.link.connector_object_id = link.transmitter.connector_object_id;
  cfg.link.dp.timing = mode.plan.timing;
  cfg.link.dp.bpc = kScreenBpc;
  cfg.link.hdmi.bpc = kScreenBpc;
  cfg.link.hdmi.tmds_character_khz = mode.crtc.pixel_clock_khz;
  cfg.planes = ArrayView<const amd_display::AmdDisplayStreamPlane>(plane, 1);
  *out = cfg;
}

ScreenStatus AmdNavi1xScreen::raise_clocks(const Mode& mode) {
  AmdNavi1xDisplayEngine& engine = *attachment_.engine;
  const DisplayBoundingBox& box = *engine.bounding_box();
  const dml::ClockState& top = box.states[box.num_states - 1];
  const uint32_t pix = mode.crtc.pixel_clock_khz;
  const uint32_t phy = mode.plan.timing.signal == AmdDisplaySignal::DisplayPort ? uint32_t{mode.link_rate_code} * 27'000 : pix;
  // 15.1: the SMU's minima first (the voltage follows them), then DENTIST.
  if (attachment_.smu != nullptr) {
    const struct {
      DisplaySmuClock clock;
      uint32_t khz;
    } minima[] = {{DisplaySmuClock::kDcefclk, top.dcfclk_khz}, {DisplaySmuClock::kDispclk, mode.dispclk_khz},
                  {DisplaySmuClock::kPixclk, pix}, {DisplaySmuClock::kPhyclk, phy}};
    for (const auto& m : minima) {
      const SmuStatus status = attachment_.smu->display_hard_min(m.clock, (m.khz + 999) / 1000);
      if (status != SmuStatus::Ok && status != SmuStatus::NotSupported) [[unlikely]] return ScreenStatus::kClocks;
    }
  }
  amd_display::AmdDisplayClocks clocks(engine.registers(), time_, engine.identity().version);
  const uint32_t did = amd_display::amd_display_dentist_did(attachment_.dentist_vco_khz, mode.dispclk_khz);
  if (from_clock(clocks.set_dispclk_did(did, ArrayView<const amd_display::AmdDisplayActiveStream>())) != S::Ok) [[unlikely]] {
    return ScreenStatus::kClocks;
  }
  if (from_clock(clocks.set_dppclk_did(did)) != S::Ok) [[unlikely]] return ScreenStatus::kClocks;
  // 11.6: the pipe's DLG/TTU and request sizes, and every watermark set at its maximum.
  if (amd_display::amd_display_program_dlg_ttu(engine.registers(), kScreenOtg, mode.plan.dlg) != S::Ok) [[unlikely]] return ScreenStatus::kDlg;
  amd_display::AmdDisplayRegisterMap& map = engine.registers();
  using Fd = amd_display::AmdDisplayField;
  amd_display::AmdDisplayWatermarks max;
  const uint32_t all = 0xFFFFFFFFu;
  max.urgent_ns = map.has_field(Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL) ? all : 0;
  max.pte_meta_urgent_ns = map.has_field(Fd::DchubbubWmPteMetaUrgency_DchubbubArbPteMetaUrgencyWatermarkL) ? all : 0;
  max.sr_enter_ns = map.has_field(Fd::DchubbubWmSrEnter_DchubbubArbAllowSrEnterWatermarkL) ? all : 0;
  max.sr_exit_ns = map.has_field(Fd::DchubbubWmSrExit_DchubbubArbAllowSrExitWatermarkL) ? all : 0;
  max.dram_clock_change_ns = map.has_field(Fd::DchubbubWmDramClkChange_DchubbubArbAllowDramClkChangeWatermarkL) ? all : 0;
  amd_display::AmdDisplayWatermarks sets[amd_display::kAmdWatermarkSets];
  uint32_t count = map.instance_count(amd_display::AmdDisplayReg::DchubbubWmDataUrgency);
  if (count > amd_display::kAmdWatermarkSets) count = amd_display::kAmdWatermarkSets;
  for (uint32_t i = 0; i < count; ++i) sets[i] = max;
  amd_display::AmdDisplayHubbub hubbub(map, time_, engine.identity().version);
  if (hubbub.set_watermarks(ArrayView<const amd_display::AmdDisplayWatermarks>(sets, count), dchub_reference_khz_) != S::Ok) [[unlikely]] {
    return ScreenStatus::kWatermarks;
  }
  return ScreenStatus::kOk;
}

ScreenStatus AmdNavi1xScreen::train(uint32_t c, const Mode& mode) {
  const DisplayLink& link = attachment_.links->links[c];
  if (!aux_ready(c)) [[unlikely]] return ScreenStatus::kAux;
  amd_display::AmdVbiosTransmitter t = link.transmitter;
  t.mode = amd_display::AmdVbiosEncoderMode::DisplayPort;
  t.lanes = mode.lanes;
  t.symbol_clock_khz = uint32_t{mode.link_rate_code} * 27'000;
  AmdNavi1xDisplayEngine& engine = *attachment_.engine;
  Transmitter transmitter(*attachment_.links_control, t);
  amd_display::AmdDisplayLinkEncoder encoder(engine.registers(), time_, engine.identity().version);
  amd_display::AmdDisplayDpSource source(encoder, transmitter, time_, link.transmitter.dig, mode.lanes);
  amd_display::AmdDisplayAuxChannel channel(*aux_, link.aux);
  const DpLinkTrainer::Outcome outcome = DpLinkTrainer::train(channel, source, sinks_[c].caps, mode.link_rate_code, mode.lanes);
  training_ = outcome.result;
  return outcome.trained() ? ScreenStatus::kOk : ScreenStatus::kTraining;
}

void AmdNavi1xScreen::put_out_locked() {
  if (!lit_) return;
  if (stream_) (void)stream_->put_out(lit_config_);   // every step runs; a failure there does not keep the output lit
  lit_ = false;
  // The shadow copy stays the framebuffer: drawing while dark (suspended, unplugged) is kept and shown by the next light of that size.
  if (counted_ && attachment_.smu != nullptr) (void)attachment_.smu->display_count(0);
  counted_ = false;
}

bool AmdNavi1xScreen::light_once(uint32_t c, uint32_t m) {
  if (is_panel(attachment_.links->links[c].connector)) [[unlikely]] {
    last_ = ScreenStatus::kUnsupported;
    return false;
  }
  const Mode& mode = sinks_[c].modes[m];
  const uint32_t width = mode.crtc.h_display, height = mode.crtc.v_display;
  const uint64_t pitch_bytes = uint64_t{mode.plan.pitch} * kScanoutBytesPerPixel;
  // The shadow copy: kept when the size is the same (a relight after resume shows what was drawn while dark), else a new black one.
  // Its storage may move: the framebuffer view is replaced before anything draws.
  const bool same_size = lit_width_ == width && lit_height_ == height && shadow_.size() == pitch_bytes * height;
  if (!same_size) {
    set_framebuffer(ByteView(), 0, 0, 0, true);
    lit_width_ = lit_height_ = 0;
    shadow_.clear();
    if (!shadow_.put_zeros(pitch_bytes * height)) [[unlikely]] {
      last_ = ScreenStatus::kOutOfMemory;
      return false;
    }
  }
  build_config(c, mode, &lit_plane_, &lit_config_);
  StreamHooks hooks(*this, c, mode);
  stream_status_ = stream_->light(lit_config_, hooks);
  if (stream_status_ != S::Ok) [[unlikely]] {
    last_ = hooks.failure() != ScreenStatus::kOk ? hooks.failure() : ScreenStatus::kStream;
    (void)stream_->put_out(lit_config_);   // 7.3 left the stream as far as it got
    return false;
  }
  lit_ = true;
  primary_ = c;
  current_ = m;
  lit_width_ = width;
  lit_height_ = height;
  last_ = ScreenStatus::kOk;
  if (attachment_.smu != nullptr) {
    const SmuStatus status = attachment_.smu->display_count(1);
    counted_ = status == SmuStatus::Ok;
  }
  set_framebuffer(shadow_.writable_view(), width, height, static_cast<uint32_t>(pitch_bytes), true);
  mark_all_dirty();
  present_locked();
  return true;
}

bool AmdNavi1xScreen::light(uint32_t c, uint32_t m) {
  const bool was_lit = lit_;
  const uint32_t old_connector = primary_, old_mode = current_;
  put_out_locked();
  if (light_once(c, m)) return true;
  const ScreenStatus failure = last_;
  if (was_lit && light_once(old_connector, old_mode)) {
    last_ = failure;
    return false;
  }
  last_ = failure;
  primary_ = kMaxDisplayLinks;
  current_ = 0;
  return false;
}

// ------------------------------------------------------------------------------------------------------------------- drawing

void AmdNavi1xScreen::present_locked() {
  if (!lit_ || !attached_locked()) return;
  uint32_t x = 0, y = 0, w = 0, h = 0;
  if (!take_dirty(&x, &y, &w, &h)) return;
  const uint64_t pitch = pitch_bytes();
  const ConstByteView source = shadow_.view();
  const ByteView target = attachment_.memory.surface;
  for (uint32_t row = y; row < y + h; ++row) {
    const uint64_t offset = uint64_t{row} * pitch + uint64_t{x} * kScanoutBytesPerPixel;
    const uint64_t bytes = uint64_t{w} * kScanoutBytesPerPixel;
    ConstByteView from;
    ByteView to;
    if (!source.try_subview(offset, bytes, &from) || !target.try_subview(offset, bytes, &to)) [[unlikely]] break;
    (void)to.copy_from(from);
  }
}

void AmdNavi1xScreen::present() {
  if (__atomic_load_n(&panic_, __ATOMIC_ACQUIRE)) {
    present_locked();   // the other cores may hold the mutex for ever
    return;
  }
  kernel::ScopedMutex guard(mutex_);
  present_locked();
}

namespace {
// The screen's mutex for one drawing call, or none once the panic path took the screen over (the other cores may hold it for ever).
class DrawLock {
 public:
  DrawLock(kernel::Mutex& mutex, const bool& panic) : mutex_(__atomic_load_n(&panic, __ATOMIC_ACQUIRE) ? nullptr : &mutex) {
    if (mutex_ != nullptr) mutex_->lock();
  }
  ~DrawLock() {
    if (mutex_ != nullptr) mutex_->unlock();
  }
  DrawLock(const DrawLock&) = delete;
  DrawLock& operator=(const DrawLock&) = delete;

 private:
  kernel::Mutex* mutex_;
};
}  // namespace

void AmdNavi1xScreen::put_pixel(uint32_t x, uint32_t y, uint32_t color) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::put_pixel(x, y, color);
}

void AmdNavi1xScreen::fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::fill_rect(x, y, w, h, color);
}

void AmdNavi1xScreen::copy_rect(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t w, uint32_t h) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::copy_rect(src_x, src_y, dst_x, dst_y, w, h);
}

void AmdNavi1xScreen::clear(uint32_t color) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::fill_rect(0, 0, FramebufferGpu::width(), FramebufferGpu::height(), color);
}

void AmdNavi1xScreen::blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t* pixels, uint32_t pitch_pixels) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::blit(x, y, w, h, pixels, pitch_pixels);
}

bool AmdNavi1xScreen::read_screen(ArrayView<uint32_t> out) const {
  DrawLock lock(mutex_, panic_);
  return FramebufferGpu::read_screen(out);
}

void AmdNavi1xScreen::draw_char(uint32_t x, uint32_t y, char c, uint32_t fg, uint32_t bg) {
  DrawLock lock(mutex_, panic_);
  FramebufferGpu::draw_char(x, y, c, fg, bg);
}

void AmdNavi1xScreen::draw_text(uint32_t x, uint32_t y, const char* text, uint32_t fg, uint32_t bg) {
  if (text == nullptr) [[unlikely]] return;
  DrawLock lock(mutex_, panic_);
  // FramebufferGpu::draw_char by name: the virtual one would take the mutex again.
  for (const uint32_t step = FramebufferGpu::glyph_width(); *text != '\0'; ++text, x += step) FramebufferGpu::draw_char(x, y, *text, fg, bg);
}

uint32_t AmdNavi1xScreen::mode_count() const {
  kernel::ScopedMutex guard(mutex_);
  return primary_ < connector_count_ ? sinks_[primary_].mode_count : 0;
}

bool AmdNavi1xScreen::mode_info(uint32_t index, DisplayMode* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || primary_ >= connector_count_ || index >= sinks_[primary_].mode_count) [[unlikely]] return false;
  out->width = sinks_[primary_].modes[index].crtc.h_display;
  out->height = sinks_[primary_].modes[index].crtc.v_display;
  return true;
}

uint32_t AmdNavi1xScreen::current_mode() const {
  kernel::ScopedMutex guard(mutex_);
  return current_;
}

bool AmdNavi1xScreen::set_mode(uint32_t index) {
  kernel::ScopedMutex guard(mutex_);
  if (!lit_ || !attached_locked() || primary_ >= connector_count_ || index >= sinks_[primary_].mode_count) [[unlikely]] return false;
  if (index == current_) return true;
  return light(primary_, index);
}

bool AmdNavi1xScreen::pci_location(PciAddress* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (!attachment_.memory.has_pci || out == nullptr) return false;
  *out = attachment_.memory.pci;
  return true;
}

bool AmdNavi1xScreen::framebuffer_range(uint64_t* base, uint64_t* bytes) const {
  kernel::ScopedMutex guard(mutex_);
  if (!lit_ || attachment_.memory.bus_address == 0 || base == nullptr || bytes == nullptr) return false;
  *base = attachment_.memory.bus_address;
  *bytes = attachment_.memory.surface.size();
  return true;
}

bool AmdNavi1xScreen::video_memory(uint64_t* total_bytes, uint64_t* used_bytes) const {
  kernel::ScopedMutex guard(mutex_);
  if (attachment_.memory.vram_bytes == 0) [[unlikely]] return false;
  if (total_bytes != nullptr) *total_bytes = attachment_.memory.vram_bytes;
  if (used_bytes != nullptr) *used_bytes = lit_ ? uint64_t{pitch_bytes()} * height() : 0;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- IMonitorSource

uint32_t AmdNavi1xScreen::connector_count() const {
  kernel::ScopedMutex guard(mutex_);
  return connector_count_ < kMaxConnectors ? connector_count_ : kMaxConnectors;
}

bool AmdNavi1xScreen::connector_info(uint32_t connector, ConnectorInfo* out) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || connector >= connector_count_ || attachment_.links == nullptr) [[unlikely]] return false;
  const AtomConnectorType type = attachment_.links->links[connector].connector;
  const ConnectorType kind = connector_kind(type);
  uint32_t number = 1;
  for (uint32_t c = 0; c < connector; ++c) number += connector_kind(attachment_.links->links[c].connector) == kind;
  *out = ConnectorInfo();
  out->connected = sinks_[connector].connected;
  out->type = kind;
  format_name(name_prefix(type), number, ArrayView<char>(out->name, sizeof(out->name)));
  if (sinks_[connector].preferred && sinks_[connector].mode_count != 0) {
    out->preferred_width = sinks_[connector].modes[0].crtc.h_display;
    out->preferred_height = sinks_[connector].modes[0].crtc.v_display;
  }
  return true;
}

uint32_t AmdNavi1xScreen::read_edid(uint32_t connector, ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (connector >= connector_count_ || !sinks_[connector].connected) [[unlikely]] return 0;
  const ConstByteView edid = ConstByteView(sinks_[connector].edid, sinks_[connector].edid_bytes).at_most(out.size());
  if (edid.empty()) return 0;
  (void)out.first(edid.size()).copy_from(edid);
  return static_cast<uint32_t>(edid.size());
}

bool AmdNavi1xScreen::refresh_connectors() {
  kernel::ScopedMutex guard(mutex_);
  return refresh_locked();
}

bool AmdNavi1xScreen::mode_available(uint32_t connector, uint32_t width, uint32_t height) const {
  kernel::ScopedMutex guard(mutex_);
  return find_mode(connector, width, height) >= 0;
}

uint32_t AmdNavi1xScreen::device_modes(uint32_t connector, MonitorMode* out, uint32_t capacity) const {
  kernel::ScopedMutex guard(mutex_);
  if (out == nullptr || connector >= connector_count_) [[unlikely]] return 0;
  const Sink& sink = sinks_[connector];
  const ArrayView<MonitorMode> modes(out, capacity);
  uint32_t n = 0;
  for (uint32_t i = 0; i < sink.mode_count && n < modes.size(); ++i) {
    MonitorMode m;
    m.width = sink.modes[i].crtc.h_display;
    m.height = sink.modes[i].crtc.v_display;
    m.refresh_millihz = scanout_refresh_millihz(sink.modes[i].crtc);
    m.preferred = i == 0 && sink.preferred;
    modes[n++] = m;
  }
  return n;
}

bool AmdNavi1xScreen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (!attached_locked() || connector >= connector_count_ || !sinks_[connector].connected) [[unlikely]] return false;
  const int32_t m = find_mode(connector, width, height);
  if (m < 0) [[unlikely]] return false;
  if (lit_ && primary_ == connector && current_ == static_cast<uint32_t>(m)) return true;
  return light(connector, static_cast<uint32_t>(m));
}

bool AmdNavi1xScreen::lit() const {
  kernel::ScopedMutex guard(mutex_);
  return lit_;
}

uint32_t AmdNavi1xScreen::primary_connector() const {
  kernel::ScopedMutex guard(mutex_);
  return lit_ ? primary_ : kMaxDisplayLinks;
}

ScreenStatus AmdNavi1xScreen::last_status() const {
  kernel::ScopedMutex guard(mutex_);
  return last_;
}

ScanoutStatus AmdNavi1xScreen::last_plan_status() const {
  kernel::ScopedMutex guard(mutex_);
  return plan_status_;
}

amd_display::AmdDisplayStatus AmdNavi1xScreen::last_stream_status() const {
  kernel::ScopedMutex guard(mutex_);
  return stream_status_;
}

DpLinkTrainer::Result AmdNavi1xScreen::last_training() const {
  kernel::ScopedMutex guard(mutex_);
  return training_;
}

}  // namespace hardware::amd_navi1x
