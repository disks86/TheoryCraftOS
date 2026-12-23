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

// The PMC interrupt tree (NvFermiPmcInterrupt, NVC0Fermi.md 14.1 and 4.2) and the DEVINIT pieces built on NvVbios (NvFermiDevinit,
// 7.2 and 15.3) against register models. The VPLL coefficients for 148.5 MHz from a 27 MHz reference were worked out by hand from 15.3
// step 5.
#include <vector>
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUnitInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

struct Recorder final : INvFermiUnitInterruptHandler {
  RegisterModel* bar0 = nullptr;
  std::vector<uint32_t> bits;
  void on_unit_interrupt(uint32_t bit) override {
    bits.push_back(bit);
    // The unit's handler clears its own status; the PMC bit follows (level).
    bar0->poke_bits(0x000100, 0, 1u << bit);
  }
};

void pmc_tree() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  const uint32_t handled = nvf_pmc_handled_mask(gf100, gf100.copy_engines, true, true);
  RegisterModel bar0("bar0", kBar0);
  nvf_pmc_interrupt_arm(bar0, handled);
  CHECK(bar0.wrote_exactly({{0x000640, handled}, {0x000644, 0}, {0x000140, 1}, {0x000144, 1}}));

  // PRIVRING (30), PBUS (28) and PFIFO (8) pending; PTHERM (18) is never armed.
  bar0.clear_log();
  bar0.poke(0x000100, (1u << 30) | (1u << 28) | (1u << 8) | (1u << 18));
  bar0.poke(0x000640, handled);
  Recorder rec;
  rec.bar0 = &bar0;
  const NvFermiPmcInterrupt r = nvf_pmc_interrupt(gf100, bar0, handled, true, rec);
  CHECK((handled & (1u << 18)) == 0);
  CHECK(!r.device_lost && r.stall == ((1u << 30) | (1u << 28) | (1u << 8) | (1u << 18)) && r.nonstall == 0);
  CHECK(rec.bits.size() == 3 && rec.bits[0] == 8 && rec.bits[1] == 28 && rec.bits[2] == 30);
  CHECK(r.dispatched == ((1u << 30) | (1u << 28) | (1u << 8)) && r.masked == (1u << 18));
  // Disarm with the read-back, then the masking of PTHERM, the re-arm and the MSI re-arm of GF100 (mirror 0x704).
  CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}, {0x000640, handled & ~(1u << 18)}, {0x000140, 1}, {0x000144, 1},
                            {0x088704, 0xff}}));
  CHECK(bar0.read_count(0x000140) == 1 && bar0.read_count(0x000104) == 1);

  // Nothing pending (a shared line): only the disarm and re-arm; no MSI re-arm without MSI.
  bar0.clear_log();
  bar0.poke(0x000100, 0);
  rec.bits.clear();
  const NvFermiPmcInterrupt idle = nvf_pmc_interrupt(gf100, bar0, handled, false, rec);
  CHECK(idle.dispatched == 0 && idle.masked == 0 && rec.bits.empty());
  CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}, {0x000140, 1}, {0x000144, 1}}));

  // GF108 re-arms MSI at mirror 0x068.
  const NvFermiChip gf108 = nvfermitest::chip(0xc1);
  RegisterModel b2("bar0", kBar0);
  b2.poke(0x000100, 1u << 20);
  Recorder rec2;
  rec2.bar0 = &b2;
  const NvFermiPmcInterrupt t = nvf_pmc_interrupt(gf108, b2, nvf_pmc_handled_mask(gf108, gf108.copy_engines, true, true), true, rec2);
  CHECK(t.dispatched == (1u << 20) && rec2.bits.size() == 1 && rec2.bits[0] == 20);
  CHECK(b2.writes_to(0x088068).size() == 1 && b2.writes_to(0x088704).empty());

  // A dead device: the trees stay disarmed, nothing is dispatched.
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  Recorder rec3;
  rec3.bar0 = &dead;
  const NvFermiPmcInterrupt d = nvf_pmc_interrupt(gf100, dead, handled, true, rec3);
  CHECK(d.device_lost && rec3.bits.empty() && d.dispatched == 0);

  bar0.clear_log();
  nvf_pmc_interrupt_disarm(bar0);
  CHECK(bar0.wrote_exactly({{0x000140, 0}, {0x000144, 0}}) && bar0.read_count(0x000140) == 1);
}

uint32_t crtc_data_port(RegisterModel& bar0, uint16_t chipset) {
  hardware::nv_vbios::NvVbiosVga vga(bar0, chipset);
  uint32_t address = 0;
  CHECK(vga.port_address(0x3d5, 0, &address));
  return address;
}

void post_check() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  bool needs = false;
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x000000, 0x0c0000a1);
    bar0.poke(0x02240c, 0x2);
    CHECK(nvf_needs_post(chip, bar0, &needs) == NvFermiStatus::Ok && !needs);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x000000, 0x0c0000a1);
    CHECK(nvf_needs_post(chip, bar0, &needs) == NvFermiStatus::Ok && needs);   // bit clear, no VGA mode
    bar0.poke(crtc_data_port(bar0, 0xc0), 0x5f);                                // a VGA BIOS set CR00/CR1A
    CHECK(nvf_needs_post(chip, bar0, &needs) == NvFermiStatus::Ok && !needs);
    bar0.poke(0x022500, 0x1);                                                   // display fused off: the CRTC test does not count
    CHECK(nvf_needs_post(chip, bar0, &needs) == NvFermiStatus::Ok && needs);
  }
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_needs_post(chip, dead, &needs) == NvFermiStatus::NoDevice);
}

void vpll() {
  hardware::nv_vbios::NvVbiosPllLimits limits;
  limits.reg = 0x614100;
  limits.ref_khz = 27000;
  limits.vco1_max = 1600000;
  limits.vco1_in_min = 13500;
  limits.vco1_in_max = 27000;
  limits.n1_min = 8;
  limits.n1_max = 255;
  limits.m1_min = 1;
  limits.m1_max = 255;
  limits.p_min = 1;
  limits.p_max = 63;
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x61410c, 0x00000001);
  hardware::nv_vbios::NvVbiosPllCoefficients c;
  CHECK(nvf_vpll_set(bar0, limits, 148500, &c) == NvFermiStatus::Ok);
  // P = 1600000 / 148500 = 10; M from 2: t = 2970000, N = 110 with no remainder, below r/2 so N = 109 and the remainder is r:
  // fN = ((27000 << 13) + 13500) / 27000 - 4096 = 4096.
  CHECK(c.p == 10 && c.m1 == 2 && c.n1 == 109 && c.fn == 0x1000 && c.khz == 148500);
  CHECK(bar0.wrote_exactly({{0x61410c, 0x101}, {0x614104, 0x000a6d02u}, {0x614110, 0x10000000u}}));

  // A clock no N reaches within the limits, and a register that is not a VPLL: nothing written.
  bar0.clear_log();
  limits.n1_max = 20;
  CHECK(nvf_vpll_set(bar0, limits, 148500, &c) == NvFermiStatus::BadArgument);
  limits.n1_max = 255;
  limits.reg = 0x137000;
  CHECK(nvf_vpll_set(bar0, limits, 148500, &c) == NvFermiStatus::BadArgument);
  CHECK(nvf_vpll_set(bar0, limits, 0, &c) == NvFermiStatus::BadArgument);
  CHECK(bar0.writes().empty());
}

}  // namespace

int main() {
  pmc_tree();
  post_check();
  vpll();
  return nvfermitest::report("NvFermiBringupTest");
}
