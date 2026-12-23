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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"

namespace hardware::nv_nv30 {
namespace {

constexpr bool one_of(uint8_t chipset, uint32_t a, uint32_t b = 0x100, uint32_t c = 0x100, uint32_t d = 0x100, uint32_t e = 0x100,
                      uint32_t f = 0x100, uint32_t g = 0x100, uint32_t h = 0x100) {
  return chipset == a || chipset == b || chipset == c || chipset == d || chipset == e || chipset == f || chipset == g || chipset == h;
}

constexpr bool is_igp(uint8_t c) { return one_of(c, 0x4c, 0x4e, 0x63, 0x67, 0x68); }

// Section 9, tile regions: 8 on NV30-NV36, NV40, NV45; 12 on NV41-NV43, NV44, NV4A, NV4E; 15 on NV46, NV47, NV49, NV4B, NV4C and 0x6x.
constexpr uint32_t tile_regions(uint8_t c) {
  if (c < 0x40 || one_of(c, 0x40, 0x45)) return 8;
  if (one_of(c, 0x41, 0x42, 0x43, 0x44, 0x4a, 0x4e)) return 12;
  return 15;
}

// Section 9, "Tiling and depth compression", the TILE row.
constexpr Nv30TileForm tile_form(uint8_t c) {
  if (c == 0x34) return Nv30TileForm::Nv10;
  if (one_of(c, 0x44, 0x4a)) return Nv30TileForm::ModeNoBank;
  if (one_of(c, 0x46, 0x4c, 0x4e) || (c & 0xf0u) == 0x60u) return Nv30TileForm::ModeBank3;
  return Nv30TileForm::Enable;
}

// The ZCOMP table: NV30/NV31, NV35, NV36 and the Curie chips with a pool (NV40-NV43, NV45, NV47, NV49, NV4B).
constexpr Nv30ZcompForm zcomp_form(uint8_t c) {
  if (one_of(c, 0x30, 0x31)) return Nv30ZcompForm::Nv30;
  if (c == 0x35) return Nv30ZcompForm::Nv35;
  if (c == 0x36) return Nv30ZcompForm::Nv36;
  if (one_of(c, 0x40, 0x41, 0x42, 0x43, 0x45, 0x47, 0x49, 0x4b)) return Nv30ZcompForm::Curie;
  return Nv30ZcompForm::None;
}

// The PGRAPH mirror table of section 9.
constexpr Nv30TileMirrors mirrors(uint8_t c) {
  Nv30TileMirrors m;
  if (c < 0x40) {
    m.first_set = 0x400900;
    m.zcomp_first = c == 0x34 ? 0 : 0x400980;
    m.rdi = true;
  } else if (one_of(c, 0x40, 0x45)) {
    m = {0x400900, 0x406900, 0x400980, 0x406980, false};
  } else if (one_of(c, 0x41, 0x42, 0x43)) {
    m = {0x400900, 0x406900, 0x4009c0, 0x4069c0, false};
  } else if (one_of(c, 0x47, 0x49, 0x4b)) {
    m = {0x400d00, 0x406900, 0x400e00, 0x4068c0, false};
  } else if (one_of(c, 0x44, 0x4a)) {
    m.first_set = 0x400900;
  } else if (c == 0x4e) {
    m.first_set = 0x400900;
    m.second_set = 0x406900;
  } else {   // NV46, NV4C, 0x63, 0x67, 0x68
    m.first_set = 0x400d00;
    m.second_set = 0x406900;
  }
  return m;
}

// Section 15, the thermal sensor table.
constexpr Nv30ThermLayout therm(uint8_t c) {
  if (one_of(c, 0x43, 0x44, 0x4a, 0x47)) return Nv30ThermLayout::Nv43;
  if (one_of(c, 0x46, 0x49, 0x4b, 0x4e, 0x4c, 0x63, 0x67, 0x68)) return Nv30ThermLayout::G70;
  return Nv30ThermLayout::None;
}

// Section 4: chips 0x40-0x45, 0x47, 0x49, 0x4a, 0x4b re-arm through the MMIO mirror, NV46 through configuration space; the Rankine chips
// and the IGPs have no known method.
constexpr Nv30MsiRearm msi(uint8_t c) {
  if (c == 0x46) return Nv30MsiRearm::ConfigSpace;
  if ((c >= 0x40 && c <= 0x45) || one_of(c, 0x47, 0x49, 0x4a, 0x4b)) return Nv30MsiRearm::MmioMirror;
  return Nv30MsiRearm::None;
}

// Section 9, address spaces: the per-vertex-unit term of the Curie instance-memory size.
constexpr uint32_t per_vs(uint8_t c) {
  if (c == 0x40) return 0x6aa0;
  if (one_of(c, 0x41, 0x42)) return 0x4f00;
  if (nv30_is_nv44_class(c)) return 0x4980;
  return 0x4a40;
}

}  // namespace

Optional<Nv30Chip> nv30_describe_chip(uint8_t chipset) {
  for (const Nv30ChipRow& row : kNv30Chips) {
    if (row.chipset != chipset) continue;
    Nv30Chip chip;
    chip.row = row;
    chip.chipset = chipset;
    chip.rankine = row.family == Nv30Family::Rankine;
    chip.curie = !chip.rankine;
    chip.nv44_class = nv30_is_nv44_class(chipset);
    chip.igp = is_igp(chipset);
    chip.native_agp = chip.rankine || one_of(chipset, 0x40, 0x45, 0x4a);
    chip.nv41_plus = chip.curie && !one_of(chipset, 0x40, 0x45);
    chip.nv43_plus = chip.curie && !one_of(chipset, 0x40, 0x41, 0x42, 0x45);
    chip.has_mpeg = row.mpeg != Nv30MpegKind::None;
    chip.has_overlay = chipset <= 0x40;
    chip.has_bar2 = chip.curie;
    chip.pbus = one_of(chipset, 0x30, 0x35) ? Nv30PbusLayout::Original : Nv30PbusLayout::Newer;
    chip.therm = therm(chipset);
    chip.msi = msi(chipset);
    chip.pci_mirror = chip.rankine ? 0x001800u : 0x088000u;
    if (chip.rankine) {
      chip.rankine_context_bytes = one_of(chipset, 0x30, 0x31) ? 0x5f48u : chipset == 0x34 ? 0x46dcu : 0x577cu;
      chip.ramin_reversal_unit = chipset == 0x34 ? 16u : 64u;
    } else {
      chip.ramin_reversal_unit = 512u * 1024u;
      chip.instance_per_vs = per_vs(chipset);
    }
    chip.tile_regions = tile_regions(chipset);
    chip.tile_base = (chip.rankine || one_of(chipset, 0x40, 0x45)) ? 0x100240u : 0x100600u;
    chip.zcomp_form = zcomp_form(chipset);
    if (chip.zcomp_form != Nv30ZcompForm::None) chip.zcomp_base = chip.tile_base == 0x100240u ? 0x100300u : 0x100700u;
    chip.tile_form = tile_form(chipset);
    // Start field: bits 31:14 on NV30-NV36, NV44, NV44A, G72 and the IGPs; bits 31:16 on NV40-NV43, NV45, G70, G71, G73.
    chip.tile_granularity = (chip.rankine || chip.nv44_class) ? 16u * 1024u : 64u * 1024u;
    chip.mirrors = mirrors(chipset);
    chip.pmpeg_tile_mirror = chip.has_mpeg;
    return chip;
  }
  return {};
}

uint32_t nv30_instance_bytes(const Nv30Chip& chip, uint32_t pbus_units) {
  constexpr uint32_t kKiB = 1024;
  if (chip.rankine) return 512 * kKiB;
  const uint32_t vs = static_cast<uint32_t>(__builtin_popcount((pbus_units >> 8) & 0xffu));   // at most 8: no overflow below
  const uint32_t bytes = 32 * (chip.instance_per_vs * vs + 16 * kKiB) + 512 * kKiB + 512 * kKiB;
  return (bytes + 4 * kKiB - 1) & ~(4 * kKiB - 1);
}

const Nv30PciId* nv30_find_pci_id(uint16_t device) {
  for (const Nv30PciId& id : kNv30PciIds) {
    if (id.device == device) return &id;
  }
  return nullptr;
}

}  // namespace hardware::nv_nv30
