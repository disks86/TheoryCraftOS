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

// The chip description of the Nv30 unit against docs/Hardware/Nvidia/NV30NV40.md: the chip table and its notes (section 1), the bus facts
// (section 4), the PBUS layout (section 5), the instance memory (sections 6 and 9), tiling and compression (section 9), the thermal layout
// (section 15), and the PCI ID companion.
#include <set>
#include "FakeNv30Check.hpp"

using namespace hardware::nv_nv30;

namespace {

void every_row() {
  CHECK(kNv30ChipCount == 21);
  for (uint8_t chipset : nv30test::kChipsets) {
    const Nv30Chip c = nv30test::chip(chipset);
    CHECK(c.chipset == chipset);
    CHECK(c.rankine == (chipset < 0x40));
    CHECK(c.curie == !c.rankine);
    // The NV44-class rule of section 1 selects exactly the chips whose 3D class is 0x4497.
    if (c.curie) CHECK(c.nv44_class == (c.row.class_3d == 0x4497));
    else CHECK(!c.nv44_class);
    CHECK(c.tile_regions == 8 || c.tile_regions == 12 || c.tile_regions == 15);
    CHECK(c.has_mpeg == (c.row.mpeg != Nv30MpegKind::None));
    CHECK(c.pci_mirror == (c.rankine ? 0x001800u : 0x088000u));
    CHECK(c.has_bar2 == c.curie);
    CHECK((c.instance_per_vs != 0) == c.curie);
    CHECK((c.rankine_context_bytes != 0) == c.rankine);
    if (c.curie) CHECK(c.row.vertex_units >= 1 && c.row.vertex_units <= 8);
    else CHECK(c.row.vertex_units == 0);
  }
  CHECK(!nv30_describe_chip(0x20).has_value());
  CHECK(!nv30_describe_chip(0x48).has_value());   // NV48 is a board name, no BOOT0 value of its own
  CHECK(!nv30_describe_chip(0x4d).has_value());   // RSX
  CHECK(!nv30_describe_chip(0x50).has_value());
  CHECK(!nv30_describe_chip(0x33).has_value());
}

void table_values() {
  // Classes, MPEG and vertex units straight from the table.
  CHECK(nv30test::chip(0x30).row.class_3d == 0x0397);
  CHECK(nv30test::chip(0x34).row.class_3d == 0x0697);
  CHECK(nv30test::chip(0x36).row.class_3d == 0x0497);
  CHECK(nv30test::chip(0x47).row.class_3d == 0x4097);
  CHECK(nv30test::chip(0x63).row.class_3d == 0x4497);
  CHECK(nv30test::chip(0x30).row.mpeg == Nv30MpegKind::None);
  CHECK(nv30test::chip(0x35).row.mpeg == Nv30MpegKind::None);
  CHECK(nv30test::chip(0x31).row.mpeg == Nv30MpegKind::Nv31);
  CHECK(nv30test::chip(0x43).row.mpeg == Nv30MpegKind::Nv40);
  CHECK(nv30test::chip(0x44).row.mpeg == Nv30MpegKind::Nv44);
  CHECK(nv30test::chip(0x40).row.vertex_units == 6);
  CHECK(nv30test::chip(0x45).row.vertex_units == 6);   // the note: the Linux list's 1 is an omission
  CHECK(nv30test::chip(0x41).row.vertex_units == 5);
  CHECK(nv30test::chip(0x4b).row.vertex_units == 8);
  CHECK(nv30test::chip(0x68).row.vertex_units == 1);
  CHECK(nv30test::chip(0x41).row.gart == Nv30GartKind::Nv41);
  CHECK(nv30test::chip(0x4a).row.gart == Nv30GartKind::Nv04);
  CHECK(nv30test::chip(0x4e).row.gart == Nv30GartKind::Nv44);
  CHECK(nv30test::chip(0x45).row.gart == Nv30GartKind::Nv04);
  // The NV44-class rule by itself, for every chip of both families.
  const std::set<uint8_t> nv44 = {0x44, 0x46, 0x4a, 0x4c, 0x4e, 0x63, 0x67, 0x68};
  for (uint8_t chipset : nv30test::kChipsets) CHECK(nv30_is_nv44_class(chipset) == (nv44.count(chipset) != 0));
}

void derived_facts() {
  // Section 5 / 14: the original PBUS layout only on NV30 and NV35.
  for (uint8_t chipset : nv30test::kChipsets)
    CHECK((nv30test::chip(chipset).pbus == Nv30PbusLayout::Original) == (chipset == 0x30 || chipset == 0x35));
  // Section 11: the Rankine context sizes.
  CHECK(nv30test::chip(0x30).rankine_context_bytes == 0x5f48);
  CHECK(nv30test::chip(0x31).rankine_context_bytes == 0x5f48);
  CHECK(nv30test::chip(0x34).rankine_context_bytes == 0x46dc);
  CHECK(nv30test::chip(0x35).rankine_context_bytes == 0x577c);
  CHECK(nv30test::chip(0x36).rankine_context_bytes == 0x577c);
  // Section 6: the reversal unit.
  CHECK(nv30test::chip(0x30).ramin_reversal_unit == 64);
  CHECK(nv30test::chip(0x34).ramin_reversal_unit == 16);
  CHECK(nv30test::chip(0x36).ramin_reversal_unit == 64);
  CHECK(nv30test::chip(0x4e).ramin_reversal_unit == 512 * 1024);
  // Section 9: per-vertex-unit context term.
  CHECK(nv30test::chip(0x40).instance_per_vs == 0x6aa0);
  CHECK(nv30test::chip(0x42).instance_per_vs == 0x4f00);
  CHECK(nv30test::chip(0x46).instance_per_vs == 0x4980);
  CHECK(nv30test::chip(0x43).instance_per_vs == 0x4a40);
  CHECK(nv30test::chip(0x45).instance_per_vs == 0x4a40);
  CHECK(nv30test::chip(0x49).instance_per_vs == 0x4a40);
  // Section 9: tile regions and their registers.
  CHECK(nv30test::chip(0x34).tile_regions == 8 && nv30test::chip(0x34).tile_base == 0x100240);
  CHECK(nv30test::chip(0x45).tile_regions == 8 && nv30test::chip(0x45).tile_base == 0x100240);
  CHECK(nv30test::chip(0x43).tile_regions == 12 && nv30test::chip(0x43).tile_base == 0x100600);
  CHECK(nv30test::chip(0x4e).tile_regions == 12);
  CHECK(nv30test::chip(0x4a).tile_regions == 12);
  CHECK(nv30test::chip(0x46).tile_regions == 15);
  CHECK(nv30test::chip(0x4c).tile_regions == 15);
  CHECK(nv30test::chip(0x67).tile_regions == 15);
  CHECK(nv30test::chip(0x34).tile_form == Nv30TileForm::Nv10);
  CHECK(nv30test::chip(0x35).tile_form == Nv30TileForm::Enable);
  CHECK(nv30test::chip(0x49).tile_form == Nv30TileForm::Enable);
  CHECK(nv30test::chip(0x44).tile_form == Nv30TileForm::ModeNoBank);
  CHECK(nv30test::chip(0x46).tile_form == Nv30TileForm::ModeBank3);
  CHECK(nv30test::chip(0x63).tile_form == Nv30TileForm::ModeBank3);
  CHECK(nv30test::chip(0x36).tile_granularity == 16 * 1024);
  CHECK(nv30test::chip(0x44).tile_granularity == 16 * 1024);
  CHECK(nv30test::chip(0x46).tile_granularity == 16 * 1024);
  CHECK(nv30test::chip(0x40).tile_granularity == 64 * 1024);
  CHECK(nv30test::chip(0x4b).tile_granularity == 64 * 1024);
  // Depth compression pools.
  const std::set<uint8_t> zcomp = {0x30, 0x31, 0x35, 0x36, 0x40, 0x41, 0x42, 0x43, 0x45, 0x47, 0x49, 0x4b};
  for (uint8_t chipset : nv30test::kChipsets) {
    const Nv30Chip c = nv30test::chip(chipset);
    CHECK((c.zcomp_form != Nv30ZcompForm::None) == (zcomp.count(chipset) != 0));
    CHECK((c.zcomp_base != 0) == (zcomp.count(chipset) != 0));
  }
  CHECK(nv30test::chip(0x30).zcomp_base == 0x100300);
  CHECK(nv30test::chip(0x45).zcomp_base == 0x100300);
  CHECK(nv30test::chip(0x41).zcomp_base == 0x100700);
  CHECK(nv30test::chip(0x35).zcomp_form == Nv30ZcompForm::Nv35);
  CHECK(nv30test::chip(0x36).zcomp_form == Nv30ZcompForm::Nv36);
  CHECK(nv30test::chip(0x47).zcomp_form == Nv30ZcompForm::Curie);
  // PGRAPH mirrors.
  CHECK(nv30test::chip(0x31).mirrors.rdi && nv30test::chip(0x31).mirrors.zcomp_first == 0x400980);
  CHECK(nv30test::chip(0x34).mirrors.rdi && nv30test::chip(0x34).mirrors.zcomp_first == 0);
  CHECK(nv30test::chip(0x40).mirrors.second_set == 0x406900 && nv30test::chip(0x40).mirrors.zcomp_second == 0x406980);
  CHECK(nv30test::chip(0x42).mirrors.zcomp_first == 0x4009c0 && nv30test::chip(0x42).mirrors.zcomp_second == 0x4069c0);
  CHECK(nv30test::chip(0x49).mirrors.first_set == 0x400d00 && nv30test::chip(0x49).mirrors.zcomp_second == 0x4068c0);
  CHECK(nv30test::chip(0x44).mirrors.first_set == 0x400900 && nv30test::chip(0x44).mirrors.second_set == 0);
  CHECK(nv30test::chip(0x4e).mirrors.first_set == 0x400900 && nv30test::chip(0x4e).mirrors.second_set == 0x406900);
  CHECK(nv30test::chip(0x68).mirrors.first_set == 0x400d00 && nv30test::chip(0x68).mirrors.zcomp_first == 0);
  // Section 15: thermal layouts.
  CHECK(nv30test::chip(0x30).therm == Nv30ThermLayout::None);
  CHECK(nv30test::chip(0x40).therm == Nv30ThermLayout::None);
  CHECK(nv30test::chip(0x42).therm == Nv30ThermLayout::None);
  CHECK(nv30test::chip(0x45).therm == Nv30ThermLayout::None);
  CHECK(nv30test::chip(0x43).therm == Nv30ThermLayout::Nv43);
  CHECK(nv30test::chip(0x47).therm == Nv30ThermLayout::Nv43);   // the mainline choice for G70
  CHECK(nv30test::chip(0x49).therm == Nv30ThermLayout::G70);
  CHECK(nv30test::chip(0x67).therm == Nv30ThermLayout::G70);
  // Section 4: MSI re-arm.
  CHECK(nv30test::chip(0x36).msi == Nv30MsiRearm::None);
  CHECK(nv30test::chip(0x45).msi == Nv30MsiRearm::MmioMirror);
  CHECK(nv30test::chip(0x46).msi == Nv30MsiRearm::ConfigSpace);
  CHECK(nv30test::chip(0x4b).msi == Nv30MsiRearm::MmioMirror);
  CHECK(nv30test::chip(0x4c).msi == Nv30MsiRearm::None);
  CHECK(nv30test::chip(0x63).msi == Nv30MsiRearm::None);
  CHECK(nv30_msi_allowed(nv30test::chip(0x43), 0x0140, false));
  CHECK(!nv30_msi_allowed(nv30test::chip(0x43), 0x00f1, false));    // behind a BR02 bridge
  CHECK(!nv30_msi_allowed(nv30test::chip(0x43), 0x0140, true));     // big-endian host
  CHECK(!nv30_msi_allowed(nv30test::chip(0x4e), 0x0240, false));    // IGP
  // Other per-chip facts.
  CHECK(nv30test::chip(0x40).has_overlay && nv30test::chip(0x36).has_overlay && !nv30test::chip(0x41).has_overlay);
  CHECK(!nv30test::chip(0x40).nv41_plus && !nv30test::chip(0x45).nv41_plus && nv30test::chip(0x41).nv41_plus && nv30test::chip(0x68).nv41_plus);
  CHECK(!nv30test::chip(0x42).nv43_plus && nv30test::chip(0x43).nv43_plus && nv30test::chip(0x4c).nv43_plus);
  CHECK(nv30test::chip(0x40).native_agp && nv30test::chip(0x45).native_agp && nv30test::chip(0x4a).native_agp && !nv30test::chip(0x41).native_agp);
  CHECK(nv30test::chip(0x4c).igp && nv30test::chip(0x68).igp && !nv30test::chip(0x46).igp);
}

void instance_size() {
  CHECK(nv30_instance_bytes(nv30test::chip(0x31), 0xffffffffu) == 512 * 1024);
  // NV40 with 6 vertex units: 32 * (0x6aa0 * 6 + 0x4000) + 1 MiB = 0x67f800, rounded up to 0x680000.
  CHECK(nv30_instance_bytes(nv30test::chip(0x40), 0x00003f00u) == 0x680000u);
  // NV44 with 3 vertex units: 32 * (0x4980 * 3 + 0x4000) + 1 MiB = 0x339000, already aligned.
  CHECK(nv30_instance_bytes(nv30test::chip(0x44), 0x00000700u) == 0x339000u);
  // No vertex unit reported: only the 16 KiB per channel and the two 512 KiB terms.
  CHECK(nv30_instance_bytes(nv30test::chip(0x49), 0x000000ffu) == 32 * 16 * 1024 + 1024 * 1024);
}

void pci_ids() {
  CHECK(kNv30PciIdCount == 180);
  std::set<uint16_t> seen;
  uint32_t envytools_only = 0;
  for (const Nv30PciId& id : kNv30PciIds) {
    CHECK(seen.insert(id.device).second);
    envytools_only += id.linux_lists ? 0 : 1;
    if (id.chip_a != 0) {
      CHECK(nv30_describe_chip(id.chip_a).has_value());
      CHECK(nv30_describe_chip(id.chip_b).has_value());
    }
    // A BR02 ID lies in one of the bridge's ranges (section 4).
    if (id.behind_br02) CHECK(nv30_is_br02_device(id.device));
    CHECK(nv30_find_pci_id(id.device) == &id);
  }
  CHECK(envytools_only == 4);
  const Nv30PciId* fx5800 = nv30_find_pci_id(0x0301);
  CHECK(fx5800 != nullptr && fx5800->chip_a == 0x30);
  const Nv30PciId* br02 = nv30_find_pci_id(0x00f8);
  CHECK(br02 != nullptr && br02->behind_br02 && br02->chip_a == 0x40 && br02->chip_b == 0x45);
  const Nv30PciId* unlisted = nv30_find_pci_id(0x038b);
  CHECK(unlisted != nullptr && unlisted->chip_a == 0);
  CHECK(nv30_find_pci_id(0x0dead) == nullptr);
  CHECK(nv30_find_pci_id(0x1234) == nullptr);
  CHECK(nv30_is_br02_device(0x02e3) && nv30_is_br02_device(0x00fe) && !nv30_is_br02_device(0x0140));
}

}  // namespace

int main() {
  every_row();
  table_values();
  derived_facts();
  instance_size();
  pci_ids();
  return nv30test::report("Nv30ChipTest");
}
