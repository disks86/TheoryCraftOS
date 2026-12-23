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

// Host test of the Tegra20-210 DSI controllers (Tegra.md 4.2, 12.6, 12.9, 15.1, 16): the corrected format table, the clocks, the D-PHY timing and its
// register encoding, the three packet sequences, the packet lengths, SOL delay and timeouts, all as literal values worked out by hand from the document;
// the enable sequence against tests/FakeNvTegraDsi.hpp, the MIPI calibration model and the display model on Tegra124 (with the boot-loader-enabled
// quirk), Tegra20 (old pads, no calibration) and ganged mode; host transfers (short and long writes, the FIFO choice, low power, FIFO reset, every read
// response type including the generic short ones, acknowledgements with error reports, protocol errors, timeouts, size limits, a transfer while the video
// runs); the disable sequence with the idle timeout; every power and panel failure undone; suspend and resume.
//
// Run: tests/run_host_tests.sh NvTegraDsiTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvTegraDisplayBoard.hpp"
#include "FakeNvTegraDsi.hpp"
#include "FakeNvTegraMipi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Soc = NvTegraSoc;
using RS = driver::ResourceStatus;
using Fmt = NvTegraDsiFormat;
using Mode = NvTegraDsiMode;

// Literal word offsets (Tegra.DisplayRegisters.md).
constexpr uint32_t kRdData = 0x009, kPower = 0x00b, kHostControl = 0x00f, kControl = 0x010, kSol = 0x011, kThreshold = 0x012, kTrigger = 0x013,
                   kPktSeq0 = 0x023, kDcsCmds = 0x033, kPktLen01 = 0x034, kPktLen23 = 0x035, kPktLen45 = 0x036, kPktLen67 = 0x037, kPhy0 = 0x03c,
                   kPhy1 = 0x03d, kPhy2 = 0x03e, kBta = 0x03f, kTimeout0 = 0x044, kTimeout1 = 0x045, kTally = 0x046, kPad0 = 0x04b, kPad1 = 0x04f,
                   kPad2 = 0x050, kPad3 = 0x051, kPad4 = 0x052, kGangedControl = 0x053, kGangedStart = 0x054, kGangedSize = 0x055;
constexpr uint32_t kWinOptions = 0x402, kDsiEnable = 0x20000000;
// DSI_HOST_CONTROL: CRC_RESET | TX_TRIG_HOST | CS | ECC, HS 0x20, FIFO_SEL 0x10, PKT_BTA 0x4, FIFO_RESET 0x200000.
constexpr uint32_t kHostBase = 0x102003, kHs = 0x20, kFifoSel = 0x10, kBta4 = 0x4;

// A panel that sends one DCS command in each step and records them.
struct TestPanel final : INvTegraDsiPanel {
  EventLog* log;
  int prepare_error = 0, enable_error = 0;
  explicit TestPanel(EventLog* l) : log(l) {}
  int prepare(NvTegraDsiLink& link) override {
    log->add("panel prepare");
    const int sent = link.dcs_write(0x11, ConstByteView());   // exit_sleep_mode
    return prepare_error != 0 ? prepare_error : (sent < 0 ? sent : 0);
  }
  int enable(NvTegraDsiLink& link) override {
    log->add("panel enable");
    const int sent = link.dcs_write(0x29, ConstByteView());   // set_display_on
    return enable_error != 0 ? enable_error : (sent < 0 ? sent : 0);
  }
  void disable(NvTegraDsiLink& link) override {
    log->add("panel disable");
    (void)link.dcs_write(0x28, ConstByteView());
  }
  void unprepare(NvTegraDsiLink& link) override {
    log->add("panel unprepare");
    (void)link.dcs_write(0x10, ConstByteView());
  }
};

// A display board with one or two DSI nodes, the MIPI calibration node, their models and the objects.
struct DsiBoard {
  FakeNvTegraDisplayBoard display;
  FakeNvTegraDsi model{&display.log, "d"};
  FakeNvTegraDsi model_b{&display.log, "e"};
  FakeNvTegraMipi mipi_model{&display.log};
  driver::PlatformDevice node, node_b, mipi_node;
  NvTegraMipi mipi;
  NvTegraDsi dsi, dsi_b;
  NvTegraDsi::Config config, config_b;
  TestPanel panel{&display.log};
  int clocks = 0, clocks_b = 0, mipi_clocks = 0;

  explicit DsiBoard(Soc soc) : display(soc) {
    using RefKind = driver::PlatformReferenceKind;
    const auto make = [](driver::PlatformDevice& n, const char* name, uint64_t base) {
      n = FakePlatformBus::make(name, "nvidia,tegra124-dsi");
      FakePlatformBus::add_range(n, "", base, 0x40000);
      FakePlatformBus::add_reference(n, RefKind::Clock, "dsi", 1, {48});
      FakePlatformBus::add_reference(n, RefKind::Clock, "lp", 1, {147});
      FakePlatformBus::add_reference(n, RefKind::Clock, "parent", 1, {70});
      FakePlatformBus::add_reference(n, RefKind::Reset, "dsi", 1, {48});
      FakePlatformBus::add_reference(n, RefKind::Supply, "avdd-dsi-csi", 2, {1});
    };
    make(node, "dsi@54300000", 0x54300000);
    make(node_b, "dsi@54400000", 0x54400000);
    mipi_node = FakePlatformBus::make("mipi@700e3000", "nvidia,tegra124-mipi");
    FakePlatformBus::add_range(mipi_node, "", 0x700e3000, 0x100);
    FakePlatformBus::add_reference(mipi_node, RefKind::Clock, "mipi-cal", 1, {56});
    auto previous = display.resources.observer;
    display.resources.observer = [this, previous](const char* call, const driver::PlatformDevice& d, const std::string& name) {
      if (previous) previous(call, d, name);
      const bool a = !strcmp(d.name.c_str(), node.name.c_str()), b = !strcmp(d.name.c_str(), node_b.name.c_str());
      if (!strcmp(d.name.c_str(), mipi_node.name.c_str())) {
        if (!strcmp(call, "clock_enable")) mipi_model.set_clock(++mipi_clocks > 0);
        if (!strcmp(call, "clock_disable")) mipi_model.set_clock(--mipi_clocks > 0);
        return;
      }
      if (!a && !b) return;
      FakeNvTegraDsi& m = a ? model : model_b;
      int& count = a ? clocks : clocks_b;
      if (name == "dsi" && !strcmp(call, "clock_enable")) m.set_power(++count > 0, m.out_of_reset);
      if (name == "dsi" && !strcmp(call, "clock_disable")) m.set_power(--count > 0, m.out_of_reset);
      if (name == "dsi" && !strcmp(call, "reset_release")) m.set_power(m.clock_on, true);
      if (name == "dsi" && !strcmp(call, "reset_assert")) m.set_power(m.clock_on, false);
    };
    NvTegraMipi::Config mc;
    mc.device = &mipi_node;
    mc.soc = soc_info(soc);
    mc.registers = &mipi_model;
    mc.resources = &display.resources;
    mc.time = &display.time;
    const bool has_mipi = mipi_chip(soc) != nullptr && mipi.initialize(mc);
    config.device = &node;
    config.soc = soc_info(soc);
    config.registers = &model;
    config.resources = &display.resources;
    config.time = &display.time;
    config.mipi = has_mipi ? &mipi : nullptr;
    config.mipi_pads = has_mipi ? kMipiDsiA : 0;
    config_b = config;
    config_b.device = &node_b;
    config_b.registers = &model_b;
    config_b.mipi_pads = has_mipi ? kMipiDsiB : 0;
  }
  bool build(bool ganged = false) {
    if (!display.build()) return false;
    if (ganged) {
      if (!dsi_b.initialize(config_b)) return false;
      config.slave = &dsi_b;
    }
    return dsi.initialize(config);
  }
  bool head_on(const NvTegraDsiDevice& device, uint32_t pipe = 0, const NvTegraMode& mode = mode_1080p()) {
    const Optional<NvTegraDsiClock> clock = dsi_clock(uint64_t{mode.clock_khz} * 1000, device.format, dsi.total_lanes(device));
    return clock.has_value() && display.dc[pipe].enable(mode, clock.value().dc, NvTegraDcOutput::Dsi) == 0;
  }
  // The DSI controllers and the calibration block are off (the head may still run).
  bool all_off() {
    FakeResourceControl& r = display.resources;
    bool off = clocks == 0 && clocks_b == 0 && mipi_clocks == 0;
    for (const driver::PlatformDevice* n : {&node, &node_b}) off = off && r.enable_count(*n, "dsi") == 0 && r.enable_count(*n, "lp") == 0 && r.supply_count(*n, "avdd-dsi-csi") == 0;
    return off && r.unbalanced == 0;
  }
};

NvTegraDsiDevice device(Fmt format = Fmt::Rgb888, Mode mode = Mode::SyncPulse, uint32_t lanes = 4) {
  NvTegraDsiDevice d;
  d.format = format;
  d.mode = mode;
  d.lanes = lanes;
  return d;
}

std::string text(const char* tag, uint32_t word, uint32_t value) { return std::string(tag) + " " + hex(word) + " " + hex(value); }

void test_math() {
  // The corrected table of 12.9: code, ratio and data type together.
  CHECK(dsi_format_info(Fmt::Rgb888).code == 3 && dsi_format_info(Fmt::Rgb888).mul == 3 && dsi_format_info(Fmt::Rgb888).div == 1 &&
        dsi_format_info(Fmt::Rgb888).data_type == 0x3E);
  CHECK(dsi_format_info(Fmt::Rgb666).code == 2 && dsi_format_info(Fmt::Rgb666).mul == 3 && dsi_format_info(Fmt::Rgb666).div == 1 &&
        dsi_format_info(Fmt::Rgb666).data_type == 0x2E);
  CHECK(dsi_format_info(Fmt::Rgb666Packed).code == 1 && dsi_format_info(Fmt::Rgb666Packed).mul == 9 && dsi_format_info(Fmt::Rgb666Packed).div == 4 &&
        dsi_format_info(Fmt::Rgb666Packed).data_type == 0x1E);
  CHECK(dsi_format_info(Fmt::Rgb565).code == 0 && dsi_format_info(Fmt::Rgb565).mul == 2 && dsi_format_info(Fmt::Rgb565).div == 1 &&
        dsi_format_info(Fmt::Rgb565).data_type == 0x0E);

  // Clocks: 148.5 MHz RGB888 on 4 lanes: 111.375 MHz byte clock, PLL_D 891 MHz, 1 ns, DC 445.5 MHz from pll_d_out0, divider 4.
  Optional<NvTegraDsiClock> c = dsi_clock(148'500'000, Fmt::Rgb888, 4);
  CHECK(c.has_value() && c.value().byte_hz == 111'375'000 && c.value().plld_hz == 891'000'000 && c.value().period_ns == 1 &&
        c.value().dc.dc_hz == 445'500'000 && c.value().dc.parent_hz == 445'500'000 && c.value().dc.shift_divider == 4);
  // The divider gives back the pixel clock: 445.5 MHz x 2 / 6 = 148.5 MHz.
  CHECK(c.value().dc.dc_hz * 2 / (c.value().dc.shift_divider + 2) == 148'500'000);
  c = dsi_clock(148'500'000, Fmt::Rgb666Packed, 4);   // 83.53125 MHz, PLL_D rounded up to 669 MHz, divider 72/16 - 2 = 2
  CHECK(c.has_value() && c.value().byte_hz == 83'531'250 && c.value().plld_hz == 669'000'000 && c.value().dc.shift_divider == 2);
  c = dsi_clock(148'500'000, Fmt::Rgb565, 4);
  CHECK(c.has_value() && c.value().byte_hz == 74'250'000 && c.value().plld_hz == 594'000'000 && c.value().dc.shift_divider == 2);
  c = dsi_clock(148'500'000, Fmt::Rgb888, 8);   // ganged 4 + 4: 55.6875 MHz, 446 MHz, 2 ns, divider 1
  CHECK(c.has_value() && c.value().plld_hz == 446'000'000 && c.value().period_ns == 2 && c.value().dc.shift_divider == 1 && c.value().dc.dc_hz == 223'000'000);
  c = dsi_clock(25'000'000, Fmt::Rgb888, 1);   // 75 MHz byte clock, 600 MHz, 2 ns (1.667 rounded), divider 22
  CHECK(c.has_value() && c.value().plld_hz == 600'000'000 && c.value().period_ns == 2 && c.value().dc.shift_divider == 22);
  CHECK(!dsi_clock(0, Fmt::Rgb888, 4).has_value() && !dsi_clock(148'500'000, Fmt::Rgb888, 0).has_value() &&
        !dsi_clock(148'500'000, Fmt::Rgb888, 9).has_value());
  CHECK(!dsi_clock(800'000'000, Fmt::Rgb888, 1).has_value());   // PLL_D 19.2 GHz: the bit period rounds to 0

  // D-PHY timing at 1 ns.
  const NvTegraDphyTiming t = dphy_timing(1);
  CHECK(t.clkpost == 122 && t.clkpre == 8 && t.clkprepare == 65 && t.clksettle == 95 && t.clktrail == 80 && t.clkzero == 260 && t.hsexit == 120 &&
        t.hsprepare == 70 && t.hszero == 150 && t.hssettle == 91 && t.hsskip == 40 && t.hstrail == 76 && t.init == 100000 && t.lpx == 60 &&
        t.taget == 300 && t.tago == 240 && t.tasure == 120 && t.wakeup == 1000000);
  CHECK(dphy_timing(4).hstrail == 128);   // 32p wins over 60 + 16p from p = 4
  CHECK(dphy_timing_valid(t, 1) && dphy_timing_valid(dphy_timing(2), 2) && dphy_timing_valid(dphy_timing(20), 20));
  NvTegraDphyTiming bad = t;
  bad.hsprepare = 92;   // above 85 + 6p
  CHECK(!dphy_timing_valid(bad, 1));
  bad = t;
  bad.clkpost = 100;
  CHECK(!dphy_timing_valid(bad, 1));
  bad = t;
  bad.hszero = 80;      // hsprepare + hszero below 145 + 10p
  CHECK(!dphy_timing_valid(bad, 1));
  // Register words at 1 ns (byte period 8 ns), worked out by hand.
  const NvTegraDsiPhyWords w = dsi_phy_words(t, 1);
  CHECK(w.timing0 == 0x0e0a1008 && w.timing1 == 0x090e2007 && w.timing2 == 0x000700ff && w.bta == 0x00250e1d);
  // At 2 ns (byte period 16 ns): clkpre 8/16 rounds to 1, less 1 = 0; at 5 ns (40 ns) it rounds to 0 and wraps to 0xff as the reference's does.
  CHECK(((dsi_phy_words(dphy_timing(2), 2).timing2 >> 8) & 0xff) == 0 && ((dsi_phy_words(dphy_timing(5), 5).timing2 >> 8) & 0xff) == 0xff);

  // Packet sequences.
  NvTegraDsiPacketSequence s = dsi_packet_sequence(Mode::SyncPulse, Fmt::Rgb888);
  const uint32_t pulse[12] = {0x788B2608, 0, 0x788B2688, 0, 0x788B2708, 0, 0x388B2708, 0x2CCFCECA, 0x788B2708, 0, 0x388B2708, 0x2CCFCECA};
  for (uint32_t i = 0; i < 12; ++i) CHECK(s.words[i] == pulse[i]);
  CHECK(dsi_packet_sequence(Mode::SyncPulse, Fmt::Rgb666).words[7] == 0x2CCDCECA && dsi_packet_sequence(Mode::SyncPulse, Fmt::Rgb565).words[11] == 0x2CC9CECA &&
        dsi_packet_sequence(Mode::SyncPulse, Fmt::Rgb666Packed).words[7] == 0x2CCBCECA);
  s = dsi_packet_sequence(Mode::SyncEvent, Fmt::Rgb888);
  const uint32_t event[12] = {0x40091E08, 0, 0x40091F08, 0, 0x40091F08, 0, 0x3F3B2B08, 0x2CC, 0x40091F08, 0, 0x3F3B2B08, 0x2CC};
  for (uint32_t i = 0; i < 12; ++i) CHECK(s.words[i] == event[i]);
  CHECK(dsi_packet_sequence(Mode::SyncEvent, Fmt::Rgb565).words[6] == 0x273B2B08);   // pixel type 0x0e in the third slot
  s = dsi_packet_sequence(Mode::Command, Fmt::Rgb888);
  for (uint32_t i = 0; i < 12; ++i) CHECK(s.words[i] == (i == 6 ? 0x400003CBu : i == 10 ? 0x400003CDu : 0u));

  // Lengths of 1080p RGB888: hact 5760, hsw 132 - 10, hbp 444 - 14, hfp 264 - 8.
  Optional<NvTegraDsiLengths> l = dsi_lengths(mode_1080p(), Fmt::Rgb888, Mode::SyncPulse, false);
  CHECK(l.has_value() && l.value().len01 == 0x007A0000 && l.value().len23 == 0x168001AE && l.value().len45 == 0x100 && l.value().len67 == 0x0F0F0000);
  l = dsi_lengths(mode_1080p(), Fmt::Rgb888, Mode::SyncEvent, false);   // hbp += hsw: 576 - 14
  CHECK(l.has_value() && l.value().len23 == 0x16800232 && l.value().len01 == 0x007A0000);
  l = dsi_lengths(mode_1080p(), Fmt::Rgb888, Mode::SyncPulse, true);    // halves: 2880, 66, 222, 132
  CHECK(l.has_value() && l.value().len01 == 0x00380000 && l.value().len23 == 0x0B4000D0 && l.value().len45 == 0x7C);
  l = dsi_lengths(mode_1080p(), Fmt::Rgb888, Mode::Command, false);
  CHECK(l.has_value() && l.value().len01 == 0 && l.value().len23 == 0x16810000 && l.value().len45 == 0x16810000 && l.value().len67 == 0);
  l = dsi_lengths(mode_1080p(), Fmt::Rgb888, Mode::Command, true);      // 1 + 960 x 3
  CHECK(l.has_value() && l.value().len23 == 0x0B410000);
  l = dsi_lengths(mode_1080p(), Fmt::Rgb666Packed, Mode::SyncPulse, false);   // 9/4: hact 4320, hsw 99, hbp 333, hfp 198
  CHECK(l.has_value() && l.value().len01 == (89u << 16) && l.value().len23 == (4320u << 16 | 319) && l.value().len45 == 190);
  NvTegraMode narrow = mode_1080p();
  narrow.hsync_end = narrow.hsync_start + 3;   // hsw 9 bytes: too short with sync pulses, unused without them
  CHECK(!dsi_lengths(narrow, Fmt::Rgb888, Mode::SyncPulse, false).has_value());
  l = dsi_lengths(narrow, Fmt::Rgb888, Mode::SyncEvent, false);
  CHECK(l.has_value() && l.value().len01 == 0);
  narrow = mode_1080p();
  narrow.hsync_start = narrow.hdisplay + 2;   // hfp 6 bytes
  CHECK(!dsi_lengths(narrow, Fmt::Rgb888, Mode::SyncPulse, false).has_value());
  narrow = mode_1080p();
  narrow.htotal = narrow.hsync_end + 4;       // hbp 12 bytes
  CHECK(!dsi_lengths(narrow, Fmt::Rgb888, Mode::SyncPulse, false).has_value());

  // SOL delay: 8 x mul / div; ganged 1080p RGB888 on 4 + 4 lanes: 825 - 413 + (4 + 6) + 20.
  CHECK(dsi_sol_delay(mode_1080p(), Fmt::Rgb888, 4, false) == 24 && dsi_sol_delay(mode_1080p(), Fmt::Rgb666Packed, 4, false) == 18 &&
        dsi_sol_delay(mode_1080p(), Fmt::Rgb565, 4, false) == 16);
  CHECK(dsi_sol_delay(mode_1080p(), Fmt::Rgb888, 8, true) == 442);
  // Timeouts: HTX 111375000 / 60 / 512 = 3625, PR 2 ms = 435 units of 512 byte clocks.
  CHECK(dsi_vrefresh(mode_1080p()) == 60);
  const NvTegraDsiTimeouts to = dsi_timeouts(111'375'000, 60);
  CHECK(to.timeout0 == 0x20000e29 && to.timeout1 == 0x01b32000);
  CHECK((dsi_timeouts(4'000'000'000ull, 1).timeout0 & 0xFFFF) == 0xFFFF);   // capped

  // Packet kinds and chips.
  CHECK(dsi_is_long_packet(0x39) && dsi_is_long_packet(0x29) && dsi_is_long_packet(0x3E) && dsi_is_long_packet(0x19) && !dsi_is_long_packet(0x05) &&
        !dsi_is_long_packet(0x15) && !dsi_is_long_packet(0x06) && !dsi_is_long_packet(0x37) && !dsi_is_long_packet(0x23));
  CHECK(dsi_chip(Soc::Tegra186) == nullptr && dsi_chip(Soc::Tegra234) == nullptr && dsi_chip(Soc::Tegra132) == dsi_chip(Soc::Tegra124));
  CHECK(dsi_chip(Soc::Tegra20)->legacy_pads && !dsi_chip(Soc::Tegra20)->mipi_calibration && dsi_chip(Soc::Tegra20)->controllers == 1);
  CHECK(!dsi_chip(Soc::Tegra114)->legacy_pads && dsi_chip(Soc::Tegra114)->mipi_calibration && dsi_chip(Soc::Tegra210)->controllers == 4);
}

void test_enable_tegra124() {
  DsiBoard b(Soc::Tegra124);
  CHECK(b.build() && b.head_on(device()));
  CHECK(b.display.resources.rate(b.display.nodes[0], "parent") == 445'500'000 && b.display.resources.rate(b.display.nodes[0], "dc") == 445'500'000);
  b.display.log.clear();
  CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0 && b.dsi.enabled());
  CHECK(std::string(b.dsi.status()) == "running");
  // The order of 12.9's enable.
  CHECK(b.display.log.in_order({
      "supply_enable dsi@54300000 avdd-dsi-csi", "clock_enable dsi@54300000 dsi", "clock_enable dsi@54300000 lp", "reset_release dsi@54300000 dsi",
      text("d", kPad0, 0), text("d", kPad4, 0), text("d", kPad2, 0x77110), text("d", kPad3, 0x3333),
      text("d", kTimeout0, 0x20000e29), text("d", kTimeout1, 0x01b32000), text("d", kTally, 0), text("d", kPhy0, 0x0e0a1008),
      text("d", kPhy1, 0x090e2007), text("d", kPhy2, 0x000700ff), text("d", kBta, 0x00250e1d),
      "panel prepare", text("d", kTrigger, 2),
      text("d", kControl, 0x3030), text("d", kThreshold, 1920), text("d", kHostControl, kHs), text("d", kControl, 0x3032),
      text("d", kPktSeq0, 0x788B2608), text("d", kPktLen23, 0x168001AE), text("d", kSol, 24),
      "w0 " + hex(kWinOptions) + " " + hex(kDsiEnable),
      text("d", kPower, 1), "panel enable"}) ||
        (b.display.log.dump(), false));
  // The calibration ran between the pads and the timing.
  {
    int64_t first_mipi = -1;
    for (uint64_t i = 0; i < b.display.log.events.size() && first_mipi < 0; ++i)
      if (b.display.log.events[i].rfind("m ", 0) == 0) first_mipi = static_cast<int64_t>(i);
    CHECK(first_mipi > b.display.log.find(text("d", kPad3, 0x3333)) && first_mipi < b.display.log.find(text("d", kTimeout0, 0x20000e29)));
  }
  // The MIPI block calibrated DSIA only (CONFIG_DSIA 0x0e selected, DSIB 0x0f not).
  CHECK(b.mipi_model.calibrations == 1 && (b.mipi_model.reg(0x0e) & (1u << 21)) && !(b.mipi_model.reg(0x0f) & (1u << 21)));
  // No boot-loader disable: POWER_CONTROL was not written 0 before the prepare.
  CHECK(b.model.find_write(kPower, 0) < 0 || b.model.find_write(kPower, 0) > b.model.find_write(kTimeout0, 0x20000e29));
  // Final state: video in the sync pulse sequence; the DCS commands of the panel restored DSI_CONTROL and DSI_HOST_CONTROL after them.
  CHECK(b.model.reg(kControl) == 0x3032 && b.model.reg(kHostControl) == kHs && b.model.reg(kPower) == 1 && b.model.reg(kPktLen01) == 0x007A0000 &&
        b.model.reg(kPktLen45) == 0x100 && b.model.reg(kPktLen67) == 0x0F0F0000 && b.model.reg(kPktSeq0 + 7) == 0x2CCFCECA);
  CHECK(!b.model.writes_of(kGangedStart).size() && !b.model.writes_of(kDcsCmds).size());
  CHECK((b.display.display.reg(0, kWinOptions) & kDsiEnable) != 0);
  // The panel's two packets: exit_sleep_mode (0x05, 0x11) and set_display_on (0x05, 0x29), in high speed, one lane, host enabled.
  CHECK(b.model.packets.size() == 2 && b.model.packets[0].words == std::vector<uint32_t>{0x1105} && b.model.packets[1].words == std::vector<uint32_t>{0x2905});
  CHECK(b.model.packets[0].host_control == (kHostBase | kHs) && b.model.packets[0].control == 1);
  CHECK(b.model.violation_count() == 0 && b.mipi_model.violations.empty() && b.display.display.violation_count() == 0);

  // Disable: 12.9 order.
  b.display.log.clear();
  CHECK(b.dsi.disable() == 0 && !b.dsi.enabled() && std::string(b.dsi.status()) == "off");
  CHECK(b.display.log.in_order({"panel disable", text("d", kTrigger, 2), text("d", kControl, 0x3030), "w0 " + hex(kWinOptions) + " 0x0", text("d", kPower, 0),
                                text("d", kPower, 1), "panel unprepare", text("d", kTrigger, 2), text("d", kGangedControl, 0), text("d", kPower, 0),
                                "reset_assert dsi@54300000 dsi", "clock_disable dsi@54300000 lp", "clock_disable dsi@54300000 dsi",
                                "supply_disable dsi@54300000 avdd-dsi-csi"}) ||
        (b.display.log.dump(), false));
  CHECK(b.model.packets.size() == 4 && b.model.packets[2].words == std::vector<uint32_t>{0x2805} && b.model.packets[3].words == std::vector<uint32_t>{0x1005});
  CHECK((b.display.display.reg(0, kWinOptions) & kDsiEnable) == 0 && b.all_off() && b.model.violation_count() == 0);
  CHECK(b.dsi.disable() == E::kEinval);
  CHECK(b.display.dc[0].disable() == 0);
}

void test_modes_and_formats() {
  // Command mode, RGB666 loosely packed, non-continuous clock, 2 lanes, on head 1.
  DsiBoard b(Soc::Tegra124);
  NvTegraDsiDevice d = device(Fmt::Rgb666, Mode::Command, 2);
  d.clock_non_continuous = true;
  CHECK(b.build() && b.head_on(d, 1));
  CHECK(b.dsi.enable(b.display.dc[1], mode_1080p(), d, nullptr) == 0);
  // FORMAT 2, LANES 1, SOURCE 1, HS_CLK_CTRL, DCS_ENABLE, VIDEO_ENABLE.
  CHECK(b.model.reg(kControl) == (0x100000u | 0x2000 | 0x10 | 0x4 | 0x8 | 0x2));
  CHECK(b.model.reg(kDcsCmds) == 0x2C3C && b.model.reg(kPktLen23) == 0x16810000 && b.model.reg(kPktLen01) == 0 && b.model.reg(kPktSeq0 + 6) == 0x400003CB);
  CHECK(b.model.packets.empty());   // no panel: no commands
  CHECK((b.display.display.reg(1, kWinOptions) & kDsiEnable) != 0 && (b.display.display.reg(0, kWinOptions) & kDsiEnable) == 0);
  CHECK(b.dsi.disable() == 0 && b.all_off());
  // Sync event mode with RGB565: the pixel packets carry 0x0e, not 0x3e (16).
  DsiBoard c(Soc::Tegra124);
  CHECK(c.build() && c.head_on(device(Fmt::Rgb565, Mode::SyncEvent)));
  CHECK(c.dsi.enable(c.display.dc[0], mode_1080p(), device(Fmt::Rgb565, Mode::SyncEvent), nullptr) == 0);
  CHECK(c.model.reg(kPktSeq0 + 6) == 0x273B2B08 && (c.model.reg(kControl) & 0x3000) == 0 && c.model.reg(kSol) == 16);
  CHECK(c.dsi.disable() == 0);
}

void test_bootloader_enabled() {
  DsiBoard b(Soc::Tegra124);
  CHECK(b.build() && b.head_on(device()));
  b.model.poke(kPower, 1);          // left on by the boot loader
  b.model.poke(kControl, 0x3032);
  b.display.log.clear();
  CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0);
  // The controller went off (no video, ganged mode off, POWER_CONTROL 0) before the timeouts and the panel's commands.
  CHECK(b.display.log.in_order({text("d", kControl, 0x3030), text("d", kGangedControl, 0), text("d", kPower, 0), text("d", kTimeout0, 0x20000e29),
                                "panel prepare"}));
  CHECK(b.dsi.disable() == 0);
}

void test_tegra20() {
  DsiBoard b(Soc::Tegra20);
  CHECK(b.config.mipi == nullptr && b.build() && b.head_on(device()));
  CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0);
  CHECK(b.model.reg(kPad0) == 0x06685000 && b.model.writes_of(kPad2).empty() && b.model.writes_of(kPad1).empty());
  CHECK(b.mipi_model.calibrations == 0);
  CHECK(b.dsi.disable() == 0 && b.model.writes_of(kGangedControl).empty() && b.all_off() && b.model.violation_count() == 0);
  // One controller: no ganged mode.
  DsiBoard c(Soc::Tegra20);
  CHECK(c.display.build() && c.dsi_b.initialize(c.config_b));
  c.config.slave = &c.dsi_b;
  CHECK(!c.dsi.initialize(c.config));
}

void test_ganged() {
  DsiBoard b(Soc::Tegra124);
  CHECK(b.build(true) && b.dsi.ganged() && b.dsi_b.is_slave());
  const NvTegraDsiDevice d = device();
  CHECK(b.dsi.total_lanes(d) == 8 && b.head_on(d));
  CHECK(b.display.resources.rate(b.display.nodes[0], "dc") == 223'000'000);
  CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), d, &b.panel) == 0 && b.dsi_b.enabled());
  CHECK(std::string(b.dsi.status()) == "running (ganged)");
  // Both controllers: the halves, the same head, the ganged SOL delay, both powered on.
  for (FakeNvTegraDsi* m : {&b.model, &b.model_b}) {
    CHECK(m->reg(kControl) == 0x3032 && m->reg(kPktLen23) == 0x0B4000D0 && m->reg(kPktLen01) == 0x00380000 && m->reg(kSol) == 442 &&
          m->reg(kGangedSize) == 0x03C003C0 && m->reg(kGangedControl) == 1 && m->reg(kPower) == 1);
    // 2 ns bit period: PHY_TIMING_0 = hsexit 120/16 -> 8 - 1, hstrail 92/16 -> 6, hszero 155/16 -> 10 - 3, hsprepare 75/16 -> 5 - 1.
    CHECK(m->reg(kPhy0) == 0x07060704);
  }
  CHECK(b.model.reg(kGangedStart) == 0 && b.model_b.reg(kGangedStart) == 960);
  // The panel talks to the master only; both pads calibrated together.
  CHECK(b.model.packets.size() == 2 && b.model_b.packets.empty());
  CHECK(b.mipi_model.calibrations == 1 && (b.mipi_model.reg(0x0e) & (1u << 21)) && (b.mipi_model.reg(0x0f) & (1u << 21)));
  // The slave takes no calls of its own.
  NvTegraDsiMessage m;
  m.type = 0x05;
  CHECK(b.dsi_b.enable(b.display.dc[1], mode_1080p(), d, nullptr) == E::kEbusy && b.dsi_b.transfer(m) == E::kEbusy && b.dsi_b.disable() == E::kEinval);
  CHECK(b.dsi.disable() == 0 && !b.dsi_b.enabled() && b.model_b.reg(kGangedControl) == 0 && b.model_b.reg(kPower) == 0 && b.all_off());
  CHECK(b.model.violation_count() == 0 && b.model_b.violation_count() == 0);
  // An odd width cannot be split.
  NvTegraMode odd = mode_1080p();
  odd.hdisplay = 1919;
  CHECK(b.dsi.enable(b.display.dc[0], odd, d, nullptr) == E::kEinval);
  // A slave cannot serve two masters, nor be its own.
  NvTegraDsi other;
  NvTegraDsi::Config oc = b.config_b;
  oc.slave = &b.dsi_b;
  CHECK(!other.initialize(oc));
}

// A board with the controller running (no panel), for the transfers.
struct Running {
  DsiBoard b{Soc::Tegra124};
  bool ok = false;
  Running() { ok = b.build() && b.head_on(device()) && b.dsi.enable(b.display.dc[0], mode_1080p(), device(), nullptr) == 0; }
  ~Running() {
    if (b.dsi.enabled()) (void)b.dsi.disable();
  }
};

void test_transfers() {
  // Not powered: no link.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build());
    NvTegraDsiMessage m;
    m.type = 0x05;
    CHECK(b.dsi.transfer(m) == E::kEnodev);
  }
  Running r;
  CHECK(r.ok);
  FakeNvTegraDsi& model = r.b.model;
  NvTegraDsi& dsi = r.b.dsi;
  // A DCS long write: header 0x39 with length 6, the payload as little-endian words; DSI_CONTROL and DSI_HOST_CONTROL are put back for the video.
  {
    const uint8_t payload[6] = {0xB0, 1, 2, 3, 4, 5};
    NvTegraDsiMessage m;
    m.type = 0x39;
    m.tx = ConstByteView(payload);
    model.clear_history();
    CHECK(dsi.transfer(m) == 6);
    CHECK(model.packets.size() == 1 && model.packets[0].words == (std::vector<uint32_t>{0x0639, 0x030201B0, 0x0504}));
    CHECK(model.packets[0].host_control == (kHostBase | kHs) && model.packets[0].control == 1);
    CHECK(model.reg(kControl) == 0x3032 && model.reg(kHostControl) == kHs);
  }
  // Short write with two bytes on channel 2, in low power: header 0x23 | 2 << 6, the bytes in the header; no HS.
  {
    const uint8_t data[2] = {0xAA, 0x55};
    NvTegraDsiMessage m;
    m.channel = 2;
    m.type = 0x23;
    m.tx = ConstByteView(data);
    m.low_power = true;
    model.clear_history();
    CHECK(dsi.transfer(m) == 2 && model.packets[0].words == std::vector<uint32_t>{0x55AAA3} && model.packets[0].host_control == kHostBase);
  }
  // Above 64 words the video FIFO is used (FIFO_SEL); above 1920 words it does not fit.
  {
    std::vector<uint8_t> big(300, 0x5A);
    NvTegraDsiMessage m;
    m.type = 0x29;
    m.tx = ConstByteView(big.data(), big.size());
    model.clear_history();
    CHECK(dsi.transfer(m) == 300 && (model.packets[0].host_control & kFifoSel) && model.packets[0].words.size() == 1 + 75);
    big.assign(252, 0);   // 256 bytes with the header: still the host FIFO
    m.tx = ConstByteView(big.data(), big.size());
    CHECK(dsi.transfer(m) == 252 && !(model.packets[1].host_control & kFifoSel));
    big.assign(1920 * 4 - 3, 0);
    m.tx = ConstByteView(big.data(), big.size());
    CHECK(dsi.transfer(m) == E::kEnospc && model.packets.size() == 2);
    big.assign(1920 * 4 - 4, 0);
    m.tx = ConstByteView(big.data(), big.size());
    CHECK(dsi.transfer(m) == 1920 * 4 - 4);
  }
  // Malformed messages.
  {
    const uint8_t three[3] = {1, 2, 3};
    NvTegraDsiMessage m;
    m.type = 0x15;
    m.tx = ConstByteView(three);
    CHECK(dsi.transfer(m) == E::kEinval);
    m.tx = ConstByteView();
    m.channel = 4;
    CHECK(dsi.transfer(m) == E::kEinval);
    m.channel = 0;
    m.type = 0x45;
    CHECK(dsi.transfer(m) == E::kEinval);
  }
  // A FIFO error is cleared first.
  {
    NvTegraDsiMessage m;
    m.type = 0x05;
    model.fifo_error = true;
    model.clear_history();
    CHECK(dsi.transfer(m) == 0 && !model.fifo_error);
    CHECK(model.find_write(kHostControl, 0x200000) >= 0 && model.find_write(kHostControl, 0x200000) < model.find_write(kPower, 1));
  }
  // Reads: DCS short 1 and 2 bytes, generic short 1 and 2 bytes (decoded like the DCS ones, 16), DCS and generic long.
  {
    uint8_t rx[8] = {};
    NvTegraDsiMessage m;
    m.type = 0x06;
    const uint8_t cmd[1] = {0x0A};
    m.tx = ConstByteView(cmd);
    m.rx = ByteView(rx, 1);
    model.responses.push_back({0x84, 0x9C21});
    model.clear_history();
    NvTegraDsiReply reply;
    CHECK(dsi.transfer(m, &reply) == 1 && rx[0] == 0x9C && reply.received == 1 && reply.trigger == 0x84 && !reply.error_reported);
    CHECK(model.packets[0].words == std::vector<uint32_t>{0x0A06} && model.packets[0].host_control == (kHostBase | kHs | kBta4));
    m.rx = ByteView(rx, 2);
    model.responses.push_back({0x84, 0x00BBAA22});
    CHECK(dsi.transfer(m) == 2 && rx[0] == 0xAA && rx[1] == 0xBB);
    model.responses.push_back({0x84, 0x5511});
    CHECK(dsi.transfer(m) == 1 && rx[0] == 0x55);
    model.responses.push_back({0x84, 0x00776612});
    CHECK(dsi.transfer(m) == 2 && rx[0] == 0x66 && rx[1] == 0x77);
    m.rx = ByteView(rx, 1);   // a 2-byte response into a 1-byte buffer: capped
    model.responses.push_back({0x84, 0x00776612});
    CHECK(dsi.transfer(m) == 1 && model.fifo_left() == 0);
    memset(rx, 0, sizeof rx);
    m.rx = ByteView(rx, 8);
    model.responses.push_back({0x84, 0x51C, 0x44332211, 0x55});
    CHECK(dsi.transfer(m) == 5 && rx[0] == 0x11 && rx[3] == 0x44 && rx[4] == 0x55 && rx[5] == 0 && model.fifo_left() == 0);
    memset(rx, 0, sizeof rx);
    m.rx = ByteView(rx, 3);
    model.responses.push_back({0x84, 0x51A, 0x44332211, 0x55});
    CHECK(dsi.transfer(m) == 3 && rx[2] == 0x33 && model.fifo_left() == 0);
    // The escape-mode trigger and an unknown one (counted).
    model.responses.push_back({0x87, 0x9C21});
    NvTegraDsiReply escape;
    CHECK(dsi.transfer(m, &escape) == 1 && escape.trigger == 0x87 && dsi.unknown_triggers() == 0);
    model.responses.push_back({0x99, 0x9C21});
    CHECK(dsi.transfer(m) == 1 && dsi.unknown_triggers() == 1);
    // Not a read response: EPROTO, the FIFO emptied.
    model.responses.push_back({0x84, 0x0000031D, 0x1, 0x2});
    CHECK(dsi.transfer(m) == E::kEproto && model.fifo_left() == 0);
    // Only the trigger came back: nothing read.
    model.responses.push_back({0x84});
    CHECK(dsi.transfer(m) == 0);
  }
  // Acknowledged write with an error report.
  {
    NvTegraDsiMessage m;
    m.type = 0x05;
    m.request_ack = true;
    model.responses.push_back({0x84, 0x00ABCD02});
    NvTegraDsiReply reply;
    model.clear_history();
    CHECK(dsi.transfer(m, &reply) == 0 && reply.error_reported && reply.error_report == 0xABCD && (model.packets[0].host_control & kBta4));
  }
  // Timeouts: the trigger never clears; no response comes. 250 ms each; DSI_CONTROL is restored afterwards.
  {
    NvTegraDsiMessage m;
    m.type = 0x05;
    model.trigger_stuck = true;
    const uint64_t before = r.b.display.time.now_us();
    CHECK(dsi.transfer(m) == E::kEtimedout && r.b.display.time.now_us() - before >= 250'000);
    CHECK(model.reg(kControl) == 0x3032);
    model.trigger_stuck = false;
    uint8_t rx[1];
    m.rx = ByteView(rx, 1);
    m.type = 0x06;
    CHECK(model.responses.empty() && dsi.transfer(m) == E::kEtimedout);
  }
  // The link helpers pick the data types.
  {
    struct Helpers final : INvTegraDsiPanel {
      int result = 0;
      int prepare(NvTegraDsiLink& link) override {
        const uint8_t one[1] = {0x77}, two[2] = {1, 2}, three[3] = {1, 2, 3};
        uint8_t rx[2];
        int r = 0;
        r |= link.dcs_write(0x36, ConstByteView(one)) != 2;
        r |= link.dcs_write(0x2A, ConstByteView(three)) != 4;
        r |= link.generic_write(ConstByteView()) != 0;
        r |= link.generic_write(ConstByteView(one)) != 1;
        r |= link.generic_write(ConstByteView(two)) != 2;
        r |= link.generic_write(ConstByteView(three)) != 3;
        r |= link.dcs_read(0x0A, ByteView()) != E::kEinval;
        r |= link.generic_read(ConstByteView(three), ByteView(rx, 1)) != E::kEinval;
        r |= link.generic_read(ConstByteView(two), ByteView(rx, 2)) != 2;
        result = r;
        return 0;
      }
      int enable(NvTegraDsiLink&) override { return 0; }
      void disable(NvTegraDsiLink&) override {}
      void unprepare(NvTegraDsiLink&) override {}
    } helpers;
    DsiBoard b(Soc::Tegra124);
    b.model.responses.push_back({0x84, 0x00020112});
    CHECK(b.build() && b.head_on(device()) && b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &helpers) == 0 && helpers.result == 0);
    const std::vector<std::vector<uint32_t>> expected = {{0x7736 << 8 | 0x15}, {0x0439, 0x0302012A}, {0x03}, {0x7713}, {0x020123}, {0x0329, 0x030201},
                                                         {0x020124}};
    CHECK(b.model.packets.size() == expected.size());
    for (size_t i = 0; i < expected.size() && i < b.model.packets.size(); ++i) {
      CHECK(b.model.packets[i].words == expected[i] || (printf("  packet %zu: 0x%x (%zu words)\n", i, b.model.packets[i].words[0], b.model.packets[i].words.size()), false));
    }
    CHECK(b.dsi.disable() == 0);
  }
  CHECK(model.violation_count() == 0);
}

void test_failures() {
  // Initialisation.
  {
    DsiBoard b(Soc::Tegra186);
    CHECK(b.display.build() && !b.dsi.initialize(b.config));
    DsiBoard c(Soc::Tegra114);
    NvTegraDsi::Config bad = c.config;
    bad.mipi = nullptr;   // Tegra114+ calibrates its pads
    CHECK(c.display.build() && !c.dsi.initialize(bad));
    bad = c.config;
    bad.mipi_pads = 0;
    CHECK(!c.dsi.initialize(bad));
    bad = c.config;
    bad.registers = nullptr;
    CHECK(!c.dsi.initialize(bad));
    CHECK(c.dsi.initialize(c.config) && !c.dsi.initialize(c.config));
  }
  // Refused before anything is powered.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build());
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), nullptr) == E::kEinval);   // head not enabled
    CHECK(b.head_on(device()));
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(Fmt::Rgb888, Mode::SyncPulse, 0), nullptr) == E::kEinval);
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(Fmt::Rgb888, Mode::SyncPulse, 5), nullptr) == E::kEinval);
    NvTegraMode m = mode_1080p();
    m.hsync_start = m.hdisplay + 2;
    CHECK(b.dsi.enable(b.display.dc[0], m, device(), nullptr) == E::kEinval);
    m = mode_1080p();
    m.interlaced = true;
    CHECK(b.dsi.enable(b.display.dc[0], m, device(), nullptr) == E::kEinval);
    CHECK(!b.display.log.contains("supply_enable dsi@54300000 avdd-dsi-csi") && !b.dsi.enabled());
    FakeNvTegraDisplayBoard nv(Soc::Tegra186);
    CHECK(nv.build() && nv.dc[0].enable(mode_1080p(), NvTegraDcClock(), NvTegraDcOutput::Sor) == 0);
    CHECK(b.dsi.enable(nv.dc[0], mode_1080p(), device(), nullptr) == E::kEinval);
    CHECK(nv.dc[0].disable() == 0);
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), nullptr) == 0);
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), nullptr) == E::kEbusy);
    CHECK(b.dsi.disable() == 0);
  }
  // Each power step failing, undone.
  struct Case {
    const char* call;
    const char* resource;
    RS status;
    int error;
    const char* status_text;
  };
  const Case cases[] = {
      {"supply_enable", "avdd-dsi-csi", RS::Failed, E::kEio, "dsi: supply avdd-dsi-csi: failed"},
      {"clock_enable", "dsi", RS::Timeout, E::kEtimedout, "dsi: clock dsi: timed out"},
      {"clock_enable", "lp", RS::Failed, E::kEio, "dsi: clock lp: failed"},
      {"reset_release", "dsi", RS::Failed, E::kEio, "dsi: reset dsi: failed"},
  };
  for (const Case& k : cases) {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on(device()));
    b.display.resources.fail(k.call, k.resource, k.status);
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == k.error);
    CHECK(std::string(b.dsi.status()) == k.status_text || (printf("  status: %s\n", b.dsi.status()), false));
    CHECK(!b.dsi.enabled() && b.all_off() && b.model.violation_count() == 0 && !b.display.log.contains("panel prepare"));
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0 && b.dsi.disable() == 0);
  }
  // The slave's power failing undoes the master's.
  {
    DsiBoard b(Soc::Tegra124);
    using RefKind = driver::PlatformReferenceKind;
    b.node_b.reference_count = 0;   // the slave's node lacks its module clock
    FakePlatformBus::add_reference(b.node_b, RefKind::Clock, "lp", 1, {147});
    FakePlatformBus::add_reference(b.node_b, RefKind::Reset, "dsi", 1, {48});
    CHECK(b.build(true) && b.head_on(device()));
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), nullptr) == E::kEio && b.all_off() && !b.dsi.enabled());
    CHECK(std::string(b.dsi.status()) == "dsi: slave power failed");
  }
  // The calibration block's clock cannot be enabled (its node has none): EIO, all off.
  {
    DsiBoard b(Soc::Tegra124);
    b.mipi_node.reference_count = 0;
    CHECK(b.build() && b.head_on(device()));
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == E::kEio && std::string(b.dsi.status()) == "dsi: pad calibration failed");
    CHECK(b.all_off() && b.mipi.users() == 0 && !b.display.log.contains("panel prepare"));
  }
  // The calibration never finishes: ETIMEDOUT, all off.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on(device()));
    b.mipi_model.stuck = true;
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == E::kEtimedout && b.all_off() && b.mipi.users() == 0);
  }
  // The panel's prepare fails: its error passed up, everything off, the DC never told to drive DSI.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on(device()));
    b.panel.prepare_error = -5;
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == -5 && std::string(b.dsi.status()) == "dsi: panel prepare failed");
    CHECK(b.all_off() && (b.display.display.reg(0, kWinOptions) & kDsiEnable) == 0 && b.mipi.users() == 0);
  }
  // The panel's enable fails: torn down, the panel unprepared but never disabled.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on(device()));
    b.panel.enable_error = -16;
    CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == -16 && !b.dsi.enabled());
    CHECK(b.display.log.contains("panel unprepare") && !b.display.log.contains("panel disable") && b.all_off());
    CHECK((b.display.display.reg(0, kWinOptions) & kDsiEnable) == 0 && b.model.violation_count() == 0);
  }
  // Not idle in 100 ms: ETIMEDOUT, the rest of the disable still runs.
  {
    DsiBoard b(Soc::Tegra124);
    CHECK(b.build() && b.head_on(device()) && b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0);
    b.model.idle_stuck = true;
    CHECK(b.dsi.disable() == E::kEtimedout && !b.dsi.enabled() && b.all_off() && b.display.log.contains("panel unprepare"));
    CHECK(std::string(b.dsi.status()) == "dsi: not idle before the soft reset");
  }
}

void test_suspend_resume() {
  DsiBoard b(Soc::Tegra124);
  CHECK(b.build() && b.head_on(device()) && b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == 0);
  b.dsi.suspend();
  CHECK(!b.dsi.enabled() && b.all_off());
  CHECK(b.dsi.enable(b.display.dc[0], mode_1080p(), device(), &b.panel) == E::kEbusy);
  b.model.clear_history();
  CHECK(b.dsi.resume() == 0 && b.dsi.enabled() && b.model.reg(kControl) == 0x3032 && b.model.packets.size() == 2);
  CHECK(b.dsi.resume() == 0);
  CHECK(b.dsi.disable() == 0);
  // Asleep while off: wakes off.
  b.dsi.suspend();
  CHECK(b.dsi.resume() == 0 && !b.dsi.enabled() && b.all_off());
}

}  // namespace

int main() {
  test_math();
  test_enable_tegra124();
  test_modes_and_formats();
  test_bootloader_enabled();
  test_tegra20();
  test_ganged();
  test_transfers();
  test_failures();
  test_suspend_resume();
  if (g_failed) {
    printf("NvTegraDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDsiTest: all passed\n");
  return 0;
}
