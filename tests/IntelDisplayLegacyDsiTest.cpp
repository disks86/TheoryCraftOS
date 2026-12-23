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

// The Valleyview/Cherryview MIPI DSI output (DisplayLegacy.md section 12.22): the link clock (dual link, overlap, burst ratio and its
// fuzzy rule), the DSI PLL search, LFSR codes and register values (worked out by hand from the document), the PLL enable/disable over
// the CCK model and a PLL that never locks, the D-PHY parameters (hand values, the clamps and the exit-zero minimum), every
// controller register of the prepare step, the generic FIFO (long and short packets, padding, reads, full FIFOs, special packets),
// the enable and disable sequences in the document's order (PLL, gate, prepare, FLISDSI, device ready, sequences, TURN_ON, port
// enable, backlight; SHUTDOWN, FIFO drain, unprepare, clear device ready, PLL off, reset and power off), the power-cycle wait, and
// the DSI output in the Valleyview mode set, including the takeover of a firmware-lit DSI pipe.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplayLegacyDsi.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "FakeIntelDisplayLegacyVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVlvModeSet.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

namespace {

DisplayMode panel() {
  DisplayMode m;
  m.clock_khz = 150000;
  m.hdisplay = 1200;
  m.hsync_start = 1300;
  m.hsync_end = 1310;
  m.htotal = 1350;
  m.vdisplay = 1920;
  m.vsync_start = 1930;
  m.vsync_end = 1932;
  m.vtotal = 1950;
  return m;
}

DsiConfig video_config() {
  DsiConfig c;
  c.ports = kDsiPortA;
  c.lanes = 4;
  c.format = DsiPixelFormat::Rgb888;
  c.video_mode = DsiVideoMode::NonBurstSyncPulse;
  c.escape_clock_sel = 0;
  c.eot_disabled = true;
  c.ths_prepare = 60;
  c.tclk_prepare = 50;
  c.ths_prepare_hszero = 200;
  c.tclk_prepare_clkzero = 300;
  c.tclk_trail = 50;
  c.ths_trail = 60;
  c.lp_rx_timeout = 0x1FFFFFF;   // 25 bits: masked to 24
  c.turnaround_timeout = 0x41;   // masked to 6 bits
  c.device_reset_timer = 0x1234;
  c.master_init_timer = 0x7D0;
  c.dbi_bw_timer = 0x820;
  c.panel_on_delay_ms = 5;
  c.panel_off_delay_ms = 7;
  c.power_cycle_delay_ms = 50;
  return c;
}

uint32_t mipi(uint8_t port, uint32_t offset) { return FakeDsiController::reg(port, offset); }

std::vector<uint64_t> writes_to(const Rig& rig, uint64_t offset) { return rig.mmio.writes_to(offset); }

void model_transconf(Rig& rig, uint8_t pipes) {
  for (uint8_t pipe = 0; pipe < pipes; ++pipe) {
    const uint32_t conf = rig.io.address(reg::kTransconf, pipe);
    rig.mmio.define(conf).on_write([&rig, conf](uint64_t v) {
      const uint64_t state = (v & 0x80000000u) ? 0x40000000u : 0u;
      rig.mmio.poke(conf, (v & ~uint64_t{0x40000000u}) | state);
    });
    const uint32_t frame = rig.io.address(reg::kPipeFrmcountG4x, pipe);
    rig.mmio.define(frame).on_read([&rig, conf](uint64_t v) -> uint64_t { return (rig.mmio.peek(conf) & 0x80000000u) ? v + 1 : v; });
  }
}

class CountingBacklight final : public IDsiPanelBacklight {
 public:
  explicit CountingBacklight(std::vector<std::string>& events) : events_(events) {}
  DisplayStatus on() override {
    events_.push_back("bl on");
    return DisplayStatus::Ok;
  }
  DisplayStatus off() override {
    events_.push_back("bl off");
    return DisplayStatus::Ok;
  }

 private:
  std::vector<std::string>& events_;
};

class Recorder final : public IModeSetEncoder {
 public:
  explicit Recorder(IModeSetEncoder& inner) : inner_(inner) {}
  uint32_t outputs() const override { return inner_.outputs(); }
  PllOutput pll_output() const override { return inner_.pll_output(); }
  DisplayStatus pre_pll_enable(const EncoderContext& c) override { return names.push_back("pre_pll_enable"), inner_.pre_pll_enable(c); }
  DisplayStatus pre_enable(const EncoderContext& c) override { return names.push_back("pre_enable"), inner_.pre_enable(c); }
  DisplayStatus enable(const EncoderContext& c) override { return names.push_back("enable"), inner_.enable(c); }
  DisplayStatus disable(const EncoderContext& c) override { return names.push_back("disable"), inner_.disable(c); }
  DisplayStatus post_disable(const EncoderContext& c) override { return names.push_back("post_disable"), inner_.post_disable(c); }
  DisplayStatus post_pll_disable(const EncoderContext& c) override { return names.push_back("post_pll_disable"), inner_.post_pll_disable(c); }
  std::vector<std::string> names;

 private:
  IModeSetEncoder& inner_;
};

// A sequence block of version 3 with one panel entry (ID 0): each listed sequence is one send-packet element (LP, DCS short write
// without parameter: opcode 1, size 5, flags, type 0x05, length 1, the DCS byte), then the end byte.
std::vector<uint8_t> sequences_v3(const std::vector<std::pair<uint8_t, uint8_t>>& list) {
  std::vector<uint8_t> entry;
  for (const auto& s : list) {
    const std::vector<uint8_t> elements = {1, 5, 0x00, 0x05, 1, 0, s.second, 0};
    entry.push_back(s.first);
    entry.push_back(static_cast<uint8_t>(elements.size()));
    entry.push_back(0);
    entry.push_back(0);
    entry.push_back(0);
    entry.insert(entry.end(), elements.begin(), elements.end());
  }
  entry.push_back(0);
  std::vector<uint8_t> block = {3, 0, 0, 0, 0, 0, static_cast<uint8_t>(entry.size()), 0, 0, 0};
  block.insert(block.end(), entry.begin(), entry.end());
  block[1] = static_cast<uint8_t>(block.size() - 5);
  return block;
}

}  // namespace

// ---- Clocks

static void test_link_clock() {
  DsiLinkClockInput in;
  in.mode = panel();
  in.lanes = 4;
  DsiClockCheck why = DsiClockCheck::Ok;
  Optional<DsiLinkClock> c = dsi_link_clock(in, &why);
  CHECK(c.has_value() && c->pclk_khz == 150000 && c->burst_ratio == 100 && c->bit_rate_khz == 900000);
  // Front/back dual link: half the clock plus ceil(vtotal * overlap * 60 / 1000) = ceil(1950 * 2 * 60 / 1000) = 234.
  in.mode.clock_khz = 300000;
  in.dual_link = DsiDualLink::FrontBack;
  in.pixel_overlap = 2;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->pclk_khz == 150234);
  in.dual_link = DsiDualLink::PixelAlternate;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->pclk_khz == 150000);
  // Burst: ratio ceil(1000000 * 100 / 900000) = 112, pclk ceil(150000 * 112 / 100) = 168000.
  in.mode.clock_khz = 150000;
  in.dual_link = DsiDualLink::None;
  in.video_mode = DsiVideoMode::Burst;
  in.target_burst_khz = 1000000;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->burst_ratio == 112 && c->pclk_khz == 168000 && c->bit_rate_khz == 1008000);
  // A target just below the bit rate (within the fuzzy check) is the bit rate; further below is refused.
  in.target_burst_khz = 890000;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->burst_ratio == 100 && c->pclk_khz == 150000);
  in.target_burst_khz = 800000;
  CHECK(!dsi_link_clock(in, &why) && why == DsiClockCheck::BurstBelowBitRate);
  // Command mode ignores the burst target.
  in.command_mode = true;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->burst_ratio == 100);
  in.command_mode = false;
  in.video_mode = DsiVideoMode::NonBurstSyncEvents;
  in.format = DsiPixelFormat::Rgb666Packed;
  c = dsi_link_clock(in);
  CHECK(c.has_value() && c->bit_rate_khz == 150000u * 18 / 4);
  in.lanes = 0;
  CHECK(!dsi_link_clock(in, &why) && why == DsiClockCheck::BadLanes);
  in.lanes = 4;
  in.format = static_cast<DsiPixelFormat>(7);
  CHECK(!dsi_link_clock(in, &why) && why == DsiClockCheck::BadFormat);
  in.format = DsiPixelFormat::Rgb888;
  in.mode.clock_khz = 0;
  CHECK(!dsi_link_clock(in, &why) && why == DsiClockCheck::ClockZero);
}

static void test_pll() {
  // The LFSR table: first and last entries, an inner one, the ends outside, and every code distinct (so the readback is exact).
  CHECK(dsi_pll_lfsr(62) == 426 && dsi_pll_lfsr(72) == 486 && dsi_pll_lfsr(83) == 282 && dsi_pll_lfsr(100) == 506);
  CHECK(dsi_pll_lfsr(61) == 0 && dsi_pll_lfsr(101) == 0 && dsi_pll_lfsr(0) == 0);
  for (uint32_t m = 62; m <= 100; ++m) CHECK(dsi_pll_m_from_lfsr(dsi_pll_lfsr(m)) == m);
  CHECK(dsi_pll_m_from_lfsr(1) == 0);

  // Valleyview: target 150000 * 24 / 4 = 900000 = 72 * 25000 / 2: exact at M 72, P 2.
  DsiClockCheck why = DsiClockCheck::Ok;
  Optional<DsiPllPlan> p = plan_dsi_pll(Platform::Valleyview, 150000, DsiPixelFormat::Rgb888, 4, kDsiPortA, false, &why);
  CHECK(p.has_value() && p->dividers.m == 72 && p->dividers.p == 2 && p->dividers.n == 1 && p->dividers.dsi_clock_khz == 900000);
  if (p.has_value()) {
    CHECK(p->control == (0x80000000u | 0x20000u | 0x100u));
    CHECK(p->divider == 486u);
    CHECK(p->port_clock_khz == 150000 && p->pipe_clock_khz == 150000);
  }
  // Cherryview: 25000 * M / P, N 4 (log2 2 in bits 17:16); both ports, dual link: the pipe clock doubles.
  p = plan_dsi_pll(Platform::Cherryview, 150000, DsiPixelFormat::Rgb888, 4, kDsiPortA | kDsiPortC, true);
  CHECK(p.has_value() && p->dividers.m == 72 && p->dividers.p == 2 && p->dividers.n == 4);
  if (p.has_value()) {
    CHECK(p->control == (0x80000000u | 0x20000u | 0x100u | 0x80u) && p->divider == (0x20000u | 486u) && p->pipe_clock_khz == 300000);
  }
  // Not exact: target 65000 * 24 / 3 = 520000; best M 83, P 4 (518750, error 1250); pclk round(518750 * 3 / 24) = 64844.
  p = plan_dsi_pll(Platform::Valleyview, 65000, DsiPixelFormat::Rgb888, 3, kDsiPortC, false);
  CHECK(p.has_value() && p->dividers.m == 83 && p->dividers.p == 4 && p->dividers.dsi_clock_khz == 518750 && p->port_clock_khz == 64844);
  if (p.has_value()) CHECK(p->control == (0x80000000u | 0x80000u | 0x80u) && p->divider == 282u);
  // The readback inverts it.
  if (p.has_value()) {
    const Optional<DsiPllDividers> back = decode_dsi_pll(Platform::Valleyview, p->control, p->divider);
    CHECK(back.has_value() && back->m == 83 && back->p == 4 && back->n == 1 && back->dsi_clock_khz == 518750);
    CHECK(!decode_dsi_pll(Platform::Valleyview, p->control | 0x40000u, p->divider));          // two P bits
    CHECK(!decode_dsi_pll(Platform::Valleyview, p->control, (p->divider & ~0x1FFu) | 1u));  // not an LFSR code
    CHECK(!decode_dsi_pll(Platform::Cherryview, p->control, p->divider));                    // N 1 on Cherryview
    CHECK(!decode_dsi_pll(Platform::Haswell, p->control, p->divider));
  }
  // The DSI clock range of step 1.
  CHECK(!plan_dsi_pll(Platform::Valleyview, 40000, DsiPixelFormat::Rgb888, 4, kDsiPortA, false, &why) && why == DsiClockCheck::DsiClockOutOfRange);
  CHECK(!plan_dsi_pll(Platform::Valleyview, 200000, DsiPixelFormat::Rgb888, 4, kDsiPortA, false, &why) && why == DsiClockCheck::DsiClockOutOfRange);
  CHECK(!plan_dsi_pll(Platform::Haswell, 150000, DsiPixelFormat::Rgb888, 4, kDsiPortA, false, &why) && why == DsiClockCheck::WrongPlatform);
  CHECK(!plan_dsi_pll(Platform::Valleyview, 150000, DsiPixelFormat::Rgb888, 5, kDsiPortA, false, &why) && why == DsiClockCheck::BadLanes);
  CHECK(!plan_dsi_pll(Platform::Valleyview, 150000, DsiPixelFormat::Rgb888, 4, 0, false, &why));
  CHECK(dsi_pixel_clock_from_dsi_clock(900000, DsiPixelFormat::Rgb565, 4) == 225000);
}

static void test_pll_sequence() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  const Optional<DsiPllPlan> p = plan_dsi_pll(Platform::Valleyview, 150000, DsiPixelFormat::Rgb888, 4, kDsiPortA, false);
  CHECK(p.has_value());
  if (!p.has_value()) return;
  DsiPll pll(rig.io);
  CHECK(pll.enable(*p) == DisplayStatus::Ok);
  // Control 0, the divider, the control without the VCO, then with it.
  std::vector<std::pair<uint32_t, uint32_t>> cck;
  for (const auto& r : rig.boxes.iosf_requests())
    if (r.port == 0x14 && r.opcode == 0x07) cck.push_back({r.address, r.data});
  CHECK((cck == std::vector<std::pair<uint32_t, uint32_t>>{{0x48, 0}, {0x4C, 486}, {0x48, p->control & ~0x80000000u}, {0x48, p->control}}));
  uint32_t control = 0, divider = 0;
  CHECK(pll.read(&control, &divider) == DisplayStatus::Ok && (control & 1u) && divider == 486u);
  CHECK(pll.disable() == DisplayStatus::Ok);
  const uint32_t off = rig.boxes.iosf(0x14, 0x48);
  CHECK((off & 0x80000000u) == 0 && (off & 0x40000000u) != 0);
  // A PLL that never locks: Timeout after the 20 ms of polls.
  ctl.pll_never_locks = true;
  const uint64_t before = rig.time.now_us();
  CHECK(pll.enable(*p) == DisplayStatus::Timeout);
  CHECK(rig.time.now_us() - before >= DsiPll::kLockTimeoutUs);
  // Without a sideband, or on another platform.
  Rig bare(Platform::Valleyview, Pch::None, true, false, false);
  CHECK(DsiPll(bare.io).enable(*p) == DisplayStatus::NoSideband);
  Rig hsw(Platform::Haswell, Pch::LynxPointH);
  CHECK(DsiPll(hsw.io).disable() == DisplayStatus::WrongPlatform);
  // A sideband that stays busy.
  rig.boxes.hold_iosf_busy(true);
  CHECK(pll.disable() == DisplayStatus::SidebandFailed);
  rig.boxes.hold_iosf_busy(false);
}

// ---- D-PHY and the plan

static void test_dphy_and_plan() {
  DsiConfig c = video_config();
  Optional<DsiDphy> d = dsi_dphy(c, 900000);
  CHECK(d.has_value());
  if (d.has_value()) {
    CHECK(d->prepare == 27 && d->exit_zero == 63 && d->clk_zero == 108 && d->trail == 27 && d->lp_byte_clk == 6);
    CHECK(d->dphy_param == 0x3F1B6C1Bu);
    CHECK(d->high_low_switch == 50 && d->clk_lane_switch == ((60u << 16) | 22u));
  }
  // The clamps: prepare 0x3F, clk zero 0xFF, trail 0x1F.
  DsiConfig big = c;
  big.ths_prepare = 200;
  big.ths_prepare_hszero = 1000;
  big.tclk_prepare_clkzero = 2000;
  big.ths_trail = 200;
  d = dsi_dphy(big, 900000);
  CHECK(d.has_value() && d->prepare == 0x3F && d->exit_zero == 0x3F && d->clk_zero == 0xFF && d->trail == 0x1F);
  // The exit-zero minimum: 0 computed, below 55 * 300000 / 1000000 = 16 with a remainder: plus 1.
  DsiConfig small = c;
  small.ths_prepare_hszero = 60;
  d = dsi_dphy(small, 300000);
  CHECK(d.has_value() && d->exit_zero == 1);
  // Two lanes: extra byte count 2; three lanes: 4.
  DsiConfig two = c;
  two.lanes = 2;
  const Optional<DsiDphy> d2 = dsi_dphy(two, 900000);
  two.lanes = 3;
  const Optional<DsiDphy> d3 = dsi_dphy(two, 900000);
  CHECK(d2.has_value() && d3.has_value() && d2->high_low_switch == 49 && d3->high_low_switch == 51);
  c.escape_clock_sel = 3;
  CHECK(!dsi_dphy(c, 900000));
  CHECK(!dsi_dphy(video_config(), 0));
  // Escape clock 2 (200 ns): lp_byte_clk ceil(200 * 900000 / 8000000) = 23.
  c.escape_clock_sel = 2;
  d = dsi_dphy(c, 900000);
  CHECK(d.has_value() && d->lp_byte_clk == 23);

  const Chip vlv = make_chip(Platform::Valleyview, Pch::None, true);
  DsiPlanCheck why = DsiPlanCheck::Ok;
  const Optional<DsiPlan> plan = plan_dsi(vlv, video_config(), panel(), 0, &why);
  CHECK(plan.has_value() && why == DsiPlanCheck::Ok);
  if (plan.has_value()) {
    const DsiPortRegisters& r = plan->port;
    CHECK(r.dpi_resolution == ((1920u << 16) | 1200u));
    CHECK(r.hactive == 900 && r.hfp == 75 && r.hsync == 8 && r.hbp == 30);
    CHECK(r.vfp == 10 && r.vsync == 2 && r.vbp == 18);
    CHECK(r.func_prg == 0x204u);
    CHECK(r.hs_tx_timeout == 1974376u);
    CHECK(r.init_count_first == 2000 && r.eot_disable == 1u && r.video_mode_format == 0x15u);
    CHECK(plan->pipe_mode.clock_khz == 150000 && plan->pipe_bpc == 8 && plan->pll.divider == 486u);
  }
  // Burst mode: the timeout is one line; the video format carries the burst code and BTA disable.
  DsiConfig burst = video_config();
  burst.video_mode = DsiVideoMode::Burst;
  burst.target_burst_khz = 900000;
  burst.bta_disabled = true;
  const Optional<DsiPlan> bp = plan_dsi(vlv, burst, panel(), 0);
  CHECK(bp.has_value() && bp->port.hs_tx_timeout == dsi_txbyteclkhs(1350, 24, 4, 100) + 1 && bp->port.video_mode_format == (0x8u | 0x4u | 0x10u | 3u));
  // Command mode: channel 0 and 8-bit data width, no video format.
  DsiConfig cmd = video_config();
  cmd.command_mode = true;
  const Optional<DsiPlan> cp = plan_dsi(vlv, cmd, panel(), 0);
  CHECK(cp.has_value() && cp->port.func_prg == (4u | 0x6000u) && cp->port.video_mode_format == 0);
  // Dual link front/back: the per-link horizontal values (hactive 600 + overlap 4).
  DsiConfig dual = video_config();
  dual.ports = kDsiPortA | kDsiPortC;
  dual.dual_link = DsiDualLink::FrontBack;
  dual.pixel_overlap = 4;
  DisplayMode wide = panel();
  wide.clock_khz = 300000;
  const Optional<DsiPlan> dp = plan_dsi(vlv, dual, wide, 1);
  CHECK(dp.has_value() && (dp->port.dpi_resolution & 0xFFFF) == 604 && dp->port.hfp == dsi_txbyteclkhs(50, 24, 4, 100) && dp->pipe_mode.clock_khz == dp->pll.pipe_clock_khz);
  // RGB666 runs the pipe at 6 bpc.
  DsiConfig six = video_config();
  six.format = DsiPixelFormat::Rgb666Packed;
  const Optional<DsiPlan> sp = plan_dsi(vlv, six, panel(), 0);
  CHECK(sp.has_value() && sp->pipe_bpc == 6 && (sp->port.func_prg & 0x780u) == 0x100u);
  // Refusals.
  CHECK(!plan_dsi(vlv, video_config(), panel(), 1, &why) && why == DsiPlanCheck::BadPipe);   // port A on pipe B
  DsiConfig portc = video_config();
  portc.ports = kDsiPortC;
  CHECK(!plan_dsi(vlv, portc, panel(), 0, &why) && why == DsiPlanCheck::BadPipe);
  CHECK(plan_dsi(vlv, portc, panel(), 1).has_value());
  CHECK(!plan_dsi(vlv, dual, wide, 2, &why) && why == DsiPlanCheck::BadPipe);
  DsiConfig mismatch = video_config();
  mismatch.dual_link = DsiDualLink::FrontBack;   // dual link with one port
  CHECK(!plan_dsi(vlv, mismatch, panel(), 0, &why) && why == DsiPlanCheck::BadPipe);
  DisplayMode broken = panel();
  broken.hsync_start = 1100;
  CHECK(!plan_dsi(vlv, video_config(), broken, 0, &why) && why == DsiPlanCheck::ModeInvalid);
  DisplayMode slow = panel();
  slow.clock_khz = 40000;
  CHECK(!plan_dsi(vlv, video_config(), slow, 0, &why) && why == DsiPlanCheck::ClockRefused);
  CHECK(!plan_dsi(make_chip(Platform::Haswell, Pch::LynxPointH), video_config(), panel(), 0, &why) && why == DsiPlanCheck::WrongPlatform);
  CHECK(std::string(dsi_plan_check_name(DsiPlanCheck::ClockRefused)) == "clock refused");
}

// ---- The FIFO

static void test_fifo() {
  Rig rig(Platform::Cherryview, Pch::None, true);
  FakeDsiController ctl(rig);
  DsiPacketFifo fifo(rig.io);
  const uint8_t payload[5] = {0x2C, 1, 2, 3, 4};
  CHECK(fifo.send(1, DsiTransfer::HighSpeed, dsi_type::kDcsLongWrite, 2, ConstByteView(payload, 5)) == DisplayStatus::Ok);
  CHECK(ctl.packets.size() == 1);
  if (ctl.packets.size() == 1) {
    const DsiPacketRecord& p = ctl.packets[0];
    CHECK(p.port == 1 && p.hs && p.type() == 0x39 && p.channel() == 2 && p.header[1] == 5 && p.header[2] == 0);
    CHECK((p.payload == std::vector<uint8_t>{0x2C, 1, 2, 3, 4}));
  }
  // The second word carries one byte, zero-padded.
  CHECK((writes_to(rig, mipi(1, 0xB068)) == std::vector<uint64_t>{0x0302012Cu, 0x04u}));
  const uint8_t two[2] = {0xB0, 0x04};
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kGenericShortWrite2, 0, ConstByteView(two, 2)) == DisplayStatus::Ok);
  CHECK(writes_to(rig, mipi(0, 0xB06C)).back() == 0x0004B023u);
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kGenericShortWrite0, 0, {}) == DisplayStatus::Ok);
  CHECK(writes_to(rig, mipi(0, 0xB06C)).back() == 0x03u);
  // Refusals: a short type with three bytes, port 2, channel 4.
  const uint8_t three[3] = {1, 2, 3};
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kDcsShortWrite1, 0, ConstByteView(three, 3)) == DisplayStatus::InvalidArgument);
  CHECK(fifo.send(2, DsiTransfer::LowPower, dsi_type::kDcsShortWrite0, 0, {}) == DisplayStatus::InvalidArgument);
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kDcsShortWrite0, 4, {}) == DisplayStatus::InvalidArgument);
  // A read: GEN_READ_DATA_AVAIL cleared first, the request, then the reply.
  ctl.control_display = 0x24;
  uint8_t reply = 0;
  const uint8_t get = 0x54;
  CHECK(fifo.read(0, DsiTransfer::LowPower, dsi_type::kDcsRead, 0, ConstByteView(&get, 1), ByteView(&reply, 1)) == DisplayStatus::Ok && reply == 0x24);
  CHECK(fifo.read(0, DsiTransfer::LowPower, dsi_type::kDcsLongWrite, 0, {}, ByteView(&reply, 1)) == DisplayStatus::InvalidArgument);
  ctl.read_never_answers = true;
  CHECK(fifo.read(0, DsiTransfer::LowPower, dsi_type::kDcsRead, 0, ConstByteView(&get, 1), ByteView(&reply, 1)) == DisplayStatus::Timeout);
  ctl.read_never_answers = false;
  // Special packets: LP sets DPI_LP_MODE, HS clears it.
  CHECK(fifo.special_packet(0, dsi::kTurnOn, DsiTransfer::LowPower) == DisplayStatus::Ok);
  CHECK(writes_to(rig, mipi(0, 0xB048)).back() == (dsi::kTurnOn | dsi::kDpiLpMode));
  CHECK(fifo.special_packet(1, dsi::kShutdown | dsi::kDpiLpMode, DsiTransfer::HighSpeed) == DisplayStatus::Ok);
  CHECK(writes_to(rig, mipi(1, 0xB048)).back() == dsi::kShutdown);
  CHECK(fifo.special_packet(3, dsi::kTurnOn, DsiTransfer::LowPower) == DisplayStatus::InvalidArgument);
  ctl.special_stuck = true;
  CHECK(fifo.special_packet(0, dsi::kTurnOn, DsiTransfer::LowPower) == DisplayStatus::Timeout);
  ctl.special_stuck = false;
  // Full FIFOs: no header goes out; the empty wait times out.
  CHECK(fifo.wait_empty(0) == DisplayStatus::Ok);
  ctl.fifo_stuck_full = true;
  const size_t headers = writes_to(rig, mipi(0, 0xB06C)).size();
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kGenericShortWrite0, 0, {}) == DisplayStatus::Timeout);
  CHECK(fifo.send(0, DsiTransfer::LowPower, dsi_type::kGenericLongWrite, 0, ConstByteView(payload, 5)) == DisplayStatus::Timeout);
  CHECK(writes_to(rig, mipi(0, 0xB06C)).size() == headers);
  CHECK(fifo.wait_empty(0) == DisplayStatus::Timeout);
  CHECK(fifo.wait_empty(2) == DisplayStatus::InvalidArgument);
}

// ---- The output

static void test_output_sequences() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  const Optional<DsiPlan> plan = plan_dsi(rig.chip, video_config(), panel(), 0);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  const std::vector<uint8_t> block = sequences_v3({{2, 0x11}, {3, 0x29}, {4, 0x28}});
  DsiSequences sequences;
  CHECK(DsiSequences::parse(ConstByteView(block.data(), block.size()), 0, &sequences) == DsiSequencesStatus::Ok);
  DsiSequenceSetup seq_setup;
  seq_setup.ports = kDsiPortA;
  seq_setup.board = DsiBoardControl::Soc;
  FakeMemorySpace nc(4096);
  seq_setup.gpio.valleyview_north = &nc;
  DsiSequenceRunner runner(rig.io, sequences, seq_setup);
  std::vector<std::string>& events = ctl.events;
  CountingBacklight backlight(events);
  DsiOutputSetup setup;
  setup.sequences = &runner;
  setup.backlight = &backlight;
  IntelDisplayLegacyDsi output(rig.io, *plan, setup);
  CHECK(output.outputs() == kOutputDsiA && output.pll_output() == PllOutput::Dsi);

  EncoderContext context;
  context.pipe = 0;
  const uint64_t start = rig.time.now_us();
  CHECK(output.pre_enable(context) == DisplayStatus::Ok && output.panel_on());
  // The power cycle delay ran from construction.
  CHECK(rig.time.now_us() - start >= 50000);
  // The PLL locked, the DPO gate is disabled.
  CHECK((rig.boxes.iosf(0x14, 0x48) & 0x80000001u) == 0x80000001u);
  CHECK((rig.mmio.peek(0x186200) & reg::kDpounitClockGateDisable) != 0);
  // Every prepared register.
  CHECK(rig.mmio.peek(mipi(0, 0xB080)) == plan->dphy.dphy_param && rig.mmio.peek(mipi(0, 0xB020)) == plan->port.dpi_resolution);
  CHECK(rig.mmio.peek(mipi(0, 0xB034)) == 900 && rig.mmio.peek(mipi(0, 0xB030)) == 75 && rig.mmio.peek(mipi(0, 0xB028)) == 8 &&
        rig.mmio.peek(mipi(0, 0xB02C)) == 30);
  CHECK(rig.mmio.peek(mipi(0, 0xB040)) == 10 && rig.mmio.peek(mipi(0, 0xB038)) == 2 && rig.mmio.peek(mipi(0, 0xB03C)) == 18);
  CHECK(rig.mmio.peek(mipi(0, 0xB00C)) == 0x204u && rig.mmio.peek(mipi(0, 0xB010)) == 1974376u);
  CHECK(rig.mmio.peek(mipi(0, 0xB014)) == 0xFFFFFFu && rig.mmio.peek(mipi(0, 0xB018)) == 0x01u && rig.mmio.peek(mipi(0, 0xB01C)) == 0x1234u);
  CHECK((writes_to(rig, mipi(0, 0xB050)) == std::vector<uint64_t>{2000, 0x7D0}));
  CHECK(rig.mmio.peek(mipi(0, 0xB05C)) == 1u && rig.mmio.peek(mipi(0, 0xB044)) == plan->dphy.high_low_switch);
  CHECK(rig.mmio.peek(mipi(0, 0xB060)) == plan->dphy.lp_byte_clk && rig.mmio.peek(mipi(0, 0xB084)) == 0x820u &&
        rig.mmio.peek(mipi(0, 0xB088)) == plan->dphy.clk_lane_switch);
  CHECK(rig.mmio.peek(mipi(0, 0xB058)) == 0x15u && rig.mmio.peek(mipi(0, 0xB008)) == 0xFFFFFFFFu);
  CHECK((rig.mmio.peek(mipi(0, 0xB104)) & 0x78u) == 0x18u);   // escape divider 1, read priority high
  // FLISDSI: compensation, then the band gap reset.
  std::vector<std::pair<uint32_t, uint32_t>> flis;
  for (const auto& r : rig.boxes.iosf_requests())
    if (r.port == 0x1B) flis.push_back({r.address, r.data});
  CHECK((flis == std::vector<std::pair<uint32_t, uint32_t>>{{0x04, 4}, {0x08, 1}, {0x0F, 5}, {0x0F, 0x25}, {0x0F, 0}, {0x08, 0}}));
  // Device ready: ULPS enter, exit, ready; the PHY latch held; the port on with DPI_ENABLE (RGB888: no dithering).
  CHECK((writes_to(rig, mipi(0, 0xB000)) == std::vector<uint64_t>{4, 2, 1}));
  const uint32_t ctrl = static_cast<uint32_t>(rig.mmio.peek(0x1E1190));
  CHECK((ctrl & 0x80000000u) && (ctrl & 0x10000u) && !(ctrl & 0x2000000u) && (ctrl & 0xFu) == 0);
  // Init OTP before TURN_ON (LP), the display-on packet after it, then the backlight.
  CHECK((events == std::vector<std::string>{"pkt 5", "spl 2", "pkt 5", "bl on"}));
  CHECK(ctl.packets.size() == 2 && ctl.packets[0].header[1] == 0x11 && ctl.packets[1].header[1] == 0x29 && !ctl.packets[0].hs);
  CHECK(writes_to(rig, mipi(0, 0xB048)).back() == (dsi::kTurnOn | dsi::kDpiLpMode));
  // The board GPIOs (SoC on Valleyview): panel enable NC pin 11 (pad 15) set at power-on.
  CHECK((nc.get32(15 * 16 + 8) & 1u) == 1u);

  // Disable: the backlight off and SHUTDOWN before the pipe stops; then the drain, the port off, unprepare, clear ready, PLL off.
  events.clear();
  rig.mmio.clear_log();
  CHECK(output.disable(context) == DisplayStatus::Ok);
  CHECK((events == std::vector<std::string>{"bl off", "spl 1"}));
  CHECK(writes_to(rig, mipi(0, 0xB048)).back() == (dsi::kShutdown | dsi::kDpiLpMode));
  rig.mmio.poke_bits(0x1E1190, 0x20000u);   // AFE_LATCHOUT still set: the wait times out (port A only)
  CHECK(output.post_disable(context) == DisplayStatus::Timeout);
  CHECK((events == std::vector<std::string>{"bl off", "spl 1", "pkt 5"}));   // the display-off sequence
  CHECK((writes_to(rig, mipi(0, 0xB000)) == std::vector<uint64_t>{0, 1, 5, 3, 5, 0}));
  CHECK(rig.mmio.peek(mipi(0, 0xB05C)) == dsi::kClockstop && rig.mmio.peek(mipi(0, 0xB00C)) == 0x4u);
  CHECK((rig.mmio.peek(0x1E1190) & (0x80000000u | 0x10000u)) == 0);
  CHECK((rig.boxes.iosf(0x14, 0x48) & 0xC0000000u) == 0x40000000u);
  CHECK((rig.mmio.peek(0x186200) & reg::kDpounitClockGateDisable) == 0);
  CHECK(!output.panel_on() && (nc.get32(15 * 16 + 8) & 1u) == 0);
  rig.mmio.poke_bits(0x1E1190, 0, 0x20000u);

  // Enable again at once: the 50 ms power cycle delay is waited for again.
  const uint64_t again = rig.time.now_us();
  CHECK(output.pre_enable(context) == DisplayStatus::Ok);
  CHECK(rig.time.now_us() - again >= 50000);
  // A context on another pipe is refused.
  EncoderContext wrong;
  wrong.pipe = 1;
  CHECK(output.pre_enable(wrong) == DisplayStatus::InvalidArgument);

  // A PLL that never locks: Timeout, the PLL off again, the DPO gate untouched, the panel not powered.
  Rig rig2(Platform::Valleyview, Pch::None, true);
  FakeDsiController dsi2(rig2);
  dsi2.pll_never_locks = true;
  IntelDisplayLegacyDsi output2(rig2.io, *plan, DsiOutputSetup{});
  CHECK(output2.pre_enable(context) == DisplayStatus::Timeout && !output2.panel_on());
  CHECK((rig2.boxes.iosf(0x14, 0x48) & 0x40000000u) != 0 && (rig2.mmio.peek(0x186200) & reg::kDpounitClockGateDisable) == 0);
  // Without the sideband the device-ready step cannot run: the panel is powered off again.
  Rig rig3(Platform::Valleyview, Pch::None, true, false, false);
  IntelDisplayLegacyDsi output3(rig3.io, *plan, DsiOutputSetup{});
  CHECK(output3.pre_enable(context) == DisplayStatus::NoSideband && !output3.panel_on());
}

static void test_dual_link_and_command_mode() {
  // Dual link, pixel alternate, RGB666 on pipe B: both ports, DUAL_LINK_MODE, lane configuration B, dithering.
  Rig rig(Platform::Cherryview, Pch::None, true);
  FakeDsiController ctl(rig);
  DsiConfig c = video_config();
  c.ports = kDsiPortA | kDsiPortC;
  c.dual_link = DsiDualLink::PixelAlternate;
  c.format = DsiPixelFormat::Rgb666;
  DisplayMode wide = panel();
  wide.clock_khz = 300000;
  const Optional<DsiPlan> plan = plan_dsi(rig.chip, c, wide, 1);
  CHECK(plan.has_value());
  if (!plan.has_value()) return;
  IntelDisplayLegacyDsi output(rig.io, *plan, DsiOutputSetup{});
  CHECK(output.outputs() == (kOutputDsiA | kOutputDsiC));
  EncoderContext context;
  context.pipe = 1;
  CHECK(output.pre_enable(context) == DisplayStatus::Ok);
  for (uint8_t port = 0; port < 2; ++port) {
    const uint32_t ctrl = static_cast<uint32_t>(rig.mmio.peek(FakeDsiController::port_ctrl(port)));
    CHECK((ctrl & 0x80000000u) && (ctrl & 0x4000000u) && (ctrl & 0x2000000u) && (ctrl & 0xFu) == 2u);
    CHECK((writes_to(rig, mipi(port, 0xB000)) == std::vector<uint64_t>{4, 2, 1}));
  }
  CHECK((ctl.events == std::vector<std::string>{"spl 2", "spl 2"}));
  // Front/back: the overlap in VLV_CHICKEN_3 bits 31:30.
  Rig rig2(Platform::Valleyview, Pch::None, true);
  FakeDsiController dsi2(rig2);
  c.dual_link = DsiDualLink::FrontBack;
  c.pixel_overlap = 3;
  const Optional<DsiPlan> fb = plan_dsi(rig2.chip, c, wide, 0);
  CHECK(fb.has_value());
  if (fb.has_value()) {
    IntelDisplayLegacyDsi output2(rig2.io, *fb, DsiOutputSetup{});
    context.pipe = 0;
    CHECK(output2.pre_enable(context) == DisplayStatus::Ok);
    CHECK((rig2.mmio.peek(0x1F040C) >> 30) == 3u);
    const uint32_t ctrl = static_cast<uint32_t>(rig2.mmio.peek(FakeDsiController::port_ctrl(0)));
    CHECK((ctrl & 0x4000000u) == 0 && (ctrl & 0xFu) == 1u);
  }
  // Command mode: the maximum return packet size, no TURN_ON, no port enable; no SHUTDOWN on disable.
  Rig rig3(Platform::Valleyview, Pch::None, true);
  FakeDsiController dsi3(rig3);
  DsiConfig cmd = video_config();
  cmd.command_mode = true;
  const Optional<DsiPlan> cp = plan_dsi(rig3.chip, cmd, panel(), 0);
  CHECK(cp.has_value());
  if (cp.has_value()) {
    IntelDisplayLegacyDsi output3(rig3.io, *cp, DsiOutputSetup{});
    context.pipe = 0;
    CHECK(output3.pre_enable(context) == DisplayStatus::Ok);
    CHECK(rig3.mmio.peek(mipi(0, 0xB054)) == 32 && dsi3.events.empty());
    CHECK((rig3.mmio.peek(0x1E1190) & 0x80000000u) == 0 && writes_to(rig3, mipi(0, 0xB058)).empty());
    CHECK(output3.disable(context) == DisplayStatus::Ok && dsi3.events.empty());
    CHECK(output3.post_disable(context) == DisplayStatus::Ok);
  }
}

static void test_mode_set() {
  Rig rig(Platform::Valleyview, Pch::None, true);
  FakeDsiController ctl(rig);
  model_transconf(rig, 2);
  const Optional<DsiPlan> dplan = plan_dsi(rig.chip, video_config(), panel(), 0);
  CHECK(dplan.has_value());
  if (!dplan.has_value()) return;
  IntelDisplayLegacyDsi output(rig.io, *dplan, DsiOutputSetup{});
  Recorder enc(output);
  VlvPipeRequest r;
  r.pipe = 0;
  r.mode = dplan->pipe_mode;
  r.bpc = dplan->pipe_bpc;
  PipePlanCheck why = PipePlanCheck::Ok;
  const Optional<VlvPipePlan> plan = plan_vlv_pipe(rig.chip, r, enc, &why);
  CHECK(plan.has_value() && why == PipePlanCheck::Ok);
  if (!plan.has_value()) return;
  IntelDisplayLegacyVlvModeSet modeset(rig.io, VlvModeSetConfig{});
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  CHECK((enc.names == std::vector<std::string>{"pre_pll_enable", "pre_enable", "enable"}));
  // The DPLL is never written; the DSI port runs before the transcoder.
  const uint32_t dpll = rig.io.address(reg::kDpll, 0);
  CHECK(writes_to(rig, dpll).empty());
  const uint32_t transconf = rig.io.address(reg::kTransconf, 0);
  const auto all = rig.mmio.writes();
  size_t port_on = ~size_t{0}, conf_on = ~size_t{0};
  for (size_t i = 0; i < all.size(); ++i) {
    if (port_on == ~size_t{0} && all[i].offset == 0x1E1190 && (all[i].value & 0x80000000u)) port_on = i;
    if (conf_on == ~size_t{0} && all[i].offset == transconf && (all[i].value & 0x80000000u)) conf_on = i;
  }
  CHECK(port_on != ~size_t{0} && conf_on != ~size_t{0} && port_on < conf_on);
  enc.names.clear();
  CHECK(modeset.disable_pipe(0) == DisplayStatus::Ok);
  CHECK((enc.names == std::vector<std::string>{"disable", "post_disable", "post_pll_disable"}));
  CHECK(writes_to(rig, dpll).empty() && (rig.mmio.peek(transconf) & 0x80000000u) == 0);

  // Takeover: the firmware left the pipe and the DSI port running. The DSI pipe is never adopted: the output's disable steps run,
  // then the enable.
  CHECK(modeset.enable_pipe(*plan, enc) == DisplayStatus::Ok);
  IntelDisplayLegacyVlvModeSet fresh(rig.io, VlvModeSetConfig{});
  IntelDisplayLegacyDsi output2(rig.io, *dplan, DsiOutputSetup{});
  Recorder enc2(output2);
  TakeoverResult result;
  CHECK(fresh.take_over(*plan, enc2, ReadoutClocks{100000, 0, 0}, &result) == DisplayStatus::Ok);
  CHECK(!result.adopted && (result.mismatch & kMismatchOutputs) && result.firmware_active);
  CHECK((enc2.names == std::vector<std::string>{"disable", "post_disable", "pre_pll_enable", "pre_enable", "enable"}));
  CHECK(fresh.pipe_in_use(0) && (rig.mmio.peek(transconf) & 0x80000000u) != 0);
  // Nothing lit: no disable steps.
  CHECK(fresh.disable_pipe(0) == DisplayStatus::Ok);
  IntelDisplayLegacyVlvModeSet third(rig.io, VlvModeSetConfig{});
  enc2.names.clear();
  CHECK(third.take_over(*plan, enc2, ReadoutClocks{100000, 0, 0}, &result) == DisplayStatus::Ok);
  CHECK((enc2.names == std::vector<std::string>{"pre_pll_enable", "pre_enable", "enable"}));
}

int main() {
  test_link_clock();
  test_pll();
  test_pll_sequence();
  test_dphy_and_plan();
  test_fifo();
  test_output_sequences();
  test_dual_link_and_command_mode();
  test_mode_set();
  if (g_failed == 0) printf("IntelDisplayLegacyDsiTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
