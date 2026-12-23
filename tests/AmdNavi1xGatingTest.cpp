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

// Host test of the Navi 1x clock-gating sequences (Navi1x.md 15.3, 15.4) against a register model: the graphics enable and disable on
// Navi 10 and Navi 12 (light sleep), in safe mode and in order, the TCP/SM workaround (24 and 20 registers, SM_MODE only), the idle
// interrupts, no 3D coarse-grain, nothing on Cyan Skillfish, write-only-on-change, GFXOFF and the perfmon clock, SDMA per instance and
// version, ATHUB, MMHUB (skipped on a VF), HDP memory power and clock overrides.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGating.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSixOverrides = 1u << 1 | 1u << 2 | 1u << 5 | 1u << 6 | 1u << 8 | 1u << 16;
constexpr uint32_t kIdle = 0xFu << 18;

void test_workaround_registers() {
  const CgtsWorkaround n10 = cgts_workaround(Chip::kNavi10);
  CHECK(n10.tcp_count == 24 && n10.tcp[0] == 0x3C04C && n10.tcp[23] == 0x3C1BC);
  const CgtsWorkaround n12 = cgts_workaround(Chip::kNavi12);
  CHECK(n12.tcp_count == 20);
  for (uint32_t i = 0; i < n12.tcp_count; ++i) CHECK(n12.tcp[i] < 0x3C18C);   // no WGP12 register
  CHECK(cgts_workaround(Chip::kCyanSkillfish).tcp_count == 0);
  CHECK(n10.sm[0] == 0x3C000 && n10.sm[3] == 0x3C018);
}

void test_gfx_enable_navi10() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcCgttMgcgOverride, 0xFFFFFFFFu);
  d.bar.poke(reg::gc::kCgtsSa0Quad0SmCtrlReg, 0x001E0001u);   // SM_MODE 7, other bits set
  CHECK(gfx_clock_gating(d.gc, chip_info(Chip::kNavi10), true) == SafeModeStatus::kEntered);
  CHECK(d.bar.writes_to(reg::gc::kRlcSafeMode).front() == 3 && d.bar.writes_to(reg::gc::kRlcSafeMode).back() == 1);
  CHECK(d.bar.wrote_in_order({{reg::gc::kRlcSafeMode, 3},
                              {reg::gc::kGrbmGfxIndex, kGfxIndexBroadcast},
                              {reg::gc::kCgttWdClkCtrl, kCgttKeepOff},
                              {reg::gc::kCgttVgtClkCtrl, kCgttKeepOff},
                              {reg::gc::kCgttIaClkCtrl, kCgttKeepOff},
                              {reg::gc::kRlcCgttMgcgOverride, 0xFFFFFFFFu & ~kSixOverrides},
                              {reg::gc::kRlcCgttMgcgOverride, 0xFFFFFFFFu & ~kSixOverrides & ~(1u << 3)},
                              {reg::gc::kRlcCgcgCglsCtrl, 0x36u << 8 | 1u},
                              {reg::gc::kCpRbWptrPollCntl, 0x00900100u},
                              {reg::gc::kCgtsSa0Wgp00Cu0TcpCtrlReg, 1u << 17},
                              {reg::gc::kCpIntCntlRing0, kIdle},
                              {reg::gc::kRlcSafeMode, 1}}));
  CHECK(d.bar.writes_to(reg::gc::kRlcCgcgCglsCtrl3d).empty());                 // no 3D coarse-grain
  CHECK(d.bar.writes_to(reg::gc::kRlcMemSlpCntl).empty() && d.bar.writes_to(reg::gc::kCpMemSlpCntl).empty());   // no MGLS on Navi 10
  CHECK(d.bar.peek(reg::gc::kCgtsSa0Quad0SmCtrlReg) == 0x00140001u);           // SM_MODE 2, the rest kept
  CHECK(d.bar.peek(reg::gc::kCgtsSa1Wgp12Cu1TcpCtrlReg) == 1u << 17);
  // A second enable changes nothing in the gating registers.
  d.bar.clear_log();
  (void)gfx_clock_gating(d.gc, chip_info(Chip::kNavi10), true);
  CHECK(d.bar.writes_to(reg::gc::kRlcCgttMgcgOverride).empty() && d.bar.writes_to(reg::gc::kCgtsSa0Wgp00Cu0TcpCtrlReg).empty());
  CHECK(d.bar.writes_to(reg::gc::kCpIntCntlRing0).empty());
}

void test_gfx_navi12_and_disable() {
  FakeAmdNavi1xDevice d;
  CHECK(gfx_clock_gating(d.gc, chip_info(Chip::kNavi12), true) == SafeModeStatus::kEntered);
  CHECK(d.bar.peek(reg::gc::kRlcMemSlpCntl) == 1 && d.bar.peek(reg::gc::kCpMemSlpCntl) == 1);
  CHECK(d.bar.writes_to(reg::gc::kCgtsSa0Wgp12Cu0TcpCtrlReg).empty());
  // Disable: coarse-grain off, overrides back, light sleep off, idle interrupts off.
  d.bar.clear_log();
  CHECK(gfx_clock_gating(d.gc, chip_info(Chip::kNavi12), false) == SafeModeStatus::kEntered);
  CHECK(d.bar.wrote_in_order({{reg::gc::kRlcSafeMode, 3}, {reg::gc::kRlcCgcgCglsCtrl, 0x36u << 8}, {reg::gc::kRlcCgttMgcgOverride, kSixOverrides},
                              {reg::gc::kCpMemSlpCntl, 0}, {reg::gc::kRlcMemSlpCntl, 0}, {reg::gc::kCpIntCntlRing0, 0}, {reg::gc::kRlcSafeMode, 1}}));
  // Cyan Skillfish: no features, no safe mode, nothing but the (already clear) idle bits.
  FakeAmdNavi1xDevice c;
  CHECK(gfx_clock_gating(c.gc, chip_info(Chip::kCyanSkillfish), true) == SafeModeStatus::kNotNeeded);
  CHECK(c.bar.write_count() == 0);
  // The RLC never acknowledges: the writes still happen, the status says so.
  FakeAmdNavi1xDevice h;
  h.rlc_hangs = true;
  CHECK(gfx_clock_gating(h.gc, chip_info(Chip::kNavi14), true) == SafeModeStatus::kTimeout);
  CHECK(h.bar.peek(reg::gc::kCpIntCntlRing0) == kIdle);
}

void test_gfxoff_and_perfmon() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcPgCntl, 1u << 23);
  gfx_power_gating(d.gc, true);
  CHECK(d.bar.peek(reg::gc::kRlcPgCntl) == 1u);
  gfx_power_gating(d.gc, false);
  CHECK(d.bar.peek(reg::gc::kRlcPgCntl) == 0);
  perfmon_clock(d.gc, true);
  CHECK(d.bar.peek(reg::gc::kRlcPerfmonClkCntl) == 1);
  perfmon_clock(d.gc, false);
  CHECK(d.bar.peek(reg::gc::kRlcPerfmonClkCntl) == 0);
}

void test_sdma() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kSdma0ClkCtrl, 0xFF000100u);
  d.bar.poke(reg::gc::kSdma0ClkCtrl + kSdmaInstanceStride, 0xFF000100u);
  sdma_clock_gating(d.gc, chip_info(Chip::kNavi10), true);
  CHECK(d.bar.peek(reg::gc::kSdma0ClkCtrl) == 0x100u && d.bar.peek(reg::gc::kSdma0ClkCtrl + kSdmaInstanceStride) == 0x100u);
  CHECK(d.bar.peek(reg::gc::kSdma0PowerCntl) == 1u << 8 && d.bar.peek(reg::gc::kSdma0PowerCntl + kSdmaInstanceStride) == 1u << 8);
  CHECK(reg::gc::kSdma0ClkCtrl + kSdmaInstanceStride == 0x061EC);
  sdma_clock_gating(d.gc, chip_info(Chip::kNavi10), false);
  CHECK(d.bar.peek(reg::gc::kSdma0ClkCtrl) == 0xFF000100u && d.bar.peek(reg::gc::kSdma0PowerCntl) == 0);
  FakeAmdNavi1xDevice c;
  sdma_clock_gating(c.gc, chip_info(Chip::kCyanSkillfish), true);
  CHECK(c.bar.write_count() == 0);
}

void test_hubs() {
  FakeAmdNavi1xDevice d;
  athub_clock_gating(d.gc, chip_info(Chip::kNavi14), true);
  CHECK(d.bar.peek(reg::athub::kAthubMiscCntl) == (1u << 18 | 1u << 19));
  athub_clock_gating(d.gc, chip_info(Chip::kNavi14), false);
  CHECK(d.bar.peek(reg::athub::kAthubMiscCntl) == 0);
  d.bar.poke(reg::mmhub::kDagb0CntlMisc2, 0xFFu);
  mmhub_clock_gating(d.gc, chip_info(Chip::kNavi10), true);
  CHECK(d.bar.peek(reg::mmhub::kDagb0CntlMisc2) == 0x03u && d.bar.peek(reg::mmhub::kMmAtcL2MiscCg) == (1u << 18 | 1u << 19));
  mmhub_clock_gating(d.gc, chip_info(Chip::kNavi10), false);
  CHECK(d.bar.peek(reg::mmhub::kDagb0CntlMisc2) == 0xFFu && d.bar.peek(reg::mmhub::kMmAtcL2MiscCg) == 0);
  // MMHUB 2.0.3 (Cyan Skillfish) and a VF: nothing.
  FakeAmdNavi1xDevice c;
  mmhub_clock_gating(c.gc, chip_info(Chip::kCyanSkillfish), true);
  CHECK(c.bar.write_count() == 0);
  hardware::amd_core::RlcgRegisters regs;
  regs.scratch1 = 0x101;
  hardware::amd_core::AmdCoreRlcg rlcg(c.mmio, regs);
  AmdNavi1xGc vf(c.mmio, &rlcg);
  mmhub_clock_gating(vf, chip_info(Chip::kNavi12), true);
  CHECK(c.bar.write_count() == 0);
}

void test_hdp() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::hdp::kHdpMemPowerCtrl, 0x000E000Eu | 0x00700070u);   // DS/SD bits set, hysteresis fields set
  d.bar.poke(reg::hdp::kHdpClkCntl, 0xFC000000u);
  hdp_clock_gating(d.gc, chip_info(Chip::kNavi10), true);
  CHECK(d.bar.writes_to(reg::hdp::kHdpMemPowerCtrl) == std::vector<uint64_t>({0x00700070u, 0x00730073u}));
  CHECK(d.bar.peek(reg::hdp::kHdpClkCntl) == 0);   // the overrides released, MGCG on
  CHECK(d.bar.wrote_in_order({{reg::hdp::kHdpClkCntl, 0xFC000000u}, {reg::hdp::kHdpMemPowerCtrl, 0x00700070u}, {reg::hdp::kHdpMemPowerCtrl, 0x00730073u},
                              {reg::hdp::kHdpClkCntl, 0xF0000000u}, {reg::hdp::kHdpClkCntl, 0}}));
  hdp_clock_gating(d.gc, chip_info(Chip::kNavi10), false);
  CHECK(d.bar.peek(reg::hdp::kHdpMemPowerCtrl) == 0x00700070u && d.bar.peek(reg::hdp::kHdpClkCntl) == 0xFC000000u);
  hdp_init(d.gc);
  CHECK((d.bar.peek(reg::hdp::kHdpMiscCntl) & 1) == 1);
  FakeAmdNavi1xDevice c;
  hdp_clock_gating(c.gc, chip_info(Chip::kCyanSkillfish), true);
  CHECK(c.bar.write_count() == 0);
}

}  // namespace

int main() {
  test_workaround_registers();
  test_gfx_enable_navi10();
  test_gfx_navi12_and_disable();
  test_gfxoff_and_perfmon();
  test_sdma();
  test_hubs();
  test_hdp();
  if (g_failed != 0) {
    printf("AmdNavi1xGatingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xGatingTest: all passed\n");
  return 0;
}
