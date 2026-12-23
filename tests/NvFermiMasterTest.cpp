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

// The master-control sequences (NvFermiMaster) and the small unit interrupt handlers (NvFermiUnitInterrupts) against register models,
// with the exact writes of NVC0Fermi.md sections 4.2, 7.3, 7.4, 5.2, 15.1 and 14.6-14.10. PTIMER values are worked out by hand from the
// algorithm of 7.4 for each of the four crystals of 1.3.
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUnitInterrupts.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

void pmc() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x000000, 0x0c0000a1);
  CHECK(nvf_pmc_enable_all(bar0) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x000200, 0xffffffff}}));
  CHECK(bar0.read_count(0x000200) == 1);
  bar0.clear_log();
  nvf_pmc_reset(bar0, nvf_unit_enable_bit(NvFermiUnit::Pgraph));
  CHECK(bar0.wrote_exactly({{0x000200, 0xffffefff}, {0x000200, 0xffffffff}}));
  CHECK(bar0.read_count(0x000200) == 4);   // two masked updates, each followed by the read-back
  bar0.clear_log();
  nvf_pmc_enable(bar0, nvf_unit_enable_bit(NvFermiUnit::Ce1) | nvf_unit_enable_bit(NvFermiUnit::Ce0), false);
  CHECK(bar0.wrote_exactly({{0x000200, 0xffffff3f}}));
  bar0.clear_log();
  nvf_firmware_gate(bar0, false);
  nvf_firmware_gate(bar0, true);
  CHECK(bar0.wrote_exactly({{0x000260, 0}, {0x000260, 1}}));
  // The 15.1 and 14.1 bit tables.
  CHECK(nvf_unit_enable_bit(NvFermiUnit::Msppp) == 0x2 && nvf_unit_enable_bit(NvFermiUnit::Pfifo) == 0x100 &&
        nvf_unit_enable_bit(NvFermiUnit::Pmu) == 0x2000 && nvf_unit_enable_bit(NvFermiUnit::Msvld) == 0x8000 &&
        nvf_unit_enable_bit(NvFermiUnit::Mspdec) == 0x20000 && nvf_unit_enable_bit(NvFermiUnit::Ce0) == 0x40);
  CHECK(nvf_unit_interrupt_bit(NvFermiUnit::Msppp) == 0x1 && nvf_unit_interrupt_bit(NvFermiUnit::Ce0) == 0x20 &&
        nvf_unit_interrupt_bit(NvFermiUnit::Ce1) == 0x40 && nvf_unit_interrupt_bit(NvFermiUnit::Pmu) == 0x1000000 &&
        nvf_unit_interrupt_bit(NvFermiUnit::Pgraph) == 0x1000);
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_pmc_enable_all(dead) == NvFermiStatus::NoDevice);
}

void pbus_privring() {
  RegisterModel bar0("bar0", kBar0);
  nvf_pbus_init(bar0);
  CHECK(bar0.wrote_exactly({{0x001100, 0xffffffff}, {0x001140, 0x0000000e}}));

  // GF100-GF116 form.
  RegisterModel a("bar0", kBar0);
  a.poke(0x122310, 0xfffc0001);
  a.poke(0x122348, 0x00000002);
  nvf_privring_init(nvfermitest::chip(0xc4), a);
  CHECK(a.wrote_exactly({{0x122310, 0xfffc0800}, {0x12232c, 0x00100064}, {0x122330, 0x00100064}, {0x122334, 0x00100064},
                         {0x122348, 0x00000100}}));
  // GF117/GF119 form.
  for (uint16_t chipset : {0xd7, 0xd9}) {
    RegisterModel b("bar0", kBar0);
    b.poke(0x1223b0, 0x80000000);
    nvf_privring_init(nvfermitest::chip(chipset), b);
    CHECK(b.wrote_exactly({{0x122310, 0x00000800}, {0x122348, 0x00000100}, {0x1223b0, 0x80000fff}}));
  }
}

void ptimer() {
  struct Case {
    uint32_t crystal;
    uint32_t m1, n, d;
  };
  // Worked by hand from 7.4 (see the file comment).
  static const Case cases[] = {{27000, 2, 324, 125}, {25000, 2, 12, 5}, {13500, 4, 54, 25}, {14318, 4, 7159, 3125}};
  for (const Case& c : cases) {
    NvFermiTimerSetup s;
    CHECK(nvf_ptimer_compute(c.crystal, &s));
    CHECK(s.multiplier_minus_one == c.m1 && s.numerator == c.n && s.denominator == c.d);
    RegisterModel bar0("bar0", kBar0);
    CHECK(nvf_ptimer_init(bar0, c.crystal) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x009220, c.m1}, {0x009200, c.n}, {0x009210, c.d}}));
  }
  NvFermiTimerSetup s;
  CHECK(!nvf_ptimer_compute(0, &s));
  RegisterModel bar0("bar0", kBar0);
  CHECK(nvf_ptimer_init(bar0, 0) == NvFermiStatus::BadArgument);
  CHECK(bar0.write_count() == 0);
  // A large crystal goes through the 16-bit fitting of step 3.
  CHECK(nvf_ptimer_compute(4000000, &s) && s.numerator <= 0xffff && s.denominator <= 0xffff && s.multiplier_minus_one == 0);

  // Read: the high word changes between the first two reads, the second try agrees.
  RegisterModel t("bar0", kBar0);
  t.define(0x009410).script({0x00000001, 0x00000002, 0x00000002, 0x00000002});
  t.define(0x009400).script({0xffffffff, 0x00000010});
  uint64_t ns = 0;
  CHECK(nvf_ptimer_read(t, &ns) == NvFermiStatus::Ok);
  CHECK(ns == 0x0000000200000010ull);
  // A counter whose high word never agrees.
  RegisterModel spin("bar0", kBar0);
  uint32_t tick = 0;
  spin.define(0x009410).on_read([&](uint64_t) { return ++tick; });
  CHECK(nvf_ptimer_read(spin, &ns) == NvFermiStatus::Timeout);
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_ptimer_read(dead, &ns) == NvFermiStatus::NoDevice);
  // Alarm.
  RegisterModel al("bar0", kBar0);
  nvf_ptimer_arm_alarm(al, 0x123456789abcull);
  nvf_ptimer_disarm_alarm(al);
  CHECK(al.wrote_exactly({{0x009420, 0x56789abc}, {0x009140, 1}, {0x009140, 0}}));
  // Its interrupt.
  RegisterModel irq("bar0", kBar0);
  irq.define(0x009100).write_one_to_clear().reset_value(0x5);
  uint32_t other = 0;
  CHECK(nvf_ptimer_interrupt(irq, &other));
  CHECK(other == 0x4);
  CHECK(irq.wrote_exactly({{0x009100, 1}}));
  CHECK(irq.peek(0x009100) == 0x4);
  irq.clear_log();
  CHECK(!nvf_ptimer_interrupt(irq, &other));
  CHECK(irq.write_count() == 0);
}

void fuses() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x022400, 0x00000005);
  bar0.poke(0x021000, 0x00000010);
  bar0.poke(0x021100 + 0x1a8, 1);
  bar0.poke(0x021100 + 0x1cc, 0x1234);
  bar0.poke(0x021100 + 0x3a8, 0x5678);
  uint32_t value = 0;
  CHECK(nvf_fuse_read(bar0, 0x1a8, &value) == NvFermiStatus::Ok && value == 1);
  CHECK(bar0.wrote_exactly({{0x022400, 0x805}, {0x021000, 0x11}, {0x021000, 0x10}, {0x022400, 0x5}}));
  CHECK(bar0.read_count(0x021100 + 0x1a8) == 1);
  bool calibrated = false;
  CHECK(nvf_thermal_calibrated(bar0, &calibrated) == NvFermiStatus::Ok && calibrated);
  bar0.poke(0x021100 + 0x1a8, 2);
  CHECK(nvf_thermal_calibrated(bar0, &calibrated) == NvFermiStatus::Ok && !calibrated);
  uint32_t speedo = 0;
  CHECK(nvf_speedo(nvfermitest::chip(0xc0), bar0, &speedo) == NvFermiStatus::Ok && speedo == 0x1234);
  CHECK(nvf_speedo(nvfermitest::chip(0xd7), bar0, &speedo) == NvFermiStatus::Ok && speedo == 0x5678);
  bar0.clear_log();
  CHECK(nvf_fuse_read(bar0, 0x1a9, &value) == NvFermiStatus::BadArgument);
  CHECK(nvf_fuse_read(bar0, 0xf00, &value) == NvFermiStatus::BadArgument);
  CHECK(nvf_fuse_read(bar0, 0xfffffffc, &value) == NvFermiStatus::BadArgument);
  CHECK(bar0.write_count() == 0);
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_fuse_read(dead, 0, &value) == NvFermiStatus::NoDevice);

  // Engine fuses (7.2).
  bar0.poke(0x022500, 0x00000307);
  const NvFermiEngineFuses f = nvf_engine_fuses(bar0);
  CHECK(f.raw == 0x307 && f.display && f.mspdec_msppp && f.msvld && !f.msenc && f.ce0 && f.ce1);
  CHECK(nvf_usable_copy_engines(nvfermitest::chip(0xc0), f) == 0);
  bar0.poke(0x022500, 0x00000200);
  const NvFermiEngineFuses g = nvf_engine_fuses(bar0);
  CHECK(nvf_usable_copy_engines(nvfermitest::chip(0xc0), g) == kNvfCopyEngine0);
  CHECK(nvf_usable_copy_engines(nvfermitest::chip(0xc1), NvFermiEngineFuses{}) == kNvfCopyEngine0);   // GF108 has no CE1
  bar0.poke(0x022500, 0x00000008);
  CHECK(nvf_engine_fuses(bar0).msenc);
}

void pcie() {
  // Extended tags supported: set 0x080 bit 8; link at 5 GT/s: 0x02241c bit 7.
  RegisterModel a("bar0", kBar0);
  a.poke(0x088000 + 0x07c, 0x20);
  a.poke(0x088000 + 0x088, 0x00020000);
  nvf_pcie_init(a, true);
  CHECK(a.wrote_exactly({{0x088080, 0x100}, {0x02241c, 0x80}}));
  // Not supported: clear 0x60 of 0x41c; at 2.5 GT/s nothing else.
  RegisterModel b("bar0", kBar0);
  b.poke(0x088000 + 0x41c, 0xff);
  b.poke(0x088000 + 0x088, 0x00010000);
  nvf_pcie_init(b, true);
  CHECK(b.wrote_exactly({{0x08841c, 0x9f}}));
  CHECK(nvf_pcie_current_speed(b) == NvFermiLinkSpeed::Gen1);
  // Not a PCIe board: no extended-tag writes.
  RegisterModel c("bar0", kBar0);
  nvf_pcie_init(c, false);
  CHECK(c.write_count() == 0);
  CHECK(nvf_pcie_current_speed(c) == NvFermiLinkSpeed::Unknown);

  // Maximum speed and version.
  RegisterModel d("bar0", kBar0);
  d.poke(0x088460, 0x00002200);
  CHECK(nvf_pcie_max_speed(d) == NvFermiLinkSpeed::Gen2);
  d.poke(0x088460, 0x00003300);
  CHECK(nvf_pcie_max_speed(d) == NvFermiLinkSpeed::Gen1);
  d.poke(0x02241c, 0x1);
  CHECK(nvf_pcie_version(d) == 2);
  d.poke(0x02241c, 0x80);
  CHECK(nvf_pcie_version(d) == 1);

  // Change to 5 GT/s, then back to 2.5 GT/s.
  RegisterModel e("bar0", kBar0);
  e.poke(0x088460, 0x00002200);
  CHECK(nvf_pcie_set_speed(e, NvFermiLinkSpeed::Gen2) == NvFermiStatus::Ok);
  CHECK(e.wrote_exactly({{0x02241c, 0x80}, {0x088460, 0x2220}, {0x088460, 0x2221}}));
  e.clear_log();
  CHECK(nvf_pcie_set_speed(e, NvFermiLinkSpeed::Gen1) == NvFermiStatus::Ok);
  CHECK(e.wrote_exactly({{0x02241c, 0x00}, {0x088460, 0x2211}, {0x088460, 0x2211}}));
  e.clear_log();
  CHECK(nvf_pcie_set_speed(e, NvFermiLinkSpeed::Gen3) == NvFermiStatus::Unsupported);
  CHECK(nvf_pcie_set_speed(e, NvFermiLinkSpeed::Unknown) == NvFermiStatus::BadArgument);
  e.poke(0x088460, 0x00003300);
  CHECK(nvf_pcie_set_speed(e, NvFermiLinkSpeed::Gen2) == NvFermiStatus::Unsupported);
  CHECK(e.write_count() == 0);

  // MSI re-arm: one byte write of 0xff, at 0x704 or 0x068 by chip.
  RegisterModel m("bar0", kBar0);
  m.define(0x088704).width(1);
  m.define(0x088068).width(1);
  nvf_msi_rearm(nvfermitest::chip(0xc0), m);
  nvf_msi_rearm(nvfermitest::chip(0xce), m);
  nvf_msi_rearm(nvfermitest::chip(0xc1), m);
  nvf_msi_rearm(nvfermitest::chip(0xd9), m);
  CHECK(m.wrote_exactly({{0x088704, 0xff}, {0x088704, 0xff}, {0x088068, 0xff}, {0x088068, 0xff}}));
  CHECK(m.violations().empty());
}

void interrupt_masks() {
  const uint32_t base = 0x00000100 | 0x00001000 | 0x00100000 | 0x00200000 | 0x02000000 | 0x10000000 | 0x40000000;
  CHECK(nvf_pmc_handled_mask(nvfermitest::chip(0xc0), 3, true, false) == (base | 0x20 | 0x40 | 0x01000000 | 0x04000000));
  CHECK(nvf_pmc_handled_mask(nvfermitest::chip(0xc0), 1, false, true) == (base | 0x20 | 0x01000000 | 0x1 | 0x8000 | 0x20000));
  CHECK(nvf_pmc_handled_mask(nvfermitest::chip(0xd7), 3, true, false) == (base | 0x20 | 0x04000000));   // no PMU, no CE1
  // PTHERM, PBFB and PFFB never.
  for (uint16_t chipset : {0xc0, 0xc1, 0xd7, 0xd9}) {
    CHECK((nvf_pmc_handled_mask(nvfermitest::chip(chipset), 3, true, true) & (0x00040000 | 0x00002000 | 0x08000000)) == 0);
  }
}

void pbus_interrupt() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x001100, 0x16);
  bar0.poke(0x001140, 0x1e);
  bar0.poke(0x009084, 0x00123456 | 2);
  bar0.poke(0x009088, 0xcafe);
  NvFermiPbusReport r;
  CHECK(nvf_pbus_interrupt(bar0, &r));
  CHECK(r.status == 0x16 && r.mmio_fault && r.fault_causes == 0x6 && r.fault_address == 0x123454 && r.fault_write && r.fault_data == 0xcafe);
  CHECK(r.disabled == 0x10);
  CHECK(bar0.wrote_exactly({{0x009084, 0}, {0x001100, 0x6}, {0x001140, 0x0e}}));
  // Nothing enabled and pending.
  RegisterModel quiet("bar0", kBar0);
  quiet.poke(0x001100, 0x2);
  CHECK(!nvf_pbus_interrupt(quiet, &r));
  CHECK(quiet.write_count() == 0);
}

void privring_interrupt() {
  RegisterModel bar0("bar0", kBar0);
  drivertest::FakeDriverTime time;
  bar0.poke(0x121c58, (1u << 8) | (1u << 17));       // hub station 0, ROP station 1
  bar0.poke(0x121c5c, (1u << 2) | (1u << 5));        // GPC 2, GPC 5 (beyond the 4 present)
  bar0.poke(0x121c70, 2);
  bar0.poke(0x121c74, 4);
  bar0.poke(0x121c78, 4);
  bar0.poke(0x122120, 0x00400100);
  bar0.poke(0x122124, 0xdead);
  bar0.poke(0x122128, 0x5);
  bar0.poke(0x124120 + 0x400, 0x00410000);
  bar0.poke(0x128120 + 0x800, 0x00500000);
  bar0.poke(0x121c4c, 0x40);
  bar0.define(0x121c4c).self_clearing(0x3f);
  NvFermiPrivringReport r;
  CHECK(nvf_privring_interrupt(bar0, time, &r) == NvFermiStatus::Ok);
  CHECK(r.count == 3 && r.beyond_count == 1);
  CHECK(r.errors[0].station == NvFermiStation::Hub && r.errors[0].index == 0 && r.errors[0].address == 0x00400100 &&
        r.errors[0].data == 0xdead && r.errors[0].status == 5);
  CHECK(r.errors[1].station == NvFermiStation::Rop && r.errors[1].index == 1 && r.errors[1].address == 0x00410000);
  CHECK(r.errors[2].station == NvFermiStation::Gpc && r.errors[2].index == 2 && r.errors[2].address == 0x00500000);
  CHECK(bar0.wrote_exactly({{0x121c4c, 0x42}}));
  // The acknowledge never finishes.
  RegisterModel stuck("bar0", kBar0);
  drivertest::FakeDriverTime time2;
  stuck.poke(0x121c58, 1u << 8);
  stuck.poke(0x121c70, 1);
  CHECK(nvf_privring_interrupt(stuck, time2, &r) == NvFermiStatus::Timeout);
  CHECK(time2.total_delay_us() >= 2'000'000);
  // Nothing pending: no write, no wait.
  RegisterModel quiet("bar0", kBar0);
  CHECK(nvf_privring_interrupt(quiet, time2, &r) == NvFermiStatus::Ok && r.count == 0);
  CHECK(quiet.write_count() == 0);
  RegisterModel dead("bar0", kBar0);
  dead.set_dead(true);
  CHECK(nvf_privring_interrupt(dead, time2, &r) == NvFermiStatus::NoDevice);
}

void gpio_interrupt() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x00e054, 0x00030001);
  bar0.poke(0x00e050, 0x00010001);
  bar0.poke(0x00e074, 0x80000004);
  bar0.poke(0x00e070, 0xffffffff);
  bar0.poke(0x00e06c, 0x88);
  bar0.poke(0x00e068, 0x08);
  NvFermiGpioReport r;
  CHECK(nvf_gpio_interrupt(bar0, &r));
  CHECK(r.rising == ((1u << 0) | (1u << 18)));
  CHECK(r.falling == ((1u << 0) | (1u << 31)));
  CHECK(r.aux == 0x08);
  CHECK(bar0.wrote_exactly({{0x00e054, 0x00030001}, {0x00e074, 0x80000004}, {0x00e06c, 0x88}}));
  // Only disabled bits pending: acknowledged, reported as nothing.
  RegisterModel off("bar0", kBar0);
  off.poke(0x00e054, 0x4);
  CHECK(!nvf_gpio_interrupt(off, &r));
  CHECK(off.wrote_exactly({{0x00e054, 0x4}}));
}

void ltc_interrupt() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x00017c, 0x5);              // LTC 0 and 2
  bar0.poke(0x17e8dc, 0x20000000);       // 2 slices per LTC
  bar0.poke(0x141020, 0x0101);
  bar0.poke(0x141420, 0);
  bar0.poke(0x145020, 0x00010000);
  bar0.poke(0x145420, 0x2000);
  NvFermiLtcReport r;
  CHECK(nvf_ltc_interrupt(bar0, &r));
  CHECK(r.ltc_mask == 5 && r.count == 2 && r.dropped == 0);
  CHECK(r.errors[0].ltc == 0 && r.errors[0].slice == 0 && r.errors[0].reasons == 0x0101);
  CHECK(r.errors[1].ltc == 2 && r.errors[1].slice == 1 && r.errors[1].reasons == 0x2000);
  CHECK(r.all_reasons == 0x2101);
  CHECK(bar0.wrote_exactly({{0x141020, 0x0101}, {0x141420, 0}, {0x145020, 0x00010000}, {0x145420, 0x2000}}));
  CHECK(nvf_ltc_reason_name(0)[0] == 'I' && nvf_ltc_reason_name(13)[0] == 'B' && nvf_ltc_reason_name(7)[0] == 0 &&
        nvf_ltc_reason_name(99)[0] == 0);
  RegisterModel quiet("bar0", kBar0);
  CHECK(!nvf_ltc_interrupt(quiet, &r));
  CHECK(quiet.write_count() == 0);
  // More errors than the report holds: 32 LTCs x 15 slices, all failing.
  RegisterModel many("bar0", kBar0);
  many.poke(0x00017c, 0xffffffff);
  many.poke(0x17e8dc, 0xf0000000);
  for (uint32_t c = 0; c < 32; ++c) {
    for (uint32_t s = 0; s < 15; ++s) many.poke(0x141020 + c * 0x2000 + s * 0x400, 1);
  }
  CHECK(nvf_ltc_interrupt(many, &r));
  CHECK(r.count == kNvfLtcMaxRecords && r.dropped == 32 * 15 - kNvfLtcMaxRecords);
  CHECK(many.write_count() == 32 * 15);
}

}  // namespace

int main() {
  pmc();
  pbus_privring();
  ptimer();
  fuses();
  pcie();
  interrupt_masks();
  pbus_interrupt();
  privring_interrupt();
  gpio_interrupt();
  ltc_interrupt();
  return nvfermitest::report("NvFermiMasterTest");
}
