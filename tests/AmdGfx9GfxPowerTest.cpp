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

// Host test of the graphics clock gating, power gating and LBPW of docs/Hardware/AMD/Vega.md 15.2, 15.3, 7.7 steps 6 and 8 and 11.8,
// against FakeAmdGfx9Gpu: the exact enable and disable sequences inside safe mode on Vega 10, the GC 9.2.1 CPF exception, the GC 9.4.1
// threshold and the missing 3D path without graphics, a chip whose set lacks the features, a VF, a deaf RLC, the power-gating
// initialisation (with and without the PWR handshake, the jump table alone, refusals), the run-time switch with its GFXOFF ordering, and
// the LBPW values of both tables with the always-on CU masks.
#include <stdio.h>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9GfxPower.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), power(gc) {
    gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);   // the RLC runs, so safe mode is requested
  }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9GfxPower power;
};

// Records how many BAR writes had happened when GFXOFF was disallowed or allowed.
class Gfxoff final : public IGfxoffControl {
 public:
  explicit Gfxoff(drivertest::RegisterModel& bar) : bar_(bar) {}
  void disallow_gfxoff() override { disallowed_at.push_back(bar_.write_count()); }
  void allow_gfxoff() override { allowed_at.push_back(bar_.write_count()); }
  std::vector<uint64_t> disallowed_at, allowed_at;

 private:
  drivertest::RegisterModel& bar_;
};

using Write = drivertest::RegisterModel::Write;
Write w(hardware::amd_gfx9::reg::Reg r, uint64_t v) { return {gc_byte(r), v}; }

void test_helpers() {
  CHECK_EQ(first_cus(0, 2), 0);
  CHECK_EQ(first_cus(0xB, 2), 0x3);
  CHECK_EQ(first_cus(0xF0, 3), 0x70);
  CHECK_EQ(first_cus(0x1, 5), 0x1);
  CHECK_EQ(first_cus(0xFFFF, 12), 0xFFF);
  CHECK_EQ(lb_always_active_count(Chip::kRaven), 4);
  CHECK_EQ(lb_always_active_count(Chip::kRenoir), 4);
  CHECK_EQ(lb_always_active_count(Chip::kVega12), 8);
  CHECK_EQ(lb_always_active_count(Chip::kVega20), 12);
  CHECK(lbpw_values(Chip::kRaven) && lbpw_values(Chip::kRaven).value().thr_config_2 == 0x0333A5A7);
  CHECK(lbpw_values(Chip::kRaven2) && lbpw_values(Chip::kRaven2).value().counter_max == 0x500);
  CHECK(lbpw_values(Chip::kVega20) && lbpw_values(Chip::kVega20).value().thr_config_4 == 0x02FA2710);
  CHECK(!lbpw_values(Chip::kVega10) && !lbpw_values(Chip::kRenoir) && !lbpw_values(Chip::kArcturus));
}

void test_clock_gating_vega10() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCgttMgcgOverride), 0xFF);
  rig.gpu.bar.clear_log();
  CHECK(rig.power.set_clock_gating(true) == GcStatus::kOk);
  std::vector<Write> expected = {
      w(gcr::kRlcSafeMode, 3),
      w(gcr::kRlcCgttMgcgOverride, 0x9A),   // CPF, GRBM, MGCG and MGLS overrides cleared, the RLC's own override set
      w(gcr::kRlcMemSlpCntl, 1),
      w(gcr::kCpMemSlpCntl, 1),
      w(gcr::kRlcCgttMgcgOverride, 0x1A),   // GFX3D_CG_OVERRIDE cleared
      w(gcr::kRlcCgcgCglsCtrl3d, 0x363F),
      w(gcr::kCpRbWptrPollCntl, 0x00900100),
      w(gcr::kRlcCgttMgcgOverride, 0x02),   // CGCG and CGLS overrides cleared
      w(gcr::kRlcCgcgCglsCtrl, 0x363F),     // the poll write is already there and not repeated
      w(gcr::kRlcSafeMode, 1),
  };
  bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
  // Enabling again changes nothing: only the safe-mode pair is written.
  rig.gpu.bar.clear_log();
  CHECK(rig.power.set_clock_gating(true) == GcStatus::kOk);
  CHECK(rig.gpu.bar.wrote_exactly({w(gcr::kRlcSafeMode, 3), w(gcr::kRlcSafeMode, 1)}));
  // Disable in the reverse order.
  rig.gpu.bar.clear_log();
  CHECK(rig.power.set_clock_gating(false) == GcStatus::kOk);
  expected = {
      w(gcr::kRlcSafeMode, 3),
      w(gcr::kRlcCgcgCglsCtrl, 0x363C),
      w(gcr::kRlcCgcgCglsCtrl3d, 0x363C),
      w(gcr::kRlcCgttMgcgOverride, 0x67),
      w(gcr::kRlcMemSlpCntl, 0),
      w(gcr::kCpMemSlpCntl, 0),
      w(gcr::kRlcSafeMode, 1),
  };
  exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  // The sequences one by one.
  rig.gpu.bar.clear_log();
  CHECK(rig.power.set_coarse_grain(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgcgCglsCtrl)), 0x363F);
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl3d)).empty());
  CHECK(rig.power.set_3d_coarse_grain(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgcgCglsCtrl3d)), 0x363F);
  CHECK(rig.power.set_medium_grain(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgttMgcgOverride)), 0x02);
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
}

void test_clock_gating_other_chips() {
  {
    // GC 9.2.1: the CPF override is left alone.
    Rig rig(Chip::kVega12);
    rig.gpu.bar.poke(gc_byte(gcr::kRlcCgttMgcgOverride), 0xFF);
    CHECK(rig.power.set_medium_grain(true) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgttMgcgOverride)), 0x9B);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcMemSlpCntl)).empty());   // no RLC LS on Vega 12
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMemSlpCntl)), 1);
    rig.gpu.bar.poke(gc_byte(gcr::kRlcCgttMgcgOverride), 0x00);
    CHECK(rig.power.set_medium_grain(false) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgttMgcgOverride)), 0x66);
  }
  {
    // GC 9.4.1 (Arcturus): no graphics ring, so no 3D path; the 0x2000 threshold.
    Rig rig(Chip::kArcturus);
    CHECK(rig.power.set_clock_gating(true) == GcStatus::kOk);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl3d)).empty());
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCgcgCglsCtrl)), (0x2000u << 8) | 0x3F);
  }
  {
    // Aldebaran: MGCG, MGLS and CP LS only.
    Rig rig(Chip::kAldebaran);
    CHECK(rig.power.set_clock_gating(true) == GcStatus::kOk);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl)).empty());
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl3d)).empty());
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcMemSlpCntl)).empty());
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMemSlpCntl)), 1);
  }
  {
    // A deaf RLC: the timeout comes back and no gating register is touched.
    Rig rig;
    rig.gpu.set_rlc_deaf(true);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_clock_gating(true) == GcStatus::kTimeout);
    CHECK(rig.gpu.bar.wrote_exactly({w(gcr::kRlcSafeMode, 3)}));
    CHECK(rig.power.set_coarse_grain(true) == GcStatus::kTimeout);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl)).empty());
  }
}

void test_virtual_function() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio(gpu.bar, time);
  const Bases b = bases(Chip::kRaven);
  core::RlcgRegisters regs;
  CHECK(core::rlcg_registers(core::IpVersion{9, 1, 0, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
  core::AmdCoreRlcg rlcg(mmio, regs);
  AmdGfx9Gc gc(mmio, Chip::kRaven, b, &rlcg);
  AmdGfx9GfxPower power(gc);
  Gfxoff gfxoff(gpu.bar);
  gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  gpu.bar.clear_log();
  CHECK(power.set_clock_gating(true) == GcStatus::kOk);
  CHECK(power.set_medium_grain(false) == GcStatus::kOk);
  CHECK(power.init_power_gating(kPgGfx | kPgCp, 0x100000) == GcStatus::kOk);
  CHECK(power.set_power_gating(true, kPgGfx, &gfxoff) == GcStatus::kOk);
  GcConfig config{1, 1, 11, 2};
  CHECK(power.init_lbpw(config, CuInfo{}) == GcStatus::kOk);
  power.enable_lbpw(true);
  CHECK_EQ(gpu.bar.write_count(), 0);   // the host owns gating on a VF
  CHECK(gfxoff.allowed_at.empty() && gfxoff.disallowed_at.empty());
}

void test_power_gating_init() {
  const uint64_t table = 0x0000008012345600ull;
  {
    Rig rig(Chip::kRaven);
    uint32_t pwr = 0;
    CHECK(rig.gc.pwr_word(hardware::amd_gfx9::reg::pwr::kPwrMiscCntlStatus, &pwr));
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_power_gating(kPgGfx | kPgCp | kPgRlcSmuHandshake, table) == GcStatus::kOk);
    const std::vector<Write> expected = {
        w(gcr::kRlcJumpTableRestore, 0x80123456),
        w(gcr::kCpRbWptrPollCntl, 0x00600000),
        w(gcr::kRlcPgDelay, 0x40101010),
        w(gcr::kRlcPgDelay2, 0x400),
        w(gcr::kRlcPgDelay3, 0xFF),
        w(gcr::kRlcAutoPgCtrl, 0x55F0u << 3),
        {4ull * pwr, 1},
        {4ull * pwr, 5},
    };
    const bool exact = rig.gpu.bar.wrote_exactly(expected);
    if (!exact) rig.gpu.bar.dump_writes();
    CHECK(exact);
  }
  {
    // GC 9.3.0 (Renoir): no PWR handshake.
    Rig rig(Chip::kRenoir);
    CHECK(rig.power.init_power_gating(kPgGfx, table) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcPgDelay)), 0x40101010);
    uint32_t pwr = 0;
    if (rig.gc.pwr_word(hardware::amd_gfx9::reg::pwr::kPwrMiscCntlStatus, &pwr)) CHECK(rig.gpu.bar.writes_to(4ull * pwr).empty());
  }
  {
    // CP PG alone: only the jump table.
    Rig rig(Chip::kRaven);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_power_gating(kPgCp, table) == GcStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({w(gcr::kRlcJumpTableRestore, 0x80123456)}));
    // Nothing graphics-related: nothing.
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_power_gating(kPgSdma | kPgVcn, table) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    // Refusals write nothing.
    CHECK(rig.power.init_power_gating(kPgGfx, table + 0x80) == GcStatus::kBadArgument);
    CHECK(rig.power.init_power_gating(kPgGfx, 1ull << 40) == GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    // No PWR block (Aldebaran) where the handshake would need it.
    Rig rig(Chip::kAldebaran);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_power_gating(kPgGfx, table) == GcStatus::kBadRegister);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
}

void test_power_gating_runtime() {
  const uint32_t all = kPgGfx | kPgCp | kPgRlcSmuHandshake;
  {
    Rig rig(Chip::kRaven);
    Gfxoff gfxoff(rig.gpu.bar);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_power_gating(true, all, &gfxoff) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcPgCntl)), 0x00060001);   // the SMU slowdowns, CP PG allowed, GFX PG on
    CHECK(gfxoff.disallowed_at.empty());
    CHECK(gfxoff.allowed_at.size() == 1 && gfxoff.allowed_at[0] == rig.gpu.bar.write_count());   // re-allowed last
    CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kRlcSafeMode, 3), w(gcr::kRlcPgCntl, 0x00060001), w(gcr::kRlcSafeMode, 1)}));
    // Ungate: GFXOFF is left before the first write.
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_power_gating(false, all, &gfxoff) == GcStatus::kOk);
    CHECK(gfxoff.disallowed_at.size() == 1 && gfxoff.disallowed_at[0] == 0);
    CHECK_EQ(gfxoff.allowed_at.size(), 1);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcPgCntl)), 0x00008000);   // CP_PG_DISABLE
    // Without GFXOFF control: refused, nothing written.
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_power_gating(true, all, nullptr) == GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    // A deaf RLC: the GFX PG bit is not written, the GFXOFF calls stay paired.
    rig.gpu.set_rlc_deaf(true);
    Gfxoff deaf(rig.gpu.bar);
    CHECK(rig.power.set_power_gating(true, kPgGfx, &deaf) == GcStatus::kTimeout);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcPgCntl)) & 1, 0);
    CHECK(deaf.allowed_at.size() == 1 && deaf.disallowed_at.empty());
  }
  {
    // GC 9.2.1: GFXOFF only.
    Rig rig(Chip::kVega12);
    Gfxoff gfxoff(rig.gpu.bar);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_power_gating(true, all, &gfxoff) == GcStatus::kOk);
    CHECK(rig.power.set_power_gating(false, all, &gfxoff) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    CHECK(gfxoff.allowed_at.size() == 1 && gfxoff.disallowed_at.size() == 1);
    CHECK(rig.power.set_power_gating(true, all, nullptr) == GcStatus::kBadArgument);
  }
  {
    // GC 9.0.1: no run-time graphics power gating.
    Rig rig;
    Gfxoff gfxoff(rig.gpu.bar);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.set_power_gating(true, all, &gfxoff) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    CHECK(gfxoff.allowed_at.empty());
  }
}

void test_lbpw() {
  {
    Rig rig(Chip::kRaven);
    CuInfo cus;
    cus.bitmap[0][0] = 0x7FE;
    cus.always_on_lb_mask = first_cus(0x7FE, 4);
    rig.gpu.bar.poke(gc_byte(gcr::kRlcGpmGeneral7), 0x12345678);
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_lbpw(GcConfig{1, 1, 11, 2}, cus) == GcStatus::kOk);
    const std::vector<Write> expected = {
        w(gcr::kRlcLbThrConfig1, 0x7F),
        w(gcr::kRlcLbThrConfig2, 0x0333A5A7),
        w(gcr::kRlcLbThrConfig3, 0x77),
        w(gcr::kRlcLbThrConfig4, 0x02FA4030),
        w(gcr::kRlcLbCntrInit, 0),
        w(gcr::kRlcLbCntrMax, 0x500),
        w(gcr::kGrbmGfxIndex, kGrbmGfxIndexBroadcast),
        w(gcr::kRlcLbInitCuMask, 0xFFFFFFFF),
        w(gcr::kGrbmGfxIndex, kGrbmGfxIndexBroadcast),
        w(gcr::kRlcLbParams, 0x033F1006),
        w(gcr::kRlcGpmGeneral7, 0x00C05678),
        w(gcr::kRlcLbCntl, 0x80000094),
        w(gcr::kGrbmGfxIndex, grbm_gfx_index_value(0, 0, kBroadcast)),
        w(gcr::kGrbmGfxIndex, grbm_gfx_index_value(0, 0, kBroadcast)),
        w(gcr::kRlcPgAlwaysOnCuMask, 0x6),
        w(gcr::kGrbmGfxIndex, kGrbmGfxIndexBroadcast),
        w(gcr::kRlcLbAlwaysActiveCuMask, 0x1E),
    };
    const bool exact = rig.gpu.bar.wrote_exactly(expected);
    if (!exact) rig.gpu.bar.dump_writes();
    CHECK(exact);
    rig.power.enable_lbpw(true);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcLbCntl)), 0x80000095);
    rig.power.enable_lbpw(false);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcLbCntl)), 0x80000094);
    // Refused geometry writes nothing.
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_lbpw(GcConfig{1, 1, 17, 2}, cus) == GcStatus::kBadArgument);
    CHECK(rig.power.init_lbpw(GcConfig{0, 1, 11, 2}, cus) == GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  {
    // GC 9.4.0 (Vega 20), 4 SEs: one always-on mask per SE.
    Rig rig(Chip::kVega20);
    CuInfo cus;
    for (uint32_t se = 0; se < 4; ++se) cus.bitmap[se][0] = 0xFFF0u << se;
    CHECK(rig.power.init_lbpw(GcConfig{4, 1, 16, 4}, cus) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcLbThrConfig2)), 0x033388F8);
    CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcLbCntrMax)), 0x800);
    CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcPgAlwaysOnCuMask)) == (std::vector<uint64_t>{0x30, 0x60, 0xC0, 0x180}));
    CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
  }
  {
    Rig rig;   // Vega 10 has no LBPW values
    rig.gpu.bar.clear_log();
    CHECK(rig.power.init_lbpw(GcConfig{4, 1, 16, 4}, CuInfo{}) == GcStatus::kOk);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
}

}  // namespace

int main() {
  test_helpers();
  test_clock_gating_vega10();
  test_clock_gating_other_chips();
  test_virtual_function();
  test_power_gating_init();
  test_power_gating_runtime();
  test_lbpw();
  if (g_failed) {
    printf("AmdGfx9GfxPowerTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9GfxPowerTest: all passed\n");
  return 0;
}
