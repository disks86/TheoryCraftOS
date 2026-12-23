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

// DisplayPort link setup, training, main link and stream of the Qualcomm DP controller (DisplayMdpDpu.md 12.7.2 .. 12.7.5) against
// the controller model tests/FakeQcomDisplayDpSink.hpp (HPD, interrupts) and the training sink and LINK region model
// tests/FakeQcomDisplayDpLinkSink.hpp: capability parsing (extended field, LTTPR block, eDP table), rate lists and the link choice,
// the wait-time table, the bring-up register sequence (PHY, clocks and operating point, PHY reset, MAINLINK_CTRL, lane mapping,
// CONFIGURATION_CTRL), clock recovery and equalisation with adjustments and the MAX flags, every fallback (rate, lanes at RBR, EQ with
// and without CR, four attempts with the 20 ms re-initialisation), LTTPR order and the transparent fall back, the source pattern
// handshake time-out, refused levels, unplug, eDP with LINK_RATE_SET and ASSR, clock failures, stream on (timing, MISC, MVID/NVID,
// TU, INTF_CONFIG, SDP flush, SEND_VIDEO), PUSH_IDLE, link off and link maintenance.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayDpLinkSink.hpp"
#include "FakeQcomDisplayDpSink.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMvid.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeQcomDisplayDpLinkSink;
using drivertest::FakeQcomDisplayDpSink;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;
namespace r = dp_reg::dp_controller;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct FakePhy final : IDpPhy {
  EventLog& log;
  bool refuse_levels = false, refuse_power = false, refuse_configure = false;
  bool on = false;
  uint32_t ons = 0, offs = 0;
  std::vector<std::pair<uint8_t, uint8_t>> levels;
  std::vector<DpPhyLink> configs;
  explicit FakePhy(EventLog& l) : log(l) {}
  bool configure(const DpPhyLink& link) override {
    log.add("phy configure " + std::to_string(link.lanes) + " " + std::to_string(link.rate_khz) + " " + std::to_string(link.ssc));
    configs.push_back(link);
    return !refuse_configure;
  }
  bool power_on() override {
    log.add("phy on");
    if (refuse_power) return false;
    on = true;
    ++ons;
    return true;
  }
  void power_off() override {
    log.add("phy off");
    on = false;
    ++offs;
  }
  bool set_levels(uint8_t swing, uint8_t pre) override {
    levels.push_back({swing, pre});
    return !refuse_levels;
  }
};

PlatformDevice make_dp() {
  PlatformDevice d = FakePlatformBus::make("dp@ae90000", "qcom,sc7280-dp");
  for (const char* c : {"core_iface", "core_aux", "ctrl_link", "ctrl_link_iface", "stream_pixel"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}

struct Rig {
  EventLog log;
  FakeDriverTime time;
  FakeQcomDisplayDpSink ctrl_model;
  FakeQcomDisplayDpLinkSink sink{time};
  RegisterModel p0{"p0", 0x400};
  FakePhy phy{log};
  FakeResourceControl resources{log};
  PlatformDevice device = make_dp();
  DpController ctrl;
  DpLink link;
  DpSinkCaps caps{};
  DpLinkSettings settings{};
  explicit Rig(bool edp = false, uint32_t hw = r::kDpHwVersion12)
      : ctrl(ctrl_model.ahb, ctrl_model.aux, time, edp),
        link(ctrl, sink, ctrl_model.ahb, sink.link, p0, time, phy, resources, device, false) {
    ctrl_model.ahb.define(r::kRegDpHwVersion).reset_value(hw);
    ctrl_model.ahb.reset();
    (void)ctrl.reset();
    ctrl.enable_interrupts(false);
    sink.intr_status2 = &ctrl_model.status2;
    sink.set_caps(0x14, 0x1e, 4, true, true, true, true);
    settings.edp = edp;
  }
  bool read_caps(bool edp = false) { return read_dp_sink_caps(sink, edp, &caps); }
  DpLinkError up(uint32_t pixel_khz = 148'500, uint32_t bpp = 24) {
    if (!read_caps(settings.edp)) return DpLinkError::BadArgument;
    return link.bring_up(caps, settings, pixel_khz, bpp);
  }
  bool everything_off() const {
    return !phy.on && resources.enable_count(device, "ctrl_link") == 0 && resources.enable_count(device, "ctrl_link_iface") == 0 &&
           resources.enable_count(device, "stream_pixel") == 0;
  }
};

DpMode mode_1080p() {
  DpMode m;
  m.pixel_khz = 148'500;
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  return m;
}

}  // namespace

static void test_caps() {
  Bytes rx(16, 0);
  rx[0] = 0x12, rx[1] = 0x0a, rx[2] = 0x84, rx[3] = 0x01, rx[0x0d] = 1, rx[0x0e] = 0x02;
  DpSinkCaps c;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 0xff, {}, &c));
  CHECK(c.revision == 0x12 && c.max_rate_khz == 270'000 && c.max_lanes == 4 && c.enhanced_framing && !c.tps3 && !c.tps4 && c.downspread && c.assr);
  CHECK(c.aux_rd_interval == 2 && !c.extended && c.lttpr_count == 0 && c.edp_rate_count == 0);
  // A rate code between the standard ones rounds down; MAX_LINK_RATE 0x0c is HBR.
  rx[1] = 0x0c;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 0xff, {}, &c) && c.max_rate_khz == 270'000);
  // The extended field replaces the base one when announced and not older.
  rx[0x0e] = 0x80;
  Bytes ext(16, 0);
  ext[0] = 0x14, ext[1] = 0x1e, ext[2] = 0x02, ext[3] = 0x80;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), ConstByteView(ext.data(), 16), {}, 0xff, {}, &c));
  CHECK(c.extended && c.revision == 0x14 && c.max_rate_khz == 810'000 && c.max_lanes == 2 && c.tps4 && !c.assr);
  ext[0] = 0x11;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), ConstByteView(ext.data(), 16), {}, 0xff, {}, &c) && !c.extended && c.revision == 0x12);
  // LTTPR: one bit per count; anything else is no repeater.
  Bytes lt = {0x14, 0x14, 0x20, 0, 2, 0, 0, 0};
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, ConstByteView(lt.data(), 8), 0xff, {}, &c));
  CHECK(c.lttpr_count == 3 && c.lttpr_max_lanes == 2 && c.lttpr_max_rate_khz == 540'000);
  lt[2] = 0x03;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, ConstByteView(lt.data(), 8), 0xff, {}, &c) && c.lttpr_count == 0);
  lt[2] = 0x01;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, ConstByteView(lt.data(), 8), 0xff, {}, &c) && c.lttpr_count == 8);
  lt[0] = 0;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, ConstByteView(lt.data(), 8), 0xff, {}, &c) && c.lttpr_count == 0);
  // eDP 1.4 table: entries in 200 kHz units of the bit rate, up to the first zero; MAX_LINK_RATE may then be 0.
  Bytes rates = {0xa4, 0x1f, 0x46, 0x34, 0x00, 0x00, 0x60, 0x54, 0, 0, 0, 0, 0, 0, 0, 0};   // 8100, 13382 (2.7G), then 0
  rates[2] = 0x2f, rates[3] = 0x34;   // 13359 -> not a standard rate
  rx[0x0e] = 0, rx[1] = 0;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 3, ConstByteView(rates.data(), 16), &c));
  CHECK(c.edp_rate_count == 2 && c.edp_rates_khz[0] == 162'000 && c.edp_rates_khz[1] == 13'359 * 20);
  // Rejected fields.
  CHECK(!parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 0xff, {}, &c));   // no rate, no table
  rx[1] = 0x0a, rx[2] = 0x03;
  CHECK(!parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 0xff, {}, &c));   // three lanes
  rx[2] = 0x04, rx[0] = 0;
  CHECK(!parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 0xff, {}, &c));   // revision 0
  CHECK(!parse_dp_sink_caps(ConstByteView(rx.data(), 8), {}, {}, 0xff, {}, &c));    // truncated
  // read_dp_sink_caps: the receiver field failing is fatal; the LTTPR block failing is not.
  FakeDriverTime t;
  FakeQcomDisplayDpLinkSink s(t);
  s.set_caps(0x14, 0x14, 2, false, true, false, false);
  s.fail_read.insert(0xf0000);
  CHECK(read_dp_sink_caps(s, false, &c) && c.lttpr_count == 0 && c.max_rate_khz == 540'000 && c.max_lanes == 2 && c.tps3);
  s.fail_read.insert(0);
  CHECK(!read_dp_sink_caps(s, false, &c));
}

// The DPCD blocks are device-supplied: every truncation of each block and every single-bit flip of all four must either be refused or
// give capabilities inside their documented ranges.
static bool caps_in_range(const DpSinkCaps& c) {
  bool ok = c.revision != 0 && (c.max_lanes == 1 || c.max_lanes == 2 || c.max_lanes == 4);
  ok &= c.max_rate_khz == 0 || c.max_rate_khz == 162'000 || c.max_rate_khz == 270'000 || c.max_rate_khz == 540'000 ||
        c.max_rate_khz == 810'000;
  ok &= c.edp_rate_count <= 8 && c.lttpr_count <= 8;
  ok &= c.max_rate_khz != 0 || c.edp_rate_count != 0;
  return ok;
}

static void test_caps_fuzz() {
  Bytes rx(16, 0);
  rx[0] = 0x14, rx[1] = 0x14, rx[2] = 0x84, rx[3] = 0x01, rx[0x0d] = 1, rx[0x0e] = 0x82;
  Bytes ext(16, 0);
  ext[0] = 0x14, ext[1] = 0x1e, ext[2] = 0x84, ext[3] = 0x80;
  Bytes lt = {0x14, 0x14, 0x80, 0, 4, 0, 0, 0};
  Bytes rates = {0xa4, 0x1f, 0x46, 0x34, 0x00, 0x00, 0x60, 0x54, 0x40, 0x65, 0, 0, 0, 0, 0, 0};
  DpSinkCaps c;
  CHECK(parse_dp_sink_caps(ConstByteView(rx.data(), 16), ConstByteView(ext.data(), 16), ConstByteView(lt.data(), 8), 3,
                           ConstByteView(rates.data(), 16), &c) && caps_in_range(c));
  // Truncations: a short receiver field is refused; a short optional block must not be read past its end.
  for (size_t n = 0; n < rx.size(); ++n) {
    CHECK(!parse_dp_sink_caps(ConstByteView(rx.data(), n), ConstByteView(ext.data(), 16), ConstByteView(lt.data(), 8), 3,
                              ConstByteView(rates.data(), 16), &c));
  }
  for (size_t n = 0; n < ext.size(); ++n) {
    if (parse_dp_sink_caps(ConstByteView(rx.data(), 16), ConstByteView(ext.data(), n), {}, 0xff, {}, &c)) CHECK(caps_in_range(c));
  }
  for (size_t n = 0; n < lt.size(); ++n) {
    if (parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, ConstByteView(lt.data(), n), 0xff, {}, &c)) CHECK(caps_in_range(c));
  }
  for (size_t n = 0; n < rates.size(); ++n) {
    if (parse_dp_sink_caps(ConstByteView(rx.data(), 16), {}, {}, 3, ConstByteView(rates.data(), n), &c)) CHECK(caps_in_range(c));
  }
  // Single-bit flips of every byte of every block.
  Bytes* blocks[4] = {&rx, &ext, &lt, &rates};
  for (Bytes* block : blocks) {
    for (size_t i = 0; i < block->size(); ++i) {
      for (uint32_t b = 0; b < 8; ++b) {
        (*block)[i] ^= static_cast<uint8_t>(1u << b);
        if (parse_dp_sink_caps(ConstByteView(rx.data(), 16), ConstByteView(ext.data(), 16), ConstByteView(lt.data(), 8), 3,
                               ConstByteView(rates.data(), 16), &c)) {
          CHECK(caps_in_range(c));
        }
        (*block)[i] ^= static_cast<uint8_t>(1u << b);
      }
    }
  }
}

static void test_rates_and_choice() {
  DpSinkCaps c;
  c.revision = 0x14, c.max_rate_khz = 540'000, c.max_lanes = 4;
  DpRateList l = dp_rate_list(c, 810'000);
  CHECK(l.count == 3 && l.rate_khz[2] == 540'000 && l.index[0] == DpRateList::kNoRateIndex);
  l = dp_rate_list(c, 270'000);
  CHECK(l.count == 2 && l.rate_khz[1] == 270'000);
  c.lttpr_count = 1, c.lttpr_max_rate_khz = 162'000, c.lttpr_max_lanes = 2;
  l = dp_rate_list(c, 810'000);
  CHECK(l.count == 1 && dp_max_lanes(c, 4) == 2);
  c.lttpr_count = 0;
  CHECK(dp_max_lanes(c, 1) == 1 && dp_max_lanes(c, 4) == 4);
  // eDP: standard entries only, ascending, with their table index.
  c.edp_rate_count = 4;
  c.edp_rates_khz[0] = 540'000, c.edp_rates_khz[1] = 216'000, c.edp_rates_khz[2] = 162'000, c.edp_rates_khz[3] = 810'000;
  l = dp_rate_list(c, 540'000);
  CHECK(l.count == 2 && l.rate_khz[0] == 162'000 && l.index[0] == 2 && l.rate_khz[1] == 540'000 && l.index[1] == 0);
  // Choice: the maximum, or the lowest rate (then fewest lanes) that carries the mode.
  c.edp_rate_count = 0;
  l = dp_rate_list(c, 810'000);
  DpLinkChoice ch;
  CHECK(choose_dp_link(l, 4, 148'500, 24, false, &ch) && ch.lanes == 4 && ch.rate_position == 2);
  CHECK(choose_dp_link(l, 4, 148'500, 24, true, &ch) && ch.rate_position == 0 && ch.lanes == 4);    // 445.5 MB/s: 4 x 162
  CHECK(choose_dp_link(l, 4, 74'250, 24, true, &ch) && ch.rate_position == 0 && ch.lanes == 2);
  CHECK(!choose_dp_link(l, 1, 594'000, 24, false, &ch));                   // 4K60 on one HBR2 lane
  CHECK(!choose_dp_link(DpRateList{}, 4, 148'500, 24, false, &ch));
  CHECK(!choose_dp_link(l, 3, 148'500, 24, false, &ch));
  CHECK(dp_link_carries(270'000, 4, 297'000, 24) && !dp_link_carries(270'000, 4, 400'000, 24));
  CHECK(dp_rate_code(810'000) == 0x1e && dp_rate_code(216'000) == 0);
}

static void test_wait_table() {
  FakeDriverTime t;
  FakeQcomDisplayDpLinkSink s(t);
  struct Src final : IDpTrainingSource {
    bool source_pattern(uint8_t) override { return true; }
    bool source_levels(uint8_t, uint8_t) override { return true; }
    bool sink_connected() override { return true; }
  } src;
  DpSinkCaps c;
  c.revision = 0x14, c.aux_rd_interval = 0;
  DpLinkTrainer a(s, src, t, c);
  CHECK(a.cr_wait_us(0) == 100 && a.eq_wait_us(0, 0) == 400 && a.cr_wait_us(2) == 100 && a.eq_wait_us(2, 0) == 400 && a.eq_wait_us(1, 3) == 12'000);
  CHECK(a.eq_wait_us(1, 0x83) == 12'000);   // only bits 6:0
  c.aux_rd_interval = 2;
  CHECK(a.cr_wait_us(0) == 100 && a.eq_wait_us(0, 0) == 8'000);   // DPCD 1.4: CR stays 100 us
  c.revision = 0x12;
  CHECK(a.cr_wait_us(0) == 8'000 && a.eq_wait_us(0, 0) == 8'000);
  c.aux_rd_interval = 0;
  CHECK(a.cr_wait_us(0) == 100);
  c.aux_rd_interval = 6;   // out of range values are used as read
  CHECK(a.eq_wait_us(0, 0) == 24'000);
}

static void test_bring_up_sequence() {
  Rig g;
  g.sink.link.clear_log();
  CHECK(g.up() == DpLinkError::None);
  CHECK(g.link.trained() && g.link.lanes() == 4 && g.link.rate_khz() == 810'000 && g.link.attempts() == 1);
  CHECK(g.log.in_order({"phy configure 4 810000 1", "phy on", "clock_set_rate dp@ae90000 ctrl_link 810000000", "clock_enable dp@ae90000 ctrl_link",
                        "clock_enable dp@ae90000 ctrl_link_iface"}));
  CHECK(g.ctrl_model.ahb.writes_to(r::kRegDpPhyCtrl) == (std::vector<uint64_t>{5, 0}));
  // MAINLINK_CTRL: clear RESET and ENABLE, set RESET, clear it, ENABLE | FB_BOUNDARY_SEL with flush mode 3 (controller 1.2).
  CHECK(g.sink.link.writes_to(r::kRegDpMainlinkCtrl) == (std::vector<uint64_t>{0, 2, 0, 1u | 3u << 23 | 1u << 25}));
  CHECK(g.sink.link.writes_to(r::kRegDpLogical2physicalLaneMapping) == (std::vector<uint64_t>{0xe4}));
  CHECK(g.sink.link.peek(r::kRegDpConfigurationCtrl) == (2u << 13 | 3u << 4 | 1u << 6 | 4 | 2 | 1));
  // DPCD: lane count with enhanced framing, the rate, downspread and 8b/10b; TPS1 with scrambling off; TPS4 (scrambled); pattern 0.
  CHECK(g.sink.writes_to(0x101) == (std::vector<Bytes>{{0x84}}));
  CHECK(g.sink.writes_to(0x100) == (std::vector<Bytes>{{0x1e}}));
  CHECK(g.sink.writes_to(0x107) == (std::vector<Bytes>{{0x10, 0x01}}));
  CHECK(g.sink.writes_to(0x102) == (std::vector<Bytes>{{0x21}, {0x07}, {0x00}}));
  CHECK(g.sink.writes_to(0x103) == (std::vector<Bytes>{{0, 0, 0, 0}}));
  CHECK(g.sink.writes_to(0x10a).empty() && g.sink.writes_to(0x115).empty() && g.sink.writes_to(0xf0003).empty());
  // Source: STATE_CTRL 0, TPS1, TPS4, then 0 after success.
  CHECK(g.sink.link.writes_to(r::kRegDpStateCtrl) == (std::vector<uint64_t>{0, 1, 8, 0}));
  CHECK(g.phy.levels.size() == 1 && g.phy.levels[0] == std::make_pair(uint8_t{0}, uint8_t{0}));
  CHECK(g.link.last_training().cr_reads == 1 && g.link.last_training().eq_reads == 1);
  // Flush mode 1 on a 1.0 controller; TPS3 and TPS2 choices; no downspread write of 0x10 without sink support.
  Rig h(false, r::kDpHwVersion10);
  h.sink.set_caps(0x12, 0x0a, 2, false, true, false, false);
  CHECK(h.up(74'250) == DpLinkError::None);
  CHECK(h.sink.link.writes_to(r::kRegDpMainlinkCtrl).back() == (1u | 1u << 23 | 1u << 25));
  CHECK(h.sink.writes_to(0x102) == (std::vector<Bytes>{{0x21}, {0x23}, {0x00}}));
  CHECK(h.sink.writes_to(0x107) == (std::vector<Bytes>{{0x00, 0x01}}) && h.sink.writes_to(0x101) == (std::vector<Bytes>{{0x02}}));
  CHECK(h.log.contains("phy configure 2 270000 0") && !h.link.needs_periph_flush());
  Rig k;
  k.sink.set_caps(0x12, 0x0a, 1, false, false, false, false);
  CHECK(k.up(74'250) == DpLinkError::None && k.sink.writes_to(0x102)[1] == Bytes{0x22});
}

static void test_adjustments() {
  Rig g;
  g.sink.targets[0].need_swing = 2, g.sink.targets[0].need_pre = 1;
  CHECK(g.up() == DpLinkError::None);
  const auto sets = g.sink.writes_to(0x103);
  CHECK(sets.size() == 2 && sets[0] == Bytes(4, 0x00) && sets[1] == Bytes(4, 2 | 1 << 3));
  CHECK(g.phy.levels == (std::vector<std::pair<uint8_t, uint8_t>>{{0, 0}, {2, 1}}));
  CHECK(g.link.last_training().cr_reads == 2 && g.link.last_training().eq_reads == 1);
  // Swing 3: MAX_SWING_REACHED; the requested pre-emphasis is cut to 3 - swing.
  Rig h;
  h.sink.targets[0].need_swing = 3, h.sink.targets[0].need_pre = 0;
  CHECK(h.up() == DpLinkError::None && h.sink.writes_to(0x103).back() == Bytes(4, 3 | 0x04));
  Rig k;
  k.sink.targets[0].need_swing = 0, k.sink.targets[0].need_pre = 3;
  CHECK(k.up() == DpLinkError::None && k.sink.writes_to(0x103).back() == Bytes(4, 3 << 3 | 0x20));
  // Waits: the CR wait (100 us, DPCD 1.4) before the first read, the EQ wait (interval 1: 4 ms) before the EQ read and after the end.
  Rig w;
  w.sink.set_caps(0x14, 0x1e, 4, true, true, true, true, 1);
  CHECK(w.up() == DpLinkError::None);
  uint64_t lane_set = 0, cr_read = 0, eq_set = 0, eq_read = 0, cleared = 0;
  for (const auto& a : w.sink.log) {
    if (a.write && a.address == 0x103 && lane_set == 0) lane_set = a.time_us;
    if (!a.write && a.address == 0x202 && cr_read == 0) cr_read = a.time_us;
    if (a.write && a.address == 0x102 && a.data[0] == 7) eq_set = a.time_us;
    if (!a.write && a.address == 0x202 && eq_set != 0 && eq_read == 0) eq_read = a.time_us;
    if (a.write && a.address == 0x102 && a.data[0] == 0) cleared = a.time_us;
  }
  CHECK(cr_read - lane_set == 100 && eq_read - eq_set == 4'000 && cleared == eq_read);
  CHECK(w.sink.link.writes_to(r::kRegDpStateCtrl).back() == 0);
}

static void test_cr_fallback_rates() {
  Rig g;
  g.sink.targets[0].cr_max_rate_khz = 270'000;   // only RBR and HBR recover the clock
  CHECK(g.up() == DpLinkError::None);
  CHECK(g.link.rate_khz() == 270'000 && g.link.lanes() == 4 && g.link.attempts() == 3);
  CHECK(g.sink.writes_to(0x100) == (std::vector<Bytes>{{0x1e}, {0x14}, {0x0a}}));
  // Four reads at one swing per failed attempt, then the 20 ms re-initialisation: main link off, PHY reconfigured, clocks off, PHY off, on.
  CHECK(g.phy.ons == 3 && g.phy.offs == 2);
  CHECK(g.log.in_order({"phy configure 4 810000 1", "phy configure 4 540000 1", "clock_disable dp@ae90000 ctrl_link", "phy off", "phy on",
                        "clock_set_rate dp@ae90000 ctrl_link 540000000", "phy configure 4 270000 1"}));
  CHECK(g.time.total_delay_us() >= 40'000);
  // A swing of 3 that still has no CR fails at once.
  Rig h;
  h.sink.targets[0].need_swing = 3, h.sink.targets[0].cr_max_rate_khz = 540'000;
  CHECK(h.up() == DpLinkError::None && h.link.rate_khz() == 540'000 && h.link.attempts() == 2);
}

static void test_cr_fallback_lanes() {
  // At RBR, half the lanes with CR: two lanes, back at the highest rate.
  Rig g;
  g.settings.source_max_rate_khz = 162'000;
  g.sink.targets[0].cr_lanes_max = 2;
  CHECK(g.up(74'250) == DpLinkError::None);
  CHECK(g.link.lanes() == 2 && g.link.rate_khz() == 162'000 && g.link.attempts() == 2);
  CHECK(g.sink.writes_to(0x101) == (std::vector<Bytes>{{0x84}, {0x82}}));
  CHECK(g.log.contains("phy configure 2 162000 1"));
  // Fewer than half: give up, everything off.
  Rig h;
  h.settings.source_max_rate_khz = 162'000;
  h.sink.targets[0].cr_lanes_max = 1;
  CHECK(h.up(74'250) == DpLinkError::Training);
  CHECK(!h.link.trained() && h.everything_off() && h.link.last_training().result == DpTrainResult::ClockRecoveryFailed && h.link.last_training().cr_lanes == 1);
  CHECK(h.sink.writes_to(0x102).back() == Bytes{0});
  // Four attempts and no more.
  Rig k;
  k.sink.targets[0].cr_max_rate_khz = 1;
  CHECK(k.up() == DpLinkError::Training && k.link.attempts() == 4 && k.everything_off());
  CHECK(k.sink.writes_to(0x100).size() == 4);
}

static void test_eq_fallback() {
  // EQ fails at 4 lanes with CR kept: two lanes at the highest rate.
  Rig g;
  g.sink.targets[0].eq_max_lanes = 2;
  CHECK(g.up() == DpLinkError::None);
  CHECK(g.link.lanes() == 2 && g.link.rate_khz() == 810'000 && g.link.attempts() == 2);
  // The failed attempt read the status 6 times and adjusted 5 times; the pattern went back to 0 before the re-initialisation.
  CHECK(g.sink.writes_to(0x103).size() == 1 + 5 + 1);
  const auto patterns = g.sink.writes_to(0x102);
  CHECK(patterns.size() == 6 && patterns[2] == Bytes{0});
  // EQ fails with CR lost: lower the rate.
  Rig h;
  h.sink.targets[0].cr_lost_on_eq_above_khz = 540'000;
  CHECK(h.up() == DpLinkError::None && h.link.rate_khz() == 540'000 && h.link.lanes() == 4);
  // EQ never: 4 -> 2 -> 1 lanes, then the failure at one lane.
  Rig k;
  k.sink.targets[0].eq_never = true;
  CHECK(k.up() == DpLinkError::Training && k.link.attempts() == 3 && k.link.last_training().result == DpTrainResult::ChannelEqFailed);
  CHECK(k.link.last_training().eq_reads == 6 && k.everything_off());
}

static void test_lttpr() {
  Rig g;
  g.sink.set_lttpr(2);
  g.sink.dpcd[0xf0020 + 0x50] = 2;   // repeater 2: EQ interval 8 ms
  CHECK(g.up() == DpLinkError::None);
  CHECK(g.sink.writes_to(0xf0003) == (std::vector<Bytes>{{0x55}, {0xaa}}));
  CHECK(g.sink.pattern_targets() == (std::vector<uint8_t>{2, 1, 0}));
  CHECK(g.sink.writes_to(0xf0010 + 0x50) == (std::vector<Bytes>{{0x21}, {0x07}, {0x00}}));
  CHECK(g.sink.writes_to(0xf0010) == (std::vector<Bytes>{{0x21}, {0x07}, {0x00}}));
  // Only the repeater next to the source moves the PHY.
  CHECK(g.phy.levels.size() == 1);
  uint64_t set = 0, read = 0;
  for (const auto& a : g.sink.log) {
    if (a.write && a.address == 0xf0060 && a.data[0] == 7) set = a.time_us;
    if (!a.write && a.address == 0xf0080 && set != 0 && read == 0) read = a.time_us;
  }
  CHECK(read - set == 8'000);
  // A repeater that does not train: transparent mode, the sink alone.
  Rig h;
  h.sink.set_lttpr(1);
  h.sink.targets[1].eq_never = true;
  CHECK(h.up() == DpLinkError::None && h.link.attempts() == 2 && h.link.lttpr_transparent());
  CHECK(h.sink.writes_to(0xf0003) == (std::vector<Bytes>{{0x55}, {0xaa}, {0x55}}));
  CHECK(h.sink.pattern_targets() == (std::vector<uint8_t>{1, 0}));
  // Downstream's policy: transparent, the sink only.
  Rig k;
  k.sink.set_lttpr(2);
  k.settings.lttpr = DpLttprPolicy::Transparent;
  CHECK(k.up() == DpLinkError::None && k.sink.writes_to(0xf0003) == (std::vector<Bytes>{{0x55}}) && k.sink.pattern_targets() == (std::vector<uint8_t>{0}));
  // Non-transparent refused: transparent again, the sink only.
  Rig m;
  m.sink.set_lttpr(1);
  m.sink.fail_write.insert(0xf0003);
  CHECK(m.up() == DpLinkError::Training && m.everything_off());
  // The repeater's limits cap the link.
  Rig n;
  n.sink.set_lttpr(1, 0x0a, 2);
  CHECK(n.up() == DpLinkError::None && n.link.rate_khz() == 270'000 && n.link.lanes() == 2);
}

static void test_failures() {
  Rig a;
  a.sink.pattern_never_ready = true;
  CHECK(a.up() == DpLinkError::Training && a.link.last_training().result == DpTrainResult::SourcePattern && a.everything_off());
  CHECK(a.sink.link.read_count(r::kRegDpMainlinkReady) == 11);   // checked at 0, 1, .. 10 ms
  Rig b;
  b.phy.refuse_levels = true;
  CHECK(b.up() == DpLinkError::Training && b.link.last_training().result == DpTrainResult::Levels && b.everything_off());
  Rig c;
  c.sink.on_status_read = [&c](uint8_t) { c.ctrl_model.hpd_state = 0; };
  CHECK(c.up() == DpLinkError::Disconnected && c.everything_off());
  Rig d;
  d.sink.fail_write.insert(0x102);
  CHECK(d.up() == DpLinkError::Training && d.link.last_training().result == DpTrainResult::Aux);
  Rig e;
  e.sink.fail_write.insert(0x101);
  CHECK(e.up() == DpLinkError::Training && e.everything_off());
  Rig f;
  f.resources.fail("clock_set_rate", "ctrl_link", ResourceStatus::Failed);
  CHECK(f.up() == DpLinkError::Clock && f.everything_off() && f.phy.offs == 1);
  Rig g;
  g.resources.fail("clock_enable", "ctrl_link_iface", ResourceStatus::Failed);
  CHECK(g.up() == DpLinkError::Clock && g.everything_off());
  Rig h;
  h.phy.refuse_power = true;
  CHECK(h.up() == DpLinkError::Phy && h.everything_off());
  Rig i;
  i.phy.refuse_configure = true;
  CHECK(i.up() == DpLinkError::Phy);
  Rig j;
  j.settings.lane_map[1] = 0;
  CHECK(j.up() == DpLinkError::BadArgument && j.everything_off());
  Rig k;
  CHECK(k.up(2'000'000) == DpLinkError::BadArgument && k.phy.configs.empty());
  Rig l;
  l.settings.source_lanes = 3;
  CHECK(l.up() == DpLinkError::BadArgument);
  // Operating point: voted when the OPP table gives a voltage; Unsupported is accepted, Failed is not.
  Rig m;
  m.settings.link_microvolts[3] = 800'000;
  CHECK(m.up() == DpLinkError::None && m.log.contains("set_operating_point dp@ae90000 810000000 800000"));
  Rig n;
  n.settings.link_microvolts[3] = 800'000;
  n.resources.fail("set_operating_point", "", ResourceStatus::Unsupported);
  CHECK(n.up() == DpLinkError::None);
  Rig o;
  o.settings.link_microvolts[3] = 800'000;
  o.resources.fail("set_operating_point", "", ResourceStatus::Failed);
  CHECK(o.up() == DpLinkError::Clock && o.everything_off());
}

static void test_edp() {
  Rig g(true);
  g.sink.set_caps(0x14, 0x00, 4, true, false, false, false);
  g.sink.dpcd[0x0d] = 1;
  g.sink.dpcd[0x700] = 3;
  const uint16_t table[3] = {8'100, 13'500, 27'000};   // 1.62, 2.7, 5.4 Gb/s
  for (int i = 0; i < 3; ++i) g.sink.dpcd[0x10 + 2 * i] = table[i] & 0xff, g.sink.dpcd[0x11 + 2 * i] = table[i] >> 8;
  g.ctrl_model.hpd_state = 0;   // eDP does not look at HPD
  g.sink.targets[0].cr_max_rate_khz = 270'000;
  CHECK(g.up() == DpLinkError::None && g.link.rate_khz() == 270'000);
  CHECK(g.sink.writes_to(0x115) == (std::vector<Bytes>{{2}, {1}}) && g.sink.writes_to(0x100).empty());
  CHECK(g.sink.writes_to(0x10a) == (std::vector<Bytes>{{1}, {1}}));
  CHECK((g.sink.link.peek(r::kRegDpConfigurationCtrl) & (1u << 10)) != 0);
}

static void test_stream() {
  Rig g;
  CHECK(g.link.stream_on(mode_1080p()) == DpLinkError::NotTrained);
  CHECK(g.up() == DpLinkError::None);
  g.sink.link.clear_log();
  DpMode m = mode_1080p();
  CHECK(g.link.stream_on(m) == DpLinkError::None && g.link.streaming());
  CHECK(g.resources.rate(g.device, "stream_pixel") == 148'500'000 && g.resources.enable_count(g.device, "stream_pixel") == 1);
  CHECK(g.sink.link.peek(r::kRegDpTotalHorVer) == (1125u << 16 | 2200));
  CHECK(g.sink.link.peek(r::kRegDpStartHorVerFromSync) == ((1125u - 1084) << 16 | (2200 - 2008)));
  CHECK(g.sink.link.peek(r::kRegDpHsyncVsyncWidthPolarity) == (5u << 16 | 44));
  CHECK(g.sink.link.peek(r::kRegDpActiveHorVer) == (1080u << 16 | 1920));
  CHECK(g.sink.link.peek(r::kRegDpMisc1Misc0) == (1u | 0u << 1 | 1u << 5));
  CHECK((g.sink.link.peek(r::kRegDpConfigurationCtrl) & 0x1b80) == (1u << 8));
  DpMvid mv;
  CHECK(compute_dp_mvid(810'000, 148'500, false, &mv) && g.sink.link.peek(r::kRegDpSoftwareMvid) == mv.mvid && g.sink.link.peek(r::kRegDpSoftwareNvid) == mv.nvid);
  DpTuInput in;
  in.link_rate_khz = 810'000, in.pixel_khz = 148'500, in.hactive = 1920, in.htotal = 2200, in.lanes = 4, in.bpp = 24;
  DpTuParams tu;
  CHECK(compute_dp_tu(in, &tu) && g.sink.link.peek(r::kRegDpTu) == tu.dp_tu() && g.sink.link.peek(r::kRegDpValidBoundary) == tu.valid_boundary() &&
        g.sink.link.peek(r::kRegDpValidBoundary2) == tu.valid_boundary_2());
  CHECK(g.sink.link.writes_to(r::kRegDpStateCtrl) == (std::vector<uint64_t>{0x80}) && g.ctrl.ready_for_video_count() == 1);
  CHECK(g.sink.link.writes_to(r::kMmssDpSdpCfg3).empty() && (g.p0.peek(r::kMmssDpIntfConfig) & 0x10) == 0);
  // Wide bus, negative sync, 10 bits, CEA colorimetry, PSR on a 1.0 controller (SDP flush 1 then 0).
  Rig h(false, r::kDpHwVersion10);
  CHECK(h.up() == DpLinkError::None);
  m.wide_bus = true, m.hsync_low = true, m.vsync_low = true, m.bpc = 10, m.colorimetry = DpColorimetry::CeaRgb, m.psr = true;
  CHECK(h.link.stream_on(m) == DpLinkError::None);
  CHECK(h.resources.rate(h.device, "stream_pixel") == 74'250'000 && (h.p0.peek(r::kMmssDpIntfConfig) & 0x10) != 0);
  CHECK(h.sink.link.peek(r::kRegDpTotalHorVer) == (1125u << 16 | 1100) && h.sink.link.peek(r::kRegDpActiveHorVer) == (1080u << 16 | 960));
  CHECK(h.sink.link.peek(r::kRegDpHsyncVsyncWidthPolarity) == (5u << 16 | 1u << 31 | 22 | 1u << 15));
  CHECK(h.sink.link.peek(r::kRegDpMisc1Misc0) == (1u | 4u << 1 | 2u << 5));
  CHECK((h.sink.link.peek(r::kRegDpConfigurationCtrl) & 0x1b80) == (2u << 8 | 1u << 7));
  CHECK(h.sink.link.writes_to(r::kMmssDpSdpCfg3) == (std::vector<uint64_t>{1, 0}));
  // 4:2:0: RGB_YUV 1, the stream clock and MVID halved.
  Rig k;
  CHECK(k.up() == DpLinkError::None);
  DpMode y = mode_1080p();
  y.encoding = DpPixelEncoding::Yuv420;
  CHECK(k.link.stream_on(y) == DpLinkError::None && k.resources.rate(k.device, "stream_pixel") == 74'250'000);
  CHECK((k.sink.link.peek(r::kRegDpConfigurationCtrl) & 0x1800) == 0x800);
  CHECK(compute_dp_mvid(810'000, 148'500, true, &mv) && k.sink.link.peek(r::kRegDpSoftwareMvid) == mv.mvid);
  // Rejected modes and a missing READY_FOR_VIDEO.
  Rig b;
  CHECK(b.up() == DpLinkError::None);
  DpMode bad = mode_1080p();
  bad.bpc = 12;
  CHECK(b.link.stream_on(bad) == DpLinkError::BadArgument);
  bad = mode_1080p();
  bad.encoding = DpPixelEncoding::Yuv422;
  CHECK(b.link.stream_on(bad) == DpLinkError::BadArgument);
  bad = mode_1080p();
  bad.hsync_start = 1900;
  CHECK(b.link.stream_on(bad) == DpLinkError::BadArgument);
  bad = mode_1080p();
  bad.pixel_khz = 1'500'000;
  CHECK(b.link.stream_on(bad) == DpLinkError::BadArgument);   // more than four HBR3 lanes carry
  b.sink.no_ready_for_video = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.link.stream_on(mode_1080p()) == DpLinkError::Timeout && !b.link.streaming());
  CHECK(b.time.now_us() - before >= 500'000);
}

static void test_timing_helper() {
  DpStreamTiming t;
  DpMode m = mode_1080p();
  CHECK(dp_stream_timing(m, &t) && t.active_hor_ver == (1080u << 16 | 1920));
  m.htotal = 0x10000;
  CHECK(!dp_stream_timing(m, &t));
  m = mode_1080p();
  m.vtotal = m.vdisplay;
  CHECK(!dp_stream_timing(m, &t));
  CHECK(!dp_stream_timing(mode_1080p(), nullptr));
}

static void test_idle_off_retrain() {
  Rig g;
  CHECK(g.up() == DpLinkError::None && g.link.stream_on(mode_1080p()) == DpLinkError::None);
  g.sink.link.clear_log();
  CHECK(g.link.push_idle() && g.sink.link.writes_to(r::kRegDpStateCtrl) == (std::vector<uint64_t>{0x100}) && g.ctrl.idle_pattern_count() == 1);
  // Link maintenance at the same configuration: PUSH_IDLE, levels 0, retrain, SEND_VIDEO.
  g.sink.link.clear_log();
  g.phy.levels.clear();
  CHECK(g.link.retrain() == DpLinkError::None && g.link.streaming());
  CHECK(g.sink.link.writes_to(r::kRegDpStateCtrl) == (std::vector<uint64_t>{0x100, 0, 1, 8, 0, 0x80}));
  CHECK(g.phy.levels.front() == std::make_pair(uint8_t{0}, uint8_t{0}) && g.sink.link.writes_to(r::kRegDpTu).empty());
  // Retrain that falls back: the stream registers are written again for the new rate.
  g.sink.targets[0].cr_max_rate_khz = 540'000;
  g.sink.link.clear_log();
  CHECK(g.link.retrain() == DpLinkError::None && g.link.rate_khz() == 540'000 && g.sink.link.writes_to(r::kRegDpTu).size() == 1);
  DpMvid mv;
  CHECK(compute_dp_mvid(540'000, 148'500, false, &mv) && g.sink.link.peek(r::kRegDpSoftwareNvid) == mv.nvid);
  // No idle pattern: push_idle reports it after 30 ms.
  g.sink.intr_status2 = nullptr;
  const uint64_t before = g.time.now_us();
  CHECK(!g.link.push_idle() && g.time.now_us() - before >= 30'000);
  g.link.link_off();
  CHECK(g.everything_off() && !g.link.trained() && g.sink.link.peek(r::kRegDpMainlinkCtrl) == 0);
  CHECK(g.resources.unbalanced == 0);
  CHECK(g.link.retrain() == DpLinkError::NotTrained);
}

int main() {
  test_caps();
  test_caps_fuzz();
  test_rates_and_choice();
  test_wait_table();
  test_bring_up_sequence();
  test_adjustments();
  test_cr_fallback_rates();
  test_cr_fallback_lanes();
  test_eq_fallback();
  test_lttpr();
  test_failures();
  test_edp();
  test_stream();
  test_timing_helper();
  test_idle_off_retrain();
  if (g_failed) { printf("QcomDisplayDpLinkTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayDpLinkTest: all passed\n");
  return 0;
}
