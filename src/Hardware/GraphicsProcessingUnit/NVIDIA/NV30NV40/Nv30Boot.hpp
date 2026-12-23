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

// The first steps of bring-up (docs/Hardware/Nvidia/NV30NV40.md section 7, steps 2 to 5, 7 and 11, and the NV30/NV31/NV35 memory
// timing): the MMIO endian switch, identification and the crystal, the PMC enables with the TurboCache window or the ROM shadow, the
// pre-POST check on head 0's CRTC, the memory size, type and partitions, and the per-chip PFB set-up.
//
// Every function here takes BAR0 as an IRegisterSpace and runs with no channel or engine activity; none allocates. The VGA ports go through
// the DisplayEvo unit's NvEvoNv04Vga (CR1F lock, CR44 owner), so the caller serializes them with its display lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"

namespace hardware::nv_nv30 {

// ---- Step 2: endianness ----

struct Nv30Endian {
  uint32_t boot1 = 0;              // BOOT1 as first read
  bool switch_works = true;        // false: BOOT1 read neither 0 nor 0x01000001, the switch does not work and the chip is taken as little-endian
  bool mmio_big_endian = false;    // the order the MMIO interface had before the call
  bool switched = false;           // the call wrote BOOT1
};

// Puts the MMIO interface into the host's byte order. Writes BOOT1 only when the order differs from the host's, reads BOOT0 once and checks
// that BOOT1 reads the wanted value. NoDevice when it does not (give up on the device) or BAR0 reads all-ones.
[[nodiscard]] Nv30Status nv30_set_endianness(driver::IRegisterSpace& bar0, bool host_big_endian, Nv30Endian* out);

// ---- Step 3: identification ----

struct Nv30Identity {
  uint32_t boot0 = 0;
  uint8_t chipset = 0;      // (boot0 & 0x1ff00000) >> 20, a value of the chip table
  uint8_t revision = 0;     // boot0 bits 7:0
  uint32_t straps = 0;      // PEXTDEV 0x101000
  uint32_t crystal_khz = 0;
};

// The crystal from the strap register (section 1): mask 0x00400040, 0 = 13.5 MHz, 0x40 = 14.318 MHz, 0x400000 = 27 MHz, both = 25 MHz.
constexpr uint32_t nv30_crystal_khz(uint32_t straps) {
  switch (straps & 0x00400040u) {
    case 0x00000000u: return 13500;
    case 0x00000040u: return 14318;
    case 0x00400000u: return 27000;
    default: return 25000;
  }
}

// Reads BOOT0 and the straps. NoDevice when BAR0 reads all-ones; Unsupported for a chipset outside the chip table (section 1: refuse it).
[[nodiscard]] Nv30Status nv30_identify(driver::IRegisterSpace& bar0, Nv30Identity* out);

// ---- Step 4: PMC ----

// ENABLE = 0xffffffff, then on the NV44-class chips the TurboCache host-memory window (0x001700 = 0x001704... from the VRAM size word),
// on the others the ROM shadow word 0x001850 = 1 (which also keeps video output enabled).
void nv30_pmc_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0);

// Resets one engine by clearing and setting its PMC ENABLE bit (section 15: 0x2 PMPEG, 0x100 PFIFO, 0x1000 PGRAPH). BadArgument for a mask
// that is not exactly one of those three.
[[nodiscard]] Nv30Status nv30_reset_engine(driver::IRegisterSpace& bar0, uint32_t enable_bit);

// ---- Step 5: pre-POST check ----

struct Nv30VgaSaved {
  uint8_t lock = 0;     // CR1F as read at load
  uint8_t owner = 0;    // CR44 of head 0 as read at load
};

struct Nv30PostCheck {
  Nv30VgaSaved saved;
  uint32_t htotal = 0;  // head 0's horizontal total from CR06, CR07, CR25, CR41
  bool posted = false;  // htotal != 0: the BIOS has POSTed the chip
};

// Head 0's horizontal total as step 5 assembles it: CR06 | (CR07 & 0x01) << 8 | (CR07 & 0x20) << 4 | (CR25 & 0x01) << 10 | (CR41 & 0x01) << 11.
uint32_t nv30_head0_htotal(nv_evo::NvEvoNv04Vga& vga);

// Sets PMC ENABLE bit 0 (the I2C lines), unlocks the extended CRTC registers, saves the lock state and the owner and writes owner 0, then
// reads the horizontal total. NoDevice when the CRTC port reads all-ones (CR44 or the totals 0xff in every register).
[[nodiscard]] Nv30Status nv30_pre_post_check(driver::IRegisterSpace& bar0, nv_evo::NvEvoNv04Vga& vga, Nv30PostCheck* out);

// At unload: CR44 back to the saved owner, then CR1F locked again unless the saved CR1F read the unlock key (what CR1F reads back is not
// in the document; status file, open gaps).
void nv30_vga_restore(nv_evo::NvEvoNv04Vga& vga, const Nv30VgaSaved& saved);

// ---- Step 7: memory ----

enum class Nv30RamType : uint8_t { Unknown, Sdram, Ddr1, Ddr2, Gddr2, Gddr3 };
const char* nv30_ram_type_name(Nv30RamType type);

struct Nv30Memory {
  uint64_t vram_bytes = 0;        // 0x10020c & 0xff000000
  uint32_t partitions = 0;        // (CFG0 & 3) + 1
  Nv30RamType type = Nv30RamType::Unknown;
};

// VRAM size, partitions and type from the registers of section 5 (0x001218 on NV3x, NV40, NV45; 0x100474 on NV41-NV44-class chips;
// 0x100914 on NV49 and NV4B; unknown on the C51-style IGPs). BadArgument when the size word reads 0 (no VRAM: an unprogrammed controller).
[[nodiscard]] Nv30Status nv30_detect_memory(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Memory* out);

// ---- Step 11: PFB ----

// The NV30/NV31/NV35 memory timing words (section 7): sets of reference words from 0x1003d0 with the NV31/NV35 bias from 0x00122c.
// Unsupported on every other chip (only these three do it).
[[nodiscard]] Nv30Status nv30_memory_timing(const Nv30Chip& chip, driver::IRegisterSpace& bar0);

// The word that `ref(k, i)` of section 7 computes, for the tests and for the timing above.
uint32_t nv30_timing_reference(const Nv30Chip& chip, driver::IRegisterSpace& bar0, uint32_t input, uint32_t k, uint32_t i);

// The per-chip PFB step: NV30/NV31/NV35 the memory timing; NV40/NV45 clear 0x10033c bit 15; NV41-NV43, NV47, NV49, NV4B 0x100800 = 1;
// the NV44-class chips 0x100850 = 0x80000000 then 0x100800 = 1. NV34 and NV36 have no PFB step. Clearing the tile regions is the tiling
// code's (it needs PFIFO paused and PGRAPH idle).
void nv30_pfb_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_nv30
