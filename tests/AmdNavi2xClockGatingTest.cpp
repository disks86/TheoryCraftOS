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

// Register-model test of the graphics and SDMA clock gating of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.3, 15.4, 8; the GFX10 sequences of
// Navi1x.md 15.4): the order of the steps inside safe mode (fine-grain, medium-grain, 3D, coarse-grain, then the idle interrupts; the
// reverse to disable), the per-chip flags (Navi 21 without MGLS / 3D CGLS / FGCG, Van Gogh with all of them), the write-only-on-change
// rule, the Navi 21 virtual function with no flags, the SDMA firmware gates of section 8 per instance, and the failure paths (safe-mode
// time-out, dead device).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xClockGating.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;
// Byte offsets (KernelRegisters companion).
constexpr uint64_t kRlcCntl = 0x3B000, kRlcSafeMode = 0x3B280, kGrbmGfxIndex = 0x30800;
constexpr uint64_t kOverride = 0x3B120, kCgcg = 0x3B124, kCgcg3d = 0x3B314, kRlcClkCntl = 0x3ECC4, kRlcMemSlp = 0x3B018;
constexpr uint64_t kCpMemSlp = 0x0C1E4, kWptrPoll = 0x08708, kCpInt0 = 0x0C1A8;
constexpr uint64_t kCgttWd = 0x3C218, kCgttVgt = 0x3C210, kCgttIa = 0x3C214;
constexpr uint64_t kSdma0Power = 0x049E8, kSdma0Clk = 0x049EC;

// RLC_CGTT_MGCG_OVERRIDE bits (KernelRegisters): RLC_CGTT_SCLK 1, GFXIP_MGCG 2, GFXIP_CGCG 3, GFXIP_CGLS 4, GRBM_CGTT_SCLK 5, GFXIP_MGLS 6,
// GFXIP_GFX3D_CG 7, GFXIP_FGCG 8, ENABLE_CGTS_LEGACY 16.
constexpr uint32_t kOverrideAll = 0x000101FE;
constexpr uint32_t kIdleInts = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21);

struct Rig {
  explicit Rig(Chip chip) : bar("bar", kBarBytes), mmio(bar, time), gfx(mmio, *chip_info(chip)) {
    bar.poke(kRlcCntl, 1);                       // RLC running: safe mode is entered
    bar.define(kRlcSafeMode).self_clearing(1);   // and acknowledged
    bar.poke(kOverride, kOverrideAll);           // every override set (gating off), as after reset
    bar.poke(kRlcClkCntl, 1u << 8);
    bar.poke(kWptrPoll, 0x00400100);
  }
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
};

uint64_t index_of(const RegisterModel& m, uint64_t offset, uint64_t value, uint64_t from = 0) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i)
    if (all[i].offset == offset && all[i].value == value) return i;
  return ~uint64_t{0};
}
uint64_t first_write(const RegisterModel& m, uint64_t offset) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = 0; i < all.size(); ++i)
    if (all[i].offset == offset) return i;
  return ~uint64_t{0};
}
uint64_t last_write(const RegisterModel& m, uint64_t offset) {
  const std::vector<RegisterModel::Write> all = m.writes();
  for (uint64_t i = all.size(); i > 0; --i)
    if (all[i - 1].offset == offset) return i - 1;
  return ~uint64_t{0};
}

void test_flags() {
  const ChipInfo& n21 = *chip_info(Chip::kNavi21);
  CHECK_EQ(clock_gating_flags(n21, false), n21.cg_flags);
  CHECK_EQ(clock_gating_flags(n21, true), 0);
  CHECK_EQ(power_gating_flags(n21, true), 0);
  const ChipInfo& n22 = *chip_info(Chip::kNavi22);
  CHECK_EQ(clock_gating_flags(n22, true), n22.cg_flags);   // only Navi 21 is cleared on a VF (15.3)
  CHECK_EQ(power_gating_flags(n22, true), n22.pg_flags);
  // The FGCG override bit goes with the medium-grain bits only with the FGCG flag.
  CHECK_EQ(mgcg_override_bits(kCgGfxMgcg), 0x00010066);
  CHECK_EQ(mgcg_override_bits(kCgGfxMgcg | kCgGfxFgcg), 0x00010166);
  CHECK_EQ(idle_interrupt_bits(), kIdleInts);
}

void test_navi21_enable_disable() {
  Rig rig(Chip::kNavi21);
  AmdNavi2xClockGating cg(rig.gfx, rig.gfx.chip().cg_flags);
  CHECK(cg.any_gfx());
  CHECK(cg.set_gfx(true) == GfxStatus::kOk);
  CHECK(cg.gfx_enabled());
  // Safe mode brackets everything.
  CHECK_EQ(first_write(rig.bar, kRlcSafeMode), 0);
  CHECK_EQ(rig.bar.writes().back().offset, kRlcSafeMode);
  CHECK_EQ(rig.bar.writes().back().value, 1);
  // Medium grain: broadcast selection, the three CGTT writes, broadcast again, then the overrides.
  const uint64_t wd = index_of(rig.bar, kCgttWd, 0xFF000000);
  CHECK(wd != ~uint64_t{0});
  CHECK_EQ(rig.bar.writes()[wd - 1].offset, kGrbmGfxIndex);
  CHECK_EQ(rig.bar.writes()[wd - 1].value, kGrbmBroadcast);
  CHECK_EQ(index_of(rig.bar, kCgttVgt, 0xFF000000), wd + 1);
  CHECK_EQ(index_of(rig.bar, kCgttIa, 0xFF000000), wd + 2);
  CHECK_EQ(rig.bar.writes()[wd + 3].offset, kGrbmGfxIndex);
  // Overrides: MGCG clears 1, 2, 5, 6, 16 (not FGCG 8: Navi 21 has no FGCG); 3D clears 7; CGCG clears 3 and 4 (CGLS flag).
  const std::vector<uint64_t> ov = rig.bar.writes_to(kOverride);
  CHECK_EQ(ov.size(), 3);
  CHECK_EQ(ov[0], kOverrideAll & ~0x00010066u);
  CHECK_EQ(ov[1], ov[0] & ~0x80u);
  CHECK_EQ(ov[2], ov[1] & ~0x18u);
  CHECK_EQ(rig.bar.peek(kOverride), 0x00000100);   // only the FGCG override left
  // No fine grain on Navi 21: RLC_CLK_CNTL untouched; no MGLS: the light-sleep registers untouched.
  CHECK_EQ(rig.bar.writes_to(kRlcClkCntl).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kRlcMemSlp).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kCpMemSlp).size(), 0);
  // 3D before 2D; 3D without light sleep (no 3D CGLS on Navi 21).
  CHECK_EQ(rig.bar.peek(kCgcg3d), (0x36u << 8) | 1);
  CHECK_EQ(rig.bar.peek(kCgcg), (0x36u << 8) | (0xFu << 2) | 3);
  CHECK(last_write(rig.bar, kCgcg3d) < first_write(rig.bar, kCgcg));
  CHECK(last_write(rig.bar, kOverride) < first_write(rig.bar, kCgcg));
  // Poll control: frequency 0x100, idle count 0x90.
  CHECK_EQ(rig.bar.peek(kWptrPoll), 0x00900100);
  // Idle interrupts last, before the safe-mode exit.
  CHECK_EQ(rig.bar.peek(kCpInt0), kIdleInts);
  CHECK_EQ(last_write(rig.bar, kCpInt0) + 1, last_write(rig.bar, kRlcSafeMode));

  // Enabling again writes nothing but safe mode (every value is already in place; CGTT writes are plain writes).
  rig.bar.clear_log();
  CHECK(cg.set_gfx(true) == GfxStatus::kOk);
  CHECK_EQ(rig.bar.writes_to(kOverride).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kCgcg).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kCgcg3d).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kCpInt0).size(), 0);
  CHECK_EQ(rig.bar.writes_to(kWptrPoll).size(), 0);

  // Disable: coarse grain, 3D, medium grain (overrides set again), then the interrupts cleared.
  rig.bar.clear_log();
  CHECK(cg.set_gfx(false) == GfxStatus::kOk);
  CHECK(!cg.gfx_enabled());
  CHECK_EQ(rig.bar.peek(kCgcg), 0x36u << 8 | 0xFu << 2);
  CHECK_EQ(rig.bar.peek(kCgcg3d), 0x36u << 8);
  CHECK(first_write(rig.bar, kCgcg) < first_write(rig.bar, kCgcg3d));
  CHECK(first_write(rig.bar, kCgcg3d) < first_write(rig.bar, kOverride));
  CHECK_EQ(rig.bar.peek(kOverride), 0x00010166);   // the medium-grain bits set again, FGCG untouched (set), 3, 4, 7 clear
  CHECK_EQ(rig.bar.peek(kCpInt0), 0);
  CHECK_EQ(rig.bar.writes_to(kCgttWd).size(), 0);
}

void test_van_gogh_all_features() {
  Rig rig(Chip::kVanGogh);
  rig.bar.poke(kCpInt0, 0x00C00000);   // the privileged-register interrupts of 7.3 step 10 stay
  AmdNavi2xClockGating cg(rig.gfx, clock_gating_flags(rig.gfx.chip(), false));
  CHECK(cg.set_gfx(true) == GfxStatus::kOk);
  // Fine grain first: the override bit and the SRAM clock gater override cleared.
  CHECK(first_write(rig.bar, kRlcClkCntl) < first_write(rig.bar, kCgttWd));
  CHECK_EQ(rig.bar.writes_to(kOverride)[0], kOverrideAll & ~0x100u);
  CHECK_EQ(rig.bar.peek(kRlcClkCntl), 0);
  // Medium grain clears the remaining medium-grain bits; light sleep of RLC and CP memories.
  CHECK_EQ(rig.bar.peek(kRlcMemSlp), 1);
  CHECK_EQ(rig.bar.peek(kCpMemSlp), 1);
  // 3D with light sleep, 2D with light sleep; every override clear.
  CHECK_EQ(rig.bar.peek(kCgcg3d), (0x36u << 8) | (0xFu << 2) | 3);
  CHECK_EQ(rig.bar.peek(kCgcg), (0x36u << 8) | (0xFu << 2) | 3);
  CHECK_EQ(rig.bar.peek(kOverride), 0);
  CHECK_EQ(rig.bar.peek(kCpInt0), 0x00C00000u | kIdleInts);

  // Disable: everything back, fine grain last; the light-sleep enables cleared; other interrupt bits kept.
  rig.bar.clear_log();
  CHECK(cg.set_gfx(false) == GfxStatus::kOk);
  CHECK_EQ(rig.bar.peek(kOverride), 0x00010166);   // MGCG set 1, 2, 5, 6, 8, 16; FGCG set 8; coarse-grain bits 3, 4, 7 stay clear
  CHECK_EQ(rig.bar.peek(kRlcClkCntl), 1u << 8);
  CHECK_EQ(rig.bar.peek(kRlcMemSlp), 0);
  CHECK_EQ(rig.bar.peek(kCpMemSlp), 0);
  CHECK_EQ(rig.bar.peek(kCgcg) & 3, 0);
  CHECK_EQ(rig.bar.peek(kCgcg3d) & 3, 0);
  CHECK(last_write(rig.bar, kOverride) < last_write(rig.bar, kRlcClkCntl));   // fine grain is the last step
  CHECK_EQ(rig.bar.peek(kCpInt0), 0x00C00000);
}

void test_no_flags_and_failures() {
  {  // No graphics flag (Navi 21 VF): nothing at all, not even safe mode.
    Rig rig(Chip::kNavi21);
    AmdNavi2xClockGating cg(rig.gfx, clock_gating_flags(rig.gfx.chip(), true));
    CHECK(!cg.any_gfx());
    CHECK(cg.set_gfx(true) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // Safe mode never acknowledged: nothing changed but the enter / exit pair.
    Rig rig(Chip::kNavi21);
    rig.bar.define(kRlcSafeMode).self_clearing(0);
    AmdNavi2xClockGating cg(rig.gfx, rig.gfx.chip().cg_flags);
    CHECK(cg.set_gfx(true) == GfxStatus::kSafeModeTimeout);
    CHECK(!cg.gfx_enabled());
    CHECK(rig.bar.wrote_exactly({{kRlcSafeMode, 3}, {kRlcSafeMode, 1}}));
  }
  {  // Dead device.
    Rig rig(Chip::kNavi21);
    rig.bar.set_dead(true);
    AmdNavi2xClockGating cg(rig.gfx, rig.gfx.chip().cg_flags);
    CHECK(cg.set_gfx(true) == GfxStatus::kDeviceLost);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
}

Navi2xIdentity sdma_identity(Chip chip, uint32_t sdma_revision, uint32_t instances) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.sdma = IpVersion::decode(ip_version(5, 2, sdma_revision));
  id.sdma_instances = instances;
  return id;
}

void test_sdma_gates() {
  CHECK(!sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 1)), 69));
  CHECK(sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 1)), 70));
  CHECK(!sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 3)), 46));
  CHECK(sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 3)), 47));
  CHECK(!sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 7)), 8));
  CHECK(sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 7)), 9));
  CHECK(sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 6)), 0));
  CHECK(sdma_mgcg_allowed(IpVersion::decode(ip_version(5, 2, 0)), 0));
  CHECK(!sdma_ls_allowed(IpVersion::decode(ip_version(5, 2, 1)), 69));
  CHECK(sdma_ls_allowed(IpVersion::decode(ip_version(5, 2, 1)), 70));
  CHECK(sdma_ls_allowed(IpVersion::decode(ip_version(5, 2, 3)), 0));
  CHECK_EQ(sdma_clock_override_bits(), 0xFC000000);
}

void test_sdma_gating() {
  {  // Van Gogh, SDMA 5.2.1 firmware 70: one instance, both features.
    Rig rig(Chip::kVanGogh);
    const Navi2xIdentity id = sdma_identity(Chip::kVanGogh, 1, 1);
    rig.bar.poke(kSdma0Clk, 0xFC000100);
    AmdNavi2xSdmaGating sdma(rig.mmio, id, id.info->cg_flags, 70);
    CHECK(sdma.set_clock_gating(true) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.peek(kSdma0Clk), 0x00000100);
    CHECK(sdma.set_light_sleep(true) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.peek(kSdma0Power), 1u << 8);
    rig.bar.clear_log();
    CHECK(sdma.set_clock_gating(true) == SdmaGatingStatus::kOk);   // no change, no write
    CHECK_EQ(rig.bar.write_count(), 0);
    CHECK(sdma.set_clock_gating(false) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.peek(kSdma0Clk), 0xFC000100);
    CHECK(sdma.set_light_sleep(false) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.peek(kSdma0Power), 0);
  }
  {  // Van Gogh, firmware 69: refused, nothing written; disabling still writes.
    Rig rig(Chip::kVanGogh);
    const Navi2xIdentity id = sdma_identity(Chip::kVanGogh, 1, 1);
    AmdNavi2xSdmaGating sdma(rig.mmio, id, id.info->cg_flags, 69);
    CHECK(sdma.set_clock_gating(true) == SdmaGatingStatus::kNotSupported);
    CHECK(sdma.set_light_sleep(true) == SdmaGatingStatus::kNotSupported);
    CHECK_EQ(rig.bar.write_count(), 0);
    CHECK(sdma.set_clock_gating(false) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.peek(kSdma0Clk), 0xFC000000);
  }
  {  // GC 10.3.6 (SDMA 5.2.6) has no SDMA MGCG flag but light sleep.
    Rig rig(Chip::kRaphael);
    const Navi2xIdentity id = sdma_identity(Chip::kRaphael, 6, 1);
    AmdNavi2xSdmaGating sdma(rig.mmio, id, id.info->cg_flags, 0);
    CHECK(sdma.set_clock_gating(true) == SdmaGatingStatus::kNotSupported);
    CHECK(sdma.set_light_sleep(true) == SdmaGatingStatus::kOk);
  }
  {  // Navi 21: no SDMA flags at all; disabling reaches all four instances (0, 1 in segment 0; 2, 3 in segment 2).
    Rig rig(Chip::kNavi21);
    Navi2xIdentity id = sdma_identity(Chip::kNavi21, 0, 4);
    AmdNavi2xSdmaGating sdma(rig.mmio, id, id.info->cg_flags, 0);
    CHECK(sdma.set_clock_gating(true) == SdmaGatingStatus::kNotSupported);
    CHECK(sdma.set_clock_gating(false) == SdmaGatingStatus::kOk);
    CHECK_EQ(rig.bar.write_count(), 4);
    for (uint32_t instance = 0; instance < 4; ++instance) {
      uint32_t word = 0;
      CHECK(sdma_register_word(id, instance, reg::sdma::kSdma0ClkCtrl.index, &word));
      CHECK_EQ(rig.bar.peek(uint64_t{word} * 4), 0xFC000000);
    }
    // A dead device is reported.
    rig.bar.set_dead(true);
    CHECK(sdma.set_light_sleep(false) == SdmaGatingStatus::kDeviceLost);
  }
}

}  // namespace

int main() {
  test_flags();
  test_navi21_enable_disable();
  test_van_gogh_all_features();
  test_no_flags_and_failures();
  test_sdma_gates();
  test_sdma_gating();
  if (g_failed) {
    printf("AmdNavi2xClockGatingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xClockGatingTest: all passed\n");
  return 0;
}
