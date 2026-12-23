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

// NvFermiDisplay: NvEvo's description of each of the nine chips checked against table 12 (style, family, all six classes), the display
// fuse, the masks of both styles read through NvEvo, a display without heads or outputs, and a dead bus.
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplay.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;
namespace evo = hardware::nv_evo;

namespace {

constexpr uint64_t kBar0 = 16u << 20;

void identify_every_chip() {
  for (uint16_t chipset : {0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf, 0xd7, 0xd9}) {
    const NvFermiChip chip = nvfermitest::chip(chipset);
    RegisterModel bar0("bar0", kBar0);
    NvFermiDisplay d;
    CHECK(nvf_display_identify(chip, bar0, &d) == NvFermiStatus::Ok && d.present && !d.fused_off);
    const bool gf119 = chipset == 0xd7 || chipset == 0xd9;
    CHECK(d.style == (gf119 ? NvFermiDisplayStyle::Gf119 : NvFermiDisplayStyle::Gt215));
    CHECK(d.evo.family == (gf119 ? evo::NvEvoFamily::Evo2 : evo::NvEvoFamily::Evo1));
    CHECK(d.evo.classes.root == (gf119 ? 0x9070 : 0x8570) && d.evo.classes.core == (gf119 ? 0x907d : 0x857d));
    CHECK(d.evo.classes.cursor == (gf119 ? 0x907a : 0x857a));
  }
  const NvFermiDisplayClasses c = nvf_display_classes(NvFermiDisplayStyle::Gt215);
  CHECK(c.base == 0x857c && c.overlay == 0x857e && c.overlay_imm == 0x857b);
}

void fuse_and_masks() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  // Fused off: no display, nothing read from the display registers.
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x022500, 0x00000001);
  NvFermiDisplay d;
  CHECK(nvf_display_identify(gf100, bar0, &d) == NvFermiStatus::Ok && !d.present && d.fused_off);
  CHECK(nvf_display_read_resources(bar0, &d) == NvFermiStatus::Unsupported && bar0.read_count(0x610184) == 0);

  // GT215 style: two heads, DACs bits 22:20, SORs 27:24, PIORs 30:28 of 0x610184.
  RegisterModel b1("bar0", kBar0);
  b1.poke(0x610184, 0x7f300000);   // PIOR 0-2, SOR 0-3, DAC 0-1
  CHECK(nvf_display_identify(gf100, b1, &d) == NvFermiStatus::Ok);
  CHECK(nvf_display_read_resources(b1, &d) == NvFermiStatus::Ok && d.present && d.resources_read);
  CHECK(d.resources.head_mask == 0x3 && d.resources.heads == 2 && d.resources.dac_mask == 0x3 && d.resources.sor_mask == 0xf);
  CHECK(d.resources.pior_mask == 0x7);

  // GF119 style: 0x612004 heads 3:0, DACs 7:4, SORs 15:8; the head count from 0x022448.
  const NvFermiChip gf119 = nvfermitest::chip(0xd9);
  RegisterModel b2("bar0", kBar0);
  b2.poke(0x612004, 0x00000f1f);
  b2.poke(0x022448, 4);
  CHECK(nvf_display_identify(gf119, b2, &d) == NvFermiStatus::Ok);
  CHECK(nvf_display_read_resources(b2, &d) == NvFermiStatus::Ok && d.present);
  CHECK(d.resources.head_mask == 0xf && d.resources.dac_mask == 0x1 && d.resources.sor_mask == 0xf && d.resources.heads == 4);

  // A GF117 that reports no heads (envytools lists none): not present.
  const NvFermiChip gf117 = nvfermitest::chip(0xd7);
  RegisterModel b3("bar0", kBar0);
  b3.poke(0x612004, 0x00000f00);
  CHECK(nvf_display_identify(gf117, b3, &d) == NvFermiStatus::Ok && d.present);
  CHECK(nvf_display_read_resources(b3, &d) == NvFermiStatus::Ok && !d.present);
  // Heads but no outputs.
  b3.poke(0x612004, 0x00000003);
  CHECK(nvf_display_read_resources(b3, &d) == NvFermiStatus::Ok && !d.present);

  // A dead bus.
  RegisterModel b4("bar0", kBar0);
  b4.set_dead(true);
  CHECK(nvf_display_identify(gf100, b4, &d) == NvFermiStatus::NoDevice);
  RegisterModel b5("bar0", kBar0);
  CHECK(nvf_display_identify(gf119, b5, &d) == NvFermiStatus::Ok);
  b5.set_dead(true);
  CHECK(nvf_display_read_resources(b5, &d) == NvFermiStatus::NoDevice);

  // A chip NvEvo would describe otherwise: a GF100 marked GF119 style.
  NvFermiChip odd = gf100;
  odd.display = NvFermiDisplayStyle::Gf119;
  RegisterModel b6("bar0", kBar0);
  CHECK(nvf_display_identify(odd, b6, &d) == NvFermiStatus::DeviceError && !d.present);
}

}  // namespace

int main() {
  identify_every_chip();
  fuse_and_masks();
  return nvfermitest::report("NvFermiDisplayTest");
}
