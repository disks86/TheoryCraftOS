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

// The RP1 DSI port of Vc4Display (docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 6, 7 and 9) against register models: the byte clock and its
// clamps, the D-PHY PLL search against a brute-force search, the hsfreqrange rows at their edges, the enable plan of an 800x480 panel worked out by
// hand, the exact write order of steps 2 to 10 with the PHY test transactions, the PLL-lock and lane timeouts (each leaving the port off), video start,
// flips, the vblank interrupt, disable, and command transfers (short, long, LP and acknowledge bits, reads, FIFO and read timeouts, bad messages).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dsi.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace hardware::vc4_display::rp1reg;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode kPanel{33000, 800, 840, 888, 928, 480, 493, 496, 525, false, false, true, true};
constexpr uint32_t kPhyReady = 1u | 1u << 4 | 1u << 7 | 1u << 9 | 1u << 11;

Rp1Framebuffer fb(Rp1Format format, uint64_t address) {
  Rp1Framebuffer f;
  f.format = format;
  f.address = address;
  f.width = 800;
  f.height = 480;
  f.pitch = 800 * rp1_input_format(format).bytes_per_pixel;
  return f;
}

void arithmetic() {
  CHECK(rp1_dsi_bpp(Rp1DsiFormat::Rgb888) == 24 && rp1_dsi_bpp(Rp1DsiFormat::Rgb666) == 24 && rp1_dsi_bpp(Rp1DsiFormat::Rgb666Packed) == 18);
  CHECK(rp1_dsi_bpp(Rp1DsiFormat::Rgb565) == 16);
  CHECK(rp1_dsi_color_coding(Rp1DsiFormat::Rgb565) == 0 && rp1_dsi_color_coding(Rp1DsiFormat::Rgb666Packed) == 3);
  CHECK(rp1_dsi_color_coding(Rp1DsiFormat::Rgb666) == 0x104 && rp1_dsi_color_coding(Rp1DsiFormat::Rgb888) == 5);
  // Byte clock.
  CHECK(rp1_dsi_byte_clock(33000, 24, 4) == 24'750'000);
  CHECK(rp1_dsi_byte_clock(1000, 16, 4) == kRp1DsiMinByteHz);
  CHECK(rp1_dsi_byte_clock(148500, 24, 1) == kRp1DsiMaxByteHz);
  CHECK(rp1_dsi_byte_clock(300000, 24, 4) == rp1_dsi_byte_clock(200000, 24, 4) && rp1_dsi_byte_clock(200000, 24, 4) == 150'000'000);
  CHECK(rp1_dsi_byte_clock(33000, 24, 0) == kRp1DsiMinByteHz);
  // PLL search against a brute force over the same N range and every even M below 300.
  for (uint64_t vco = 80'000'000; vco <= 1'500'000'000; vco += 3'217'001) {
    const Optional<Rp1DphyPll> pll = rp1_dphy_pll(kRp1DsiRefclkHz, vco);
    uint64_t best = ~uint64_t{0};
    for (uint32_t n = 2; n * 5'000'000 <= kRp1DsiRefclkHz && n < 100; ++n)
      for (uint32_t m = 2; m < 300; m += 2) {
        const uint64_t r = uint64_t{m} * kRp1DsiRefclkHz / n;
        best = (r > vco ? r - vco : vco - r) < best ? (r > vco ? r - vco : vco - r) : best;
      }
    if (64 * best >= vco) {
      CHECK(!pll.has_value());
      continue;
    }
    CHECK(pll.has_value());
    const Rp1DphyPll p = pll.value();
    CHECK(p.m % 2 == 0 && p.m < 300 && p.n >= 2 && p.n <= 10 && p.vco_hz == uint64_t{p.m} * kRp1DsiRefclkHz / p.n);
    CHECK((p.vco_hz > vco ? p.vco_hz - vco : vco - p.vco_hz) == best);
  }
  // 198 MHz: no exact pair; N = 2, M = 8 gives 200 MHz first.
  CHECK(rp1_dphy_pll(kRp1DsiRefclkHz, 198'000'000).value().n == 2 && rp1_dphy_pll(kRp1DsiRefclkHz, 198'000'000).value().m == 8);
  // 264 MHz: N = 8, M = 42 gives 262.5 MHz.
  const Rp1DphyPll p264 = rp1_dphy_pll(kRp1DsiRefclkHz, 264'000'000).value();
  CHECK(p264.n == 8 && p264.m == 42 && p264.vco_hz == 262'500'000);
  CHECK(!rp1_dphy_pll(0, 100'000'000).has_value() && !rp1_dphy_pll(kRp1DsiRefclkHz, 0).has_value());
  CHECK(!rp1_dphy_pll(kRp1DsiRefclkHz, 40'000'000'000ull).has_value());   // M would be 300 or more
  // hsfreqrange rows.
  CHECK(rp1_dphy_row(79'999'999) == nullptr && rp1_dphy_row(1'501'000'000) == nullptr);
  CHECK(rp1_dphy_row(80'000'000)->hsfreqrange == 0x00 && rp1_dphy_row(89'999'999)->hsfreqrange == 0x00 && rp1_dphy_row(90'000'000)->hsfreqrange == 0x10);
  CHECK(rp1_dphy_row(200'000'000)->hsfreqrange == 0x03 && rp1_dphy_row(1'500'999'999)->hsfreqrange == 0x3c);
  // Headers.
  const uint8_t two[2] = {0x29, 0x01};
  CHECK(rp1_dsi_header(0x15, 0, ConstByteView(two), false) == (0x15u | 0x29u << 8 | 0x01u << 16));
  CHECK(rp1_dsi_header(0x05, 2, ConstByteView(two, 1), false) == (0x05u | 2u << 6 | 0x29u << 8));
  const uint8_t long_payload[7] = {1, 2, 3, 4, 5, 6, 7};
  CHECK(rp1_dsi_header(0x39, 1, ConstByteView(long_payload), true) == (0x39u | 1u << 6 | 7u << 8));
  // Output colour words.
  Rp1ColourWords w = rp1_dsi_colour(Rp1Format::Xrgb8888, Rp1DsiFormat::Rgb888);
  CHECK((w.shift >> 15) == (23u | 15u << 5 | 7u << 10) && w.omask == (0x3fcu | 0x3fcu << 10 | 0x3fcu << 20) && w.rgbsz == (3u << 16));
  w = rp1_dsi_colour(Rp1Format::Rgb565, Rp1DsiFormat::Rgb888);
  CHECK(w.rgbsz == (5u | 6u << 4 | 5u << 8 | 1u << 16));   // RGBSZ keeps the input widths
  w = rp1_dsi_colour(Rp1Format::Xrgb8888, Rp1DsiFormat::Rgb565);
  CHECK((w.shift >> 15) == (15u | 10u << 5 | 4u << 10) && w.omask == (0x3e0u | 0x3f0u << 10 | 0x3e0u << 20) && w.rgbsz == (3u << 16));
  w = rp1_dsi_colour(Rp1Format::Xrgb8888, Rp1DsiFormat::Rgb666Packed);
  CHECK((w.shift >> 15) == (17u | 11u << 5 | 5u << 10) && w.omask == (0x3f0u | 0x3f0u << 10 | 0x3f0u << 20));
  w = rp1_dsi_colour(Rp1Format::Xrgb8888, Rp1DsiFormat::Rgb666);
  CHECK((w.shift >> 15) == (21u | 13u << 5 | 5u << 10));
}

void plans() {
  // 800x480 at 33 MHz on four RGB888 lanes, by hand: byte 24.75 MHz -> 198 MHz -> PLL 200 MHz (N 2, M 8), byte 25 MHz; row 0x03.
  Rp1DsiPanel panel;
  const Rp1DsiPlan p = rp1_dsi_plan(panel, kPanel).value();
  CHECK(p.bpp == 24 && p.pll.n == 2 && p.pll.m == 8 && p.byte_clock_hz == 25'000'000 && p.row->hsfreqrange == 0x03);
  CHECK(p.vid_mode_cfg == (0x3f00u | 1u) && p.cmd_mode_cfg == 0 && p.pckhdl_cfg == 5);
  CHECK(p.to_cnt_cfg == (4772u << 16 | 0x40) && p.escape_divider == 2 && p.clkmgr_cfg == 0x5002);
  CHECK(p.packet_size == 800 && p.hsa == 36 && p.hbp == 30 && p.hline == 696 && p.vsa == 3 && p.vbp == 29 && p.vfp == 13 && p.vactive == 480);
  // outvact: (24 * 928 - 64) / 32 = 694; - 15 - 33 = 646; / 2 - 24 = 299; >> 4 = 18.
  CHECK(p.lp_cmd_tim == 18u << 16 && p.lpclk_ctrl == 1);
  CHECK(p.dpi_source == ClockSource::PllSys && p.dpi_hz == 33'333'333);
  // Variations.
  Rp1DsiPanel v = panel;
  v.burst = true, v.lp_commands = true, v.no_eot = true, v.non_continuous_clock = true;
  Rp1DsiPlan q = rp1_dsi_plan(v, kPanel).value();
  CHECK(q.vid_mode_cfg == (0x3f00u | 2u | 1u << 15) && q.cmd_mode_cfg == kRp1DsiCmdAllLp && q.pckhdl_cfg == 4 && q.lpclk_ctrl == 3);
  v = panel;
  v.sync_pulses = true;
  q = rp1_dsi_plan(v, kPanel).value();
  CHECK(q.vid_mode_cfg == (0x3f00u & ~(1u << 12)));   // 32 > 24: LP_HBP cleared, mode 0
  // (24 * (928 - 48) - 64) / 32 = 658; - 48 = 610; / 2 - 24 = 281; >> 4 = 17.
  CHECK(q.lp_cmd_tim == 17u << 16);
  v.lanes = 3;
  q = rp1_dsi_plan(v, kPanel).value();
  CHECK(q.vid_mode_cfg == 0x3f00u);   // 24 is not above 24: LP_HBP stays
  CHECK(q.pll.n == 8 && q.pll.m == 42 && q.byte_clock_hz == 32'812'500 && q.dpi_source == ClockSource::DsiByteClock && q.dpi_hz == 32'812'500);
  CHECK(q.escape_divider == 2 && q.hline == 928);
  // A very long frame: the HS timeout does not fit and is 0.
  DisplayMode tall = kPanel;
  tall.vdisplay = 4000, tall.vsync_start = 4010, tall.vsync_end = 4012, tall.vtotal = 4100;
  tall.htotal = 4000, tall.hdisplay = 3800, tall.hsync_start = 3850, tall.hsync_end = 3900;
  v = panel;
  v.lanes = 1;
  q = rp1_dsi_plan(v, tall).value();
  CHECK((q.to_cnt_cfg >> 16) == 0 && (q.to_cnt_cfg & 0xffff) == 0x40);
  // Refusals.
  v = panel;
  v.lanes = 0;
  CHECK(!rp1_dsi_plan(v, kPanel).has_value());
  v.lanes = 5;
  CHECK(!rp1_dsi_plan(v, kPanel).has_value());
  v = panel;
  v.virtual_channel = 4;
  CHECK(!rp1_dsi_plan(v, kPanel).has_value());
  DisplayMode m = kPanel;
  m.interlaced = true;
  CHECK(!rp1_dsi_plan(panel, m).has_value());
  m = kPanel;
  m.clock_khz = 0;
  CHECK(!rp1_dsi_plan(panel, m).has_value());
  m = kPanel;
  m.hsync_end = 830;
  CHECK(!rp1_dsi_plan(panel, m).has_value());
}

struct Rig {
  RegisterModel dma{"dsi-dma", 0x44};
  RegisterModel host{"dsi-host", 0x200};
  RegisterModel mipi{"mipi-cfg", 0x60};
  RegisterModel clock_regs{"clocks", kClockGeneratorBytes};
  FakeDriverTime time;
  Rp1ClockGenerator clocks{clock_regs, time};
  Rp1Dsi dsi;
  explicit Rig(const Rp1DsiPanel& panel = Rp1DsiPanel{}, Rp1DsiPort port = Rp1DsiPort::Dsi0)
      : dsi(dma, host, mipi, clocks, time, port, panel) {
    host.poke(kDsiPhyStatus, kPhyReady);
    host.poke(kDsiCmdPktStatus, kRp1DsiFifosEmpty);
    dma.define(kDmaIrqFlags).write_one_to_clear();
    dma.define(kDmaControl).on_write([this](uint64_t v) {
      if ((v & 3) == 0) time.at(500, [this] { dma.poke_bits(kDmaIrqFlags, kRp1DmaAfifoEmpty); });
    });
  }
};

void bind_and_enable() {
  Rig rig;
  CHECK(rig.dsi.enable(kPanel) == Rp1Status::NotEnabled);
  CHECK(rig.dsi.bind() == Rp1Status::Ok && rig.dsi.bound());
  CHECK(rig.clock_regs.wrote_exactly({{0xc4, kClkCtrlAuxsrc.place(0)}, {0xc8, 2}, {0xc4, kClkCtrlEnable.mask()}}));
  CHECK(rig.mipi.wrote_exactly({{kMipiCfg, 0}, {kMipiInte, 2}}));
  CHECK(rig.dsi.bind() == Rp1Status::Ok && rig.mipi.write_count() == 2);   // once

  CHECK(rig.dsi.enable(kPanel) == Rp1Status::Ok && rig.dsi.enabled());
  const uint32_t clk = 2, clr = 1, en = 1u << 16;
  auto phy = [&](uint32_t code, uint32_t data) {
    return std::vector<RegisterModel::Write>{{kDsiPhyTstCtrl1, code | en}, {kDsiPhyTstCtrl0, 0}, {kDsiPhyTstCtrl1, data}, {kDsiPhyTstCtrl0, clk}};
  };
  std::vector<RegisterModel::Write> want = {
      {kDsiPhyIfCfg, 3}, {kDsiDpiCfgPol, 0}, {kDsiGenVcid, 0}, {kDsiDpiColorCoding, 5}, {kDsiVidModeCfg, 0x3f01}, {kDsiCmdModeCfg, 0},
      {kDsiPckhdlCfg, 5}, {kDsiModeCfg, 1}, {kDsiToCntCfg, 4772u << 16 | 0x40}, {0x8c, 0xd00}, {kDsiClkmgrCfg, 0x5002},
      {kDsiVidPktSize, 800}, {kDsiVidNumChunks, 0}, {kDsiVidNullSize, 0}, {kDsiVidHsaTime, 36}, {kDsiVidHbpTime, 30}, {kDsiVidHlineTime, 696},
      {kDsiVidVsaLines, 3}, {kDsiVidVbpLines, 29}, {kDsiVidVfpLines, 13}, {kDsiVidVactiveLines, 480},
      {kDsiPhyrstz, 0}, {kDsiPhyTstCtrl0, clk}, {kDsiPhyTstCtrl1, 0}, {kDsiPhyTstCtrl0, clk | clr}, {kDsiPhyTstCtrl0, clk}};
  for (const auto& block : {phy(0x44, 0x03 << 1), phy(0x19, 0x30), phy(0x17, 1), phy(0x18, 0x80), phy(0x18, 7), phy(0x35, 0), phy(0x45, 0),
                            phy(0x55, 0), phy(0x85, 0), phy(0x95, 0)})
    want.insert(want.end(), block.begin(), block.end());
  for (RegisterModel::Write w : std::vector<RegisterModel::Write>{
           {kDsiPhyrstz, 1}, {kDsiPhyrstz, 3}, {kDsiPhyTmrLpclkCfg, 40u | 22u << 16}, {kDsiPhyTmrCfg, 33u | 15u << 16}, {kDsiDpiLpCmdTim, 18u << 16},
           {kDsiLpclkCtrl, 1}, {kDsiPhyTstCtrl0, clk}, {kDsiPwrUp, 1}})
    want.push_back(w);
  CHECK(rig.host.wrote_exactly(want));
  // The DPI clock: CLK_MIPI0_DPI from PLL_SYS at 33.33 MHz (6.0 in 16.16), on.
  CHECK(rig.clock_regs.peek(0x4020) == kClkCtrlEnable.mask() && rig.clock_regs.peek(0x4024) == 6 && rig.clock_regs.peek(0x4028) == 0);
  CHECK(rig.dsi.enable(kPanel) == Rp1Status::Busy);

  // Video.
  CHECK(rig.dsi.flip(fb(Rp1Format::Xrgb8888, 0x1000)) == Rp1Status::NotEnabled);
  Rp1Framebuffer small = fb(Rp1Format::Xrgb8888, 0x1000);
  small.height = 400;
  CHECK(rig.dsi.start_video(small) == Rp1Status::BadFramebuffer);
  rig.host.clear_log();
  CHECK(rig.dsi.start_video(fb(Rp1Format::Xrgb8888, 0x22'0000'1000ull)) == Rp1Status::Ok && rig.dsi.video());
  CHECK(rig.host.wrote_exactly({{kDsiModeCfg, 0}}));
  const Rp1ColourWords colour = rp1_dsi_colour(Rp1Format::Xrgb8888, Rp1DsiFormat::Rgb888);
  CHECK(rig.dma.wrote_in_order({{kDmaImask, colour.imask}, {kDmaOmask, colour.omask}, {kDmaShift, colour.shift}, {kDmaIrqEn, 0xbu | 4095u << 16},
                                {kDmaControl, 1u | 2u | 448u << 3 | 0x3fu << 17}, {kDmaDmaStride, 3200}, {kDmaDmaAddrH, 0x22}, {kDmaDmaAddrL, 0x1000}}));
  CHECK(rig.dsi.start_video(fb(Rp1Format::Xrgb8888, 0x1000)) == Rp1Status::Busy);
  rig.dma.clear_log();
  CHECK(rig.dsi.flip(fb(Rp1Format::Xrgb8888, 0x22'0010'0000ull)) == Rp1Status::Ok);
  CHECK(rig.dma.wrote_exactly({{kDmaDmaStride, 3200}, {kDmaDmaAddrH, 0x22}, {kDmaDmaAddrL, 0x100000}}));
  CHECK(rig.dsi.flip(fb(Rp1Format::Rgb565, 0x22'0010'0000ull)) == Rp1Status::BadFramebuffer);
  rig.dma.poke(kDmaIrqFlags, kRp1DmaReady);
  CHECK(rig.dsi.interrupt() == kRp1DmaReady && rig.dsi.vblanks() == 1 && rig.dsi.interrupt() == 0 && rig.dsi.vblanks() == 1);
  // Stop video: the engine drains, command mode.
  rig.host.clear_log();
  CHECK(rig.dsi.stop_video(true) && !rig.dsi.video() && rig.host.wrote_exactly({{kDsiModeCfg, 1}}));
  CHECK(rig.dsi.stop_video(true));
  // Disable.
  rig.host.clear_log();
  rig.dsi.disable();
  CHECK(rig.host.wrote_exactly({{kDsiModeCfg, 1}, {kDsiLpclkCtrl, 2}, {kDsiPwrUp, 0}, {kDsiPhyrstz, 0}}));
  CHECK(!rig.dsi.enabled() && !rig.clocks.enabled(Clock::Mipi0Dpi));
  rig.dsi.unbind();
  CHECK(!rig.dsi.bound() && !rig.clocks.enabled(Clock::Mipi0Cfg) && rig.mipi.peek(kMipiInte) == 0);
  CHECK(rig.host.violations().empty() && rig.dma.violations().empty() && rig.mipi.violations().empty() && rig.clock_regs.violations().empty());
}

void second_port_and_swaps() {
  Rp1DsiPanel panel;
  panel.lanes = 3;
  panel.virtual_channel = 2;
  panel.pn_swap = 0x15;   // clock lane, data lanes 1 and 3
  Rig rig(panel, Rp1DsiPort::Dsi1);
  CHECK(rig.dsi.bind() == Rp1Status::Ok && rig.clocks.enabled(Clock::Mipi1Cfg) && !rig.clocks.enabled(Clock::Mipi0Cfg));
  // Lane 3 is not used: its stop bit may stay clear.
  rig.host.poke(kDsiPhyStatus, 1u | 1u << 4 | 1u << 7 | 1u << 9);
  CHECK(rig.dsi.enable(kPanel) == Rp1Status::Ok);
  CHECK(rig.host.writes_to(kDsiGenVcid).back() == 2 && rig.host.writes_to(kDsiPhyIfCfg).back() == 2);
  // The swap codes carry their bits.
  const std::vector<uint64_t> ctrl1 = rig.host.writes_to(kDsiPhyTstCtrl1);
  std::vector<uint64_t> swaps;
  for (uint64_t i = 0; i + 1 < ctrl1.size(); ++i)
    for (uint32_t code : kDphyPnSwap)
      if (ctrl1[i] == (code | 1u << 16)) swaps.push_back(ctrl1[i + 1]);
  CHECK(swaps == std::vector<uint64_t>({1, 0, 1, 0, 1}));
  // PLL N 8, M 42: codes 0x17 = 7, 0x18 = 0x80 | 1, then 41 & 0x1f = 9.
  CHECK(rig.host.wrote_in_order({{kDsiPhyTstCtrl1, 0x17u | 1u << 16}, {kDsiPhyTstCtrl1, 7}, {kDsiPhyTstCtrl1, 0x18u | 1u << 16}, {kDsiPhyTstCtrl1, 0x81},
                                 {kDsiPhyTstCtrl1, 0x18u | 1u << 16}, {kDsiPhyTstCtrl1, 9}}));
  // The DPI clock on the port's own byte clock (AUXSRC 3), divider 1.
  CHECK(rig.clock_regs.peek(0x4030) == (kClkCtrlAuxsrc.place(3) | kClkCtrlEnable.mask()) && rig.clock_regs.peek(0x4034) == 1);
  rig.dsi.unbind();
  CHECK(!rig.dsi.enabled() && !rig.clocks.enabled(Clock::Mipi1Dpi) && !rig.clocks.enabled(Clock::Mipi1Cfg));
}

void failures() {
  {
    Rp1DsiPanel bad;
    bad.lanes = 0;
    Rig rig(bad);
    CHECK(rig.dsi.bind() == Rp1Status::BadMode && rig.clock_regs.write_count() == 0 && rig.mipi.write_count() == 0);
  }
  {
    Rig rig;
    CHECK(rig.dsi.bind() == Rp1Status::Ok);
    DisplayMode m = kPanel;
    m.interlaced = true;
    rig.host.clear_log();
    CHECK(rig.dsi.check(m) == Rp1Status::BadMode && rig.dsi.enable(m) == Rp1Status::BadMode && rig.host.write_count() == 0);
    // No PLL lock in 16384 polls of 10 us: the port is turned off again.
    rig.host.poke(kDsiPhyStatus, 0);
    CHECK(rig.dsi.enable(kPanel) == Rp1Status::PllTimeout && !rig.dsi.enabled());
    CHECK(rig.time.total_delay_us() >= 16384 * 10);
    CHECK(rig.host.writes_to(kDsiPwrUp).back() == 0 && rig.host.writes_to(kDsiPhyrstz).back() == 0 && !rig.clocks.enabled(Clock::Mipi0Dpi));
    // Locked, but the lanes never reach stop state.
    rig.host.poke(kDsiPhyStatus, 1u | 1u << 4);
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.dsi.enable(kPanel) == Rp1Status::LaneTimeout && !rig.dsi.enabled() && !rig.clocks.enabled(Clock::Mipi0Dpi));
    CHECK(rig.time.total_delay_us() - before >= 1024 * 10 && rig.time.total_delay_us() - before < 16384 * 10);
    // After the lanes settle it comes up.
    rig.host.poke(kDsiPhyStatus, kPhyReady);
    CHECK(rig.dsi.enable(kPanel) == Rp1Status::Ok);
    // The engine stays busy at video start: Busy, back to command mode.
    rig.dma.poke(kDmaStatus, 0x1);
    rig.dma.define(kDmaControl).on_write([](uint64_t) {});
    CHECK(rig.dsi.start_video(fb(Rp1Format::Xrgb8888, 0x1000)) == Rp1Status::Busy && !rig.dsi.video());
    CHECK(rig.host.writes_to(kDsiModeCfg).back() == 1 && rig.dma.writes_to(kDmaDmaAddrL).empty());
  }
  {
    // A pixel clock above 200 MHz is planned at 200 MHz (step 1), so the DPI clock never passes its 200 MHz limit.
    Rig rig;
    CHECK(rig.dsi.bind() == Rp1Status::Ok);
    DisplayMode fast = kPanel;
    fast.clock_khz = 300000;
    CHECK(rig.dsi.check(fast) == Rp1Status::Ok);
    for (uint8_t lanes = 1; lanes <= 4; ++lanes)
      for (Rp1DsiFormat format : {Rp1DsiFormat::Rgb888, Rp1DsiFormat::Rgb666, Rp1DsiFormat::Rgb666Packed, Rp1DsiFormat::Rgb565}) {
        Rp1DsiPanel panel;
        panel.lanes = lanes;
        panel.format = format;
        const Optional<Rp1DsiPlan> plan = rp1_dsi_plan(panel, fast);
        CHECK(plan.has_value() && plan.value().dpi_hz <= 200'000'000 && plan.value().byte_clock_hz <= 187'500'000);
      }
  }
}

void commands() {
  Rig rig;
  CHECK(rig.dsi.bind() == Rp1Status::Ok);
  Rp1DsiMessage message;
  message.data_type = 0x05;
  CHECK(rig.dsi.transfer(message) == Rp1Status::NotEnabled);
  CHECK(rig.dsi.enable(kPanel) == Rp1Status::Ok);

  // A DCS short write (exit sleep) in LP with an acknowledge.
  const uint8_t exit_sleep[1] = {0x11};
  message.tx = ConstByteView(exit_sleep);
  message.low_power = true;
  message.request_ack = true;
  rig.host.clear_log();
  CHECK(rig.dsi.transfer(message) == Rp1Status::Ok);
  CHECK(rig.host.wrote_exactly({{kDsiVidModeCfg, 0x3f01u | 1u << 15}, {kDsiCmdModeCfg, kRp1DsiCmdAllLp | 2u}, {kDsiGenHdr, 0x05u | 0x11u << 8}}));
  CHECK(rig.host.read_count(kDsiCmdPktStatus) == 2);
  // A long write in HS: payload words little-endian, then the header with the word count.
  const uint8_t payload[6] = {0x2a, 0x00, 0x00, 0x03, 0x1f, 0xee};
  message = Rp1DsiMessage{};
  message.data_type = 0x39;
  message.tx = ConstByteView(payload);
  rig.host.clear_log();
  CHECK(rig.dsi.transfer(message) == Rp1Status::Ok);
  CHECK(rig.host.wrote_exactly({{kDsiVidModeCfg, 0x3f01}, {kDsiCmdModeCfg, 0}, {kDsiGenPldData, 0x0300002a}, {kDsiGenPldData, 0xee1f},
                                {kDsiGenHdr, 0x39u | 6u << 8}}));
  // An empty long packet is a header only.
  message.tx = ConstByteView();
  rig.host.clear_log();
  CHECK(rig.dsi.transfer(message) == Rp1Status::Ok && rig.host.writes_to(kDsiGenPldData).empty() && rig.host.writes_to(kDsiGenHdr).back() == 0x39);
  // A DCS read of 6 bytes: two words come back.
  const uint8_t read_id[1] = {0x04};
  uint8_t answer[6] = {};
  message = Rp1DsiMessage{};
  message.data_type = 0x06;
  message.tx = ConstByteView(read_id);
  message.rx = ByteView(answer);
  rig.host.define(kDsiGenPldData).script({0x44332211, 0x99886655});
  uint32_t received = 99;
  CHECK(rig.dsi.transfer(message, &received) == Rp1Status::Ok && received == 6);
  CHECK(answer[0] == 0x11 && answer[3] == 0x44 && answer[4] == 0x55 && answer[5] == 0x66);
  // The read FIFO runs dry after one word: four bytes.
  uint8_t more[8] = {};
  message.rx = ByteView(more);
  rig.host.define(kDsiGenPldData).script({0x04030201});
  rig.host.define(kDsiCmdPktStatus).script({5, 5, 5, 5, kRp1DsiReadEmpty | 5});
  CHECK(rig.dsi.transfer(message, &received) == Rp1Status::Ok && received == 4 && more[0] == 1 && more[3] == 4 && more[4] == 0);
  // No answer: bit 4 never clears.
  rig.host.poke(kDsiCmdPktStatus, kRp1DsiReadEmpty | 5);
  uint64_t before = rig.time.total_delay_us();
  CHECK(rig.dsi.transfer(message, &received) == Rp1Status::ReadFailed && received == 0);
  CHECK(rig.time.total_delay_us() - before >= 1024 * 100);
  // The write FIFOs never drain.
  rig.host.poke(kDsiCmdPktStatus, 0);
  message = Rp1DsiMessage{};
  message.data_type = 0x05;
  rig.host.clear_log();
  before = rig.time.total_delay_us();
  CHECK(rig.dsi.transfer(message) == Rp1Status::FifoTimeout && rig.host.write_count() == 0);
  CHECK(rig.time.total_delay_us() - before >= 256 * 100);
  // They drain before the packet but not after it.
  rig.host.poke(kDsiCmdPktStatus, kRp1DsiFifosEmpty);
  rig.host.define(kDsiGenHdr).on_write([&](uint64_t) { rig.host.poke(kDsiCmdPktStatus, 0x2); });
  CHECK(rig.dsi.transfer(message) == Rp1Status::FifoTimeout);
  rig.host.define(kDsiGenHdr).on_write([](uint64_t) {});
  rig.host.poke(kDsiCmdPktStatus, kRp1DsiFifosEmpty);
  // Bad messages, without a write.
  rig.host.clear_log();
  const uint8_t three[3] = {1, 2, 3};
  message.data_type = 0x15;
  message.tx = ConstByteView(three);
  CHECK(rig.dsi.transfer(message) == Rp1Status::BadMessage);
  message.data_type = 0x06;
  message.tx = ConstByteView(read_id);
  message.rx = ByteView();
  CHECK(rig.dsi.transfer(message) == Rp1Status::BadMessage);
  CHECK(rig.host.write_count() == 0);
  CHECK(rig.host.violations().empty());
}

}  // namespace

int main() {
  arithmetic();
  plans();
  bind_and_enable();
  second_port_and_swaps();
  failures();
  commands();
  if (g_failed) {
    printf("Vc4DisplayRp1DsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayRp1DsiTest: all passed\n");
  return 0;
}
