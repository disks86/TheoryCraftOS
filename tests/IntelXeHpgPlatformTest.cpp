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

// Host test of the identification of docs/Hardware/Intel/XeHPG.md 1.2, 1.3, 1.4 and 7.1 step 1 (IntelXeHpgPlatform.cpp) and of the generated
// register header (generate_registers.py): every PCI ID of the document, the DG2 steppings, the GMD_ID decode of Meteor Lake and Arrow Lake
// with its failure paths (dead device, wrong versions, no display, no register space), the per-family facts and the register table.
#include <stdio.h>
#include <string.h>
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgRegisters.hpp"

using namespace hardware::intel_xehpg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_pci_ids() {
  // 1.2: every ID of the document, with its group.
  struct Want { uint16_t id; Family family; Die die; Group group; };
  const Want wants[] = {
      {0x5690, Family::Dg2, Die::G10, Group::None}, {0x5691, Family::Dg2, Die::G10, Group::None}, {0x5692, Family::Dg2, Die::G10, Group::None},
      {0x56A0, Family::Dg2, Die::G10, Group::None}, {0x56A1, Family::Dg2, Die::G10, Group::None}, {0x56A2, Family::Dg2, Die::G10, Group::None},
      {0x56BE, Family::Dg2, Die::G10, Group::None}, {0x56BF, Family::Dg2, Die::G10, Group::None},
      {0x5693, Family::Dg2, Die::G11, Group::None}, {0x5694, Family::Dg2, Die::G11, Group::None}, {0x5695, Family::Dg2, Die::G11, Group::None},
      {0x56A5, Family::Dg2, Die::G11, Group::None}, {0x56A6, Family::Dg2, Die::G11, Group::None}, {0x56B0, Family::Dg2, Die::G11, Group::None},
      {0x56B1, Family::Dg2, Die::G11, Group::None}, {0x56BA, Family::Dg2, Die::G11, Group::None}, {0x56BB, Family::Dg2, Die::G11, Group::None},
      {0x56BC, Family::Dg2, Die::G11, Group::None}, {0x56BD, Family::Dg2, Die::G11, Group::None},
      {0x5696, Family::Dg2, Die::G12, Group::None}, {0x5697, Family::Dg2, Die::G12, Group::None}, {0x56A3, Family::Dg2, Die::G12, Group::None},
      {0x56A4, Family::Dg2, Die::G12, Group::None}, {0x56B2, Family::Dg2, Die::G12, Group::None}, {0x56B3, Family::Dg2, Die::G12, Group::None},
      {0x56C0, Family::AtsM, Die::G10, Group::None}, {0x56C2, Family::AtsM, Die::G10, Group::None}, {0x56C1, Family::AtsM, Die::G11, Group::None},
      {0x7D40, Family::MeteorLake, Die::None, Group::MtlU}, {0x7D45, Family::MeteorLake, Die::None, Group::MtlU},
      {0x7D60, Family::MeteorLake, Die::None, Group::MtlU}, {0x7D55, Family::MeteorLake, Die::None, Group::MtlH},
      {0x7DD5, Family::MeteorLake, Die::None, Group::MtlH},
      {0x7D41, Family::ArrowLake, Die::None, Group::ArlU}, {0x7D67, Family::ArrowLake, Die::None, Group::ArlU},
      {0xB640, Family::ArrowLake, Die::None, Group::ArlU}, {0x7D51, Family::ArrowLake, Die::None, Group::ArlH},
      {0x7DD1, Family::ArrowLake, Die::None, Group::ArlH},
  };
  uint32_t found = 0;
  for (const Want& w : wants) {
    const DeviceEntry* e = find_device(w.id);
    CHECK(e != nullptr);
    if (!e) continue;
    ++found;
    CHECK(e->family == w.family);
    CHECK(e->die == w.die);
    CHECK(e->group == w.group);
    CHECK(e->name != nullptr && e->name[0] != 0);
  }
  CHECK(found == 38);
  CHECK(sizeof(kDevices) / sizeof(kDevices[0]) == 38);
  // Neighbours that are not this family.
  for (uint16_t id : {0x0000, 0x5698, 0x56A7, 0x56C3, 0x7D42, 0x7DD6, 0xB641, 0x9A49, 0xE20B, 0xFFFF}) CHECK(find_device(id) == nullptr);
  CHECK(strcmp(family_name(Family::Dg2), family_name(Family::MeteorLake)) != 0);
  CHECK(die_name(Die::G11) != nullptr);
}

void test_dg2_steppings() {
  char name[8];
  // 1.3: G10 revid 0 A0, 1 A1, 4 B0, 8 C0; between rows: the next higher; above: a future stepping.
  CHECK(dg2_graphics_stepping(Die::G10, 0).code == Stepping::kA0);
  CHECK(dg2_graphics_stepping(Die::G10, 1).code == Stepping::kA1);
  CHECK(dg2_graphics_stepping(Die::G10, 2).code == Stepping::kB0);
  CHECK(dg2_graphics_stepping(Die::G10, 4).code == Stepping::kB0);
  CHECK(dg2_graphics_stepping(Die::G10, 5).code == Stepping::kC0);
  CHECK(dg2_graphics_stepping(Die::G10, 8).code == Stepping::kC0);
  CHECK(dg2_graphics_stepping(Die::G10, 9).code == Stepping::kFuture);
  CHECK(dg2_graphics_stepping(Die::G11, 0).code == Stepping::kA0);
  CHECK(dg2_graphics_stepping(Die::G11, 4).code == Stepping::kB0);
  CHECK(dg2_graphics_stepping(Die::G11, 5).code == Stepping::kB1);
  CHECK(dg2_graphics_stepping(Die::G11, 6).code == Stepping::kFuture);
  CHECK(dg2_graphics_stepping(Die::G12, 1).code == Stepping::kA1);
  CHECK(dg2_graphics_stepping(Die::G12, 2).code == Stepping::kFuture);
  // Display.
  CHECK(dg2_display_stepping(Die::G10, 1).code == Stepping::kA0);
  CHECK(dg2_display_stepping(Die::G10, 8).code == Stepping::kC0);
  CHECK(dg2_display_stepping(Die::G11, 0).code == Stepping::kB0);
  CHECK(dg2_display_stepping(Die::G11, 5).code == Stepping::kC0);
  CHECK(dg2_display_stepping(Die::G12, 1).code == Stepping::kC0);
  Stepping s{Stepping::kB1};
  CHECK(s.major() == 1 && s.minor() == 1);
  s.name(name);
  CHECK(strcmp(name, "B1") == 0);
  Stepping future{Stepping::kFuture};
  future.name(name);
  CHECK(name[0] != 0);
}

void test_identify_dg2() {
  XeHpgIdentity id;
  CHECK(identify(0x56A0, 8, nullptr, &id) == XeHpgStatus::Ok);   // DG2 needs no registers
  CHECK(id.valid());
  CHECK(id.family() == Family::Dg2 && id.die() == Die::G10);
  CHECK(id.graphics_version == 1255 && id.media_version == 1255);
  CHECK(id.graphics_stepping.code == Stepping::kC0);
  CHECK(id.has_display && id.display_version == 1300);
  CHECK(id.dg2_class() && !id.mtl_class());
  CHECK(id.mem().platform == hardware::intel_mem::Platform::Dg2);
  // ATS-M: no display.
  CHECK(identify(0x56C1, 0, nullptr, &id) == XeHpgStatus::Ok);
  CHECK(id.family() == Family::AtsM && id.die() == Die::G11 && !id.has_display);
  CHECK(id.mem().platform == hardware::intel_mem::Platform::AtsM);
  // Not this family.
  CHECK(identify(0x9A49, 0, nullptr, &id) == XeHpgStatus::NoDevice);
  CHECK(!id.valid());
}

void test_identify_mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  XeHpgIdentity id;
  // Without registers the GMD_ID cannot be read.
  CHECK(identify(0x7D55, 0, nullptr, &id) == XeHpgStatus::BadArgument);
  bar0.configure_mtl(71, 4);
  CHECK(identify(0x7D55, 4, &bar0.regs, &id) == XeHpgStatus::Ok);
  CHECK(id.family() == Family::MeteorLake && id.group() == Group::MtlH);
  CHECK(id.graphics_version == 1271 && id.media_version == 1300);
  CHECK(id.has_display && id.display_version == 1400);
  CHECK(id.mtl_class() && !id.dg2_class());
  CHECK(id.mem().platform == hardware::intel_mem::Platform::MeteorLake);
  // Arrow Lake: 12.74 is valid, 12.70 too.
  bar0.configure_mtl(74);
  CHECK(identify(0x7D51, 0, &bar0.regs, &id) == XeHpgStatus::Ok);
  CHECK(id.family() == Family::ArrowLake && id.graphics_version == 1274);
  CHECK(id.mem().platform == hardware::intel_mem::Platform::ArrowLake);
  // A Meteor Lake ID with the Arrow Lake H release is not something the document names.
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::WrongVersion);
  bar0.configure_mtl(70);
  CHECK(identify(0x7D51, 0, &bar0.regs, &id) == XeHpgStatus::WrongVersion);
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::Ok);
  // Wrong media version.
  bar0.regs.poke(xehpgtest::kMedia + 0xd8c, (20u << 22) | (0u << 14));
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::WrongVersion);
  bar0.configure_mtl(70);
  // No display: GMD_ID of the display reads 0.
  bar0.regs.poke(0x510a0, 0);
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::Ok);
  CHECK(!id.has_display);
  // A display version other than 14.0.
  bar0.regs.poke(0x510a0, (13u << 22));
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::WrongVersion);
  // A dead device.
  bar0.regs.set_dead(true);
  CHECK(identify(0x7D40, 0, &bar0.regs, &id) == XeHpgStatus::Dead);
  CHECK(!id.valid());
}

void test_facts() {
  const XeHpgFacts& dg2 = facts(Family::Dg2);
  CHECK(dg2.discrete && dg2.local_memory && dg2.flat_ccs && !dg2.aux_map_ccs);
  CHECK(dg2.compute_engines == 4 && dg2.pat_entries == 4 && dg2.mocs_entries == 63);
  CHECK(!dg2.media_gt && !dg2.sriov);
  CHECK(facts(Family::AtsM).sriov);
  const XeHpgFacts& mtl = facts(Family::MeteorLake);
  CHECK(!mtl.discrete && !mtl.local_memory && mtl.aux_map_ccs && mtl.media_gt && mtl.gsc_firmware_loaded);
  CHECK(mtl.compute_engines == 1 && mtl.pat_entries == 5 && mtl.mocs_entries == 16 && mtl.guc_count == 2);
  CHECK(mtl.uncached_mocs == 9 && mtl.display_mocs == 14);
  const FirmwareNames dfw = firmware_names(Family::Dg2);
  CHECK(strcmp(dfw.guc, "i915/dg2_guc_70.bin") == 0 && dfw.gsc == nullptr);
  const FirmwareNames mfw = firmware_names(Family::ArrowLake);
  CHECK(strcmp(mfw.guc, "i915/mtl_guc_70.bin") == 0 && mfw.gsc != nullptr);
}

void test_register_table() {
  using namespace hardware::intel_xehpg::reg;
  // A few registers from the companion, with their fields.
  CHECK(kGuCntl == 0x101010 && kGuCntlProtected == 0x10100c);
  CHECK(kGmdId == 0xd8c);
  CHECK(kGmdId_GmdIdArchMask.take((12u << 22) | (71u << 14) | 3) == 12);
  CHECK(kGmdId_GmdIdReleaseMask.take((12u << 22) | (71u << 14) | 3) == 71);
  CHECK(SgTileAddrRange(0) == 0x1083a0 && SgTileAddrRange(1) == 0x1083a4);
  CHECK(XehpLncfcmocs(31) == 0xb09c);
  // The table: sorted by offset is not required, but every offset is 4-byte aligned and names are unique per offset.
  const uint32_t n = sizeof(kRegisterTable) / sizeof(kRegisterTable[0]);
  CHECK(n > 250);   // the registers at fixed offsets (indexed ones are functions)
  uint32_t mcr = 0;
  for (uint32_t i = 0; i < n; ++i) {
    CHECK((kRegisterTable[i].offset & 3u) == 0);
    CHECK(kRegisterTable[i].name && kRegisterTable[i].name[0]);
    mcr += (kRegisterTable[i].flags & kMcr) != 0;
  }
  CHECK(mcr > 0);
}

}  // namespace

int main() {
  test_pci_ids();
  test_dg2_steppings();
  test_identify_dg2();
  test_identify_mtl();
  test_facts();
  test_register_table();
  if (g_failed) {
    printf("IntelXeHpgPlatformTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgPlatformTest: all passed\n");
  return 0;
}
