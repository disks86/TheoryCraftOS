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

// The DSI hosts of Vc4Display (S1 to S3, docs/Hardware/Broadcom/Vc4Display.md section 12.11, Vc4Display.Downstream.md sections 1 and 6) against a
// register model of DSI0 and DSI1: the PLLD fixup, the phy / escape / pixel clocks, every pre-enable write with its value worked out by hand from the
// document (timing words at a 181.824 MHz phy clock: UI 3 ns), ULPS entry and exit and their timeouts, short / long / pixel-FIFO / read transfers on both
// ports (DSI0's 3-byte pixel words, no DSI0 long reads), the timeout, HSTX and overflow recoveries, the downstream retry, and the BCM2835 DSI1 writes
// through a DMA copy.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using Kind = driver::PlatformReferenceKind;
using RS = driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode kPanelMode{30000, 800, 820, 830, 900, 480, 490, 492, 500, false, false};

// A model of one DSI host: INT_STAT and STAT write-one-to-clear; PHYC's ULPS bits drive STAT's ULPS / STOP bits (when `lanes_follow`); a write of
// TXPKT1C with CMD_EN finishes the command after `respond` (done, or the direction turnaround for reads, or the HSTX timeout).
struct DsiRig {
  enum class Answer { Done, Nothing, Hstx };
  EventLog log;
  RegisterModel regs;
  FakeResourceControl resources{log};
  FakeDriverTime time{&log};
  driver::PlatformDevice device;
  DsiPort port;
  bool lanes_follow = true;
  Answer answer = Answer::Done;
  uint32_t rx_header = 0;
  std::vector<uint8_t> rx_fifo;
  uint32_t rx_at = 0;

  bool dsi0() const { return port == DsiPort::Dsi0; }
  uint32_t int_stat() const { return dsi0() ? reg::kDsi0IntStat : reg::kDsi1IntStat; }
  uint32_t stat() const { return dsi0() ? reg::kDsi0Stat : reg::kDsi1Stat; }
  uint32_t phyc() const { return dsi0() ? reg::kDsi0Phyc : reg::kDsi1Phyc; }
  uint32_t txpkt1c() const { return dsi0() ? reg::kDsi0Txpkt1c : reg::kDsi1Txpkt1c; }

  explicit DsiRig(DsiPort p) : regs(p == DsiPort::Dsi0 ? "dsi0" : "dsi1", p == DsiPort::Dsi0 ? 0x78 : 0x90), device(make(p)), port(p) {
    regs.poke(p == DsiPort::Dsi0 ? reg::kDsi0Id : reg::kDsi1Id, reg::kDsiIdValue);
    regs.define(int_stat()).write_one_to_clear();
    regs.define(stat()).write_one_to_clear();
    regs.define(phyc()).on_write([this](uint64_t v) {
      if (!lanes_follow) return;
      const uint32_t ulps_bits = reg::kDsiPhycDlane0Ulps | reg::kDsiPhycDlane1Ulps | reg::kDsiPhycDlane2Ulps | reg::kDsiPhycDlane3Ulps;
      // Every lane reports ULPS while asked, STOP otherwise (DSI1 STAT layout on both ports, as the driver reads it).
      const uint64_t s = regs.peek(stat());
      if (v & ulps_bits) regs.poke(stat(), s | 0xaa000000u | reg::kDsi1StatPhyClockUlps);
      else regs.poke(stat(), s | 0x55000000u | reg::kDsi1StatPhyClockStop);
    });
    regs.define(txpkt1c()).on_write([this](uint64_t v) {
      if (!(v & reg::kDsiTxpkt1cCmdEn) || answer == Answer::Nothing) return;
      const bool read = reg::kDsiTxpkt1cCmdCtrl.take(static_cast<uint32_t>(v)) == reg::kDsiTxpkt1cCmdCtrlRx;
      uint32_t bits = 0;
      if (answer == Answer::Hstx) bits = dsi0() ? reg::kDsi0IntHstxTo : reg::kDsi1IntHstxTo;
      else if (read) bits = dsi0() ? reg::kDsi0IntPhyDirRtf : reg::kDsi1IntPhyDirRtf;
      else bits = dsi0() ? reg::kDsi0IntCmdcDone.place(1) : reg::kDsi1IntTxpkt1Done;
      regs.poke(int_stat(), regs.peek(int_stat()) | bits);
      regs.poke(dsi0() ? reg::kDsi0Rxpkt1h : reg::kDsi1Rxpkt1h, rx_header);
    });
    if (!dsi0()) regs.define(reg::kDsi1RxpktFifo).on_read([this](uint64_t) -> uint64_t { return rx_at < rx_fifo.size() ? rx_fifo[rx_at++] : 0; });
  }
  static driver::PlatformDevice make(DsiPort p) {
    driver::PlatformDevice d = FakePlatformBus::make(p == DsiPort::Dsi0 ? "dsi@7e209000" : "dsi@7e700000", "brcm,bcm2835-dsi1");
    for (const char* c : {"phy", "escape", "pixel"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 1);
    return d;
  }
};

DsiPanel panel(uint8_t lanes, DsiFormat format = DsiFormat::Rgb888, bool video = true, bool non_continuous = false) {
  DsiPanel p;
  p.lanes = lanes;
  p.format = format;
  p.video_mode = video;
  p.non_continuous_clock = non_continuous;
  return p;
}

DsiConfig config(DsiPort port, bool downstream = false, uint64_t parent = 2'000'000'000) {
  DsiConfig c;
  c.port = port;
  c.pll_parent_hz = parent;
  c.downstream_rules = downstream;
  return c;
}

void arithmetic() {
  // Divider: bits per pixel / lanes, integer.
  CHECK(dsi_divider(panel(4)) == 6 && dsi_divider(panel(3)) == 8 && dsi_divider(panel(1)) == 24 && dsi_divider(panel(2, DsiFormat::Rgb666)) == 12);
  CHECK(dsi_divider(panel(4, DsiFormat::Rgb666Packed)) == 4 && dsi_divider(panel(3, DsiFormat::Rgb565)) == 5);
  CHECK(dsi_pformat(DsiFormat::Rgb888) == 3 && dsi_pformat(DsiFormat::Rgb666) == 2 && dsi_pformat(DsiFormat::Rgb666Packed) == 1 &&
        dsi_pformat(DsiFormat::Rgb565) == 0);
  // Fixup at 2 GHz: 30 MHz x 6 = 180 MHz; 2 GHz / 11 = 181.8 MHz is the last divider not below it (2 GHz / 12 = 166.7 MHz is), so the pixel clock is
  // 181818181 / 6 = 30303030 Hz -> 30303 kHz; htotal 30303 * 900 / 30000 = 909, the sync moved by 9.
  const Optional<DisplayMode> fixed = dsi_mode_fixup(kPanelMode, 6, 2'000'000'000);
  CHECK(fixed.has_value() && fixed->clock_khz == 30303 && fixed->htotal == 909 && fixed->hsync_start == 829 && fixed->hsync_end == 839);
  CHECK(fixed.has_value() && fixed->hdisplay == 800 && fixed->vtotal == 500);
  // An exact divider: 2 GHz / 10 = 200 MHz = 33.333 MHz x 6.
  DisplayMode exact = kPanelMode;
  exact.clock_khz = 33333;
  const Optional<DisplayMode> e = dsi_mode_fixup(exact, 6, 2'000'000'000);
  CHECK(e.has_value() && e->clock_khz == 33333 && e->htotal == 900);
  // No PLL parent: unchanged. No clock or divider: refused. A mode too slow for divider 255 still gets 255.
  CHECK(dsi_mode_fixup(kPanelMode, 6, 0).has_value() && dsi_mode_fixup(kPanelMode, 6, 0)->clock_khz == 30000);
  DisplayMode none = kPanelMode;
  none.clock_khz = 0;
  CHECK(!dsi_mode_fixup(none, 6, 2'000'000'000).has_value() && !dsi_mode_fixup(kPanelMode, 0, 2'000'000'000).has_value());
  DisplayMode slow = kPanelMode;
  slow.clock_khz = 100;
  const Optional<DisplayMode> s = dsi_mode_fixup(slow, 6, 2'000'000'000);
  CHECK(s.has_value() && s->clock_khz == 1307);   // 2e9 / 255 / 6 = 1307189 Hz
  // Phy clock: (30303000 + 1000) * 6.
  CHECK(fixed.has_value() && dsi_phy_clock(*fixed, 6) == 181'824'000);
  // Timings at 181.824 MHz: UI = ceil(500000000 / 181824000) = 3 ns; T(ns, ui) = round_up(ui + ceil(ns / 3), 8).
  // CZERO T(262,0) = 88, CPRE 8, CPREP T(38,0) = 16 -> 0x1601010; CTRAIL 24, CPOST 72 -> 0x3048; WUP T(1e6,0) = 333336 = 0x51618;
  // EXIT 40, ZERO 48, PRE 24 -> 0xa06018; LPX T(60,0) = 24, TRAIL max(8, 24) -> 0x3018; INIT T(5e6,0) = 1666672 = 0x196e70;
  // lpx 6: TA_GET 30, TA_SURE 6, TA_GO 24, LP_LPX 6 -> 0x1e061806; LP_WUP 100000 = 0x186a0.
  const Optional<DsiTimings> t = dsi_timings(181'824'000);
  CHECK(t.has_value() && t->hs_clt0 == 0x1601010 && t->hs_clt1 == 0x3048 && t->hs_clt2 == 0x51618 && t->hs_dlt3 == 0xa06018);
  CHECK(t.has_value() && t->hs_dlt4 == 0x3018 && t->hs_dlt5 == 0x196e70 && t->hs_dlt6 == 0x1e061806 && t->hs_dlt7 == 0x186a0 && t->lpx == 6);
  CHECK(!dsi_timings(0).has_value());
  // PHYC: DSI1 four lanes, continuous clock: lanes 0x1111, CLANE 0x10000, HS_CLK_CONTINUOUS 0x40000, ESC_CLK_LPDT 5 << 20.
  CHECK(dsi_phyc(DsiPort::Dsi1, panel(4), 6) == 0x551111);
  // DSI1 two lanes, clock may stop; DSI0 two lanes: CLANE 0x100, HS_CLK_CONTINUOUS 0x400, ESC 5 << 12.
  CHECK(dsi_phyc(DsiPort::Dsi1, panel(2, DsiFormat::Rgb888, true, true), 6) == 0x510011);
  CHECK(dsi_phyc(DsiPort::Dsi0, panel(2), 6) == 0x5511);
  // Packet types.
  CHECK(dsi_type_is_long(0x39) && dsi_type_is_long(0x29) && dsi_type_is_long(0x09) && !dsi_type_is_long(0x05) && !dsi_type_is_long(0x15));
  CHECK(dsi_type_is_read(0x06) && dsi_type_is_read(0x14) && !dsi_type_is_read(0x05) && !dsi_type_is_read(0x37));
  for (uint32_t i = 0; i <= static_cast<uint32_t>(DsiStatus::UlpsTimeout); ++i) CHECK(dsi_status_name(static_cast<DsiStatus>(i))[0] != '?');
}

constexpr uint32_t kDsi1Errors = 0x3fc0;   // DSI1 INT bits 6..13
constexpr uint32_t kDsi0Errors = 0x7f8;    // DSI0 INT bits 3..10

void dsi1_enable() {
  DsiRig rig(DsiPort::Dsi1);
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(4));
  CHECK(dsi.probe() == DsiStatus::Ok && dsi.kind() == Encoder::Dsi1);
  CHECK(dsi.pre_configure(kPanelMode) && dsi.enabled());
  // Clocks: escape 100 MHz, phy 181.824 MHz, pixel at the byte clock (/ 8).
  CHECK(rig.resources.rate(rig.device, "escape") == 100'000'000 && rig.resources.rate(rig.device, "phy") == 181'824'000 &&
        rig.resources.rate(rig.device, "pixel") == 22'728'000 && dsi.phy_clock_hz() == 181'824'000);
  CHECK(rig.log.in_order({"clock_enable dsi@7e700000 escape", "clock_enable dsi@7e700000 phy", "clock_enable dsi@7e700000 pixel"}));
  // AFEC0: PTAT 7, CTAT 7, IDR 6 on the clock lane and the four data lanes, RESET (13) = 0xdb6c2077; no PD bits with four lanes.
  // CTRL: SOFT_RESET_CFG | CLR_LDF | CLR_RXF | CLR_PDF | CLR_CDF = 0x4f0, then HSDT_EOT_DISABLE | RX_LPDT_EOT_DISABLE = 0x2800, CAL_BYTE (0x200), EN.
  // DISP0: PIX_CLK_DIV 6 << 13 | PFORMAT 3 << 2 | LP_STOP per frame 2 << 11 | ST_END = 0xd01c; DISP1 32-bit LE | ENABLE = 0x5.
  CHECK(rig.regs.wrote_in_order({{0x00, 0x4f0}, {0x00, 0x2800}, {0x70, 0xdb6c2077}, {0x74, 0}, {0x50, 0x1601010}, {0x54, 0x3048},
                                 {0x58, 0x51618}, {0x5c, 0xa06018}, {0x60, 0x3018}, {0x64, 0x196e70}, {0x68, 0x1e061806}, {0x6c, 0x186a0},
                                 {0x4c, 0x551111}, {0x00, 0x2a00}, {0x3c, 0}, {0x40, 0xffffff}, {0x44, 100000}, {0x48, 100000}, {0x2c, 0x5},
                                 {0x34, kDsi1Errors}, {0x00, 0x2a01}, {0x70, 0xdb6c0077}, {0x28, 0xd01c}}));
  // The AFE wait of 1 ms happened.
  CHECK(rig.time.total_delay_us() >= 1000);
  // Not latched in ULPS: the exit is skipped (no PHYC write besides the one of step 7).
  CHECK(rig.regs.writes_to(reg::kDsi1Phyc).size() == 1);
  CHECK(dsi.post_enable(kPanelMode) && dsi.video_on() && rig.regs.peek(reg::kDsi1Disp0Ctrl) == 0xd01d);
  dsi.post_disable();
  CHECK(!dsi.video_on() && rig.regs.peek(reg::kDsi1Disp0Ctrl) == 0xd01c);
  dsi.power_down();
  CHECK(!dsi.enabled() && rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.regs.violations().empty());
  // A step after power-down is refused.
  CHECK(!dsi.post_enable(kPanelMode) && dsi.last_status() == DsiStatus::NotEnabled);
}

void dsi0_enable() {
  DsiRig rig(DsiPort::Dsi0);
  // Command-mode panel, one lane: AFEC0 adds PD_DLANE1 (8) and RESET (11) = 0x977; AFEC1 IDR 6/6/6 = 0x666; DISP0 COMMAND_MODE.
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi0, false, 0), panel(1, DsiFormat::Rgb888, false));
  CHECK(dsi.probe() == DsiStatus::Ok && dsi.kind() == Encoder::Dsi0);
  CHECK(dsi.pre_configure(kPanelMode));
  // No fixup: phy = (30000000 + 1000) * 24 = 720024000; UI 1 ns.
  CHECK(rig.resources.rate(rig.device, "phy") == 720'024'000);
  // DSI0 FIFO resets: CLR_LDF | PBCF | CPBCF | PDF | CDF = 0xf8.
  CHECK(rig.regs.wrote_in_order({{0x00, 0x4f8}, {0x00, 0x2800}, {0x64, 0x977}, {0x68, 0x666}, {0x28, kDsi0Errors}, {0x00, 0x2a01},
                                 {0x64, 0x177}, {0x18, 0x2}}));
  dsi.power_down();
  CHECK(rig.resources.all_off());
  // DSI0 accepts at most two lanes; DSI1 at most four.
  DsiRig rig2(DsiPort::Dsi0);
  Dsi wide(rig2.regs, rig2.resources, rig2.device, rig2.time, config(DsiPort::Dsi0), panel(4));
  CHECK(!wide.pre_configure(kPanelMode) && wide.last_status() == DsiStatus::BadPanel && rig2.regs.write_count() == 0 && rig2.log.size() == 0);
  DsiRig rig3(DsiPort::Dsi1);
  Dsi five(rig3.regs, rig3.resources, rig3.device, rig3.time, config(DsiPort::Dsi1), panel(5));
  CHECK(!five.fixup(kPanelMode).has_value() && five.last_status() == DsiStatus::BadPanel);
  // The ID check.
  rig3.regs.poke(reg::kDsi1Id, 0);
  CHECK(five.probe() == DsiStatus::NotPresent);
}

void ulps() {
  DsiRig rig(DsiPort::Dsi1);
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(2, DsiFormat::Rgb888, true, true));
  CHECK(dsi.pre_configure(kPanelMode));
  rig.regs.clear_log();
  // Entry: STAT cleared with the ULPS mask (D0, D1, clock: 0x0a040000), PHYC ULPS bits (D0 0x2, D1 0x20, CLANE 0x20000), the latch (14), the STOP mask
  // cleared (0x05010000) and PHYC's ULPS bits cleared.
  CHECK(dsi.ulps(true) == DsiStatus::Ok);
  CHECK(rig.regs.wrote_in_order({{0x38, 0x0a040000}, {0x4c, 0x530033}, {0x70, rig.regs.peek(reg::kDsi1PhyAfec0)}, {0x38, 0x05010000},
                                 {0x4c, 0x510011}}));
  CHECK(rig.regs.peek(reg::kDsi1PhyAfec0) & reg::kDsi1PhyAfec0LatchUlps);
  // Already latched: nothing to do.
  rig.regs.clear_log();
  CHECK(dsi.ulps(true) == DsiStatus::Ok && rig.regs.write_count() == 0);
  // Exit clears the latch.
  CHECK(dsi.ulps(false) == DsiStatus::Ok && !(rig.regs.peek(reg::kDsi1PhyAfec0) & reg::kDsi1PhyAfec0LatchUlps));
  // Lanes that never report: 200 ms, then the PHYC bits and the latch go back.
  rig.lanes_follow = false;
  rig.regs.poke(reg::kDsi1Stat, 0);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(dsi.ulps(true) == DsiStatus::UlpsTimeout);
  CHECK(rig.time.total_delay_us() - before >= 200'000);
  CHECK((rig.regs.peek(reg::kDsi1Phyc) & 0x20022) == 0 && !(rig.regs.peek(reg::kDsi1PhyAfec0) & reg::kDsi1PhyAfec0LatchUlps));
  // A failed exit at pre-enable step 13 stops the clocks again.
  dsi.power_down();
  rig.regs.poke(reg::kDsi1PhyAfec0, reg::kDsi1PhyAfec0LatchUlps);   // pretend the lanes were left latched
  rig.lanes_follow = false;
  Dsi again(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(2));
  // pre-configure rewrites AFEC0 (no latch) in step 3, so the exit is skipped and the enable works even with dead lanes.
  CHECK(again.pre_configure(kPanelMode));
  again.power_down();
  CHECK(rig.resources.all_off());
}

void transfers_dsi1() {
  DsiRig rig(DsiPort::Dsi1);
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(4));
  DsiMessage m;
  m.data_type = 0x15;
  const uint8_t two[2] = {0x36, 0x00};
  m.tx = ConstByteView(two, 2);
  CHECK(dsi.transfer(m) == DsiStatus::NotEnabled);
  CHECK(dsi.pre_configure(kPanelMode));

  // Short write: header 0x15 | 0x0036 << 8; TXPKT1C REPEAT 1 << 10 | EN = 0x401; INT_STAT cleared of TXPKT1_DONE | PHY_DIR_RTF (0x200002), INT_EN
  // errors | TXPKT1_DONE during the transfer and errors after.
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  CHECK(rig.regs.wrote_exactly({{0x30, 0x200002}, {0x34, kDsi1Errors | 0x2}, {0x08, 0x3615}, {0x04, 0x401}, {0x30, 0x2}, {0x34, kDsi1Errors}}));
  // A short packet with 3 bytes is refused.
  const uint8_t three[3] = {1, 2, 3};
  m.tx = ConstByteView(three, 3);
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::BadMessage && rig.regs.write_count() == 0);

  // Long write of 5 bytes: all in the command FIFO; header 0x39 | 5 << 8 | 5 << 24; TXPKT1C + TYPE_LONG = 0x405.
  uint8_t bytes[1100];
  for (uint32_t i = 0; i < sizeof(bytes); ++i) bytes[i] = static_cast<uint8_t>(i);
  m.data_type = 0x39;
  m.tx = ConstByteView(bytes, 5);
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  CHECK(rig.regs.writes_to(reg::kDsi1TxpktCmdFifo) == std::vector<uint64_t>({0, 1, 2, 3, 4}));
  CHECK(rig.regs.wrote_in_order({{0x08, 0x05000539}, {0x04, 0x405}}));
  // 23 bytes: 23 % 4 = 3 through the command FIFO, five 4-byte words through the pixel FIFO (first 0x06050403), DISPLAY_NO secondary (2 << 8).
  m.data_type = 0x29;
  m.tx = ConstByteView(bytes, 23);
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  CHECK(rig.regs.writes_to(reg::kDsi1TxpktCmdFifo) == std::vector<uint64_t>({0, 1, 2}));
  CHECK(rig.regs.writes_to(reg::kDsi1TxpktPixFifo) == std::vector<uint64_t>({0x06050403, 0x0a090807, 0x0e0d0c0b, 0x1211100f, 0x16151413}));
  CHECK(rig.regs.wrote_in_order({{0x08, 0x03001729}, {0x04, 0x605}}));
  // Low power adds CMD_MODE_LP (8).
  m.low_power = true;
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::Ok && rig.regs.writes_to(reg::kDsi1Txpkt1c).back() == 0x60d);
  m.low_power = false;
  // 1027 bytes fit (3 + 256 words); 1028 do not.
  m.tx = ConstByteView(bytes, 1027);
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  m.tx = ConstByteView(bytes, 1028);
  CHECK(dsi.transfer(m) == DsiStatus::BadMessage);

  // Short read (DCS read 0x06, one parameter): CMD_CTRL RX (1 << 4) = 0x411, INT_EN errors | PHY_DIR_RTF; the answer from SHORT_0 / SHORT_1.
  uint8_t rx[4] = {};
  const uint8_t reg_a[1] = {0x0a};
  m.data_type = 0x06;
  m.tx = ConstByteView(reg_a, 1);
  m.rx = ByteView(rx, 2);
  rig.rx_header = reg::kDsiRxpkt1hShort0.place(0x9c) | reg::kDsiRxpkt1hShort1.place(0x01) | 0x21;
  rig.regs.clear_log();
  uint32_t got = 0;
  CHECK(dsi.transfer(m, &got) == DsiStatus::Ok && got == 2 && rx[0] == 0x9c && rx[1] == 0x01);
  CHECK(rig.regs.wrote_in_order({{0x34, kDsi1Errors | (1u << 21)}, {0x08, 0x0a06}, {0x04, 0x411}, {0x34, kDsi1Errors}}));
  // A read without a buffer is refused.
  m.rx = ByteView();
  CHECK(dsi.transfer(m) == DsiStatus::BadMessage);
  // Long read: three bytes through RXPKT_FIFO.
  rig.rx_header = reg::kDsiRxpkt1hPktTypeLong | reg::kDsiRxpkt1hBcParam.place(3);
  rig.rx_fifo = {0x11, 0x22, 0x33};
  rig.rx_at = 0;
  m.rx = ByteView(rx, 4);
  CHECK(dsi.transfer(m, &got) == DsiStatus::Ok && got == 3 && rx[0] == 0x11 && rx[2] == 0x33);
  // Longer than the buffer: overflow and the 12.11 step 8 recovery (CMD_EN off, FIFO reset, TXPKT1C 0, INT_EN errors).
  m.rx = ByteView(rx, 2);
  rig.regs.clear_log();
  CHECK(dsi.transfer(m, &got) == DsiStatus::RxOverflow && got == 0);
  CHECK(rig.regs.wrote_in_order({{0x04, 0x410}, {0x00, rig.regs.peek(0x00)}, {0x04, 0}, {0x34, kDsi1Errors}}));
  CHECK(rig.regs.peek(0x00) & 0xf0);

  // No answer: 1 s, then the recovery.
  m.data_type = 0x05;
  m.tx = ConstByteView(reg_a, 1);
  rig.answer = DsiRig::Answer::Nothing;
  const uint64_t before = rig.time.total_delay_us();
  CHECK(dsi.transfer(m) == DsiStatus::Timeout && rig.time.total_delay_us() - before >= 1'000'000);
  CHECK(rig.regs.peek(reg::kDsi1Txpkt1c) == 0 && rig.regs.peek(reg::kDsi1IntEn) == kDsi1Errors);
  // HSTX timeout ends the transfer with an error and counts an error interrupt.
  rig.answer = DsiRig::Answer::Hstx;
  const uint32_t errors = dsi.error_interrupts();
  CHECK(dsi.transfer(m) == DsiStatus::HstxTimeout && dsi.error_interrupts() == errors + 1 && rig.regs.peek(reg::kDsi1Txpkt1c) == 0);
  // With an interrupt line the routine runs from the interrupt: the wait only looks at what it recorded.
  rig.answer = DsiRig::Answer::Done;
  dsi.set_interrupt_attached(true);
  rig.regs.define(reg::kDsi1Txpkt1h).on_write([&](uint64_t) {});
  rig.time.at(10, [&] { (void)dsi.interrupt(); });
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  CHECK(!dsi.interrupt());   // INT_STAT is clear now
  dsi.power_down();
  CHECK(rig.resources.all_off());
}

void transfers_dsi0() {
  DsiRig rig(DsiPort::Dsi0);
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi0), panel(2));
  CHECK(dsi.pre_configure(kPanelMode));
  // 20 bytes: 20 % 3 = 2 through the command FIFO (0x14), six 3-byte words through the pixel FIFO (0x20): first bytes 2, 3, 4 = 0x020304.
  uint8_t bytes[32];
  for (uint32_t i = 0; i < sizeof(bytes); ++i) bytes[i] = static_cast<uint8_t>(i);
  DsiMessage m;
  m.data_type = 0x39;
  m.tx = ConstByteView(bytes, 20);
  rig.regs.clear_log();
  CHECK(dsi.transfer(m) == DsiStatus::Ok);
  CHECK(rig.regs.writes_to(reg::kDsi0TxpktCmdFifo) == std::vector<uint64_t>({0, 1}));
  CHECK(rig.regs.writes_to(reg::kDsi0TxpktPixFifo) == std::vector<uint64_t>({0x020304, 0x050607, 0x08090a, 0x0b0c0d, 0x0e0f10, 0x111213}));
  // DSI0 interrupts: CMDC_DONE [24:23] and PHY_DIR_RTF (22) cleared, CMDC_DONE "no repeat" (1 << 23) enabled.
  CHECK(rig.regs.wrote_in_order({{0x24, 0x1c00000}, {0x28, kDsi0Errors | 0x800000}, {0x08, 0x02001439}, {0x04, 0x605}, {0x28, kDsi0Errors}}));
  // Short read works; a long read is refused (no receive FIFO on DSI0).
  uint8_t rx[2] = {};
  const uint8_t p[1] = {0x0a};
  m.data_type = 0x06;
  m.tx = ConstByteView(p, 1);
  m.rx = ByteView(rx, 1);
  rig.rx_header = reg::kDsiRxpkt1hShort0.place(0x42);
  uint32_t got = 0;
  CHECK(dsi.transfer(m, &got) == DsiStatus::Ok && got == 1 && rx[0] == 0x42);
  rig.rx_header = reg::kDsiRxpkt1hPktTypeLong | reg::kDsiRxpkt1hBcParam.place(2);
  CHECK(dsi.transfer(m, &got) == DsiStatus::RxNotSupported && got == 0 && rig.regs.peek(reg::kDsi0Txpkt1c) == 0);
  dsi.power_down();
  CHECK(rig.resources.all_off() && rig.regs.violations().empty());
}

void downstream() {
  DsiRig rig(DsiPort::Dsi1);
  {
    Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1, true), panel(4));
    CHECK(dsi.pre_configure(kPanelMode));
    // FIFO resets after the clocks, with EN: CTRL = EN | 0xf0, then 0x2800; no SOFT_RESET write before the clocks.
    CHECK(rig.regs.writes_to(0x00).front() == 0xf1 && rig.regs.wrote_in_order({{0x00, 0xf1}, {0x00, 0x2800}}));
    CHECK(rig.log.find("clock_enable dsi@7e700000 pixel") >= 0);
    // A timeout with video off: 500 ms, then STAT.ERR_CONT_LP1 (11) cleared, DISP0 ENABLE pulsed for 30 ms, off for 30 ms, and one retry.
    rig.answer = DsiRig::Answer::Nothing;
    rig.time.at(500'000 + 30'000, [&] { rig.answer = DsiRig::Answer::Done; });
    DsiMessage m;
    m.data_type = 0x05;
    const uint8_t p[1] = {0x11};
    m.tx = ConstByteView(p, 1);
    rig.regs.clear_log();
    const uint64_t before = rig.time.total_delay_us();
    CHECK(dsi.transfer(m) == DsiStatus::Ok);
    CHECK(rig.time.total_delay_us() - before >= 500'000 + 60'000);
    CHECK(rig.regs.wrote_in_order({{0x04, 0x401}, {0x04, 0x400}, {0x38, 0x800}, {0x28, 0xd01d}, {0x28, 0xd01c}, {0x04, 0x401}}));
    // Both tries time out: the second failure is reported.
    rig.answer = DsiRig::Answer::Nothing;
    CHECK(dsi.transfer(m) == DsiStatus::Timeout);
    // With video on no retry happens.
    CHECK(dsi.post_enable(kPanelMode));
    const uint64_t t0 = rig.time.total_delay_us();
    CHECK(dsi.transfer(m) == DsiStatus::Timeout && rig.time.total_delay_us() - t0 < 600'000);
    rig.answer = DsiRig::Answer::Done;
    // Power-down: soft reset with the FIFO resets, AFEC0 = RESET | PD | PD_BG | PD of lanes 1..3 = 0x3f00, then the clocks.
    rig.regs.clear_log();
    dsi.power_down();
    CHECK(rig.regs.wrote_in_order({{0x28, 0xd01c}, {0x00, 0x4f0}, {0x00, 0x2800}, {0x70, 0x3f00}}) && rig.resources.all_off());
  }
  {
    // DSI0 vblank clears the pixel-buffer FIFO (CTRL bit 6) under the downstream rules only.
    DsiRig rig0(DsiPort::Dsi0);
    Dsi dsi(rig0.regs, rig0.resources, rig0.device, rig0.time, config(DsiPort::Dsi0, true), panel(2));
    dsi.vblank();
    CHECK(rig0.regs.write_count() == 0);   // off: nothing
    CHECK(dsi.pre_configure(kPanelMode));
    rig0.regs.poke(0x00, 0x2a01);
    dsi.vblank();
    CHECK(rig0.regs.peek(0x00) == 0x2a41);
    Dsi mainline(rig0.regs, rig0.resources, rig0.device, rig0.time, config(DsiPort::Dsi0), panel(2));
    rig0.regs.clear_log();
    mainline.vblank();
    CHECK(rig0.regs.write_count() == 0);
  }
}

void clock_failures() {
  for (const char* call : {"clock_enable", "clock_set_rate"}) {
    for (const char* clock : {"escape", "phy", "pixel"}) {
      DsiRig rig(DsiPort::Dsi1);
      Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(4));
      rig.resources.fail(call, clock, RS::Failed);
      CHECK(!dsi.pre_configure(kPanelMode) && dsi.last_status() == DsiStatus::ClockFailed && !dsi.enabled());
      CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0);
      CHECK(rig.regs.writes_to(reg::kDsi1Disp0Ctrl).empty());
    }
  }
  // A mode with no clock is refused before anything.
  DsiRig rig(DsiPort::Dsi1);
  Dsi dsi(rig.regs, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(4));
  DisplayMode none = kPanelMode;
  none.clock_khz = 0;
  CHECK(!dsi.pre_configure(none) && dsi.last_status() == DsiStatus::BadMode && rig.log.size() == 0 && rig.regs.write_count() == 0);
  // A second pre-configure restarts the host (clocks balanced).
  CHECK(dsi.pre_configure(kPanelMode) && dsi.post_enable(kPanelMode) && dsi.pre_configure(kPanelMode));
  CHECK(rig.resources.enable_count(rig.device, "phy") == 1 && !dsi.video_on());
}

// BCM2835 DSI1: every write is a DMA copy of a word; reads go straight to the block.
class FakeDmaCopy final : public IDmaWordCopy {
 public:
  RegisterModel& target;
  uint64_t base;
  bool refuse = false;
  uint32_t copies = 0;
  FakeDmaCopy(RegisterModel& t, uint64_t b) : target(t), base(b) {}
  bool copy_word(uint64_t source_bus, uint64_t destination_bus) override {
    ++copies;
    if (refuse) return false;
    const uint8_t* word = driver::dma_pointer(source_bus);
    const uint32_t value = uint32_t{word[0]} | (uint32_t{word[1]} << 8) | (uint32_t{word[2]} << 16) | (uint32_t{word[3]} << 24);
    target.write32(destination_bus - base, value);
    return true;
  }
};

void dma_writes() {
  DsiRig rig(DsiPort::Dsi1);
  DmaArena arena(1 << 16);
  driver::DmaBuffer word;
  CHECK(word.allocate(arena, 4, 64));
  constexpr uint64_t kBus = 0x7e700000;
  FakeDmaCopy dma(rig.regs, kBus);
  Dsi1DmaWriteSpace space(rig.regs, dma, word.view(), driver::dma_bus_address(word.view().data()), kBus);
  CHECK(space.length() == rig.regs.length() && space.read32(reg::kDsi1Id) == reg::kDsiIdValue);
  space.write32(reg::kDsi1Disp1Ctrl, 0x12345678);
  CHECK(dma.copies == 1 && rig.regs.peek(reg::kDsi1Disp1Ctrl) == 0x12345678 && space.failed_writes() == 0);
  // The whole enable through the DMA space.
  Dsi dsi(space, rig.resources, rig.device, rig.time, config(DsiPort::Dsi1), panel(4));
  CHECK(dsi.pre_configure(kPanelMode) && rig.regs.peek(reg::kDsi1Disp0Ctrl) == 0xd01c && dma.copies > 20);
  // Refused copies and other widths are counted and lost.
  dma.refuse = true;
  space.write32(reg::kDsi1Disp1Ctrl, 1);
  space.write16(reg::kDsi1Disp1Ctrl, 1);
  space.write32(0x90, 1);
  CHECK(space.failed_writes() == 3 && rig.regs.peek(reg::kDsi1Disp1Ctrl) == 0x5);
  dma.refuse = false;
  dsi.power_down();
  CHECK(rig.resources.all_off() && rig.regs.violations().empty());
}

}  // namespace

int main() {
  arithmetic();
  dsi1_enable();
  dsi0_enable();
  ulps();
  transfers_dsi1();
  transfers_dsi0();
  downstream();
  clock_failures();
  dma_writes();
  if (g_failed) {
    printf("Vc4DisplayDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayDsiTest: all passed\n");
  return 0;
}
