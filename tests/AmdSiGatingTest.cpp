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

// Host test of clock and power gating (docs/Hardware/AMD/SouthernSeaIslands.md 15.1, 15.2) against the register model: the feature
// tables of both drivers, the GFX6 and GFX7 graphics MGCG / CGCG sequences (RLC halted and restored, SERDES commands, CGTS, light sleep,
// the GUI-idle bracket and its GFX6 RLC_STAT wait), the MC, DMA / SDMA, BIF, HDP and UVD blocks with their write-only-when-changed rule,
// the GFX7 safe-mode handshake, VCE 2.0 in both modes, the Cape Verde power gating, and the time-outs the sequences count.
#include <stdio.h>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGating.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

struct Rig {
  explicit Rig(Chip chip, GatingDriver driver = GatingDriver::Radeon)
      : gen(chip_info(chip).generation == Generation::Gfx6 ? Gen::Gfx6 : Gen::Gfx7), gpu(gen), access(gpu.bar, chip_info(chip).generation, time),
        gating(access, chip, gating_features(chip, driver)) {
    // GFX6 RLC_STAT: graphics clock and power on, so the GUI-idle wait passes.
    gpu.bar.poke(g6::kRlcStat, 0x6);
  }
  uint64_t count_writes(uint64_t offset) const { return gpu.bar.writes_to(offset).size(); }
  uint64_t last(uint64_t offset) const {
    const std::vector<uint64_t> w = gpu.bar.writes_to(offset);
    return w.empty() ? 0xDEADDEADull : w.back();
  }
  Gen gen;
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiGating gating;
};

bool contains(const std::vector<std::pair<uint32_t, uint32_t>>& writes, uint32_t index, uint32_t value) {
  for (const auto& w : writes) {
    if (w.first == index && w.second == value) return true;
  }
  return false;
}

void test_feature_tables() {
  const GatingFeatures tahiti = gating_features(Chip::Tahiti, GatingDriver::Radeon);
  CHECK_EQ(tahiti.clock, kCgGfxMgcg | kCgGfxMgls | kCgGfxCgls | kCgGfxCgts | kCgGfxCpLs | kCgMcMgcg | kCgSdmaMgcg | kCgBifLs | kCgVceMgcg |
                             kCgUvdMgcg | kCgHdpLs | kCgHdpMgcg);
  CHECK_EQ(tahiti.power, 0);
  const GatingFeatures pitcairn = gating_features(Chip::Pitcairn, GatingDriver::Amdgpu);
  CHECK_EQ(pitcairn.clock, tahiti.clock | kCgGfxRlcLs | kCgMcLs);
  // Cape Verde: radeon as Pitcairn with DMA power gating; amdgpu Tahiti plus MC_LS, CGTS_LS and SDMA_LS, no power gating.
  CHECK_EQ(gating_features(Chip::CapeVerde, GatingDriver::Radeon).clock, pitcairn.clock);
  CHECK_EQ(gating_features(Chip::CapeVerde, GatingDriver::Radeon).power, kPgSdma);
  CHECK_EQ(gating_features(Chip::CapeVerde, GatingDriver::Amdgpu).clock, tahiti.clock | kCgMcLs | kCgGfxCgtsLs | kCgSdmaLs);
  CHECK_EQ(gating_features(Chip::CapeVerde, GatingDriver::Amdgpu).power, 0);
  CHECK_EQ(gating_features(Chip::Oland, GatingDriver::Radeon).clock, pitcairn.clock & ~kCgVceMgcg);
  CHECK_EQ(gating_features(Chip::Hainan, GatingDriver::Radeon).clock, pitcairn.clock & ~(kCgVceMgcg | kCgUvdMgcg));
  const uint32_t hawaii = gating_features(Chip::Hawaii, GatingDriver::Radeon).clock;
  CHECK_EQ(gating_features(Chip::Bonaire, GatingDriver::Radeon).clock, hawaii | kCgGfxCgtsLs);
  CHECK((hawaii & kCgGfxCgtsLs) == 0);
  CHECK((hawaii & (kCgMcLs | kCgMcMgcg | kCgSdmaLs)) == (kCgMcLs | kCgMcMgcg | kCgSdmaLs));
  for (Chip apu : {Chip::Kaveri, Chip::Kabini, Chip::Mullins}) {
    CHECK_EQ(gating_features(apu, GatingDriver::Radeon).clock, (hawaii | kCgGfxCgtsLs) & ~(kCgMcLs | kCgMcMgcg));
    CHECK_EQ(gating_features(apu, GatingDriver::Radeon).power, 0);
  }
  CHECK_EQ(gating_features(Chip::Kaveri, GatingDriver::Amdgpu).power, kPgUvd | kPgVce);
  CHECK_EQ(gating_features(Chip::Kabini, GatingDriver::Amdgpu).power, kPgUvd);
  CHECK_EQ(gating_features(Chip::Mullins, GatingDriver::Amdgpu).power, kPgUvd);
  // CGCG is enabled nowhere.
  for (uint32_t c = 0; c < static_cast<uint32_t>(Chip::Count); ++c) {
    for (GatingDriver d : {GatingDriver::Radeon, GatingDriver::Amdgpu}) {
      CHECK((gating_features(static_cast<Chip>(c), d).clock & kCgGfxCgcg) == 0);
    }
  }
}

void test_gfx6_init() {
  Rig r(Chip::Tahiti);
  r.gpu.bar.poke(g6::kCpIntCntlRing0, 0x00180000);   // context busy / empty on
  r.gpu.bar.poke(g6::kRlcCgttMgcgOverride, 0xFFFFFFFF);
  r.gpu.bar.poke(g6::kRlcCgcgCglsCtrl, 0x3);
  for (uint32_t reg : kMcGatingRegisters) r.gpu.bar.poke(reg, kMcLsEnable | 0x5);
  r.gpu.bar.poke(g6::kDmaPowerCntl, 0x100);
  r.gpu.bar.poke(g6::kDmaPowerCntl + 0x800, 0x100);
  r.gpu.bar.poke(g6::kHdpHostPathCntl, 1u << 23);
  r.gpu.bar.poke(g6::kUvdCgcCtrl, 0x7C0 | 0x3C);   // CLK_OD and CG_DT all ones
  r.gating.init_clock_gating();

  // Graphics: the GUI idle off with the RLC_STAT wait, MGCG then the CGCG disable, the GUI idle on.
  CHECK(r.gpu.bar.wrote_in_order({{g6::kCpIntCntlRing0, 0},
                                  {g6::kCgtsSmCtrlReg, kGfx6CgtsDefault},
                                  {g6::kCpMemSlpCntl, 1},
                                  {g6::kRlcCgttMgcgOverride, 0xFFFFFFC0},
                                  {g6::kRlcSerdesWrMasterMask0, 0xFFFFFFFF},
                                  {g6::kRlcSerdesWrMasterMask1, 0xFFFFFFFF},
                                  {g6::kRlcSerdesWrCtrl, kGfx6SerdesMgcgOn},
                                  {g6::kRlcCgcgCglsCtrl, 0},
                                  {g6::kCpIntCntlRing0, 0x00180000}}));
  CHECK(r.gpu.bar.read_count(g6::kDbDepthInfo) >= 2);   // once per GUI-idle off (update and the CGCG disable)
  CHECK_EQ(r.gpu.bar.read_count(g6::kCbCgttSclkCtrl), 4);
  CHECK_EQ(r.count_writes(g6::kRlcCntl), 0);             // the RLC was not running: neither halted nor restored
  CHECK_EQ(r.gating.report().gui_idle_timeouts, 0);
  // MC: Tahiti has MC_MGCG, not MC_LS.
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), kMcCgEnable | 0x5);
  // DMA: override cleared and the clock control written on both engines.
  CHECK_EQ(r.last(g6::kDmaPowerCntl), 0);
  CHECK_EQ(r.last(g6::kDmaPowerCntl + 0x800), 0);
  CHECK_EQ(r.last(g6::kDmaClkCtrl), kDmaClockOn);
  CHECK_EQ(r.last(g6::kDmaClkCtrl + 0x800), kDmaClockOn);
  // BIF in the PCIE space at 0x1C: the four light-sleep bits.
  CHECK_EQ(r.gpu.space_peek(r.gpu.pcie, g6::kPcieCntl2), 0xF0000);
  // HDP.
  CHECK_EQ(r.last(g6::kHdpHostPathCntl), 0);
  CHECK_EQ(r.last(g6::kHdpMemPowerLs), 1);
  // UVD: memory gating ORed in, DCM, the SMC overrides 0, then the hardware dynamic clock mode.
  CHECK_EQ(r.gpu.space_peek(r.gpu.uvd_ctx, g6::kUvdCgcMemCtrl), 0x3FFF);
  CHECK(contains(r.gpu.smc_writes(), 0xC0030400, 0));
  CHECK(contains(r.gpu.smc_writes(), 0xC0030401, 0));
  CHECK_EQ(r.last(g6::kUvdCgcCtrl), 0x7FFFF800u | 1u | (1u << 2) | (4u << 6));
  CHECK_EQ(r.gpu.space_peek(r.gpu.uvd_ctx, g6::kUvdCgcCtrl2), 0);
  CHECK(r.gating.report().clock_gating_on);
  // VCE 1.0 has no gating code: nothing at the VCE 2.0 offsets.
  r.gating.vce_init_clock_gating();
  r.gating.vce_set_mgcg(true, false);
  CHECK_EQ(r.count_writes(g7::kVceClockGatingB), 0);
  CHECK_EQ(r.count_writes(g7::kVceCgttClkOverride), 0);

  // Written only when the value changes: a second pass leaves the MC, HDP, DMA power and BIF alone.
  r.gpu.bar.clear_log();
  const size_t pcie_writes = r.gpu.space_writes(r.gpu.pcie).size();
  r.gating.update(kGateMc | kGateHdp | kGateBif, true);
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.count_writes(reg), 0);
  CHECK_EQ(r.count_writes(g6::kHdpHostPathCntl), 0);
  CHECK_EQ(r.count_writes(g6::kHdpMemPowerLs), 0);
  CHECK_EQ(r.gpu.space_writes(r.gpu.pcie).size(), pcie_writes);
  // DMA_CLK_CTRL is written on every enable (si_enable_dma_mgcg), the power control only on change.
  r.gating.update(kGateSdma, true);
  CHECK_EQ(r.count_writes(g6::kDmaClkCtrl), 1);
  CHECK_EQ(r.count_writes(g6::kDmaPowerCntl), 0);
}

void test_gfx6_fini() {
  Rig r(Chip::Pitcairn);
  r.gating.init_clock_gating();
  // Pitcairn has MC_LS too.
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), kMcCgEnable | kMcLsEnable);
  r.gpu.bar.clear_log();
  r.gating.fini_clock_gating();
  CHECK(!r.gating.report().clock_gating_on);
  // UVD first: memory gating cleared, DCM off, overrides all ones.
  CHECK_EQ(r.gpu.space_peek(r.gpu.uvd_ctx, g6::kUvdCgcMemCtrl), 0);
  CHECK((r.last(g6::kUvdCgcCtrl) & 1) == 0);
  CHECK(contains(r.gpu.smc_writes(), 0xC0030400, 0xFFFFFFFF));
  CHECK(contains(r.gpu.smc_writes(), 0xC0030401, 0xFFFFFFFF));
  // Graphics: CGCG off (no change), then MGCG off: overrides, CP light sleep off, CGTS overrides, SERDES 0x00E000FF.
  CHECK(r.gpu.bar.wrote_in_order({{g6::kRlcCgttMgcgOverride, 0x3},
                                  {g6::kCpMemSlpCntl, 0},
                                  {g6::kCgtsSmCtrlReg, kGfx6CgtsDefault | (1u << 21) | (1u << 22)},
                                  {g6::kRlcSerdesWrCtrl, kGfx6SerdesMgcgOff}}));
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), 0);
  CHECK_EQ(r.last(g6::kDmaPowerCntl), 0x100);
  CHECK_EQ(r.last(g6::kDmaClkCtrl), kDmaClockOff);
  CHECK_EQ(r.last(g6::kDmaClkCtrl + 0x800), kDmaClockOff);
  CHECK_EQ(r.gpu.space_peek(r.gpu.pcie, g6::kPcieCntl2), 0);
  CHECK_EQ(r.last(g6::kHdpHostPathCntl), 1u << 23);
  CHECK_EQ(r.last(g6::kHdpMemPowerLs), 0);
}

void test_gfx6_rlc_running_and_timeouts() {
  Rig r(Chip::Oland);
  r.gpu.bar.poke(g6::kRlcCntl, 1);
  r.gating.set_mgcg(true);
  // Halted for the SERDES command, then restored.
  CHECK(r.gpu.bar.wrote_in_order({{g6::kRlcCntl, 0}, {g6::kRlcSerdesWrCtrl, kGfx6SerdesMgcgOn}, {g6::kRlcCntl, 1}}));
  CHECK_EQ(r.gating.report().serdes_timeouts, 0);
  // A SERDES master that stays busy: counted, the sequence goes on.
  r.gpu.bar.poke(g6::kRlcCntl, 1);
  r.gpu.bar.poke(g6::kRlcSerdesMasterBusy1, 0x10);
  r.gating.set_mgcg(false);
  CHECK_EQ(r.gating.report().serdes_timeouts, 1);
  CHECK_EQ(r.last(g6::kRlcSerdesWrCtrl), kGfx6SerdesMgcgOff);
  CHECK_EQ(r.last(g6::kRlcCntl), 1);
  // GUI idle: RLC_STAT showing light sleep never matches.
  r.gpu.bar.poke(g6::kRlcStat, 0xE);
  r.gating.set_gui_idle_interrupt(false);
  CHECK_EQ(r.gating.report().gui_idle_timeouts, 1);
  // Oland: no VCE gating flag, UVD present.
  CHECK((r.gating.features().clock & kCgVceMgcg) == 0);
}

void test_gfx6_cgcg_enabled() {
  Rig r(Chip::Tahiti);
  GatingFeatures f = r.gating.features();
  f.clock |= kCgGfxCgcg;
  r.gating.set_features(f);
  r.gpu.bar.poke(g6::kRlcCntl, 1);
  r.gating.set_cgcg(true);
  CHECK(r.gpu.bar.wrote_in_order({{g6::kRlcGcpmGeneral3, kGfx6GcpmGeneral3},
                                  {g6::kRlcCntl, 0},
                                  {g6::kRlcSerdesWrMasterMask0, 0xFFFFFFFF},
                                  {g6::kRlcSerdesWrMasterMask1, 0xFFFFFFFF},
                                  {g6::kRlcSerdesWrCtrl, kGfx6SerdesCgcgOn},
                                  {g6::kRlcCntl, 1},
                                  {g6::kRlcSerdesWrCtrl, kGfx6SerdesCgcgOnAfter},
                                  {g6::kRlcCgcgCglsCtrl, 3}}));
  CHECK_EQ(r.gpu.bar.peek(g6::kCpIntCntlRing0) & 0x00180000, 0x00180000);
}

void test_hainan_no_uvd() {
  Rig r(Chip::Hainan);
  r.gating.init_clock_gating();
  CHECK(r.gpu.space_writes(r.gpu.uvd_ctx).empty());
  CHECK(r.gpu.smc_writes().empty());
  CHECK_EQ(r.count_writes(g6::kUvdCgcCtrl), 0);
}

void test_gfx7_init() {
  Rig r(Chip::Bonaire);
  r.gpu.bar.poke(g7::kRlcCgttMgcgOverride, 0x2);
  r.gpu.bar.poke(g7::kCgtsSmCtrlReg, 0x00FE0000 | (1u << 21) | (1u << 22));   // SM_MODE all ones, overrides set
  r.gpu.bar.poke(g7::kSdma0ClkCtrl, 0x12);
  r.gating.init_clock_gating();
  // No safe-mode traffic with the RLC stopped.
  CHECK_EQ(r.count_writes(g7::kRlcGprReg2), 0);
  CHECK(r.gpu.bar.wrote_in_order({{g7::kCpIntCntlRing0, 0},
                                  {g7::kCpMemSlpCntl, 1},
                                  {g7::kRlcCgttMgcgOverride, 1},
                                  {kGrbmGfxIndexGfx7, kGrbmBroadcast},
                                  {g7::kRlcSerdesWrCuMasterMask, 0xFFFFFFFF},
                                  {g7::kRlcSerdesWrNoncuMasterMask, 0xFFFFFFFF},
                                  {g7::kRlcSerdesWrCtrl, 0xFFu | (1u << 22)},
                                  {kGrbmGfxIndexGfx7, kGrbmBroadcast}}));
  // CGTS: SM_MODE 2, enable, both overrides cleared (Bonaire has CGTS_LS), monitor 0x96 with its enable.
  CHECK_EQ(r.last(g7::kCgtsSmCtrlReg), (2u << 17) | (1u << 20) | (1u << 23) | (0x96u << 24));
  CHECK_EQ(r.gpu.bar.read_count(g7::kCbCgttSclkCtrl), 4);
  // SDMA: clock control written plainly, light sleep set.
  CHECK_EQ(r.last(g7::kSdma0ClkCtrl), kDmaClockOn);
  CHECK_EQ(r.last(g7::kSdma0ClkCtrl + 0x800), kDmaClockOn);
  CHECK_EQ(r.last(g7::kSdma0PowerCntl), kSdmaLightSleep);
  CHECK_EQ(r.last(g7::kSdma0PowerCntl + 0x800), kSdmaLightSleep);
  // BIF at the GFX7 index.
  CHECK_EQ(r.gpu.space_peek(r.gpu.pcie, g7::kPcieCntl2), 0xF0000);
  // UVD: the dynamic clock mode, then the plain 0xFFF and DCM; no SMC writes on GFX7.
  CHECK_EQ(r.gpu.space_peek(r.gpu.uvd_ctx, g7::kUvdCgcMemCtrl), 0xFFF);
  CHECK(r.gpu.smc_writes().empty());
  CHECK_EQ(r.last(g7::kUvdCgcCtrl) & 1, 1);
  // Bonaire is discrete: MC gated.
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), kMcCgEnable | kMcLsEnable);
  CHECK_EQ(r.gating.report().serdes_timeouts, 0);

  // Disable: overrides, RLC and CP light sleep off, CGTS overrides, SERDES MGCG_OVERRIDE_1; SDMA clock ORed with 0xFF000000.
  r.gpu.bar.poke(g7::kRlcMemSlpCntl, 1);
  r.gpu.bar.clear_log();
  r.gating.fini_clock_gating();
  CHECK(r.gpu.bar.wrote_in_order({{g7::kRlcCgttMgcgOverride, 3},
                                  {g7::kRlcMemSlpCntl, 0},
                                  {g7::kCpMemSlpCntl, 0},
                                  {g7::kRlcSerdesWrCtrl, 0xFFu | (1u << 23)}}));
  CHECK_EQ(r.last(g7::kCgtsSmCtrlReg) & ((1u << 21) | (1u << 22)), (1u << 21) | (1u << 22));
  CHECK_EQ(r.last(g7::kSdma0ClkCtrl), kDmaClockOff | kDmaClockOn);
  CHECK_EQ(r.last(g7::kSdma0PowerCntl), 0);
  CHECK_EQ(r.gpu.space_peek(r.gpu.uvd_ctx, g7::kUvdCgcMemCtrl), 0);
  CHECK_EQ(r.last(g7::kUvdCgcCtrl) & 1, 0);
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), 0);
  // The MC, SDMA and UVD blocks go before graphics.
  const std::vector<Write> all = r.gpu.bar.writes();
  size_t first_mc = all.size(), first_gfx = all.size();
  for (size_t i = 0; i < all.size(); ++i) {
    if (all[i].offset == kMcGatingRegisters[0] && first_mc == all.size()) first_mc = i;
    if (all[i].offset == g7::kRlcCgttMgcgOverride && first_gfx == all.size()) first_gfx = i;
  }
  CHECK(first_mc < first_gfx);
}

void test_gfx7_hawaii_cgts_ls_and_apu_mc() {
  Rig hawaii(Chip::Hawaii);
  hawaii.gpu.bar.poke(g7::kCgtsSmCtrlReg, (1u << 21) | (1u << 22));
  hawaii.gating.set_mgcg(true);
  // Hawaii lacks CGTS_LS: the light-sleep override stays.
  CHECK_EQ(hawaii.last(g7::kCgtsSmCtrlReg), (2u << 17) | (1u << 20) | (1u << 22) | (1u << 23) | (0x96u << 24));
  Rig kaveri(Chip::Kaveri);
  kaveri.gating.init_clock_gating();
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(kaveri.count_writes(reg), 0);
  kaveri.gating.fini_clock_gating();
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(kaveri.count_writes(reg), 0);
}

void test_gfx7_safe_mode() {
  Rig r(Chip::Bonaire);
  r.gpu.bar.poke(g7::kRlcCntl, 1);
  // The RLC answers: power and clock status, request bit released.
  r.gpu.bar.define(g7::kRlcGprReg2).on_read([](uint64_t v) { return v & ~uint64_t{1}; });
  r.gpu.bar.poke(g7::kRlcGpmStat, 0x6);
  CHECK(r.gating.enter_safe_mode());
  r.gating.exit_safe_mode();
  CHECK(r.gpu.bar.wrote_in_order({{g7::kRlcGprReg2, 0x3}, {g7::kRlcGprReg2, 0x1}}));
  // update(graphics) brackets the sequences with it, and halts and restores the running RLC around the SERDES commands.
  r.gpu.bar.clear_log();
  r.gating.update(kGateGfx, true);
  CHECK(r.gpu.bar.wrote_in_order({{g7::kRlcGprReg2, 0x3},
                                  {g7::kCpIntCntlRing0, 0},
                                  {g7::kRlcCntl, 0},
                                  {g7::kRlcSerdesWrCtrl, 0xFFu | (1u << 22)},
                                  {g7::kRlcCntl, 1},
                                  {g7::kRlcGprReg2, 0x1}}));
  CHECK_EQ(r.gating.report().safe_mode_timeouts, 0);
  // No answer: counted, false; the exit is still sent by update().
  r.gpu.bar.poke(g7::kRlcGpmStat, 0x2);
  CHECK(!r.gating.enter_safe_mode());
  CHECK_EQ(r.gating.report().safe_mode_timeouts, 1);
  r.gpu.bar.clear_log();
  r.gating.update(kGateGfx, false);
  CHECK_EQ(r.gating.report().safe_mode_timeouts, 2);
  CHECK_EQ(r.last(g7::kRlcGprReg2), 0x1);
  // GPM busy during the halt: a SERDES time-out.
  CHECK(r.gating.report().serdes_timeouts == 0);
  r.gpu.bar.poke(g7::kRlcGpmStat, 0x7);
  r.gating.set_mgcg(true);
  CHECK_EQ(r.gating.report().serdes_timeouts, 1);
}

void test_gfx7_cgcg_enabled() {
  Rig r(Chip::Kabini);
  GatingFeatures f = r.gating.features();
  f.clock |= kCgGfxCgcg;
  r.gating.set_features(f);
  r.gating.set_cgcg(true);
  CHECK_EQ(r.last(g7::kRlcSerdesWrCtrl), 0xFFu | (1u << 20) | (1u << 16));
  CHECK_EQ(r.last(g7::kRlcCgcgCglsCtrl), 3);
  r.gating.set_cgcg(false);
  CHECK_EQ(r.last(g7::kRlcCgcgCglsCtrl), 0);
}

void test_vce() {
  Rig r(Chip::Bonaire);
  r.gpu.bar.poke(g7::kVceClockGatingA, 0xFFF);
  r.gpu.bar.poke(g7::kVceUencClockGating, 0xFFF);
  r.gpu.bar.poke(g7::kVceClockGatingB, 0x100000);
  r.gating.vce_init_clock_gating();
  CHECK_EQ(r.last(g7::kVceClockGatingA), 0x040u | 0x40000u);
  CHECK_EQ(r.last(g7::kVceUencClockGating), 0x040);
  CHECK_EQ(r.last(g7::kVceClockGatingB), 0x10);
  // Dynamic gate.
  r.gpu.bar.poke(g7::kVceClockGatingB, 0x00060006 | 0xE1);
  r.gpu.bar.poke(g7::kVceUencClockGating, 0xFF1FE040);
  r.gpu.bar.poke(g7::kVceUencRegClockGating, 0x3FF);
  r.gpu.bar.clear_log();
  r.gating.vce_set_mgcg(true, false);
  CHECK_EQ(r.last(g7::kVceClockGatingB), 0xE10000u | 0xE1u);
  CHECK_EQ(r.last(g7::kVceUencClockGating), 0x040);
  CHECK_EQ(r.last(g7::kVceUencRegClockGating), 0x3);
  CHECK_EQ(r.last(g7::kVceCgttClkOverride), 0);
  // Dynamic ungate: the override first, then the B bits.
  r.gpu.bar.clear_log();
  r.gating.vce_set_mgcg(false, false);
  CHECK(r.gpu.bar.wrote_in_order({{g7::kVceCgttClkOverride, 7}, {g7::kVceClockGatingB, 0xE1}}));
  CHECK_EQ(r.count_writes(g7::kVceUencClockGating), 0);   // already clear: not written
  // Software gate / ungate.
  r.gpu.bar.poke(g7::kVceClockGatingB, 0);
  r.gpu.bar.poke(g7::kVceUencClockGating, 0);
  r.gpu.bar.poke(g7::kVceUencRegClockGating, 0x3FF);
  r.gpu.bar.clear_log();
  r.gating.vce_set_mgcg(true, true);
  CHECK(r.gpu.bar.wrote_exactly({{g7::kVceClockGatingB, 0xE70000},
                                 {g7::kVceUencClockGating, 0xFF000000},
                                 {g7::kVceUencRegClockGating, 0x3},
                                 {g7::kVceCgttClkOverride, 0}}));
  r.gpu.bar.clear_log();
  r.gating.vce_set_mgcg(false, true);
  CHECK(r.gpu.bar.wrote_exactly({{g7::kVceCgttClkOverride, 7},
                                 {g7::kVceClockGatingB, 0xE7},
                                 {g7::kVceUencClockGating, 0x1FE000},
                                 {g7::kVceUencRegClockGating, 0x3FF}}));
  // update(kGateVce) is the dynamic mode.
  r.gpu.bar.clear_log();
  r.gating.update(kGateVce, true);
  CHECK_EQ(r.last(g7::kVceCgttClkOverride), 0);
  CHECK_EQ(r.last(g7::kVceClockGatingB) & 0xE10000, 0xE10000);
  // Without the flag the enable ungates.
  Rig off(Chip::Bonaire);
  GatingFeatures f = off.gating.features();
  f.clock &= ~kCgVceMgcg;
  off.gating.set_features(f);
  off.gating.vce_set_mgcg(true, false);
  CHECK_EQ(off.gpu.bar.writes_to(g7::kVceCgttClkOverride).front(), 7);
}

void test_cape_verde_power_gating() {
  Rig r(Chip::CapeVerde);
  GfxConfig config;
  config.active_cus[0][0] = 0x1D;   // CUs 0, 2, 3, 4: always-on 0 and 2
  config.active_cus[0][1] = 0x06;
  config.active_cu_count = 6;
  r.gpu.bar.poke(g6::kRlcAutoPgCtrl, 0xFFFFFFFF);
  r.gpu.bar.poke(g6::kRlcMaxPgCu, 0xFFFFFF00);
  r.gating.init_power_gating(config, 0x123456700ull, 0x89ABCD00ull);
  CHECK(r.gpu.bar.wrote_in_order({{g6::kDmaPgfsmWrite, kDmaPgfsmStart},
                                  {g6::kDmaPgfsmConfig, kDmaPgfsmConfig},
                                  {g6::kDmaPgfsmWrite, 0},
                                  {g6::kDmaPgfsmWrite, 0},
                                  {g6::kDmaPgfsmWrite, 0},
                                  {g6::kDmaPgfsmWrite, 0},
                                  {g6::kDmaPgfsmWrite, 0},
                                  {g6::kRlcPgAoCuMask, 0x5u | (0x6u << 8)},
                                  {g6::kRlcMaxPgCu, 0xFFFFFF06},
                                  {g6::kDmaPg, 1},
                                  {g6::kRlcAutoPgCtrl, 0xFFFFFFFE}}));
  CHECK_EQ(r.gpu.bar.writes_to(g6::kDmaPgfsmWrite).size(), 6);
  CHECK_EQ(r.gpu.bar.read_count(g6::kDbRenderControl), 1);
  CHECK_EQ(r.count_writes(g6::kRlcTtopD), 0);            // graphics PG is not a Linux flag
  CHECK_EQ(r.count_writes(g6::kRlcSaveAndRestoreBase), 0);
  CHECK(r.gating.report().power_gating_on);
  r.gpu.bar.clear_log();
  r.gating.disable_gating();
  CHECK_EQ(r.last(g6::kDmaPg), 0);
  CHECK(!r.gating.report().power_gating_on);
  CHECK(!r.gating.report().clock_gating_on);
  CHECK_EQ(r.last(g6::kRlcSerdesWrCtrl), kGfx6SerdesMgcgOff);

  // With graphics power gating forced on: the CGPG set-up and enable.
  Rig g(Chip::CapeVerde);
  g.gating.set_features({gating_features(Chip::CapeVerde, GatingDriver::Radeon).clock, kPgSdma | kPgGfx});
  g.gpu.bar.poke(g6::kRlcAutoPgCtrl, 0xFFFFFFF8);
  g.gating.init_power_gating(config, 0x123456700ull, 0x89ABCD00ull);
  CHECK(g.gpu.bar.wrote_in_order({{g6::kRlcSaveAndRestoreBase, 0x01234567},
                                  {g6::kRlcPgCntl, 0x2},
                                  {g6::kRlcClearStateRestoreBase, 0x0089ABCD},
                                  {g6::kRlcAutoPgCtrl, 0x700u << 3},
                                  {g6::kDmaPg, 1},
                                  {g6::kRlcTtopD, 0x10101010},
                                  {g6::kRlcPgCntl, 0x3},
                                  {g6::kRlcAutoPgCtrl, (0x700u << 3) | 1}}));

  // No power-gating flag: nothing written.
  Rig p(Chip::Pitcairn);
  p.gating.init_power_gating(config, 0x1000, 0x2000);
  CHECK_EQ(p.gpu.bar.write_count(), 0);
  p.gating.fini_power_gating();
  CHECK_EQ(p.gpu.bar.write_count(), 0);
  // GFX7 (amdgpu's UVD / VCE flags are SMU messages): nothing.
  Rig k(Chip::Kaveri, GatingDriver::Amdgpu);
  k.gating.init_power_gating(config, 0x1000, 0x2000);
  CHECK_EQ(k.gpu.bar.write_count(), 0);
}

void test_no_flags_means_ungated() {
  Rig r(Chip::Tahiti);
  r.gating.set_features({});
  for (uint32_t reg : kMcGatingRegisters) r.gpu.bar.poke(reg, kMcCgEnable | kMcLsEnable);
  r.gating.init_clock_gating();
  for (uint32_t reg : kMcGatingRegisters) CHECK_EQ(r.last(reg), 0);
  CHECK_EQ(r.last(g6::kRlcSerdesWrCtrl), kGfx6SerdesMgcgOff);
  CHECK_EQ(r.last(g6::kDmaClkCtrl), kDmaClockOff);
  CHECK_EQ(r.last(g6::kHdpHostPathCntl), 1u << 23);
}

}  // namespace

int main() {
  test_feature_tables();
  test_gfx6_init();
  test_gfx6_fini();
  test_gfx6_rlc_running_and_timeouts();
  test_gfx6_cgcg_enabled();
  test_hainan_no_uvd();
  test_gfx7_init();
  test_gfx7_hawaii_cgts_ls_and_apu_mc();
  test_gfx7_safe_mode();
  test_gfx7_cgcg_enabled();
  test_vce();
  test_cape_verde_power_gating();
  test_no_flags_means_ungated();
  if (g_failed) {
    printf("AmdSiGatingTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdSiGatingTest: all passed\n");
  return 0;
}
