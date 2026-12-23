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

// The chip description of the Maxwell/Pascal unit against tables 1.1, 1.3 and 11.2 of docs/Hardware/Nvidia/MaxwellPascal.md, the crystal
// strap of 1.2, and the generated PCI ID and GR list tables against the companion documents.
#include <string.h>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrLists.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPciIds.hpp"

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

void test_identification() {
  struct Row {
    uint16_t chipset;
    NvMaxwellChipId id;
    const char* name;
    NvMaxwellFamily family;
    uint8_t sm_major, sm_minor;
    bool tegra;
  };
  static const Row kRows[] = {
      {0x117, NvMaxwellChipId::Gm107, "GM107", NvMaxwellFamily::Maxwell1, 5, 0, false},
      {0x118, NvMaxwellChipId::Gm108, "GM108", NvMaxwellFamily::Maxwell1, 5, 0, false},
      {0x120, NvMaxwellChipId::Gm200, "GM200", NvMaxwellFamily::Maxwell2, 5, 2, false},
      {0x124, NvMaxwellChipId::Gm204, "GM204", NvMaxwellFamily::Maxwell2, 5, 2, false},
      {0x126, NvMaxwellChipId::Gm206, "GM206", NvMaxwellFamily::Maxwell2, 5, 2, false},
      {0x12b, NvMaxwellChipId::Gm20b, "GM20B", NvMaxwellFamily::Maxwell2, 5, 3, true},
      {0x130, NvMaxwellChipId::Gp100, "GP100", NvMaxwellFamily::Pascal, 6, 0, false},
      {0x132, NvMaxwellChipId::Gp102, "GP102", NvMaxwellFamily::Pascal, 6, 1, false},
      {0x134, NvMaxwellChipId::Gp104, "GP104", NvMaxwellFamily::Pascal, 6, 1, false},
      {0x136, NvMaxwellChipId::Gp106, "GP106", NvMaxwellFamily::Pascal, 6, 1, false},
      {0x137, NvMaxwellChipId::Gp107, "GP107", NvMaxwellFamily::Pascal, 6, 1, false},
      {0x138, NvMaxwellChipId::Gp108, "GP108", NvMaxwellFamily::Pascal, 6, 1, false},
      {0x13b, NvMaxwellChipId::Gp10b, "GP10B", NvMaxwellFamily::Pascal, 6, 2, true},
  };
  for (const Row& row : kRows) {
    NvMaxwellChip c;
    CHECK(nvmaxwell_describe(nvmaxtest::boot0(row.chipset, 0xa2), &c));
    CHECK(c.id == row.id);
    CHECK(strcmp(c.name, row.name) == 0);
    CHECK(strcmp(nvmaxwell_chip_name(row.id), row.name) == 0);
    CHECK(c.family == row.family);
    CHECK_EQ(c.sm_major, row.sm_major);
    CHECK_EQ(c.sm_minor, row.sm_minor);
    CHECK_EQ(c.tegra, row.tegra);
    CHECK_EQ(c.chipset, row.chipset);
    CHECK_EQ(c.revision, 0xa2);
    CHECK_EQ(c.is_pascal(), row.family == NvMaxwellFamily::Pascal);
  }
  // Not a chip of table 1.1: Kepler, Volta, all-ones (a dead GPU), a null output.
  NvMaxwellChip c;
  CHECK(!nvmaxwell_describe(nvmaxtest::boot0(0x0e4), &c));
  CHECK(!nvmaxwell_describe(nvmaxtest::boot0(0x140), &c));
  CHECK(!nvmaxwell_describe(nvmaxtest::boot0(0x12a), &c));
  CHECK(!nvmaxwell_describe(0xffffffffu, &c));
  CHECK(!nvmaxwell_describe(nvmaxtest::boot0(0x117), nullptr));
  // Bits above 28 are not part of the chipset.
  CHECK(nvmaxwell_describe(nvmaxtest::boot0(0x117) | 0x20000000u, &c) && c.id == NvMaxwellChipId::Gm107);
}

void test_blocks() {
  // Table 1.3, one column at a time.
  NvMaxwellChip c = chip(0x117);
  CHECK(c.mc == NvMaxwellMc::Gk20a && c.bar == NvMaxwellBar::Gm107 && c.devinit == NvMaxwellDevinit::Host && c.fb == NvMaxwellFb::Gm107);
  CHECK(c.ltc == NvMaxwellLtc::Gm107 && c.mmu == NvMaxwellMmu::Gk104V1 && c.fault_buffer == NvMaxwellFaultBuffer::None);
  CHECK(c.privring == NvMaxwellPrivring::Gk104 && c.therm == NvMaxwellTherm::Gm107 && c.clocks == NvMaxwellClocks::Gk104);
  CHECK(c.pmu == NvMaxwellPmu::Gm107Fuc && c.sec2 == NvMaxwellSec2::None && c.acr == NvMaxwellAcr::None && c.fifo == NvMaxwellFifo::Gm107);
  CHECK(c.gr == NvMaxwellGr::Gm107 && c.display == NvMaxwellDisplay::Gm107 && c.msi_rearm == NvMaxwellMsiRearm::ConfigByte68);
  CHECK_EQ(c.ce_mask, 0x5);
  CHECK_EQ(c.nvdec_mask, 1);
  CHECK_EQ(c.nvenc_mask, 0x3);

  c = chip(0x118);
  CHECK_EQ(c.nvdec_mask, 0);
  CHECK_EQ(c.nvenc_mask, 0);
  CHECK(c.display == NvMaxwellDisplay::Gm107);

  for (uint16_t chipset : {0x120, 0x124, 0x126}) {
    c = chip(chipset);
    CHECK(c.mc == NvMaxwellMc::Gk20a && c.bar == NvMaxwellBar::Gm107 && c.devinit == NvMaxwellDevinit::Pmu && c.fb == NvMaxwellFb::Gm200);
    CHECK(c.ltc == NvMaxwellLtc::Gm200 && c.mmu == NvMaxwellMmu::Gm200V1 && c.privring == NvMaxwellPrivring::Gm200);
    CHECK(c.therm == NvMaxwellTherm::Gm200 && c.clocks == NvMaxwellClocks::None && c.pmu == NvMaxwellPmu::Gm200Hs);
    CHECK(c.acr == NvMaxwellAcr::Gm200 && c.fifo == NvMaxwellFifo::Gm200 && c.gr == NvMaxwellGr::Gm200 && c.display == NvMaxwellDisplay::Gm200);
    CHECK_EQ(c.ce_mask, 0x7);
    CHECK_EQ(c.nvdec_mask, 1);
    CHECK_EQ(c.nvenc_mask, chipset == 0x126 ? 0x1 : 0x3);
    CHECK(!c.tsg_required);
  }

  c = chip(0x12b);
  CHECK(c.bar == NvMaxwellBar::Gm20b && c.devinit == NvMaxwellDevinit::None && c.fb == NvMaxwellFb::Gm20b && c.ltc == NvMaxwellLtc::Gm200);
  CHECK(c.mmu == NvMaxwellMmu::Gm200V1 && c.privring == NvMaxwellPrivring::Gk20a && c.therm == NvMaxwellTherm::None);
  CHECK(c.clocks == NvMaxwellClocks::Gm20b && c.pmu == NvMaxwellPmu::Gm20bRtos && c.acr == NvMaxwellAcr::Gm20b && c.fifo == NvMaxwellFifo::Gm200);
  CHECK(c.gr == NvMaxwellGr::Gm20b && !c.has_display() && c.msi_rearm == NvMaxwellMsiRearm::None);
  CHECK_EQ(c.ce_mask, 0x4);
  CHECK_EQ(c.nvdec_mask | c.nvenc_mask, 0);

  c = chip(0x130);
  CHECK(c.mc == NvMaxwellMc::Gp100 && c.fb == NvMaxwellFb::Gp100 && c.ltc == NvMaxwellLtc::Gp100 && c.mmu == NvMaxwellMmu::Gp100V2);
  CHECK(c.fault_buffer == NvMaxwellFaultBuffer::Gp100 && c.privring == NvMaxwellPrivring::Gm200 && c.therm == NvMaxwellTherm::Gp100);
  CHECK(c.pmu == NvMaxwellPmu::Gm200Hs && c.sec2 == NvMaxwellSec2::None && c.acr == NvMaxwellAcr::Gm200 && c.fifo == NvMaxwellFifo::Gp100);
  CHECK(c.gr == NvMaxwellGr::Gp100 && c.display == NvMaxwellDisplay::Gp100 && c.msi_rearm == NvMaxwellMsiRearm::ConfigDword704);
  CHECK_EQ(c.ce_mask, 0x3f);
  CHECK_EQ(c.nvenc_mask, 0x7);
  CHECK(c.tsg_required);

  const struct {
    uint16_t chipset;
    NvMaxwellGr gr;
    uint8_t nvenc;
  } kGp10x[] = {{0x132, NvMaxwellGr::Gp102, 0x3}, {0x134, NvMaxwellGr::Gp104, 0x3}, {0x136, NvMaxwellGr::Gp104, 0x1}, {0x137, NvMaxwellGr::Gp107, 0x3}};
  for (const auto& row : kGp10x) {
    c = chip(row.chipset);
    CHECK(c.mc == NvMaxwellMc::Gp100 && c.fb == NvMaxwellFb::Gp102 && c.ltc == NvMaxwellLtc::Gp102 && c.pmu == NvMaxwellPmu::Gp102HsUnload);
    CHECK(c.sec2 == NvMaxwellSec2::Gp102 && c.acr == NvMaxwellAcr::Gp102 && c.display == NvMaxwellDisplay::Gp102 && c.gr == row.gr);
    CHECK_EQ(c.ce_mask, 0xf);
    CHECK_EQ(c.nvenc_mask, row.nvenc);
    CHECK_EQ(c.nvdec_mask, 1);
  }
  c = chip(0x138);
  CHECK(c.sec2 == NvMaxwellSec2::Gp108 && c.acr == NvMaxwellAcr::Gp108 && c.gr == NvMaxwellGr::Gp108 && c.pmu == NvMaxwellPmu::Gp102HsUnload);
  CHECK(c.fb == NvMaxwellFb::Gp102 && c.ltc == NvMaxwellLtc::Gp102 && c.display == NvMaxwellDisplay::Gp102);
  CHECK_EQ(c.nvdec_mask, 1);
  CHECK_EQ(c.nvenc_mask, 0);

  c = chip(0x13b);
  CHECK(c.mc == NvMaxwellMc::Gp10b && c.bar == NvMaxwellBar::Gm20b && c.devinit == NvMaxwellDevinit::None && c.fb == NvMaxwellFb::Gp10b);
  CHECK(c.ltc == NvMaxwellLtc::Gp10b && c.mmu == NvMaxwellMmu::Gp100V2 && c.fault_buffer == NvMaxwellFaultBuffer::Gp10b);
  CHECK(c.privring == NvMaxwellPrivring::Gp10b && c.clocks == NvMaxwellClocks::Gp10b && c.pmu == NvMaxwellPmu::Gp10bRtos);
  CHECK(c.acr == NvMaxwellAcr::Gp10b && c.fifo == NvMaxwellFifo::Gp100 && c.gr == NvMaxwellGr::Gp10b && !c.has_display());
  CHECK(c.msi_rearm == NvMaxwellMsiRearm::None);
  CHECK_EQ(c.ce_mask, 0x1);
}

void test_classes() {
  NvMaxwellChip c = chip(0x117);
  CHECK_EQ(c.class_3d, 0xb097u);
  CHECK_EQ(c.class_compute, 0xb0c0u);
  CHECK_EQ(c.class_copy[0], 0xb0b5u);
  CHECK_EQ(c.class_copy[1], 0xa0b5u);
  CHECK_EQ(c.class_channel, 0xa16fu);
  CHECK_EQ(c.class_display_core, 0x9470u);
  for (uint16_t chipset : {0x120, 0x124, 0x126, 0x12b}) {
    c = chip(chipset);
    CHECK_EQ(c.class_3d, 0xb197u);
    CHECK_EQ(c.class_compute, 0xb1c0u);
    CHECK_EQ(c.class_copy[0], 0xb0b5u);
    CHECK_EQ(c.class_copy[1], 0u);
    CHECK_EQ(c.class_channel, 0xb06fu);
    CHECK_EQ(c.class_display_core, chipset == 0x12b ? 0u : 0x9570u);
  }
  for (uint16_t chipset : {0x130, 0x13b}) {
    c = chip(chipset);
    CHECK_EQ(c.class_3d, 0xc097u);
    CHECK_EQ(c.class_compute, 0xc0c0u);
    CHECK_EQ(c.class_copy[0], 0xc0b5u);
    CHECK_EQ(c.class_copy[1], 0u);
    CHECK_EQ(c.class_channel, 0xc06fu);
    CHECK_EQ(c.class_display_core, chipset == 0x130 ? 0x9770u : 0u);
  }
  for (uint16_t chipset : {0x132, 0x134, 0x136, 0x137, 0x138}) {
    c = chip(chipset);
    CHECK_EQ(c.class_3d, 0xc197u);
    CHECK_EQ(c.class_compute, 0xc1c0u);
    CHECK_EQ(c.class_copy[0], 0xc1b5u);
    CHECK_EQ(c.class_copy[1], 0xc0b5u);
    CHECK_EQ(c.class_channel, 0xc06fu);
    CHECK_EQ(c.class_display_core, 0x9870u);
    CHECK(c.tsg_required);
  }
  for (uint16_t chipset : {0x117, 0x118, 0x120, 0x124, 0x126, 0x12b, 0x130, 0x132, 0x134, 0x136, 0x137, 0x138, 0x13b}) {
    c = chip(chipset);
    CHECK_EQ(c.class_2d, 0x902du);
    CHECK_EQ(c.class_inline_to_memory, 0xa140u);
    CHECK_EQ(c.class_channel_group, 0xa06cu);
  }
}

void test_topology_and_constants() {
  struct Row {
    uint16_t chipset;
    uint8_t gpc_max, tpc_max, ppc, sm_per_tpc;
    uint32_t shared_kib;
    uint8_t tpc_per_gpc;
    uint32_t page_pool, bundle, gpm_depth, token_limit, attrib_max, attrib, alpha_max, alpha, gfxp;
  };
  static const Row kRows[] = {
      {0x117, 0, 0, 2, 1, 64, 0, 0x8000, 0x3000, 0x180, 0x2c0, 0xff0, 0xaa0, 0x1800, 0x1000, 0},
      {0x118, 0, 0, 2, 1, 64, 0, 0x8000, 0x3000, 0x180, 0x2c0, 0xff0, 0xaa0, 0x1800, 0x1000, 0},
      {0x120, 0, 4, 2, 1, 96, 4, 0x20000, 0x3000, 0x180, 0x780, 0x600, 0x400, 0x1800, 0x1000, 0},
      {0x124, 0, 4, 2, 1, 96, 4, 0x20000, 0x3000, 0x180, 0x780, 0x600, 0x400, 0x1800, 0x1000, 0},
      {0x126, 0, 4, 2, 1, 96, 4, 0x20000, 0x3000, 0x180, 0x780, 0x600, 0x400, 0x1800, 0x1000, 0},
      {0x12b, 0, 0, 1, 1, 64, 4, 0x8000, 0x1800, 0x182, 0x1c0, 0x600, 0x400, 0xc00, 0x800, 0},
      {0x130, 6, 5, 2, 2, 64, 5, 0x20000, 0x3000, 0x180, 0x1080, 0x660, 0x440, 0xc00, 0x800, 0},
      {0x132, 6, 5, 3, 1, 96, 5, 0x20000, 0x3000, 0x180, 0x900, 0x4b0, 0x320, 0xc00, 0x800, 0xba8},
      {0x134, 6, 5, 3, 1, 96, 5, 0x20000, 0x3000, 0x180, 0x900, 0x4b0, 0x320, 0xc00, 0x800, 0xba8},
      {0x136, 6, 5, 3, 1, 96, 5, 0x20000, 0x3000, 0x180, 0x900, 0x4b0, 0x320, 0xc00, 0x800, 0xba8},
      {0x137, 2, 3, 1, 1, 96, 3, 0x20000, 0x3000, 0x180, 0x300, 0x15de, 0x540, 0xc00, 0x800, 0xe94},
      {0x138, 2, 3, 1, 1, 96, 3, 0x20000, 0x3000, 0x180, 0x300, 0x15de, 0x540, 0xc00, 0x800, 0xe94},
      {0x13b, 1, 2, 1, 1, 64, 2, 0x20000, 0x3000, 0x180, 0x1080, 0x660, 0x440, 0xc00, 0x800, 0},
  };
  for (const Row& row : kRows) {
    const NvMaxwellChip c = chip(row.chipset);
    CHECK_EQ(c.gpc_max, row.gpc_max);
    CHECK_EQ(c.tpc_max, row.tpc_max);
    CHECK_EQ(c.ppc_per_gpc, row.ppc);
    CHECK_EQ(c.sm_per_tpc, row.sm_per_tpc);
    CHECK_EQ(c.shared_memory_bytes, row.shared_kib * 1024);
    CHECK_EQ(c.tpc_per_gpc, row.tpc_per_gpc);
    const NvMaxwellGrConstants& k = c.gr_constants;
    CHECK_EQ(k.page_pool_bytes, row.page_pool);
    CHECK_EQ(k.bundle_cb_bytes, row.bundle);
    CHECK_EQ(k.bundle_min_gpm_fifo_depth, row.gpm_depth);
    CHECK_EQ(k.bundle_token_limit, row.token_limit);
    CHECK_EQ(k.attrib_nr_max, row.attrib_max);
    CHECK_EQ(k.attrib_nr, row.attrib);
    CHECK_EQ(k.alpha_nr_max, row.alpha_max);
    CHECK_EQ(k.alpha_nr, row.alpha);
    CHECK_EQ(k.gfxp_nr, row.gfxp);
  }
}

void test_crystal() {
  CHECK_EQ(nvmaxwell_crystal_khz(0x00000000u), 13500u);
  CHECK_EQ(nvmaxwell_crystal_khz(0x00000040u), 14318u);
  CHECK_EQ(nvmaxwell_crystal_khz(0x00400000u), 27000u);
  CHECK_EQ(nvmaxwell_crystal_khz(0x00400040u), 25000u);
  // Only bits 22 and 6 count.
  CHECK_EQ(nvmaxwell_crystal_khz(0xffbfffbfu), 13500u);
  CHECK_EQ(nvmaxwell_crystal_khz(0xffffffffu), 25000u);
}

void test_pci_tables() {
  // The companion's row counts (generate_tables.py checks them too).
  CHECK_EQ(sizeof(kNvMaxwellNvidiaNames) / sizeof(kNvMaxwellNvidiaNames[0]), 147u);
  CHECK_EQ(sizeof(kNvMaxwellNvidiaSubsystemNames) / sizeof(kNvMaxwellNvidiaSubsystemNames[0]), 162u);
  // Base tables ascending (the lookup is a binary search), IDs in the Maxwell/Pascal range, names present.
  for (size_t i = 1; i < sizeof(kNvMaxwellNvidiaNames) / sizeof(kNvMaxwellNvidiaNames[0]); ++i)
    CHECK(kNvMaxwellNvidiaNames[i - 1].device < kNvMaxwellNvidiaNames[i].device);
  for (size_t i = 1; i < sizeof(kNvMaxwellNouveauNames) / sizeof(kNvMaxwellNouveauNames[0]); ++i)
    CHECK(kNvMaxwellNouveauNames[i - 1].device < kNvMaxwellNouveauNames[i].device);
  for (const NvMaxwellPciName& entry : kNvMaxwellNvidiaNames) {
    CHECK(entry.device >= 0x1340 && entry.device <= 0x1d7f);
    CHECK(entry.name && entry.name[0]);
    // Every ID the lookup finds by itself (no subsystem).
    CHECK(nvmaxwell_product_name(entry.device, 0, 0) != nullptr);
    const Optional<NvMaxwellChipId> die = nvmaxwell_expected_chip(entry.device);
    CHECK(die.has_value());
  }
  // A subsystem entry wins over the base name of its device.
  for (const NvMaxwellPciSubsystemName& entry : kNvMaxwellNvidiaSubsystemNames)
    CHECK(strcmp(nvmaxwell_product_name(entry.device, entry.subsystem_vendor, entry.subsystem_device), entry.name) == 0);
  // IDs outside every table.
  CHECK(nvmaxwell_product_name(0x0000, 0, 0) == nullptr);
  CHECK(nvmaxwell_product_name(0xffff, 0, 0) == nullptr);
  CHECK(!nvmaxwell_expected_chip(0x1000).has_value());
}

void test_gr_lists() {
  // The generator checks that each pack's counts add up to the companion's "Writes in this pack"; check the constants agree here.
  uint32_t writes = 0;
  for (const NvMaxwellGrListEntry& entry : kNvMaxwellGm107GrInit) {
    CHECK(entry.count >= 1);
    writes += entry.count;
  }
  CHECK_EQ(writes, kNvMaxwellGm107GrInitWrites);
}

}  // namespace

int main() {
  test_identification();
  test_blocks();
  test_classes();
  test_topology_and_constants();
  test_crystal();
  test_pci_tables();
  test_gr_lists();
  return nvmaxtest::report("NvMaxwellChipTest");
}
