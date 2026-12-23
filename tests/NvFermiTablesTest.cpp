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

// The generated companion tables (NvFermiTables.hpp) against values read by hand from NVC0Fermi.InitLists.md, .GoldenContext.md,
// .ContextMethods.md and .Tables.md: the write counts each composition states, first and last rows of some tables, the class lists
// per chip, and the PCI ID rows including the 0x109a/0x109b disagreement.
#include <initializer_list>
#include <string.h>
#include "FakeNvFermiCheck.hpp"

using namespace hardware::nv_fermi;
namespace t = hardware::nv_fermi::tables;

namespace {

uint32_t sum_writes(t::Lists lists) {
  uint32_t total = 0;
  for (const t::List* list : lists) {
    uint32_t list_total = 0;
    for (const t::Row& row : list->rows) list_total += row.count;
    CHECK(list_total == list->writes);
    total += list_total;
  }
  return total;
}

void compositions() {
  struct Expect {
    uint8_t chipset;
    uint32_t init;
    uint32_t golden[6];
  };
  // The "(N register writes)" and "(N writes)" figures of the two companions.
  static const Expect expect[] = {
      {0xc0, 110, {200, 41, 56, 23, 56, 0}}, {0xc4, 113, {200, 41, 56, 23, 69, 0}}, {0xc3, 113, {200, 41, 56, 23, 69, 0}},
      {0xce, 113, {200, 41, 56, 23, 69, 0}}, {0xcf, 113, {200, 41, 56, 23, 69, 0}}, {0xc1, 113, {202, 41, 56, 24, 70, 0}},
      {0xc8, 110, {200, 41, 56, 23, 56, 0}}, {0xd7, 141, {209, 40, 56, 24, 58, 13}}, {0xd9, 139, {201, 40, 56, 24, 72, 0}},
  };
  for (const Expect& e : expect) {
    const NvFermiChip c = nvfermitest::chip(e.chipset);
    CHECK(c.lists != nullptr);
    if (!c.lists) continue;
    CHECK(c.lists->chipset == e.chipset);
    CHECK(sum_writes(c.lists->init) == e.init);
    CHECK(c.lists->init_writes == e.init);
    for (uint32_t g = 0; g < 6; ++g) {
      CHECK(sum_writes(c.lists->golden[g]) == e.golden[g]);
      CHECK(c.lists->golden_writes[g] == e.golden[g]);
    }
    CHECK(c.lists->golden[5].empty() == (e.chipset != 0xd7));   // ppc only on GF117
    CHECK(c.lists->icmd != nullptr);
  }
  // Init order of GF100: main_0 first, pe_1 last; GF117 ends with gf119.fe_1.
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  CHECK(strcmp(gf100.lists->init[0]->name, "gf100.main_0") == 0);
  CHECK(strcmp(gf100.lists->init.back()->name, "gf100.pe_1") == 0);
  CHECK(gf100.lists->init.size() == 27);
  const NvFermiChip gf117 = nvfermitest::chip(0xd7);
  CHECK(strcmp(gf117.lists->init.back()->name, "gf119.fe_1") == 0);
  CHECK(strcmp(gf117.lists->golden[5][0]->name, "gf117.pes_0") == 0);
}

void rows() {
  // InitLists gf100.main_0: first row 0x400080 x1 0x003083c2, the 2-register row 0x400130.
  const t::List& main0 = t::kInitGf100Main0;
  CHECK(main0.rows.size() == 11);
  CHECK(main0.rows[0].address == 0x400080 && main0.rows[0].count == 1 && main0.rows[0].stride == 4 && main0.rows[0].value == 0x003083c2);
  CHECK(main0.rows[9].address == 0x400130 && main0.rows[9].count == 2 && main0.rows[9].value == 0);
  CHECK(main0.writes == 12);
  // GoldenContext gf100.fe_0: 0x404004 x11, 0x4040c8 = 0xf0000087.
  CHECK(t::kGoldenGf100Fe0.rows[0].address == 0x404004 && t::kGoldenGf100Fe0.rows[0].count == 11);
  CHECK(t::kGoldenGf100Fe0.rows[3].address == 0x4040c8 && t::kGoldenGf100Fe0.rows[3].value == 0xf0000087);
  CHECK(t::kGoldenGf117Pes0.rows[0].address == 0x41be24 && t::kGoldenGf117Pes0.rows[0].value == 2);
  // icmd: every list starts with bundle 0x1000 = 4, then 0x00a9 = 0xffff.
  for (const t::List* icmd : {&t::kIcmdGf100Icmd0, &t::kIcmdGf108Icmd0, &t::kIcmdGf110Icmd0, &t::kIcmdGf119Icmd0}) {
    CHECK(icmd->rows[0].address == 0x1000 && icmd->rows[0].value == 4);
    CHECK(icmd->rows[1].address == 0x00a9 && icmd->rows[1].value == 0xffff);
  }
  // mthd gf100.9097_0 starts 0x0800 x8 step 0x40; gf119.90c0_0 ends with 0x1664 = 0.
  CHECK(t::kMthdGf100Class9097.rows[0].address == 0x0800 && t::kMthdGf100Class9097.rows[0].count == 8 && t::kMthdGf100Class9097.rows[0].stride == 0x40);
  CHECK(t::kMthdGf119Class90c0.rows.back().address == 0x1664 && t::kMthdGf119Class90c0.rows.back().value == 0);
}

void classes_per_chip() {
  struct Expect {
    uint8_t chipset;
    uint32_t classes[6];
    uint32_t count;
  };
  static const Expect expect[] = {
      {0xc0, {0x9097, 0x902d, 0x9039, 0x90c0}, 4},
      {0xc4, {0x9097, 0x902d, 0x9039, 0x90c0}, 4},
      {0xc1, {0x9097, 0x9197, 0x902d, 0x9039, 0x90c0}, 5},
      {0xc8, {0x9097, 0x9197, 0x9297, 0x902d, 0x9039, 0x90c0}, 6},
      {0xd7, {0x9097, 0x9197, 0x9297, 0x902d, 0x9039, 0x90c0}, 6},
      {0xd9, {0x9097, 0x9197, 0x9297, 0x902d, 0x9039, 0x90c0}, 6},
  };
  for (const Expect& e : expect) {
    const NvFermiChip c = nvfermitest::chip(e.chipset);
    CHECK(c.lists->mthd.size() == e.count);
    for (uint32_t i = 0; i < e.count && i < c.lists->mthd.size(); ++i) CHECK(c.lists->mthd[i].class_id == e.classes[i]);
  }
  // GF110 takes gf108.9097_0 and its own 9197/9297; GF117 and GF119 use gf119.90c0_0, GF110 gf100.90c0_0.
  CHECK(nvfermitest::chip(0xc8).lists->mthd[0].list == &t::kMthdGf108Class9097);
  CHECK(nvfermitest::chip(0xc8).lists->mthd[1].list == &t::kMthdGf110Class9197);
  CHECK(nvfermitest::chip(0xd7).lists->mthd[5].list == &t::kMthdGf119Class90c0);
  CHECK(nvfermitest::chip(0xc8).lists->mthd[5].list == &t::kMthdGf100Class90c0);
  CHECK(nvfermitest::chip(0xd7).lists->icmd == &t::kIcmdGf119Icmd0);
  CHECK(nvfermitest::chip(0xc4).lists->icmd == &t::kIcmdGf100Icmd0);
}

void pci_ids() {
  const t::PciId* gtx480 = nvf_pci_id(0x06c0);
  CHECK(gtx480 && strcmp(gtx480->name, "GeForce GTX 480") == 0 && gtx480->chip_by_range == 0xc0 && gtx480->chip_by_pciids == 0xc0);
  const t::PciId* quadro = nvf_pci_id(0x109a);
  CHECK(quadro && quadro->chip_by_range == 0xc8 && quadro->chip_by_envytools == 0xc8 && quadro->chip_by_pciids == 0xc0);
  const t::PciId* gt730 = nvf_pci_id(0x0f02);
  CHECK(gt730 && gt730->chip_by_envytools == 0 && gt730->chip_by_range == 0xc1);
  const t::PciId* oem = nvf_pci_id(0x104b);
  CHECK(oem && oem->renamed_by_subsystem && strcmp(oem->name, "GeForce GT 625 (OEM)") == 0);
  const t::PciId* gf117 = nvf_pci_id(0x1140);
  CHECK(gf117 && gf117->chip_by_range == 0xd7);
  CHECK(nvf_pci_id(0x06c1) == nullptr);
  CHECK(nvf_pci_id(0x0000) == nullptr && nvf_pci_id(0xffff) == nullptr);
  // Every row: its range chip agrees with the block of table 1.5, and with BOOT0 decoding as a known chip.
  for (const t::PciId& id : t::kPciIds) {
    CHECK(nvf_pci_block_chip(id.device) == id.chip_by_range);
    CHECK(nvf_pci_id(id.device) == &id);
    NvFermiChip c;
    CHECK(nvf_describe_chip(id.chip_by_range, 0, &c));
  }
}

}  // namespace

int main() {
  compositions();
  rows();
  classes_per_chip();
  pci_ids();
  return nvfermitest::report("NvFermiTablesTest");
}
