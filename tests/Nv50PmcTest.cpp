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

// PMC, PBUS and GPIO against docs/Hardware/Nvidia/NV50Tesla.md 5.1, 5.2, 7.1, 7.3, 14.1 and 14.5: the init writes, engine resets in the
// documented order, the INTR_0 decode of every chip generation (shared bits, absent engines, the FB fault mask), disarm and re-arm with
// and without MSI, the PBUS handler (MMIO fault, thermal alarm through the callback before the acknowledge, unknown bits masked), and
// the GPIO interrupt with its two registers on G94+.
#include <string>
#include <vector>
#include "FakeNv50Check.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"

using namespace hardware::nv_nv50;
using drivertest::RegisterModel;
using U = Nv50IntrUnit;
using E = Nv50Engine;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

Nv50IntrUnits units(std::initializer_list<U> list) {
  Nv50IntrUnits u = 0;
  for (U x : list) u |= nv50_intr_bit(x);
  return u;
}

void init_and_reset() {
  RegisterModel bar0("bar0", kBar0);
  nv50_pmc_init(bar0);
  CHECK(bar0.wrote_exactly({{kPmcEnable, 0xffffffff}, {kPmcIntrEn, 0}, {kPbusIntr, 0xffffffff}, {kPbusIntrEn, 0x00010008}}));

  const Nv50Chip g84 = nv50test::chip(0x84), g80 = nv50test::chip(0x50), gt215 = nv50test::chip(0xa3);
  bar0.clear_log();
  CHECK(nv50_engine_reset(g84, bar0, E::Pgraph));
  CHECK(bar0.wrote_exactly({{kPmcEnable, 0xffdfefff}, {kPmcEnable, 0xffffffff}}));
  const auto a = bar0.accesses();
  CHECK(!a.empty() && !a.back().write && a.back().offset == kPmcEnable);   // read back after the reset
  bar0.clear_log();
  CHECK(nv50_engine_reset(g80, bar0, E::Pgraph) && bar0.wrote_exactly({{kPmcEnable, 0xffffefff}, {kPmcEnable, 0xffffffff}}));
  bar0.clear_log();
  CHECK(!nv50_engine_reset(g80, bar0, E::Pvp) && !nv50_engine_reset(gt215, bar0, E::Sec) && !nv50_engine_reset(gt215, bar0, E::Pmu));
  CHECK(bar0.write_count() == 0);
  CHECK(nv50_engine_enable(gt215, bar0, E::Ce0, false) && bar0.peek(kPmcEnable) == (0xffffffffu & ~0x00802000u));
  CHECK(nv50_engine_enable(gt215, bar0, E::Ce0, true) && bar0.peek(kPmcEnable) == 0xffffffff);
  CHECK(!nv50_engine_enable(gt215, bar0, E::Display, true));
  CHECK(bar0.violations().empty());
}

void decode() {
  const Nv50Chip g80 = nv50test::chip(0x50), g84 = nv50test::chip(0x84), g98 = nv50test::chip(0x98), gt215 = nv50test::chip(0xa3),
                 gt218 = nv50test::chip(0xa8);
  // G80: PMPEG, PFIFO and PGRAPH are the VM clients.
  Nv50IntrDecode d = nv50_intr_decode(g80, g80.engines, 0x00001100);
  CHECK(d.units == units({U::Pfifo, U::Pgraph, U::FbFault}) && d.unclaimed == 0);
  d = nv50_intr_decode(g80, g80.engines, 0x00100000);
  CHECK(d.units == units({U::Timer}) && d.unclaimed == 0);
  // G80 has no VP: bit 17 is nobody's, but it is still in no FB mask either.
  d = nv50_intr_decode(g80, g80.engines, 0x00020000);
  CHECK(d.units == 0 && d.unclaimed == 0x00020000);
  // G84: bits 14, 15, 17 are PCRYPT, PBSP, PVP and VM clients.
  d = nv50_intr_decode(g84, g84.engines, 0x0002c000);
  CHECK(d.units == units({U::Pcrypt, U::Pbsp, U::Pvp, U::FbFault}) && d.unclaimed == 0);
  d = nv50_intr_decode(g84, g84.engines, 0x14200001);
  CHECK(d.units == units({U::Pmpeg, U::Gpio, U::Display, U::Bus, U::FbFault}) && d.unclaimed == 0);
  // G98: the same bits name the falcon engines.
  d = nv50_intr_decode(g98, g98.engines, 0x0002c001);
  CHECK(d.units == units({U::Msppp, U::Sec, U::Msvld, U::Mspdec, U::FbFault}) && d.unclaimed == 0);
  // GT215: bit 0 calls both PMPEG and MSPPP; PMU, PTHERM and CE0 bits; the FB mask includes bit 22.
  d = nv50_intr_decode(gt215, gt215.engines, 0x004c0001);
  CHECK(d.units == units({U::Pmpeg, U::Msppp, U::Pmu, U::Therm, U::Ce0, U::FbFault}) && d.unclaimed == 0);
  // GT218 has no PMPEG and no PSEC: bit 14 (and the unknown GT215 bits 9, 11, 13, 16, 27, and 4, 29) stay unclaimed.
  d = nv50_intr_decode(gt218, gt218.engines, 0x28016a11);
  CHECK(d.units == units({U::Msppp, U::FbFault}) && d.unclaimed == 0x28016a10);
  // Software interrupt bit 31.
  d = nv50_intr_decode(gt218, gt218.engines, 0x80000000);
  CHECK(d.units == units({U::Software}) && d.unclaimed == 0);
  // An engine fused off is not called.
  const Nv50EngineSet without_ce = gt218.engines & ~nv50_engine_bit(E::Ce0);
  d = nv50_intr_decode(gt218, without_ce, 0x00400000);
  CHECK(d.units == units({U::FbFault}) && d.unclaimed == 0x00400000);
  // Pre-GT215 chips have no PMU, PTHERM or CE bits.
  d = nv50_intr_decode(g84, g84.engines, 0x004c0000);
  CHECK(d.units == 0 && d.unclaimed == 0x004c0000);
}

void arm() {
  const Nv50Chip g94 = nv50test::chip(0x94), g84 = nv50test::chip(0x84);
  RegisterModel bar0("bar0", kBar0);
  bar0.define(kPmcIntr).reset_value(0x00001000).read_only();
  bar0.define(kPciMirror + 0x68).width(1);
  CHECK(nv50_intr_disarm(bar0) == 0x00001000);
  const auto a = bar0.accesses();
  CHECK(a.size() == 3 && a[0].write && a[0].offset == kPmcIntrEn && a[0].value == 0 && !a[1].write && a[1].offset == kPmcIntrEn &&
        !a[2].write && a[2].offset == kPmcIntr);
  bar0.clear_log();
  CHECK(nv50_intr_rearm(g94, bar0, false) && bar0.wrote_exactly({{kPmcIntrEn, 1}}));
  bar0.clear_log();
  CHECK(nv50_intr_rearm(g94, bar0, true) && bar0.wrote_exactly({{kPmcIntrEn, 1}, {kPciMirror + 0x68, 0xff}}));
  bar0.clear_log();
  CHECK(!nv50_intr_rearm(g84, bar0, true) && bar0.wrote_exactly({{kPmcIntrEn, 1}}));   // the caller re-arms through config space
  CHECK(bar0.violations().empty());
}

struct ThermalProbe final : INv50ThermalAlarm {
  RegisterModel* bar0 = nullptr;
  uint64_t writes_seen = 0;
  int calls = 0;
  void thermal_alarm() override {
    ++calls;
    writes_seen = bar0->write_count();
  }
};

void pbus() {
  RegisterModel bar0("bar0", kBar0);
  bar0.define(kPbusIntr).write_one_to_clear().reset_value(0);
  bar0.define(kPbusIntrEn).reset_value(kPbusIntrEnInit);
  bar0.define(kPbusMmioFaultAddr).reset_value(0x00123456 | 2).read_only();
  bar0.define(kPbusMmioFaultData).reset_value(0xcafe).read_only();
  Nv50PbusReport r;
  CHECK(!nv50_pbus_intr(bar0, nullptr, &r) && r.status == 0 && bar0.write_count() == 0);
  // MMIO fault.
  bar0.poke(kPbusIntr, kPbusIntrMmioFault);
  CHECK(nv50_pbus_intr(bar0, nullptr, &r));
  CHECK(r.mmio_fault && r.fault_address == 0x00123454 && r.fault_write && r.fault_data == 0xcafe && !r.thermal && r.disabled == 0);
  CHECK(bar0.wrote_exactly({{kPbusIntr, kPbusIntrMmioFault}}) && bar0.peek(kPbusIntr) == 0);
  // Thermal alarm: the PTHERM handler runs before PBUS acknowledges.
  ThermalProbe probe;
  probe.bar0 = &bar0;
  bar0.clear_log();
  bar0.poke(kPbusIntr, kPbusIntrTherm);
  CHECK(nv50_pbus_intr(bar0, &probe, &r) && r.thermal && probe.calls == 1 && probe.writes_seen == 0);
  CHECK(bar0.wrote_exactly({{kPbusIntr, kPbusIntrTherm}}));
  // Without a thermal handler it is still acknowledged.
  bar0.clear_log();
  bar0.poke(kPbusIntr, kPbusIntrTherm);
  CHECK(nv50_pbus_intr(bar0, nullptr, &r) && bar0.wrote_exactly({{kPbusIntr, kPbusIntrTherm}}));
  // Unknown bits (USER0 enabled by someone): masked off in 0x1140, not acknowledged.
  bar0.clear_log();
  bar0.poke(kPbusIntrEn, kPbusIntrEnInit | kPbusIntrUser0);
  bar0.poke(kPbusIntr, kPbusIntrUser0 | kPbusIntrMmioFault);
  CHECK(nv50_pbus_intr(bar0, nullptr, &r) && r.disabled == kPbusIntrUser0 && r.mmio_fault);
  CHECK(bar0.wrote_exactly({{kPbusIntr, kPbusIntrMmioFault}, {kPbusIntrEn, kPbusIntrEnInit}}));
  // Pending but disabled bits are not ours.
  bar0.clear_log();
  bar0.poke(kPbusIntr, 1u << 1);
  CHECK(!nv50_pbus_intr(bar0, nullptr, &r) && bar0.write_count() == 0);
  CHECK(bar0.violations().empty());
}

void gpio() {
  const Nv50Chip g84 = nv50test::chip(0x84), g94 = nv50test::chip(0x94);
  RegisterModel bar0("bar0", kBar0);
  bar0.define(kGpioIntr0).write_one_to_clear();
  bar0.define(kGpioIntr1).write_one_to_clear();
  Nv50GpioEvents e;
  CHECK(!nv50_gpio_intr(g94, bar0, &e) && bar0.write_count() == 0);
  CHECK(nv50_gpio_intr_enable(g94, bar0, 3, true) && bar0.peek(kGpioIntrEn0) == 0x00080008);
  CHECK(nv50_gpio_intr_enable(g94, bar0, 20, true) && bar0.peek(kGpioIntrEn1) == 0x00100010);
  CHECK(!nv50_gpio_intr_enable(g84, bar0, 20, true) && !nv50_gpio_intr_enable(g94, bar0, 32, true));
  bar0.poke(kGpioIntr0, 0x00080008 | 0x00000001);   // line 3 both edges, line 0 (not enabled)
  bar0.poke(kGpioIntr1, 0x00100000);                // line 20 low
  bar0.clear_log();
  CHECK(nv50_gpio_intr(g94, bar0, &e));
  CHECK(e.rising == (1u << 3) && e.falling == ((1u << 3) | (1u << 20)));
  CHECK(bar0.wrote_exactly({{kGpioIntr0, 0x00080008}, {kGpioIntr1, 0x00100000}}));
  CHECK(bar0.peek(kGpioIntr0) == 1 && bar0.peek(kGpioIntr1) == 0);
  // G84 has 16 lines: the second register is never read.
  bar0.poke(kGpioIntr1, 0x00100010);
  bar0.clear_log();
  CHECK(!nv50_gpio_intr(g84, bar0, &e) && bar0.read_count(kGpioIntr1) == 0);
  CHECK(nv50_gpio_intr_enable(g94, bar0, 3, false) && bar0.peek(kGpioIntrEn0) == 0);
  CHECK(bar0.violations().empty());
}

}  // namespace

int main() {
  init_and_reset();
  decode();
  arm();
  pbus();
  gpio();
  return nv50test::report("Nv50PmcTest");
}
