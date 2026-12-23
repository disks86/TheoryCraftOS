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

// The facts of one NV30/NV40-family chip that every other part of the unit branches on (docs/Hardware/Nvidia/NV30NV40.md sections 1, 4,
// 5, 9, 12, 13, 15): the row of the generated chip table plus the rules the document states in prose (the NV44-class rule, the PBUS
// interrupt layout, tile regions, depth compression, the thermal sensor layout, the MSI re-arm method, the instance-memory reversal unit).
//
// Where the document says "NV41 and later" for a feature this unit counts NV45 with NV40: NV45 is NV40 silicon behind a BR02 bridge
// (section 1), so it gets NV40's PTIMER source and has no MMIO-fault reporting. That is a decision, listed in the status file.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Tables.generated.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

// Section 5, PBUS INTR: the original layout (NV30, NV35) or the newer one (NV31, NV34, NV36 and every Curie chip).
enum class Nv30PbusLayout : uint8_t { Original, Newer };

// Section 15, "Thermal sensor (Curie)": no on-die sensor, the 8-bit NV43 layout, or the 14-bit G70 layout. G70 (0x47) is in the 8-bit
// group as the mainline driver has it (section 19 lists the disagreement).
enum class Nv30ThermLayout : uint8_t { None, Nv43, G70 };

// Section 4, "Interrupt": how the chip is re-armed after an MSI (byte 0xff to PCI configuration 0x68), or None when no method is known
// and the chip runs with INTx.
enum class Nv30MsiRearm : uint8_t { None, MmioMirror, ConfigSpace };

// Section 9, "Tiling and depth compression": the TILE register form.
enum class Nv30TileForm : uint8_t {
  Nv10,          // NV34: 0x80000000 | start (the mainline driver's layout; envytools disagrees, section 19)
  Enable,        // NV30-NV36 except NV34, NV40-NV43, NV45, NV47, NV49, NV4B: start | 1, bit 4 for zeta
  ModeNoBank,    // NV44, NV4A: start | 1, no bank offset
  ModeBank3,     // NV46, NV4C, NV4E, 0x6x: start | 1, bit 3 for zeta
};

// Section 9, "Tiling and depth compression": the ZCOMP value form, or None for the chips without a tag pool.
enum class Nv30ZcompForm : uint8_t { None, Nv30, Nv35, Nv36, Curie };

// Which PGRAPH tile mirrors a chip writes (section 9, the PGRAPH mirror table).
struct Nv30TileMirrors {
  uint32_t first_set = 0;       // 0x400900 or 0x400d00 (TILE at +0, TLIMIT +4, TSIZE +8, 16-byte stride)
  uint32_t second_set = 0;      // 0x406900, or 0 when the chip writes only the first set
  uint32_t zcomp_first = 0;     // 0x400980 / 0x4009c0 / 0x400e00, 0 without depth compression
  uint32_t zcomp_second = 0;    // 0x406980 / 0x4069c0 / 0x4068c0, 0 without
  bool rdi = false;             // Rankine: also through RDI (0x00ea0010 + 4i address, 0x00ea0030 limit, 0x00ea0050 pitch, 0x00ea0090 ZCOMP)
};

struct Nv30Chip {
  Nv30ChipRow row{};
  uint8_t chipset = 0;
  bool rankine = false;
  bool curie = false;
  bool nv44_class = false;          // the 0x4497 3D class rule of section 1
  bool igp = false;                 // 0x4c, 0x4e, 0x63, 0x67, 0x68
  bool native_agp = false;          // NV40, NV45, NV44A (Curie) and the Rankine chips: no configuration space at 0x100 and above on the Curie ones
  bool nv41_plus = false;           // "NV41 and later": NV41-NV4E and 0x6x, NV45 excluded (see the header comment)
  bool nv43_plus = false;           // THERM_THRS_HIGH (PBUS INTR bit 18)
  bool has_mpeg = false;
  bool has_overlay = false;         // PVIDEO driven (chips up to 0x40, section 13)
  bool has_bar2 = false;            // the instance-memory aperture (Curie)
  Nv30PbusLayout pbus = Nv30PbusLayout::Newer;
  Nv30ThermLayout therm = Nv30ThermLayout::None;
  Nv30MsiRearm msi = Nv30MsiRearm::None;
  uint32_t pci_mirror = 0;          // MMIO base of the PCI configuration mirror: 0x001800 (NV3x), 0x088000 (NV4x)
  uint32_t rankine_context_bytes = 0;   // 0x5f48 / 0x46dc / 0x577c on Rankine, 0 on Curie (the context program sizes Curie's)
  uint32_t ramin_reversal_unit = 0;     // section 6: 64 (NV30, NV31, NV35, NV36), 16 (NV34), 512 KiB (Curie)
  uint32_t instance_per_vs = 0;         // section 9: per-vertex-unit context bytes of the Curie instance sizing, 0 on Rankine
  uint32_t tile_regions = 0;        // 8, 12 or 15
  uint32_t tile_base = 0;           // PFB TILE(0): 0x100240 or 0x100600
  uint32_t zcomp_base = 0;          // PFB ZCOMP(0): 0x100300 or 0x100700, 0 without depth compression
  Nv30TileForm tile_form = Nv30TileForm::Enable;
  Nv30ZcompForm zcomp_form = Nv30ZcompForm::None;
  uint32_t tile_granularity = 0;    // section 9 register fields: 16 KiB (start >> 14) or 64 KiB (start >> 16)
  Nv30TileMirrors mirrors{};
  bool pmpeg_tile_mirror = false;   // the PMPEG mirror at 0x00b000 (the chips with PMPEG)

  bool is(uint8_t value) const { return chipset == value; }
};

// The description of `chipset` (BOOT0 bits 28:20); empty for a chipset this family does not have (section 1: refuse it).
[[nodiscard]] Optional<Nv30Chip> nv30_describe_chip(uint8_t chipset);

// The NV44-class rule of section 1, for any chipset of the two families.
constexpr bool nv30_is_nv44_class(uint8_t chipset) {
  return (chipset & 0xf0u) == 0x60u || ((chipset & 0xf0u) == 0x40u && ((0x0aafu >> (chipset & 0xfu)) & 1u) == 0);
}

// Section 9, address spaces: the bytes reserved for instance memory at the end of VRAM. Rankine 512 KiB; Curie
// round_up(32 * (per_vs * vs + 16 KiB) + 512 KiB + 512 KiB, 4 KiB) with vs the set bits of PBUS 0x001540 bits 15:8 (`pbus_units`).
uint32_t nv30_instance_bytes(const Nv30Chip& chip, uint32_t pbus_units);

// The PCI ID list entry of `device` (vendor 0x10de), or nullptr when the companion does not list it.
const Nv30PciId* nv30_find_pci_id(uint16_t device);

// Section 4: the device IDs of the BR02 bridge, which shows its own ID in front of the chip.
constexpr bool nv30_is_br02_device(uint16_t device) { return (device & 0x0ff0u) == 0x00f0u || (device & 0x0ff0u) == 0x02e0u; }

// Section 4, "Interrupt": whether MSI may be used. Only on chips with a known re-arm method, not behind a BR02 bridge, never on a
// big-endian host.
constexpr bool nv30_msi_allowed(const Nv30Chip& chip, uint16_t pci_device, bool host_big_endian) {
  return chip.msi != Nv30MsiRearm::None && !nv30_is_br02_device(pci_device) && !host_big_endian;
}

}  // namespace hardware::nv_nv30
