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

// Host test of the SOR output (Tegra.md 5.5, 6.3, 12.6, 12.10, 12.11, 15.1, 15.6, 16) against tests/FakeNvTegraSor.hpp and the display model: the
// per-SoC constants and moved registers; init and its failures; the HDMI enable on Tegra210 SOR1 (legacy DC) as exact register values worked out by
// hand from 12.11 (production row, crossbar, reference clock, HDMI_CTRL, head timing) and its order (lane sequencer after PD_TXD, PAD_CAL_PD around the
// production settings); HDMI 2.0 on Tegra186 (nvdisplay) with SCDC and the 5 s recheck; HDMI audio through the codec scratch interrupt; the eDP
// enable on Tegra124 (probe, eDP revision, link choice, termination calibration, training with the sink's adjust requests, the drive tables, the
// transfer unit, CSTM and PWM, the panel); the AUX read interval; rate fallback, post cursor at 5.4 Gbps and the -ERANGE that follows; a training
// that fails everywhere; the disable paths with the power-down tail; every timeout and refusal undone; CRC, the pad clock mux, suspend and resume.
//
// Run: tests/run_host_tests.sh NvTegraSorTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeNvTegraDisplayBoard.hpp"
#include "FakeNvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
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

constexpr uint32_t kSorLine = 108;
constexpr uint64_t kLut = 0x8'0000'1000ull;

// The words of 5.5 that move, as literals: PLL0, PLL1, DP_PADCTL0.
struct Words {
  uint32_t pll0, pll1, pll2, pll3, padctl0, padctl2;
};
Words words_of(Soc soc) {
  if (soc == Soc::Tegra186) return {0x163, 0x164, 0x165, 0x166, 0x168, 0x16a};
  if (soc == Soc::Tegra194) return {0x169, 0x16a, 0x16b, 0x16c, 0x16e, 0x16f};
  return {0x17, 0x18, 0x19, 0x1a, 0x5c, 0x73};
}

// A display board with a SOR node, its model, the DP sink, the SCDC bus, the clock parents and a panel.
struct SorBoard {
  Soc soc;
  Words w;
  FakeNvTegraDisplayBoard display;
  FakeNvTegraSor model;
  FakeDpSink sink{&display.time};
  FakeScdcBus ddc;
  FakeClockParents parents;
  FakeEdpPanel panel;
  driver::PlatformDevice node;
  NvTegraSor sor;
  NvTegraSor::Config config;
  int clocks = 0;

  // `kind`: 0 HDMI (DDC, no AUX), 1 DP (AUX), 2 eDP (AUX and panel), 3 LVDS (a panel, no AUX).
  SorBoard(Soc s, bool sor1, int kind, const char* pad) : soc(s), w(words_of(s)), display(s), model(&display.log, w.pll1, w.padctl0) {
    using RefKind = driver::PlatformReferenceKind;
    node = FakePlatformBus::make("sor@54540000", sor1 ? "nvidia,tegra210-sor1" : "nvidia,tegra124-sor");
    FakePlatformBus::add_range(node, "", 0x54540000, 0x40000);
    FakePlatformBus::add_interrupt(node, "", kSorLine);
    for (const char* clock : {"sor", "out", "parent", "dp", "safe", "pad"}) FakePlatformBus::add_reference(node, RefKind::Clock, clock, 1, {60});
    FakePlatformBus::add_reference(node, RefKind::Reset, "sor", 1, {60});
    for (const char* supply : {"avdd-io-hdmi-dp", "vdd-hdmi-dp-pll", "hdmi"}) FakePlatformBus::add_reference(node, RefKind::Supply, supply, 2, {1});
    FakePlatformBus::add_reference(node, RefKind::PowerDomain, pad, 3, {1});
    auto previous = display.resources.observer;
    display.resources.observer = [this, previous](const char* call, const driver::PlatformDevice& d, const std::string& name) {
      if (previous) previous(call, d, name);
      if (strcmp(d.name.c_str(), node.name.c_str()) != 0 || name != "sor") return;
      if (!strcmp(call, "clock_enable")) model.set_power(++clocks > 0, model.out_of_reset);
      if (!strcmp(call, "clock_disable")) model.set_power(--clocks > 0, model.out_of_reset);
      if (!strcmp(call, "reset_release")) model.set_power(model.clock_on, true);
      if (!strcmp(call, "reset_assert")) model.set_power(model.clock_on, false);
    };
    config.device = &node;
    config.soc = soc_info(s);
    config.sor1 = sor1;
    if (s == Soc::Tegra186 || s == Soc::Tegra194) config.index = 0u;
    config.registers = &model;
    config.resources = &display.resources;
    config.parents = &parents;
    config.time = &display.time;
    config.interrupt_number = kSorLine;
    config.has_interrupt = true;
    if (kind == 0) config.ddc = &ddc;
    if (kind == 1 || kind == 2) config.aux = &sink;
    if (kind == 2 || kind == 3) config.panel = &panel;
  }
  bool build() { return display.build() && sor.initialize(config) && sor.start() == 0; }
  bool head_on(const NvTegraMode& mode, uint32_t pipe = 0) {
    return display.dc[pipe].enable(mode, sor_dc_clock(uint64_t{mode.clock_khz} * 1000), NvTegraDcOutput::Sor) == 0;
  }
  uint32_t dc_active(uint32_t word, uint32_t pipe = 0) { return display.display.active(pipe, word); }
};

NvTegraMode mode_4k60() {
  NvTegraMode m;
  m.clock_khz = 594000;
  m.hdisplay = 3840;
  m.hsync_start = 4016;
  m.hsync_end = 4104;
  m.htotal = 4400;
  m.vdisplay = 2160;
  m.vsync_start = 2168;
  m.vsync_end = 2178;
  m.vtotal = 2250;
  return m;
}

NvTegraMode mode_720p() {
  NvTegraMode m;
  m.clock_khz = 74250;
  m.hdisplay = 1280;
  m.hsync_start = 1390;
  m.hsync_end = 1430;
  m.htotal = 1650;
  m.vdisplay = 720;
  m.vsync_start = 725;
  m.vsync_end = 730;
  m.vtotal = 750;
  return m;
}

NvTegraSorHdmiSink hdmi_sink(const NvTegraMode& mode = mode_1080p()) {
  NvTegraSorHdmiSink s;
  s.mode = mode;
  for (uint32_t i = 0; i < 20; ++i) s.eld[i] = static_cast<uint8_t>(0x40 + i);
  s.eld_size = 20;
  return s;
}

NvTegraSorDpSink dp_sink(const NvTegraMode& mode = mode_1080p()) {
  NvTegraSorDpSink s;
  s.mode = mode;
  return s;
}

void test_constants() {
  // 5.5 per-SoC table.
  CHECK(sor_chip(Soc::Tegra20, false) == nullptr && sor_chip(Soc::Tegra114, false) == nullptr && sor_chip(Soc::Tegra234, false) == nullptr);
  const NvTegraSorChip& t124 = *sor_chip(Soc::Tegra124, false);
  CHECK(t124.lvds && !t124.hdmi && t124.dp && !t124.audio && !t124.nvdisplay && t124.lane_map[0] == 2 && t124.lane_map[2] == 0 && t124.xbar[0] == 0);
  CHECK(sor_chip(Soc::Tegra132, false)->lvds);
  const NvTegraSorChip& t210 = *sor_chip(Soc::Tegra210, false);
  const NvTegraSorChip& t210s1 = *sor_chip(Soc::Tegra210, true);
  CHECK(!t210.hdmi && t210.dp && !t210.audio && t210.lane_map[0] == 0 && t210.xbar[0] == 2);
  CHECK(t210s1.hdmi && t210s1.audio && t210s1.hdcp && !t210s1.nvdisplay);
  CHECK(sor_chip(Soc::Tegra186, true) == sor_chip(Soc::Tegra186, false));   // "sor1" is a Tegra210 name only
  const NvTegraSorChip& t194 = *sor_chip(Soc::Tegra194, false);
  CHECK(t194.nvdisplay && t194.hdmi && t194.lane_map[0] == 2 && t194.xbar[0] == 2 && sor_chip(Soc::Tegra186, false)->xbar[0] == 0);
  // 5.5 moved registers.
  const NvTegraSorLayout l124 = sor_layout(Soc::Tegra124), l186 = sor_layout(Soc::Tegra186), l194 = sor_layout(Soc::Tegra194);
  CHECK(l124.head_state(0, 0) == 0x05 && l124.head_state(1, 0) == 0x07 && l124.head_state(5, 1) == 0x10 && l124.pll0 == 0x17 && l124.pll3 == 0x1a);
  CHECK(l124.padctl0 == 0x5c && l124.padctl2 == 0x73 && l124.pll4 == 0);
  CHECK(l186.head_state(0, 0) == 0x151 && l186.head_state(1, 0) == 0x154 && l186.head_state(5, 0) == 0x160 && l186.head_state(2, 1) == 0x158);
  CHECK(l186.pll0 == 0x163 && l186.pll3 == 0x166 && l186.pll4 == 0x167 && l186.padctl0 == 0x168 && l186.padctl2 == 0x16a);
  CHECK(l194.head_state(1, 0) == 0x155 && l194.head_state(5, 0) == 0x165 && l194.pll0 == 0x169 && l194.pll4 == 0x16d && l194.padctl0 == 0x16e &&
        l194.padctl2 == 0x16f);
  const NvTegraDcClock c = sor_dc_clock(148500000);
  CHECK(c.dc_hz == 148500000 && c.parent_hz == 148500000 && c.shift_divider == 0);
}

void test_initialize() {
  {
    SorBoard b(Soc::Tegra186, false, 0, "hdmi-dp0");
    CHECK(b.display.build());
    NvTegraSor::Config c = b.config;
    c.index = Optional<uint32_t>();
    NvTegraSor s1;
    CHECK(!s1.initialize(c));   // nvdisplay needs nvidia,interface
    c.index = 2u;
    NvTegraSor s2;
    CHECK(!s2.initialize(c));   // Tegra186 has SOR0-1
    c = b.config;
    c.has_xbar = true;
    const uint8_t bad[5] = {0, 1, 2, 3, 5};
    memcpy(c.xbar, bad, 5);
    NvTegraSor s3;
    CHECK(!s3.initialize(c));
    c = b.config;
    c.soc = soc_info(Soc::Tegra30);
    NvTegraSor s4;
    CHECK(!s4.initialize(c));
    NvTegraSor s5;
    CHECK(s5.initialize(b.config) && !s5.initialize(b.config) && s5.index() == 0);
    CHECK(s5.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEnodev);   // not started
  }
  // 15.1 init order and the supplies; a failing clock undoes the supplies.
  {
    SorBoard b(Soc::Tegra210, true, 0, "hdmi");
    CHECK(b.display.build() && b.sor.initialize(b.config));
    b.display.resources.fail("clock_enable", "sor", RS::Failed);
    CHECK(b.sor.start() == E::kEio && strstr(b.sor.status(), "clock sor") != nullptr);
    CHECK(b.display.resources.supply_count(b.node, "avdd-io-hdmi-dp") == 0 && b.display.resources.supply_count(b.node, "vdd-hdmi-dp-pll") == 0);
    b.display.log.clear();
    CHECK(b.sor.start() == 0 && b.sor.started());
    CHECK(b.display.log.in_order({"supply_enable sor@54540000 avdd-io-hdmi-dp", "supply_enable sor@54540000 vdd-hdmi-dp-pll", "reset_assert sor@54540000 sor",
                               "clock_enable sor@54540000 sor", "reset_release sor@54540000 sor", "clock_enable sor@54540000 safe",
                               "clock_enable sor@54540000 dp"}));
    CHECK(b.display.time.total_delay_us() >= 1000);
    b.sor.stop();
    CHECK(b.display.resources.enable_count(b.node, "sor") == 0 && b.display.resources.enable_count(b.node, "safe") == 0 &&
          b.display.resources.supply_count(b.node, "avdd-io-hdmi-dp") == 0);
    CHECK(b.model.violation_count() == 0);
  }
}

void test_hdmi_tegra210() {
  SorBoard b(Soc::Tegra210, true, 0, "hdmi");
  CHECK(b.build());
  CHECK(b.sor.connector() == NvTegraSorConnector::Hdmi && b.sor.index() == 1);
  b.display.resources.set_rate(b.node, "sor", 101'250'000);   // the safe parent's rate: div = 101 x 4
  CHECK(b.head_on(mode_1080p()));
  b.model.clear_history();
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == 0);
  CHECK(b.sor.enabled() && b.sor.hdmi() && !b.sor.scrambling() && strcmp(b.sor.status(), "running (HDMI)") == 0);
  // Production row of 150 MHz (Tegra.Tables.md): ICHPMP 1, VCOCAP 3; LOADADJ 3, TERMADJ 9, TERM; BG 3/8, AVDD 4/4; drive 33 3a 3a 3a; TX_PU 0x66.
  CHECK(b.model.reg(0x17) == 0x01000300);
  CHECK(b.model.reg(0x18) == 0x00301300);
  CHECK(b.model.reg(0x1a) == 0x38000440);
  CHECK(b.model.reg(0x19) == 0);
  CHECK(b.model.reg(0x4e) == 0x3a3a3a33 && b.model.reg(0x52) == 0);
  CHECK(b.model.reg(0x5c) == 0x00C0660F);   // PAD_CAL_PD, TX_PU_ENABLE, TX_PU 0x66, PD_TXD 3..0
  CHECK(b.model.reg(0x73) == 0);
  CHECK(b.model.reg(0x13) == 0x28);         // G2_70, SINGLE_PCLK
  CHECK(b.model.reg(0x4c) == 0x000F0000);   // four lanes
  CHECK(b.model.reg(0x60) == 0);            // DP_SPARE0
  CHECK(b.model.reg(0x20) == 0x8800 && b.model.reg(0x22) == 0x0080A001 && b.model.reg(0x2a) == 0x0080A001);
  CHECK(b.model.reg(0xe6) == 0x6500);       // REFCLK DIV_INT 101
  CHECK(b.model.reg(0xe8) == 0);            // head 0, full range at 148.5 MHz
  CHECK(b.model.reg(0xc0) == 0x40060438);   // ENABLE, MAX_AC_PACKET 6, AUDIO_LAYOUT, REKEY 0x38
  CHECK(b.model.reg(0x4b) == 0 && b.model.reg(0x4a) == 0x8D111828);   // crossbar 2 1 0 3 4
  CHECK(b.model.reg(0x04) == 0x000A0141);   // CRC complete, owner head 0 + 1, 24 bpp, TMDS
  CHECK(b.model.reg(0x05) == 0);
  CHECK(b.model.reg(0x07) == 0x04650898 && b.model.reg(0x09) == 0x0004002B && b.model.reg(0x0b) == 0x002800BF && b.model.reg(0x0d) == 0x0460083F &&
        b.model.reg(0x0f) == 1);
  CHECK((b.model.reg(0x15) & 1) == 1 && b.model.attached());
  CHECK(b.model.reg(0x9f) == 0x201 && b.model.reg(0xa1) == 0x000D0282);   // AVI: checksum by the hardware, enabled; type 0x82 v2 len 13
  CHECK((b.model.reg(0x9a) & 1) == 0);
  CHECK(b.model.reg(0x11e) == 3 && b.model.reg(0x11d) == 3 && b.model.reg(0x10d) == 3 && b.model.eld_writes.size() == 96);
  CHECK(b.model.eld_writes[0] == 0x40 && b.model.eld_writes[19] == (19u << 8 | 0x53) && b.model.eld_writes[95] == 95u << 8);
  // The order: PD_TXD before the lane sequencer's power-up; PAD_CAL_PD cleared before the production settings and set after; power up before attach.
  const long pd = b.model.find(0x5c, 0xF, 0xF);
  const long lane = b.model.find(0x21, 0xFFFFFFFF, 0x80105000);
  CHECK(pd >= 0 && lane > pd);
  const long cal_off = b.model.find(0x5c, 0x800000, 0, lane);
  const long drive = b.model.find(0x4e, 0xFFFFFFFF, 0x3a3a3a33);
  const long cal_on = b.model.find(0x5c, 0x800000, 0x800000, drive);
  CHECK(cal_off > lane && drive > cal_off && cal_on > drive);
  const long power = b.model.find(0x15, 0x80000001, 0x80000001);
  const long attach = b.model.find(0x02, 0x8, 0x8);
  CHECK(power > cal_on && attach > power);
  CHECK(b.parents.calls.size() == 3 && b.parents.calls[0] == "sor<-safe" && b.parents.calls[1] == "sor<-pad" && b.parents.calls[2] == "out<-parent");
  CHECK(b.display.resources.rate(b.node, "parent") == 148500000);
  CHECK(b.display.resources.powered(b.node, "hdmi") && b.display.resources.supply_count(b.node, "hdmi") == 1);
  // The head: SOR_ENABLE(1) and SOR1_TIMING_CYA, VSYNC_H_POSITION(1), 888 without dithering, H_PULSE2.
  CHECK((b.dc_active(0x402) & 0x0C000000) == 0x0C000000);
  CHECK(b.dc_active(0x405) == 1 && (b.dc_active(0x430) & 0x30F) == 8);
  CHECK((b.dc_active(0x400) & 0x1000) == 0x1000);
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEbusy);
  // CRC.
  uint32_t crc = 0;
  CHECK(b.sor.read_crc(&crc) == 0 && crc == 0xC0FFEE && (b.model.reg(0x04) & 0xC0) == 0 && b.model.reg(0x1d) == 0);
  b.model.crc_stuck = true;
  CHECK(b.sor.read_crc(&crc) == E::kEtimedout);
  // Pad clock mux.
  CHECK(b.sor.set_pad_clock_parent(1) == 0 && (b.model.reg(0x13) & 3) == 2 && b.sor.pad_clock_parent().value_or(9) == 1);
  CHECK(b.sor.set_pad_clock_parent(0) == 0 && (b.model.reg(0x13) & 3) == 0 && b.sor.pad_clock_parent().value_or(9) == 0);
  CHECK(b.sor.set_pad_clock_parent(2) == E::kEinval);
  b.model.poke(0x13, 0x29);   // DIFF_PCLK reads as parent 0, DIFF_DPCLK as 1
  CHECK(b.sor.pad_clock_parent().value_or(9) == 0);
  b.model.poke(0x13, 0x2B);
  CHECK(b.sor.pad_clock_parent().value_or(9) == 1);
  // Disable: audio unprepared, detach, STATE1 0, the head's bits, the power-down tail, pad, supply, reset.
  b.model.clear_history();
  b.parents.calls.clear();
  CHECK(b.sor.disable() == 0 && !b.sor.enabled() && strcmp(b.sor.status(), "off") == 0);
  CHECK(b.model.reg(0x10d) == 0 && b.model.reg(0x11d) == 0 && b.model.reg(0x11e) == 0 && b.model.reg(0x04) == 0);
  const long safe_mode = b.model.find(0x02, 0x4, 0);
  const long pwr_down = b.model.find(0x15, 0x80000001, 0x80000000);
  const long port = b.model.find(0x19, 0x800000, 0x800000, pwr_down);
  const long vco = b.model.find(0x17, 0x5, 0x5, port);
  const long cap = b.model.find(0x19, 0x1020000, 0x1020000, vco);
  CHECK(safe_mode >= 0 && pwr_down > safe_mode && port > pwr_down && vco > port && cap > vco);
  CHECK(b.parents.calls.size() == 1 && b.parents.calls[0] == "sor<-safe");
  CHECK((b.dc_active(0x402) & 0x0C000000) == 0);
  CHECK(!b.display.resources.powered(b.node, "hdmi") && b.display.resources.supply_count(b.node, "hdmi") == 0);
  CHECK(b.display.resources.in_reset(b.node, "sor") && b.display.resources.enable_count(b.node, "sor") == 0);
  CHECK(b.sor.disable() == E::kEinval);
  CHECK(b.sor.read_crc(&crc) == E::kEinval);
  // Enabled again (runtime resume) it works the same.
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == 0 && b.model.reg(0x04) == 0x000A0141);
  CHECK(b.sor.disable() == 0);
  CHECK(b.model.violation_count() == 0);
}

void test_hdmi_audio() {
  SorBoard b(Soc::Tegra210, true, 0, "hdmi");
  CHECK(b.build() && b.head_on(mode_1080p()));
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == 0);
  b.model.clear_history();
  // 48 kHz, 16 bits, two channels.
  b.model.poke(0x10a, 0x40000000u | 1u << 4 | 1u);
  CHECK(b.model.raise(1));
  b.sor.poll();
  CHECK(b.sor.scratch_events() == 1 && b.sor.audio_enabled() && b.sor.sample_rate() == 48000 && b.sor.channels() == 2);
  CHECK(b.model.reg(0x11c) == 0);
  const std::vector<uint32_t> cntrl = b.model.writes_of(0xfc);
  CHECK(cntrl.size() == 2 && cntrl[0] == 0x20201000 && cntrl[1] == 0x20200000);
  CHECK(b.model.reg(0xfe) == 0x08000000 && b.model.reg(0xb1) == 0 && b.model.reg(0xcb) == 0x80010001);
  CHECK(b.model.reg(0xb4) == 0 && b.model.reg(0xb5) == 0x80000000);
  const std::vector<uint32_t> n = b.model.writes_of(0x13c);
  CHECK(n.size() == 2 && n[0] == 0x10100000 && n[1] == 0x10000000);
  CHECK(b.model.reg(0xff) == 4096 && b.model.reg(0x10f) == 16000);    // 0320
  CHECK(b.model.reg(0x100) == 4704 && b.model.reg(0x110) == 20000);   // 0441
  CHECK(b.model.reg(0x103) == 6144 && b.model.reg(0x113) == 24000);   // 0480
  CHECK(b.model.reg(0x105) == 24576 && b.model.reg(0x115) == 96000);  // 1920 (192 kHz family: 24000 x 24576 / 6144)
  // The NVAL/AVAL pairs are written before AUDIO_N leaves reset.
  CHECK(b.model.find(0x113, 0xFFFFFFFF, 24000) < b.model.find(0x13c, 0xFFFFFFFF, 0x10000000));
  CHECK(b.model.reg(0x9a) == 0x201 && b.model.reg(0x9c) == 0x000A0184);   // audio infoframe: type 0x84 v1 len 10
  // Six channels at 44.1 kHz: no null samples.
  b.model.poke(0x10a, 0x40000000u | 0x4000u | 1u << 4 | 5u);
  CHECK(b.model.raise(1));
  b.sor.poll();
  CHECK(b.sor.sample_rate() == 44100 && b.sor.channels() == 6 && b.model.reg(0xfc) == 0x00200000);
  // Not valid: audio off.
  b.model.poke(0x10a, 0);
  CHECK(b.model.raise(1));
  b.sor.poll();
  CHECK(!b.sor.audio_enabled() && (b.model.reg(0x9a) & 1) == 0 && b.sor.scratch_events() == 3);
  // A reserved rate code (decodes as 0 Hz) cannot be clocked.
  b.model.poke(0x10a, 0x40000000u | 7u << 11 | 1u << 4 | 1u);
  CHECK(b.model.raise(1));
  b.sor.poll();
  CHECK(!b.sor.audio_enabled() || b.sor.sample_rate() != 0);
  // Only SCRATCH1 (no format change): acknowledged, no work.
  CHECK(b.model.raise(2));
  b.sor.poll();
  CHECK(b.model.reg(0x11c) == 0 && b.sor.scratch_events() == 4);
  CHECK(b.sor.disable() == 0);
  // After disable the interrupt is masked and nothing reaches the line.
  CHECK(!b.model.raise(1));
  b.sor.poll();
  CHECK(b.sor.scratch_events() == 4);
  CHECK(b.model.violation_count() == 0);
}

void test_hdmi_interrupt_line() {
  SorBoard b(Soc::Tegra210, true, 0, "hdmi");
  b.config.interrupts = &b.display.lines;
  CHECK(b.build() && b.head_on(mode_1080p()));
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == 0 && b.sor.interrupt_driven());
  b.model.poke(0x10a, 0x40000000u | 1u << 4 | 1u);
  CHECK(b.model.raise(1));
  CHECK(b.display.lines.raise(kSorLine));
  b.sor.poll();   // (runs the deferred work where no thread does)
  CHECK(b.sor.audio_enabled() && b.sor.sample_rate() == 48000);
  CHECK(b.sor.disable() == 0 && !b.sor.interrupt_driven());
}

void test_hdmi2_tegra186() {
  SorBoard b(Soc::Tegra186, false, 0, "hdmi-dp0");
  CHECK(b.build());
  CHECK(b.head_on(mode_4k60()));
  NvTegraSorHdmiSink sink = hdmi_sink(mode_4k60());
  sink.output_lut = kLut;
  // From 340 MHz the sink must have SCDC; nvdisplay needs the LUT. Neither refusal touches the SOR.
  b.model.clear_history();
  CHECK(b.sor.enable_hdmi(b.display.dc[0], sink) == E::kEinval);
  sink.scdc = true;
  NvTegraSorHdmiSink no_lut = sink;
  no_lut.output_lut = 0;
  CHECK(b.sor.enable_hdmi(b.display.dc[0], no_lut) == E::kEinval);
  NvTegraSorHdmiSink bad_bpc = sink;
  bad_bpc.bpc = 7;
  CHECK(b.sor.enable_hdmi(b.display.dc[0], bad_bpc) == E::kEinval);
  CHECK(b.model.history.empty());
  CHECK(b.sor.enable_hdmi(b.display.dc[0], sink) == 0);
  CHECK(b.sor.scrambling() && strcmp(b.sor.status(), "running (HDMI 2.0, scrambled)") == 0);
  CHECK(b.model.reg(0x13) == 0x50);                          // G5_40
  CHECK(b.model.reg(0x13e) == 3);                            // SCRAMBLE | CLOCK_MODE_DIV_BY_4
  CHECK(b.ddc.writes.size() == 1 && b.ddc.writes[0].first == 0x20 && b.ddc.writes[0].second == 3);
  CHECK(b.display.resources.rate(b.node, "parent") == 297000000);
  // The moved words of Tegra186: PLL0 0x163 (600 MHz row: ICHPMP 5, FILTER 5, VCOCAP 3), DP_PADCTL0 0x168, DP_PADCTL2 0x16a (SPAREPLL 0x34).
  CHECK(b.model.reg(0x163) == 0x05050300);
  CHECK((b.model.reg(0x164) & 0x00F01F00) == 0x00301900);   // LOADADJ 3, TERMADJ 0xc, TERM
  CHECK((b.model.reg(0x168) & 0x00C0FF0F) == 0x00C0600F && b.model.reg(0x16a) == 0x34000000);
  CHECK(b.model.reg(0x4e) == 0x333d3d3d);
  CHECK(b.model.reg(0x154) == (2250u << 16 | 4400u) && b.model.reg(0x151) == 0 && b.model.reg(0x160) == 1);
  CHECK(b.model.reg(0x17) == 0 && b.model.reg(0x07) == 0);   // the Tegra124 words are not used
  CHECK(b.model.reg(0xe6) == 0 && b.model.reg(0xe8) == 0);   // no REFCLK, INPUT_CONTROL on nvdisplay
  // The head: SOR_ENABLE(0), the SOR protocol TMDS, the output LUT and CMU.
  CHECK((b.dc_active(0x402) & 0x0E000000) == 0x02000000);
  CHECK((b.dc_active(0x403) & 0xF00) == 0x100);
  CHECK((b.dc_active(0x430) & 0x10000F) == 0x100008);
  CHECK(b.display.resources.powered(b.node, "hdmi-dp0"));
  // The 5 s recheck: nothing before, then a sink that lost scrambling is set up again.
  b.display.time.advance(4'000'000);
  b.sor.poll();
  CHECK(b.sor.scdc_redone() == 0 && b.ddc.writes.size() == 1);
  b.display.time.advance(1'000'000);
  b.sor.poll();
  CHECK(b.sor.scdc_redone() == 0);   // still scrambling
  b.ddc.regs[0x21] = 0;
  b.display.time.advance(5'000'000);
  b.sor.poll();
  CHECK(b.sor.scdc_redone() == 1 && b.ddc.writes.size() == 2 && b.ddc.regs[0x20] == 3);
  b.ddc.fail = true;
  b.display.time.advance(5'000'000);
  b.sor.poll();
  CHECK(b.sor.scdc_redone() == 2 && strstr(b.sor.status(), "SCDC not answering") != nullptr);
  b.ddc.fail = false;
  // Disable: SCDC stopped (sink and SOR), HDMI2_CTRL cleared.
  CHECK(b.sor.disable() == 0);
  CHECK(b.ddc.writes.back().first == 0x20 && b.ddc.writes.back().second == 0 && b.model.reg(0x13e) == 0 && !b.sor.scrambling());
  CHECK((b.model.reg(0x165) & 0x1820000) == 0x1820000 && (b.model.reg(0x163) & 5) == 5);
  // An SCDC that does not answer fails the enable, undone.
  b.ddc.fail = true;
  CHECK(b.sor.enable_hdmi(b.display.dc[0], sink) == E::kEio && strstr(b.sor.status(), "SCDC") != nullptr && !b.sor.enabled());
  CHECK(!b.display.resources.powered(b.node, "hdmi-dp0") && b.display.resources.enable_count(b.node, "sor") == 0);
  CHECK(b.model.violation_count() == 0);
}

void test_hdmi_refusals_and_timeouts() {
  {
    SorBoard b(Soc::Tegra124, false, 0, "lvds");
    CHECK(b.build() && b.head_on(mode_1080p()));
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEinval);   // no HDMI on the Tegra124 SOR
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEinval);       // no AUX: not a DP connector
  }
  {
    SorBoard b(Soc::Tegra210, true, 1, "hdmi");
    CHECK(b.build() && b.head_on(mode_1080p()));
    CHECK(b.sor.connector() == NvTegraSorConnector::Dp);
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEinval);   // a DP connector
  }
  {
    SorBoard b(Soc::Tegra210, true, 0, "hdmi");
    CHECK(b.build());
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEinval);   // head off
    CHECK(b.head_on(mode_1080p()));
    NvTegraSorHdmiSink s = hdmi_sink();
    s.mode.clock_khz = 700000;   // above every production row
    CHECK(b.sor.enable_hdmi(b.display.dc[0], s) == E::kEinval);
    s = hdmi_sink();
    s.mode.interlaced = true;
    CHECK(b.sor.enable_hdmi(b.display.dc[0], s) == E::kEinval);
    s = hdmi_sink();
    s.eld_size = 97;
    CHECK(b.sor.enable_hdmi(b.display.dc[0], s) == E::kEinval);
    // The timeouts of 12.11 and 16, each undone: pad off, supply off, SOR in reset.
    struct Case {
      bool* flag;
      const char* text;
    } cases[] = {{&b.model.pwr_stuck, "power up timed out"}, {&b.model.lane_stuck, "lane power-up timed out"}, {&b.model.attach_stuck, "attach timed out"}};
    for (const Case& c : cases) {
      *c.flag = true;
      const uint64_t before = b.display.time.now_us();
      CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEtimedout);
      CHECK(strstr(b.sor.status(), c.text) != nullptr && !b.sor.enabled());
      CHECK(b.display.time.now_us() - before >= kSorSequenceTimeoutUs);
      CHECK(!b.display.resources.powered(b.node, "hdmi") && b.display.resources.supply_count(b.node, "hdmi") == 0);
      CHECK(b.display.resources.enable_count(b.node, "sor") == 0 && (b.dc_active(0x402) & 0x0C000000) == 0);
      CHECK((b.model.reg(0x17) & 5) == 5);   // the PLL is off again
      *c.flag = false;
    }
    // A clock parent the platform refuses; an I/O pad that does not power.
    b.parents.fail_parent = "pad";
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEio && strstr(b.sor.status(), "clock parent pad") != nullptr);
    b.parents.fail_parent.clear();
    b.display.resources.fail("power_on", "hdmi", RS::Failed);
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEio && strstr(b.sor.status(), "io pad hdmi") != nullptr);
    b.display.resources.fail("clock_enable", "sor", RS::Failed);
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == E::kEio);
    CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink()) == 0 && b.sor.disable() == 0);
    CHECK(b.model.violation_count() == 0);
  }
}

// The eDP panel on Tegra124: two HBR lanes for 1080p, alternate scrambler reset and eDP 1.2, swing and pre-emphasis 1 after the sink's request.
void test_edp_tegra124() {
  SorBoard b(Soc::Tegra124, false, 2, "lvds");
  b.sink.dpcd[0x0D] = 0x01;   // alternate scrambler reset
  b.sink.dpcd[0x700] = 0x01;  // eDP 1.2
  CHECK(b.build() && b.sor.connector() == NvTegraSorConnector::Edp);
  CHECK(b.head_on(mode_1080p()));
  b.model.clear_history();
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == 0);
  CHECK(b.sor.enabled() && !b.sor.hdmi() && strcmp(b.sor.status(), "running (DP)") == 0);
  const NvTegraSorDpLink& link = b.sor.dp_link();
  CHECK(link.edp && link.edp_revision == 0x12 && link.max_rate_khz == 270000 && link.lanes == 2 && link.rate_khz == 270000 && link.trained);
  CHECK(link.clock_recovery_reads == 2 && link.channel_eq_reads == 1 && link.downgrades == 0);
  CHECK(link.swing[0] == 1 && link.swing[1] == 1 && link.pre_emphasis[0] == 1 && link.pre_emphasis[1] == 1 && link.post_cursor[0] == 0);
  // The drive tables at (vs 1, pe 1, pc 0), lane 0 in byte 2 and lane 1 in byte 1 (lane map 2 1 0 3).
  const NvTegraSorLaneDrive d = sor_lane_drive(sor_drive_tables(Soc::Tegra124).value(), 1, 1, 0);
  CHECK(b.model.reg(0x4e) == (uint32_t{d.swing} << 16 | uint32_t{d.swing} << 8));
  CHECK(b.model.reg(0x52) == (uint32_t{d.pre_emphasis} << 16 | uint32_t{d.pre_emphasis} << 8));
  CHECK(b.model.writes_of(0x56).empty());   // no TPS3: LANE_POSTCURSOR0 is not written
  CHECK(b.model.reg(0x6d) == 0x5050);       // pattern off, Galois scrambler, 8b/10b, two lanes
  CHECK((b.model.reg(0x5c) & 0x00C0FFFF) == (0x00C00006u | uint32_t{d.tx_pu} << 8));
  // Termination calibration ends at the model's comparator point (5); LOADADJ 4 for 2.7 Gbps.
  CHECK(b.model.reg(0x18) == 0x00400B00);
  CHECK(b.model.reg(0x17) == 0x01000310 && b.model.reg(0x1a) == 0x2000 && b.model.reg(0x19) == 0x20000);
  CHECK(b.model.reg(0x13) == 0x2A);         // 2.7 Gbps, SINGLE_DPCLK (eDP)
  CHECK(b.model.reg(0x60) == 3);            // PANEL_INTERNAL, SEQ_ENABLE
  CHECK(b.model.reg(0x1c) == 0);            // SOR_LVDS
  const NvTegraDpTu tu = dp_transfer_unit(mode_1080p(), 24, 2, 270000, true).value();
  const NvTegraDpTuWords tw = dp_tu_words(tu);
  CHECK(b.model.reg(0x4c) == (0x00034001u | tw.linkctl_tu));
  CHECK(b.model.reg(0x58) == tw.config0 && b.model.reg(0x63) == tw.hblank && b.model.reg(0x64) == tw.vblank);
  CHECK(link.tu.tu_size == tu.tu_size && link.tu.watermark == tu.watermark);
  CHECK(b.model.reg(0x04) == 0x000A0841);   // CRC complete, owner 1, 24 bpp, DP_A
  CHECK(b.model.reg(0x1b) == 0x0001C800);   // CSTM: LVDS, LINK_ACT_A/B, UPPER
  CHECK(b.model.reg(0x32) == 0x400 && b.model.writes_of(0x33).size() == 1 && b.model.writes_of(0x33)[0] == 0x80000400);
  CHECK(b.model.reg(0x4a) == 0x8D111A20);   // crossbar 0 1 2 3 4 on both links
  // Lane sequences: every lane down (no PD_TXD), then lanes 0 and 1 up (PD_TXD bits 2 and 1).
  CHECK(b.model.lane_sequences.size() == 2 && b.model.lane_sequences[0].value == 0x80010000 && (b.model.lane_sequences[0].padctl0 & 0xF) == 0);
  CHECK(b.model.lane_sequences[1].value == 0x80100000 && (b.model.lane_sequences[1].padctl0 & 0xF) == 6);
  CHECK(b.model.find(0x5c, 0xF0, 0x60) > 0);   // precharge on lanes 0 and 1
  // The sink: link setup, coding, eDP alternate scrambler, the training sets and the pattern off, D0.
  CHECK(b.sink.written(0x100).size() == 1 && b.sink.writes[b.sink.writes.size() > 0 ? 0 : 0].first == 0x100);
  bool setup = false;
  for (const auto& w : b.sink.writes) setup |= w.first == 0x100 && w.second.size() == 2 && w.second[0] == 0x0a && w.second[1] == 0x82;
  CHECK(setup);
  CHECK(b.sink.written(0x108) == std::vector<uint8_t>{1} && b.sink.written(0x10A) == std::vector<uint8_t>{1});
  const std::vector<uint8_t> patterns = b.sink.written(0x102);
  CHECK(patterns.size() == 4 && patterns[0] == 0x21 && patterns[1] == 0x21 && patterns[2] == 0x22 && patterns[3] == 0);
  CHECK(b.sink.written(0x103).back() == 0x09);
  CHECK(b.sink.written(0x600) == std::vector<uint8_t>{1});
  CHECK(b.sink.written(0x10F).empty());   // no post cursor below 5.4 Gbps
  CHECK(b.panel.calls.size() == 2 && b.panel.calls[0] == "prepare" && b.panel.calls[1] == "enable");
  CHECK(b.sink.enables == 1 && b.display.resources.powered(b.node, "lvds"));
  CHECK((b.dc_active(0x402) & 0x0E000000) == 0x02000000);   // SOR_ENABLE(0), no SOR1_TIMING_CYA
  CHECK(b.parents.calls.size() == 2 && b.parents.calls[0] == "sor<-safe" && b.parents.calls[1] == "sor<-pad");
  // Disable (12.11 DP disable).
  b.model.clear_history();
  b.parents.calls.clear();
  CHECK(b.sor.disable() == 0);
  CHECK(b.sink.written(0x600).back() == 2);   // D3
  CHECK(b.panel.calls.size() == 4 && b.panel.calls[2] == "disable" && b.panel.calls[3] == "unprepare");
  CHECK(b.sink.disables == 1 && !b.display.resources.powered(b.node, "lvds"));
  const std::vector<uint32_t> state1 = b.model.writes_of(0x04);
  CHECK(state1.size() == 2 && state1[0] == 0 && state1[1] == 0);
  CHECK(b.parents.calls.size() == 2 && b.parents.calls[0] == "sor<-safe" && b.parents.calls[1] == "sor<-safe");
  CHECK((b.model.reg(0x19) & 0x1820000) == 0x1820000 && (b.model.reg(0x17) & 5) == 5);
  CHECK((b.dc_active(0x402) & 0x02000000) == 0 && b.display.resources.enable_count(b.node, "sor") == 0);
  // Suspend with the output on, then resume.
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == 0);
  b.sor.suspend();
  CHECK(!b.sor.enabled() && b.display.resources.enable_count(b.node, "sor") == 0);
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEbusy);
  CHECK(b.sor.resume() == 0 && b.sor.enabled() && b.sor.dp_link().trained);
  CHECK(b.sor.resume() == 0);
  CHECK(b.sor.disable() == 0);
  CHECK(b.model.violation_count() == 0);
}

// The AUX read interval (12.11, corrected in 16): a field of 2 is 8 ms before every lane status read on a DPCD 1.2 sink.
void test_aux_read_interval() {
  SorBoard b(Soc::Tegra210, false, 1, "lvds");
  b.sink.dpcd[0x0E] = 2;
  CHECK(b.build() && b.head_on(mode_720p()));
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink(mode_720p())) == 0 && b.sor.dp_link().trained);
  CHECK(b.sor.dp_link().lanes == 1 && b.sor.dp_link().rate_khz == 270000 && !b.sor.dp_link().edp);
  CHECK(b.model.reg(0x13) == 0x2B && b.model.reg(0x60) == 1);   // DIFF_DPCLK for DP; SEQ_ENABLE without PANEL_INTERNAL
  CHECK(b.sink.status_times.size() == 3 && b.sink.pattern_times.size() >= 3);
  for (size_t i = 0; i < b.sink.status_times.size(); ++i) CHECK(b.sink.status_times[i] - b.sink.pattern_times[i] >= 8000);
  // The Tegra210 lane map is the identity: lane 0 in byte 0, PD_TXD bit 0.
  CHECK((b.model.lane_sequences.back().padctl0 & 0xF) == 1 && (b.model.reg(0x4e) & 0xFFFFFF00) == 0 && b.model.reg(0x6d) == 0x50);
  CHECK(b.sor.disable() == 0 && b.model.violation_count() == 0);
}

// 1 lane HBR2 chosen for 1080p; clock recovery never succeeds at 5.4 Gbps (post cursor requested there), so the rate falls to 2.7 Gbps where the
// training works but the link no longer carries the mode: -ERANGE, everything undone.
void test_rate_fallback() {
  SorBoard b(Soc::Tegra210, false, 1, "lvds");
  b.sink.dpcd[0x001] = 0x14;
  b.sink.dpcd[0x002] = 0xC4;   // TPS3, enhanced framing, 4 lanes
  b.sink.cr_fail_codes.insert(0x14);
  b.sink.post_cursor = 1;
  CHECK(b.build() && b.head_on(mode_1080p()));
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kErange);
  CHECK(strstr(b.sor.status(), "the trained link does not carry the mode") != nullptr && !b.sor.enabled());
  const NvTegraSorDpLink& link = b.sor.dp_link();
  CHECK(link.lanes == 1 && link.rate_khz == 270000 && link.trained && link.downgrades == 1);
  CHECK(link.clock_recovery_reads == 4 + 2 && link.channel_eq_reads == 1);
  bool post = false;
  for (const uint8_t v : b.sink.written(0x10F)) post |= v == 1;
  CHECK(post);                                  // post cursor level 1 asked for at 5.4 Gbps
  CHECK(!b.model.writes_of(0x56).empty());      // TPS3 sinks get LANE_POSTCURSOR0
  CHECK(b.sink.written(0x102).back() == 0);     // the pattern is off at the end
  bool tps3 = false;
  for (const uint8_t v : b.sink.written(0x102)) tps3 |= v == 0x23;
  CHECK(tps3);
  CHECK(b.sink.disables == 1 && b.display.resources.enable_count(b.node, "sor") == 0 && !b.display.resources.powered(b.node, "lvds"));
  CHECK(b.model.violation_count() == 0);
  // A link no rate of the sink carries is refused before the PLL is touched.
  SorBoard c(Soc::Tegra210, false, 1, "lvds");
  c.sink.dpcd[0x002] = 0x81;   // one lane, HBR
  CHECK(c.build() && c.head_on(mode_1080p()));
  c.model.clear_history();
  CHECK(c.sor.enable_dp(c.display.dc[0], dp_sink()) == E::kErange && strstr(c.sor.status(), "no DP link") != nullptr);
  CHECK(c.model.find(0x19, 0x400000, 0) < 0 || c.model.writes_of(0x19).size() <= 2);   // only the power-down tail touched PLL2
  CHECK(c.model.violation_count() == 0);
}

// Training fails at every rate: the enable goes on at the chosen rate (12.11 step 15) and says so.
void test_training_failure() {
  SorBoard b(Soc::Tegra210, false, 1, "lvds");
  b.sink.cr_fail_codes = {0x06, 0x0a};
  CHECK(b.build() && b.head_on(mode_720p()));
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink(mode_720p())) == 0);
  CHECK(strcmp(b.sor.status(), "running (DP, link training failed)") == 0);
  const NvTegraSorDpLink& link = b.sor.dp_link();
  CHECK(!link.trained && link.rate_khz == 270000 && link.downgrades == 1 && link.clock_recovery_reads == 8);
  CHECK((b.model.reg(0x13) & 0x7C) == 0x28 && b.sink.written(0x102).back() == 0);
  // Equalisation that never completes also falls back.
  CHECK(b.sor.disable() == 0);
  b.sink.cr_fail_codes.clear();
  b.sink.eq_fail_codes = {0x0a};
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink(mode_720p())) == E::kErange);   // trained at 1.62 Gbps, which does not carry 720p
  CHECK(b.sor.dp_link().channel_eq_reads == 4 + 1 && b.sor.dp_link().downgrades == 1);
  CHECK(b.model.violation_count() == 0);
}

void test_dp_failures() {
  {
    SorBoard b(Soc::Tegra124, false, 2, "lvds");
    CHECK(b.build() && b.head_on(mode_1080p()));
    b.panel.fail_prepare = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEio && strstr(b.sor.status(), "panel prepare") != nullptr);
    CHECK(b.panel.calls.size() == 1 && b.sink.enables == 0);
    b.panel.fail_prepare = false;
    b.sink.fail_enable = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == -5 && strstr(b.sor.status(), "DPAUX enable") != nullptr);
    CHECK(b.panel.calls.back() == "unprepare");
    b.sink.fail_enable = false;
    b.sink.fail_reads = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEio && strstr(b.sor.status(), "DPCD read") != nullptr);
    CHECK(b.sink.disables == 1 && b.panel.calls.back() == "unprepare");
    b.sink.fail_reads = false;
    // Not a DPCD (revision 0).
    b.sink.dpcd[0] = 0;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEio && strstr(b.sor.status(), "not a DisplayPort sink") != nullptr);
    b.sink.dpcd[0] = 0x12;
    // An EDP_DPCD_REV above 3 is "not eDP".
    b.sink.dpcd[0x0D] = 1;
    b.sink.dpcd[0x700] = 7;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == 0 && !b.sor.dp_link().edp && b.model.reg(0x60) == 1);
    CHECK(b.sink.written(0x10A).empty());
    CHECK(b.sor.disable() == 0);
    b.panel.fail_enable = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEio && !b.sor.enabled());
    b.panel.fail_enable = false;
    b.model.pwm_stuck = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == E::kEtimedout && strstr(b.sor.status(), "PWM") != nullptr);
    b.model.pwm_stuck = false;
    b.model.lane_stuck = true;
    CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink()) == 0 && !b.sor.dp_link().trained);   // the configure step fails inside training: not fatal
    CHECK(b.sor.disable() == 0);
    b.model.lane_stuck = false;
    CHECK(b.display.resources.enable_count(b.node, "sor") == 0 && !b.display.resources.powered(b.node, "lvds"));
    CHECK(b.model.violation_count() == 0);
  }
  {
    // Tegra194 eDP 1.4 with a rate table: 8100 (1.62), 13500 (2.7), 16200 (3.24, dropped), 27000 (5.4) x 200 kHz.
    SorBoard b(Soc::Tegra194, false, 1, "hdmi-dp0");
    b.sink.dpcd[0x001] = 0x0a;
    b.sink.dpcd[0x0D] = 1;
    b.sink.dpcd[0x700] = 3;
    const uint16_t rates[4] = {8100, 13500, 16200, 27000};
    for (uint32_t i = 0; i < 4; ++i) {
      b.sink.dpcd[0x10 + 2 * i] = static_cast<uint8_t>(rates[i] & 0xFF);
      b.sink.dpcd[0x11 + 2 * i] = static_cast<uint8_t>(rates[i] >> 8);
    }
    CHECK(b.build() && b.head_on(mode_1080p()));
    NvTegraSorDpSink s = dp_sink();
    CHECK(b.sor.enable_dp(b.display.dc[0], s) == E::kEinval);   // nvdisplay without the LUT
    s.output_lut = kLut;
    CHECK(b.sor.enable_dp(b.display.dc[0], s) == 0);
    const NvTegraSorDpLink& link = b.sor.dp_link();
    CHECK(link.edp && link.edp_revision == 0x14 && link.max_rate_khz == 540000 && link.lanes == 1 && link.rate_khz == 540000 && link.trained);
    CHECK(b.model.reg(0x16a) == 0x00600B00 || (b.model.reg(0x16a) & 0xF00000) == 0x600000);   // LOADADJ 6 at 5.4 Gbps (PLL1 = 0x16a)
    CHECK((b.dc_active(0x403) & 0xF00) == 0x800);   // the SOR protocol DP_A
    CHECK(b.model.reg(0x155) == (1125u << 16 | 2200u));
    CHECK(b.sor.disable() == 0);
    CHECK(b.model.violation_count() == 0);
  }
}

// 12.14: LVDS on the Tegra124 SOR, as exact register values.
void test_lvds_tegra124() {
  namespace lseq = sor_reg::SOR_LANE_SEQ_CTL_;
  namespace pwr = sor_reg::SOR_PWR_;
  // SOR_LVDS for the panels of step 8.
  NvTegraSorLvdsSink s24;
  s24.mode = mode_720p();
  NvTegraSorLvdsSink s18 = s24;
  s18.bpc = 6;
  NvTegraSorLvdsSink s18x = s18;
  s18x.fourth_pair = true;
  CHECK(sor_lvds_value(s24) == 0x4af0 && sor_lvds_value(s18) == 0x4af8 && sor_lvds_value(s18x) == 0x4af0);

  SorBoard b(Soc::Tegra124, false, 3, "lvds");
  const bool built = b.build();
  CHECK(built && b.sor.connector() == NvTegraSorConnector::Lvds);
  CHECK(b.head_on(mode_720p()));
  b.model.clear_history();
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == 0);
  CHECK(b.sor.enabled() && b.sor.lvds() && !b.sor.hdmi() && strcmp(b.sor.status(), "running (LVDS, 24-bit)") == 0);
  CHECK(b.model.reg(0x1c) == 0x4af0);                 // SOR_LVDS: link A, UPPER, link B off, A0-A3 on
  CHECK(b.model.reg(0x1b) == 0x02010000);             // CSTM: ROTCLK 2, LVDS
  CHECK(b.model.reg(0x32) == 0x400 && b.model.writes_of(0x33).size() == 1 && b.model.writes_of(0x33)[0] == 0x80000400);   // PWM 1024/1024
  CHECK(b.model.reg(0x04) == 0x000A0071);             // CRC complete, subowner both, owner 1, 24 bpp, protocol LVDS_CUSTOM
  CHECK((b.model.reg(0x1a) & 0x2000) == 0);           // PLL3: 1.8 V
  const std::vector<uint32_t> pll1 = b.model.writes_of(0x18);
  CHECK(pll1.size() == 1 && pll1[0] == 0x8100);       // PLL1 = TERM_COMPOUT | TMDS_TERM
  CHECK((b.model.reg(0x19) & 0x1C20000) == 0x20000);  // PLL2: SEQ_PLLCAPPD on; ENFORCE, PORT and BANDGAP power-down off at the end
  CHECK((b.model.reg(0x17) & 5) == 0);                // PLL0: PWR on, VCO on
  CHECK(b.model.reg(0x4e) == 0x40404040);             // LANE_DRIVE_CURRENT
  CHECK(b.model.reg(0x22) == 0x48000);                // SEQ_INST(0) = LANE_SEQ_RUN | HALT
  CHECK(b.model.reg(0x60) == 7);                      // DP_SPARE: SEQ_ENABLE, PANEL_INTERNAL, macro clock
  CHECK(b.model.lane_sequences.size() == 1 &&
        b.model.lane_sequences[0].value == (lseq::SOR_LANE_SEQ_CTL_TRIGGER | lseq::SOR_LANE_SEQ_CTL_SEQUENCE_DOWN | lseq::SOR_LANE_SEQ_CTL_POWER_STATE_UP |
                                            lseq::SOR_LANE_SEQ_CTL_DELAY(15)));
  CHECK(b.model.reg(0x13) == 0x1c);                   // CLK_CNTRL: SINGLE_PCLK, link speed 7
  CHECK(b.model.reg(0x02) == 0x0e && (b.model.reg(0x15) & pwr::SOR_PWR_NORMAL_STATE_PU) != 0);
  // Step 10's order: everything powered down before the bandgap comes up, the bandgap before the PLL, the PLL before the port.
  const std::vector<uint32_t> pll2 = b.model.writes_of(0x19);
  CHECK(pll2.size() >= 5 && (pll2[1] & 0x1C00000) == 0x1C00000 && (pll2[2] & 0x1C00000) == 0x1800000 && (pll2[3] & 0x1C00000) == 0x800000 &&
        (pll2[4] & 0x1C00000) == 0);
  CHECK((b.dc_active(0x402) & 0x02000000) == 0x02000000);   // SOR_ENABLE
  CHECK(b.parents.calls.size() == 2 && b.parents.calls[0] == "sor<-safe" && b.parents.calls[1] == "sor<-pad");
  CHECK(b.panel.calls.size() == 2 && b.panel.calls[0] == "prepare" && b.panel.calls[1] == "enable");
  CHECK(b.display.resources.powered(b.node, "lvds"));
  // Disable.
  b.parents.calls.clear();
  CHECK(b.sor.disable() == 0 && !b.sor.enabled());
  CHECK(b.panel.calls.size() == 4 && b.panel.calls[2] == "disable" && b.panel.calls[3] == "unprepare");
  CHECK(b.parents.calls.size() == 2 && b.parents.calls[0] == "sor<-safe" && b.parents.calls[1] == "sor<-safe");
  CHECK((b.model.reg(0x19) & 0x1820000) == 0x1820000 && (b.model.reg(0x17) & 5) == 5);   // the power-down tail
  CHECK((b.dc_active(0x402) & 0x02000000) == 0 && b.display.resources.enable_count(b.node, "sor") == 0 && !b.display.resources.powered(b.node, "lvds"));
  // 18-bit, with and without the fourth pair.
  CHECK(b.sor.enable_lvds(b.display.dc[0], s18) == 0 && b.model.reg(0x1c) == 0x4af8 && (b.model.reg(0x04) & 0x1e0000) == 0x40000);
  CHECK(strcmp(b.sor.status(), "running (LVDS, 18-bit)") == 0 && b.sor.disable() == 0);
  CHECK(b.sor.enable_lvds(b.display.dc[0], s18x) == 0 && b.model.reg(0x1c) == 0x4af0 && b.sor.disable() == 0);
  // Suspend and resume.
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == 0);
  b.sor.suspend();
  CHECK(!b.sor.enabled() && b.display.resources.enable_count(b.node, "sor") == 0);
  CHECK(b.sor.resume() == 0 && b.sor.enabled() && b.sor.lvds() && b.model.reg(0x1c) == 0x4af0);
  CHECK(b.sor.disable() == 0);
  // Refusals: another depth, an HDMI or DP enable on the LVDS connector, already enabled.
  NvTegraSorLvdsSink bad = s24;
  bad.bpc = 10;
  CHECK(b.sor.enable_lvds(b.display.dc[0], bad) == E::kEinval);
  CHECK(b.sor.enable_hdmi(b.display.dc[0], hdmi_sink(mode_720p())) == E::kEinval);
  CHECK(b.sor.enable_dp(b.display.dc[0], dp_sink(mode_720p())) == E::kEinval);
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == 0 && b.sor.enable_lvds(b.display.dc[0], s24) == E::kEbusy && b.sor.disable() == 0);
  // Failures, each undone.
  b.panel.fail_prepare = true;
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == E::kEio && strstr(b.sor.status(), "panel prepare") != nullptr && !b.sor.enabled());
  b.panel.fail_prepare = false;
  b.model.lane_stuck = true;
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == E::kEtimedout && strstr(b.sor.status(), "lane") != nullptr);
  CHECK(b.panel.calls.back() == "unprepare");
  b.model.lane_stuck = false;
  b.model.attach_stuck = true;
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == E::kEtimedout && strstr(b.sor.status(), "attach") != nullptr);
  b.model.attach_stuck = false;
  b.model.pwm_stuck = true;
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == E::kEtimedout && strstr(b.sor.status(), "PWM") != nullptr);
  b.model.pwm_stuck = false;
  b.panel.fail_enable = true;
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == E::kEio && strstr(b.sor.status(), "panel enable") != nullptr);
  b.panel.fail_enable = false;
  CHECK(b.display.resources.enable_count(b.node, "sor") == 0 && !b.display.resources.powered(b.node, "lvds") && !b.sor.enabled());
  CHECK((b.dc_active(0x402) & 0x02000000) == 0);
  CHECK(b.sor.enable_lvds(b.display.dc[0], s24) == 0 && b.sor.disable() == 0);
  CHECK(b.model.violation_count() == 0);
  // A SOR without LVDS (Tegra210 "sor") refuses.
  SorBoard c(Soc::Tegra210, false, 3, "lvds");
  CHECK(c.build() && c.head_on(mode_720p()));
  CHECK(c.sor.enable_lvds(c.display.dc[0], s24) == E::kEinval);
}

}  // namespace

int main() {
  test_constants();
  test_initialize();
  test_hdmi_tegra210();
  test_hdmi_audio();
  test_hdmi_interrupt_line();
  test_hdmi2_tegra186();
  test_hdmi_refusals_and_timeouts();
  test_edp_tegra124();
  test_aux_read_interval();
  test_rate_fallback();
  test_training_failure();
  test_dp_failures();
  test_lvds_tegra124();
  if (g_failed) {
    printf("NvTegraSorTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("NvTegraSorTest: all checks passed\n");
  return 0;
}
