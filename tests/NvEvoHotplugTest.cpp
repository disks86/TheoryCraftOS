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

// Hot plug and backlight of the NvEvo unit (DisplayEvo.md 12.13.2, 12.12): connectors watched through their HPD GPIO (edges enabled,
// events turned into connector changes with the line's state, a line shared by two connectors, a connector without hot plug), the
// IRQ_HPD status read over the AUX channel model, and the backlight register forms of NV40, NV50 and GT215+ with their rounding, the
// zero divider, out-of-range levels, GSP-RM and a dead device; the eDP AUX backlight capability.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoAux.hpp"
#include "FakeNvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHotplug.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using namespace nvevotest;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

void hotplug() {
  RegisterModel bar("bar0", 0x1000000);
  bar.define(0xdc00).write_one_to_clear();
  const NvEvoChip c = chip(0xe4);
  NvEvoGpio gpio(bar, c);
  FakeNvEvoBios bios;
  bios.gpio(6, gpio_function::kHpd0, 0x2, 0x3);    // HPD 0 on line 6, asserted when high
  bios.gpio(11, gpio_function::kHpd2, 0x2, 0x2);   // HPD 2 on line 11, asserted when low
  NvEvoHotplug hp(gpio, bios);
  CHECK(hp.watch(0, 0) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xdc08) == 0x00400040u);         // both edges of line 6
  CHECK(hp.watch(3, 2) == NvEvoStatus::Ok);
  CHECK(bar.peek(0xdc08) == 0x08400840u);
  CHECK(hp.watch(1, 1) == NvEvoStatus::NotFound);   // HPD 1 has no line: poll that connector
  CHECK(hp.watch(2, 7) == NvEvoStatus::BadArgument);
  CHECK(hp.watch(16, 0) == NvEvoStatus::BadArgument);
  CHECK(hp.watch(5, 0) == NvEvoStatus::Ok);         // a second connector on HPD 0's line
  // Line 6 went high (connector 0 and 5 plugged), line 11 went high (connector 3 unplugged: active low).
  bar.poke(0xd610 + 6 * 4, 0x4000u);
  bar.poke(0xd610 + 11 * 4, 0x4000u);
  NvEvoGpioEvents ev;
  ev.rising = (1u << 6) | (1u << 11);
  uint32_t changed = 0, present = 0;
  CHECK(hp.decode(ev, changed, present) == NvEvoStatus::Ok);
  CHECK(changed == ((1u << 0) | (1u << 3) | (1u << 5)) && present == ((1u << 0) | (1u << 5)));
  bool on = false;
  CHECK(hp.connected(3, on) == NvEvoStatus::Ok && !on);
  CHECK(hp.connected(1, on) == NvEvoStatus::BadArgument);
  // An edge on a line nobody watches changes nothing.
  ev = {};
  ev.falling = 1u << 2;
  CHECK(hp.decode(ev, changed, present) == NvEvoStatus::Ok && changed == 0);
  // Unwatching connector 0 keeps line 6 enabled for connector 5; unwatching 5 too disables it.
  CHECK(hp.unwatch(0) == NvEvoStatus::Ok && bar.peek(0xdc08) == 0x08400840u);
  CHECK(hp.unwatch(5) == NvEvoStatus::Ok && bar.peek(0xdc08) == 0x08000800u);
  CHECK(hp.unwatch(5) == NvEvoStatus::Ok);
  // A dead device while decoding.
  ev.rising = 1u << 11;
  bar.set_dead(true);
  CHECK(hp.decode(ev, changed, present) == NvEvoStatus::DeviceLost);
}

void dp_irq() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  FakeNvEvoAux model(bar, 0xd930, true);
  const uint8_t status[6] = {0x41, 0x02, 0x77, 0x07, 0x81, 0x03};
  for (int i = 0; i < 6; ++i) model.dpcd_[0x200 + i] = status[i];
  NvEvoAux aux(bar, time, chip(0x120), 0);
  NvEvoDpIrqStatus s;
  CHECK(nv_evo_dp_irq_hpd(aux, s));
  CHECK(s.sink_count == 0x41 && s.service_irq == 0x02 && s.lane01 == 0x77 && s.lane23 == 0x07 && s.align == 0x81 && s.sink_status == 0x03);
  CHECK(model.log_.size() == 1 && model.log_[0].address == 0x200 && model.log_[0].length == 6);
  CHECK(model.dpcd_[0x201] == 0x02);   // nothing written back
  // eDP AUX backlight: 0x701 bit 1 and 0x702 bit 2.
  bool supported = false;
  model.dpcd_[0x701] = 0x02;
  model.dpcd_[0x702] = 0x04;
  CHECK(nv_evo_edp_aux_backlight(aux, supported) && supported);
  model.dpcd_[0x702] = 0x02;
  CHECK(nv_evo_edp_aux_backlight(aux, supported) && !supported);
  model.set_sink(false);
  CHECK(!nv_evo_dp_irq_hpd(aux, s));
  CHECK(!nv_evo_edp_aux_backlight(aux, supported) && !supported);
}

void backlight() {
  // NV40: PMC 0x15f0 bits 20:16, 0 to 31.
  {
    RegisterModel bar("bar0", 0x1000000);
    NvEvoBacklight bl(bar, chip(0x44));
    CHECK(bl.kind() == NvEvoBacklightKind::Nv40Pmc && bl.max_level() == 31);
    bool present = true;
    CHECK(bl.probe(present) == NvEvoStatus::Ok && !present);   // the field reads 0: no control here
    bar.poke(0x15f0, 0xa0150003u);
    CHECK(bl.probe(present) == NvEvoStatus::Ok && present);
    uint32_t level = 0;
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 0x15);
    CHECK(bl.set(31) == NvEvoStatus::Ok && bar.peek(0x15f0) == 0xa01f0003u);
    CHECK(bl.set(32) == NvEvoStatus::BadArgument && bar.peek(0x15f0) == 0xa01f0003u);
    CHECK(NvEvoBacklight(bar, chip(0x20)).kind() == NvEvoBacklightKind::None);
    CHECK(NvEvoBacklight(bar, chip(0x20)).set(1) == NvEvoStatus::Unsupported);
  }
  // NV50 to GT200: SOR 0x61c084 + i * 0x800, 0x80000000 | level * 1025 / 100, read (v * 100 + 512) / 1025.
  {
    RegisterModel bar("bar0", 0x1000000);
    NvEvoBacklight bl(bar, chip(0x94), 1);
    CHECK(bl.kind() == NvEvoBacklightKind::Nv50Sor);
    CHECK(bl.set(50) == NvEvoStatus::Ok && bar.peek(0x61c884) == (0x80000000u | 512u));
    uint32_t level = 0;
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 50);
    CHECK(bl.set(100) == NvEvoStatus::Ok && bar.peek(0x61c884) == (0x80000000u | 1025u));
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 100);
    CHECK(bl.set(101) == NvEvoStatus::BadArgument);
    CHECK(NvEvoBacklight(bar, chip(0xaa)).kind() == NvEvoBacklightKind::Nv50Sor);   // MCP77
    NvEvoBacklight past(bar, chip(0x94), 8);
    CHECK(past.set(1) == NvEvoStatus::BadArgument);
  }
  // GT215+: divider 0x61c080, control 0x61c084: 0xc0000000 | level * div / 100.
  {
    RegisterModel bar("bar0", 0x1000000);
    NvEvoBacklight bl(bar, chip(0xa3), 0);
    CHECK(bl.kind() == NvEvoBacklightKind::Gt215Sor);
    uint32_t level = 0;
    CHECK(bl.set(40) == NvEvoStatus::Unsupported && bar.writes_to(0x61c084).empty());   // divider 0: nothing written
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 100);
    bar.poke(0x61c080, 1000);
    CHECK(bl.set(40) == NvEvoStatus::Ok && bar.peek(0x61c084) == (0xc0000000u | 400u));
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 40);
    bar.poke(0x61c084, 0xc0000000u | 333u);
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 33);
    bar.poke(0x61c084, 0xc0000000u | 1001u);   // above the divider
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 100);
    bar.poke(0x61c080, 0x00ffffffu);
    bar.poke(0x61c084, 0x00ffffffu);
    CHECK(bl.get(level) == NvEvoStatus::Ok && level == 100);
    CHECK(bl.set(100) == NvEvoStatus::Ok && bar.peek(0x61c084) == 0xc0ffffffu);
    CHECK(NvEvoBacklight(bar, chip(0xaf)).kind() == NvEvoBacklightKind::Gt215Sor);    // MCP89
    CHECK(NvEvoBacklight(bar, chip(0x172)).kind() == NvEvoBacklightKind::Gt215Sor);
    RegisterModel quiet("bar0", 0x1000000);
    NvEvoBacklight gsp(quiet, chip(0x172), 0, true);
    CHECK(gsp.set(10) == NvEvoStatus::GspOwned && gsp.get(level) == NvEvoStatus::GspOwned && quiet.writes().empty());
    NvEvoBacklight host(quiet, chip(0xe4), 0, true);   // GSP-RM does not exist before TU102: the flag is ignored
    CHECK(host.set(10) == NvEvoStatus::Unsupported);   // (its divider reads 0)
    bar.set_dead(true);
    CHECK(bl.get(level) == NvEvoStatus::DeviceLost && bl.set(5) == NvEvoStatus::DeviceLost);
  }
}

}  // namespace

int main() {
  hotplug();
  dp_irq();
  backlight();
  if (g_failed) {
    printf("NvEvoHotplugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoHotplugTest: all passed\n");
  return 0;
}
