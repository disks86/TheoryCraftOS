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

// Host test of the Tegra integrated GPU's platform side (docs/Hardware/Nvidia/Tegra.md 4.4, 5.9, 7.7, 15.2-15.5) against the BAR0 model
// (tests/FakeNvTegraGpu.hpp): the power sequence of GK20A, GM20B and GP10B (supply, clocks, reset and PMC clamp or the power domain) with every failure
// undone, the BOOT_0 check, the GK20A GPCPLL init, lock, sliding and direct programming, the voltage order, the GM20B noise-aware mode (calibration
// measured and fused, DVFS detection words, the safe slide, the glitchless PL change), the GM20B speedo-0 mode, GP10B through its clock, the scaling
// counters and the on-demand steps, and power-down.
//
// Run: tests/run_host_tests.sh NvTegraGpuTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include "FakeNvTegraGpuBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using Chip = NvTegraGpuChip;
using RS = driver::ResourceStatus;

std::string hex(uint32_t v) {
  char text[16];
  snprintf(text, sizeof(text), "0x%x", v);
  return text;
}
std::string g(uint32_t offset, uint32_t value) { return "g " + hex(offset) + " " + hex(value); }
uint32_t coeff(uint32_t m, uint32_t n, uint32_t pl) { return m | n << 8 | pl << 16; }
bool no_violations(NvTegraGpuBoard& b) {
  for (const std::string& v : b.model.violations) printf("  violation: %s\n", v.c_str());
  return b.model.violations.empty();
}

void test_initialize() {
  NvTegraGpuBoard b(Chip::Gk20a);
  NvTegraGpu::Config c = b.config;
  c.bar0 = nullptr;
  NvTegraGpu a;
  CHECK(!a.initialize(c));
  c = b.config;
  c.resources = nullptr;
  CHECK(!a.initialize(c));
  driver::PlatformDevice other = FakePlatformBus::make("gpu@17000000", "nvidia,gv11b");
  c = b.config;
  c.device = &other;
  CHECK(!a.initialize(c));   // powered as Tegra.IntegratedGpus.md says (G8)
  CHECK(b.gpu.initialize(b.config) && !b.gpu.initialize(b.config));
  CHECK(b.gpu.power_up() == 0 && b.gpu.power_up() == E::kEbusy);
  CHECK(b.gpu.clocks_init() == 0);
  CHECK(b.gpu.set_pstate(15) == E::kEinval);
  NvTegraGpu idle;
  CHECK(idle.power_up() == E::kEnodev && idle.set_pstate(0) == E::kEperm);
}

void test_power_gk20a() {
  NvTegraGpuBoard b(Chip::Gk20a);
  CHECK(b.gpu.initialize(b.config) && std::string(b.gpu.status()) == "gpu: off");
  CHECK(b.gpu.power_up() == 0 && b.gpu.powered());
  CHECK(b.log.in_order({"supply_enable gpu@57000000 vdd", "clock_enable gpu@57000000 gpu", "clock_enable gpu@57000000 pwr",
                        "clock_set_rate gpu@57000000 pwr 204000000", "delay 10", "reset_assert gpu@57000000 gpu", "delay 10", "pmc remove_clamping 3d",
                        "delay 10", "reset_release gpu@57000000 gpu", "delay 10"}));
  CHECK(!b.log.contains("clock_enable gpu@57000000 ref") && !b.log.contains("power_on gpu@57000000 "));
  CHECK(!b.log.contains("clock_set_rate gpu@57000000 gpu 18446744073709551615"));   // the rate was not 0
  CHECK(b.gpu.boot0() == 0x0ea000a1 && b.gpu.dma_bits() == 34 && b.gpu.speedo_known() && b.gpu.speedo() == 2000 && b.gpu.speedo_id() == 0);
  CHECK(std::string(b.gpu.status()) == "gpu: powered" && no_violations(b));
  b.log.clear();
  b.gpu.power_down();
  CHECK(!b.gpu.powered() && b.resources.all_off() && std::string(b.gpu.status()) == "gpu: off");
  CHECK(b.log.in_order({"clock_disable gpu@57000000 pwr", "clock_disable gpu@57000000 gpu", "delay 10", "supply_disable gpu@57000000 vdd"}));
  b.gpu.power_down();   // twice: nothing
  // A "gpu" clock at 0 is set to its maximum.
  NvTegraGpuBoard z(Chip::Gk20a);
  z.resources.set_rate(z.node, "gpu", 0);
  CHECK(z.gpu.initialize(z.config) && z.gpu.power_up() == 0);
  CHECK(z.log.contains("clock_set_rate gpu@57000000 gpu 18446744073709551615"));
}

void test_power_gm20b_gp10b() {
  NvTegraGpuBoard b(Chip::Gm20b);
  CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0);
  CHECK(b.log.in_order({"supply_enable gpu@57000000 vdd", "clock_enable gpu@57000000 gpu", "clock_enable gpu@57000000 ref", "clock_enable gpu@57000000 pwr",
                        "clock_set_rate gpu@57000000 pwr 204000000", "reset_assert gpu@57000000 gpu", "pmc remove_clamping 3d"}));
  b.gpu.power_down();
  CHECK(b.resources.all_off());
  // GP10B: no vdd, the power domain does the reset and the clamp.
  NvTegraGpuBoard p(Chip::Gp10b);
  p.config.pmc = nullptr;
  CHECK(p.gpu.initialize(p.config) && p.gpu.power_up() == 0 && p.gpu.dma_bits() == 36);
  CHECK(p.log.in_order({"clock_enable gpu@57000000 gpu", "clock_enable gpu@57000000 pwr", "clock_set_rate gpu@57000000 pwr 204000000", "delay 10",
                        "power_on gpu@57000000 "}));
  CHECK(!p.log.contains("supply_enable gpu@57000000 vdd") && !p.log.contains("reset_assert gpu@57000000 gpu") && !p.log.contains("pmc remove_clamping 3d"));
  CHECK(no_violations(p));
  p.gpu.power_down();
  CHECK(p.resources.all_off() && !p.resources.powered(p.node));
}

void test_power_failures() {
  // Every resource step that refuses undoes what was done.
  const char* calls[][2] = {{"supply_enable", "vdd"}, {"clock_enable", "gpu"}, {"clock_enable", "pwr"}, {"clock_set_rate", "pwr"},
                            {"reset_assert", "gpu"}, {"reset_release", "gpu"}};
  for (const auto& call : calls) {
    NvTegraGpuBoard b(Chip::Gk20a);
    b.resources.fail(call[0], call[1], RS::Failed);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEio && !b.gpu.powered() && b.resources.all_off());
    CHECK(std::string(b.gpu.status()).find(call[1]) != std::string::npos);
    // It can be tried again.
    CHECK(b.gpu.power_up() == 0);
  }
  {
    NvTegraGpuBoard b(Chip::Gm20b);
    b.resources.fail("clock_enable", "ref", RS::Timeout);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEtimedout && b.resources.all_off());
  }
  {
    NvTegraGpuBoard b(Chip::Gp10b);
    b.resources.fail("power_on", "", RS::Failed);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEio && b.resources.all_off());
  }
  {
    NvTegraGpuBoard b(Chip::Gk20a);
    b.config.pmc = nullptr;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEnodev && b.resources.all_off());
    CHECK(std::string(b.gpu.status()).find("R15") != std::string::npos);
  }
  {
    NvTegraGpuBoard b(Chip::Gk20a);
    b.pmc.answer = RS::Failed;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEio && b.resources.all_off());
    CHECK(std::string(b.gpu.status()) == "gpu: PMC clamp 3d: failed");
    CHECK(b.resources.in_reset(b.node, "gpu"));   // left held
  }
  {
    NvTegraGpuBoard b(Chip::Gk20a);
    b.resources.set_rate(b.node, "gpu", 0);
    b.resources.fail("clock_set_rate", "gpu", RS::Failed);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEio && b.resources.all_off());
  }
  {
    // BOOT_0 of another chip, and of a GPU that does not answer.
    NvTegraGpuBoard b(Chip::Gk20a);
    b.model.boot0 = NvTegraGpuBoard::boot0_of(Chip::Gm20b);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == E::kEnodev && b.resources.all_off());
    CHECK(std::string(b.gpu.status()) == "gpu: PMC_BOOT_0 names GM20B, the node GK20A");
    b.model.boot0 = 0x0e4000a1;
    CHECK(b.gpu.power_up() == E::kEnodev && std::string(b.gpu.status()) == "gpu: PMC_BOOT_0 names an unknown chip, the node GK20A");
    b.model.boot0 = 0xffffffffu;
    CHECK(b.gpu.power_up() == E::kEio && b.resources.all_off());
  }
  {
    // No fuses: powered, but no voltage table.
    NvTegraGpuBoard b(Chip::Gk20a);
    b.fuses.has_speedo = false;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && !b.gpu.speedo_known());
    CHECK(std::string(b.gpu.status()) == "gpu: powered (no speedo: integration request R14)");
    CHECK(b.gpu.clocks_init() == E::kEnodev);
    b.config.fuses = nullptr;
    NvTegraGpuBoard n(Chip::Gk20a);
    n.config.fuses = nullptr;
    CHECK(n.gpu.initialize(n.config) && n.gpu.power_up() == 0 && n.gpu.clocks_init() == E::kEnodev);
  }
}

void test_gk20a_clocks() {
  NvTegraGpuBoard b(Chip::Gk20a);
  b.model.poke(0x137000, 0x2);   // reset state: IDDQ
  CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0);
  CHECK(b.gpu.set_pstate(0) == E::kEperm);
  b.log.clear();
  CHECK(b.gpu.clocks_init() == 0 && b.gpu.clocks_init() == E::kEbusy);
  CHECK(b.gpu.pstates().count == 15 && b.gpu.pstate() == 0 && b.gpu.microvolts() == 692000);
  // Init: IDDQ cleared, 5 µs, GPC2CLK_OUT init, step constants (38.4 MHz: 0x04 / 0x05), then state 0: voltage first, then the PLL.
  CHECK(b.log.in_order({g(0x137000, 0x0), "delay 5", g(0x137250, 0x8000003c), g(0x13700c, 0x04000000), g(0x137018, 0x00050000),
                        "supply_set_voltage gpu@57000000 vdd 692000 1200000"}));
  // State 0 (72 MHz) from a stopped PLL: N_lo at the new M, then a slide up: (2, 53, 6) programmed directly with VCODIV /2 around it, then N 60.
  CHECK(b.log.in_order({"supply_set_voltage gpu@57000000 vdd 692000 1200000", g(0x137250, 0x8000023c), g(0x137250, 0x8000023c), "delay 2",
                        g(0x137004, coeff(2, 53, 6)), g(0x137000, 0x1), g(0x137100, 0x1), "delay 2", g(0x137250, 0x8000003c),
                        g(0x13701c, 0x400000), "delay 1", g(0x137004, coeff(2, 60, 6)), "delay 1", g(0x13701c, 0x80400000), g(0x13701c, 0x0)}));
  CHECK(b.model.gpc_khz() == 72000 && b.gpu.pll().n == 60 && b.model.locks == 1 && b.model.ramps == 1 && no_violations(b));
  CHECK(b.resources.microvolts(b.node, "vdd") == 692000 && std::string(b.gpu.status()) == "gpu: running");
  // State 1 (2, 90, 6): the same M and PL, a pure slide; the voltage is raised first.
  b.log.clear();
  CHECK(b.gpu.set_pstate(1) == 0 && b.model.gpc_khz() == 108000 && b.model.ramps == 2 && b.model.locks == 1);
  CHECK(b.log.in_order({"supply_set_voltage gpu@57000000 vdd 702000 1200000", g(0x13701c, 0x400000), g(0x137004, coeff(2, 90, 6)), g(0x13701c, 0x80400000)}));
  CHECK(!b.log.contains(g(0x137250, 0x8000023c)));   // no direct programming
  // State 14 (3, 133, 0): slide down to N_lo(2) = 53, program (3, 79, 0) directly, slide up to 133.
  b.log.clear();
  CHECK(b.gpu.set_pstate(14) == 0 && b.model.gpc_khz() == 851200 && b.gpu.microvolts() == 1068000);
  CHECK(b.log.in_order({"supply_set_voltage gpu@57000000 vdd 1068000 1200000", g(0x137004, coeff(2, 53, 6)), g(0x137004, coeff(3, 79, 0)),
                        g(0x137004, coeff(3, 133, 0))}));
  CHECK(no_violations(b) && b.model.locks == 2);
  // Back to state 0: the voltage is lowered after the frequency.
  b.log.clear();
  CHECK(b.gpu.set_pstate(0) == 0 && b.model.gpc_khz() == 72000);
  const int64_t pll = b.log.find(g(0x137004, coeff(2, 60, 6)));
  const int64_t volt = b.log.find("supply_set_voltage gpu@57000000 vdd 692000 1200000");
  CHECK(pll >= 0 && volt > pll && no_violations(b));
  CHECK(b.gpu.set_pstate(0) == 0);   // the same state: nothing
  // Fini: slide to N_lo, disable, IDDQ.
  b.log.clear();
  b.gpu.clocks_fini();
  CHECK(b.log.in_order({g(0x137004, coeff(2, 53, 6)), g(0x137100, 0x0), g(0x137000, 0x0), g(0x137000, 0x2)}));
  CHECK(!b.model.running() && b.gpu.set_pstate(1) == E::kEperm && no_violations(b));
  b.gpu.power_down();
  CHECK(b.resources.all_off());
}

void test_gk20a_failures() {
  {
    // The PLL never locks.
    NvTegraGpuBoard b(Chip::Gk20a);
    b.model.never_lock = true;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == E::kEtimedout);
    CHECK(std::string(b.gpu.status()) == "gpu: GPCPLL did not lock: 300 us" && !b.model.running() && no_violations(b));
    b.gpu.power_down();
    CHECK(b.resources.all_off());
  }
  {
    // A dynamic ramp that never finishes falls back to direct programming.
    NvTegraGpuBoard b(Chip::Gk20a);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0);
    b.model.ramp_stuck = true;
    CHECK(b.gpu.clocks_init() == 0 && b.model.gpc_khz() == 72000);
    b.log.clear();
    CHECK(b.gpu.set_pstate(1) == 0 && b.model.gpc_khz() == 108000 && no_violations(b));
    CHECK(b.log.in_order({g(0x13701c, 0x80400000), g(0x13701c, 0x0), g(0x137250, 0x8000023c), g(0x137004, coeff(2, 90, 6)), g(0x137000, 0x1)}));
  }
  {
    // A reference without step constants, and a regulator that refuses.
    NvTegraGpuBoard b(Chip::Gk20a);
    b.resources.set_rate(b.node, "gpu", 26000000);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == E::kEinval);
    NvTegraGpuBoard v(Chip::Gk20a);
    v.resources.fail("supply_set_voltage", "vdd", RS::Failed);
    CHECK(v.gpu.initialize(v.config) && v.gpu.power_up() == 0 && v.gpu.clocks_init() == E::kEio && !v.model.running());
    CHECK(v.gpu.clocks_init() == 0);   // tried again
    v.resources.fail("supply_set_voltage", "vdd", RS::Failed);
    CHECK(v.gpu.set_pstate(5) == E::kEio && v.gpu.pstate() == 0 && v.model.gpc_khz() == 72000);   // raised first: the frequency did not move
  }
  {
    // A PLL the firmware left running at another setting is taken over with the slide rules.
    NvTegraGpuBoard b(Chip::Gk20a);
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0);
    b.model.poke(0x137004, coeff(2, 90, 6));
    b.model.poke(0x137000, 0x1 | 1u << 17);
    b.model.write(0x137000, 4, 0x1);   // (locks in the model)
    (void)b.model.read(0x137000, 4);
    (void)b.model.read(0x137000, 4);
    b.model.poke(0x137100, 0x1);
    b.log.clear();
    CHECK(b.gpu.clocks_init() == 0 && b.model.gpc_khz() == 72000 && no_violations(b));
    CHECK(!b.log.contains(g(0x137250, 0x8000023c)));   // same M and PL: slid from 90 to 60
  }
}

void test_gm20b_noise_aware() {
  NvTegraGpuBoard b(Chip::Gm20b);
  b.fuses.speedo = 2000;
  b.fuses.speedo_id = 1;
  b.model.poke(0x137018, 20u << 24);   // DFS_TESTOUT
  b.model.poke(0x021944, 0x0);
  b.model.poke(0x020160, 0x003f00ff);
  b.model.poke(0x137340, 0x1);
  CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0);
  b.log.clear();
  CHECK(b.gpu.clocks_init() == 0);
  const NvTegraGpuPstates& p = b.gpu.pstates();
  CHECK(p.noise_aware && p.count == 13 && p.vmin_microvolts == 840000 && p.safe_fmax_vmin_khz == 414720);
  // Init: IDDQ, 5 µs, GPC2CLK_OUT, bypass control, steps, gating words, 0x020160, voltage, DVFS init (measured), state 0.
  CHECK(b.log.in_order({g(0x137000, 0x0), "delay 5", g(0x137250, 0x8000003c), g(0x137340, 0x0), g(0x13700c, 0x04000000), g(0x137018, 0x14050000),
                        g(0x021944, 0x2), g(0x021948, 0x1), g(0x020160, 0xff), "supply_set_voltage gpu@57000000 vdd 840000 1200000",
                        g(0x137014, 0x20000000), g(0x137018, 0x14050038), g(0x137014, 0x60000000)}));
  CHECK(b.gpu.na_calibration().slope_uv == 10000 && b.gpu.na_calibration().offset_uv == 640000);
  // State 0: 76.8 MHz at M 1, N 36, PL 9; detection coefficient for 840 mV is 75; ext_cal (840000 - 640000) / 10000 = 20; sdm_din 0xf0.
  CHECK(b.model.gpc_khz() == 76800 && b.gpu.pll().m == 1 && b.gpu.pll().n == 36 && b.gpu.pll().pl == 9 && b.gpu.sdm_din() == 0xf0);
  CHECK((b.model.reg(0x137010) & 0x7fff) == 75 && (b.model.reg(0x132820) & 0x17f) == 20 && (b.model.reg(0x137014) & (1u << 25 | 1u << 16)) == (1u << 25 | 1u << 16));
  CHECK((b.model.reg(0x13700c) & 0xff) == 0xf0 && no_violations(b));
  CHECK(b.log.contains(g(0x137000, 0x5)));   // SYNC_MODE after ENABLE, no lock poll
  // Up to state 12 (998.4 MHz, 1.11 V): voltage first; slide down to N_lo 34, PL 9 -> 1 shares bit 0 (no intermediate), slide up to 52.
  b.log.clear();
  CHECK(b.gpu.set_pstate(12) == 0 && b.model.gpc_khz() == 998400 && b.gpu.microvolts() == 1110000 && no_violations(b));
  CHECK(b.log.in_order({"supply_set_voltage gpu@57000000 vdd 1110000 1200000", g(0x137004, coeff(1, 34, 9)), g(0x137004, coeff(1, 34, 1)),
                        g(0x137004, coeff(1, 52, 1))}));
  CHECK(!b.log.contains(g(0x137250, 0x8000023c)));   // never stopped
  // Down to state 6 (537.6 MHz at 859 mV): above safe_fmax_vmin and the voltage changes, so first the safe slide to 0.9 x 998.4 MHz (N 46); then
  // N_lo 34, PL 1 -> 2 through 3 (no shared bit), N 56; the voltage after.
  b.log.clear();
  CHECK(b.gpu.set_pstate(6) == 0 && b.model.gpc_khz() == 537600 && b.gpu.microvolts() == 859000 && no_violations(b));
  CHECK(b.log.in_order({g(0x137004, coeff(1, 46, 1)), g(0x137004, coeff(1, 34, 1)), g(0x137004, coeff(1, 34, 3)), g(0x137004, coeff(1, 34, 2)),
                        g(0x137004, coeff(1, 56, 2)), "supply_set_voltage gpu@57000000 vdd 859000 1200000"}));
  // Each ramp moved the SDM with it: SDM_DIN_NEW before, SDM_DIN after.
  CHECK(b.log.in_order({g(0x13701c, 0x400000), g(0x13700c, 0x0400f0f0)}));
  // From state 8 (691.2 MHz at M 1, N 36, PL 1) down to state 0: 0.9 x 691.2 MHz needs N 32 at PL 1, below N_lo 34, so PL goes to 2 (through 3)
  // and N to 64 first; then N_lo 34, PL 2 -> 9 through 3, N 36.
  CHECK(b.gpu.set_pstate(8) == 0 && b.model.gpc_khz() == 691200 && b.gpu.pll().n == 36 && b.gpu.pll().pl == 1);
  b.log.clear();
  CHECK(b.gpu.set_pstate(0) == 0 && b.model.gpc_khz() == 76800 && b.gpu.microvolts() == 840000 && no_violations(b));
  CHECK(b.log.in_order({g(0x137004, coeff(1, 36, 3)), g(0x137004, coeff(1, 36, 2)), g(0x137004, coeff(1, 64, 2)), g(0x137004, coeff(1, 34, 2)),
                        g(0x137004, coeff(1, 34, 3)), g(0x137004, coeff(1, 34, 9)), g(0x137004, coeff(1, 36, 9)),
                        "supply_set_voltage gpu@57000000 vdd 840000 1200000"}));
  b.gpu.clocks_fini();
  CHECK(!b.model.running() && (b.model.reg(0x137000) & 2) && no_violations(b));
  b.gpu.power_down();
  CHECK(b.resources.all_off());
}

void test_gm20b_calibration() {
  {
    // Fused calibration: no poll, the fuse's slope and offset.
    NvTegraGpuBoard b(Chip::Gm20b);
    b.fuses.speedo_id = 1;
    b.fuses.has_calib0 = true;
    b.fuses.calib0 = 1u << 30 | 10u << 24 | 0u << 14 | 640u << 4;
    b.model.cal_stuck = true;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == 0);
    CHECK(b.gpu.na_calibration().slope_uv == 10000 && b.gpu.na_calibration().offset_uv == 640000 && no_violations(b));
  }
  {
    // The measured calibration never finishes.
    NvTegraGpuBoard b(Chip::Gm20b);
    b.fuses.speedo_id = 1;
    b.model.cal_stuck = true;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == E::kEtimedout);
    CHECK(std::string(b.gpu.status()) == "gpu: GPCPLL DFS calibration did not finish: 10 us");
  }
  {
    // Speedo id 0: the GK20A calculation with GM20B limits, no DVFS words; a speedo id past the table is refused.
    NvTegraGpuBoard b(Chip::Gm20b);
    b.fuses.speedo = 1500;
    b.fuses.speedo_id = 0;
    CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == 0);
    CHECK(!b.gpu.pstates().noise_aware && b.gpu.pstates().count == 8 && b.model.gpc_khz() == 76800 && b.gpu.microvolts() == 950000);
    CHECK(!b.log.contains(g(0x137014, 0x20000000)) && b.model.reg(0x132820) == 0 && no_violations(b));
    CHECK(b.gpu.set_pstate(7) == 0 && b.model.gpc_khz() == 614400 && no_violations(b));
    NvTegraGpuBoard x(Chip::Gm20b);
    x.fuses.speedo_id = 5;
    CHECK(x.gpu.initialize(x.config) && x.gpu.power_up() == 0 && x.gpu.clocks_init() == E::kEinval);
  }
}

void test_gp10b_clock() {
  NvTegraGpuBoard b(Chip::Gp10b);
  b.config.fuses = nullptr;   // GP10B needs no speedo
  CHECK(b.gpu.initialize(b.config) && b.gpu.power_up() == 0 && b.gpu.clocks_init() == 0);
  CHECK(b.gpu.pstate() == 12 && b.log.contains("clock_set_rate gpu@57000000 gpu 1300500000"));
  CHECK(b.gpu.set_pstate(0) == 0 && b.resources.rate(b.node, "gpu") == 114750000);
  CHECK(!b.log.contains("supply_set_voltage gpu@57000000 vdd 0 1200000") && b.model.reg(0x137004) == 0);
  b.resources.fail("clock_set_rate", "gpu", RS::Unsupported);
  CHECK(b.gpu.set_pstate(3) == E::kEio && b.gpu.pstate() == 0);
  b.gpu.power_down();
  CHECK(b.resources.all_off() && no_violations(b));
}

void test_scaling() {
  NvTegraGpuBoard b(Chip::Gk20a);
  CHECK(b.gpu.initialize(b.config));
  CHECK(b.gpu.scaling_init() == E::kEperm && !b.gpu.sample_load() && b.gpu.scaling_step() == E::kEperm);
  CHECK(b.gpu.power_up() == 0);
  CHECK(b.gpu.sample_load().has_value() == false);
  b.model.poke(0x10a9ec, 1);
  b.log.clear();
  CHECK(b.gpu.scaling_init() == 0);
  CHECK(b.log.in_order({g(0x10a544, 0x200001), g(0x10a54c, 0x2), g(0x10a50c, 0x3), g(0x10a8a0, 0x7fffffff), g(0x10a9e8, 0x0), g(0x10a508, 0x80000000),
                        g(0x10a548, 0x80000000), g(0x10a9ec, 0x1)}));
  CHECK(b.model.reg(0x10a9ec) == 0);
  CHECK(b.gpu.scaling_step() == E::kEperm);   // no clocks yet
  CHECK(b.gpu.clocks_init() == 0);
  // 60 % busy: above the up threshold, the fastest state.
  b.model.set_count(0, 1000);
  b.model.set_count(4, 600);
  CHECK(b.gpu.scaling_step() == 0 && b.gpu.pstate() == 14 && b.model.gpc_khz() == 851200);
  CHECK(b.model.read(0x10a508, 4) == 0 && b.model.read(0x10a548, 4) == 0);   // both reset
  // 42 %: within the differential, stays.
  b.model.set_count(0, 1000);
  b.model.set_count(4, 420);
  CHECK(b.gpu.scaling_step() == 0 && b.gpu.pstate() == 14);
  // 20 %: 852000 x 200 / 425 = 400941 kHz -> the first state at or above it, 468 MHz (index 6).
  b.model.set_count(0, 1000);
  b.model.set_count(4, 200);
  CHECK(b.gpu.scaling_step() == 0 && b.gpu.pstate() == 6 && b.model.gpc_khz() == 467200);
  // Idle: the slowest state. An overflowed busy counter counts as 1000.
  b.model.set_count(0, 1000);
  b.model.set_count(4, 0);
  CHECK(b.gpu.scaling_step() == 0 && b.gpu.pstate() == 0);
  b.model.set_count(0, 0);
  b.model.set_count(4, 5);
  CHECK(*b.gpu.sample_load() == 1000);
  CHECK(no_violations(b));
  b.gpu.power_down();
  CHECK(!b.gpu.sample_load() && b.resources.all_off());
}

}  // namespace

int main() {
  test_initialize();
  test_power_gk20a();
  test_power_gm20b_gp10b();
  test_power_failures();
  test_gk20a_clocks();
  test_gk20a_failures();
  test_gm20b_noise_aware();
  test_gm20b_calibration();
  test_gp10b_clock();
  test_scaling();
  if (g_failed == 0) printf("NvTegraGpuTest: all checks passed\n");
  return g_failed == 0 ? 0 : 1;
}
