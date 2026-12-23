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

// The memory configuration of an Intel GPU (docs/Hardware/Intel/MemoryAndSubmission.md 4.2, 8, 9.1): the stolen size and the GTT size
// from the GMCH control word, the base of stolen memory, the reserved area at its top, the GuC WOPCM size, and the gen 2 to 4 GTT that
// may sit inside stolen memory.
//
// Configuration spaces are given as register spaces (offsets are configuration-space offsets): the host bridge 00:00.0 (gen 2 to 5), its
// function 1 (i85x), and the graphics device itself.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_mem {

class IntelMemUncore;

inline constexpr uint64_t kKiB = 1024, kMiB = 1024 * 1024, kGiB = 1024 * 1024 * 1024;

// Configuration-space and MMIO offsets of 4.2, 9.1.
inline constexpr uint32_t kI830GmchControl = 0x52;       // bridge, 16 bits (gen 2 to 5)
inline constexpr uint32_t kSnbGmchControl = 0x50;        // device, 16 bits (gen 6 and later)
inline constexpr uint32_t kBsm = 0x5c;                   // device, 32 bits (gen 3 to 10)
inline constexpr uint32_t kBsmLow = 0xc0, kBsmHigh = 0xc4;   // device (gen 11 and later)
inline constexpr uint32_t kGgc = 0x108040;               // MMIO (Meteor Lake and later)
inline constexpr uint32_t kDsmBase = 0x1080c0;           // MMIO, 64 bits (discrete)
inline constexpr uint32_t kGsmBase = 0x108100;           // MMIO, 64 bits
inline constexpr uint32_t kStolenReserved = 0x1082c0;    // MMIO (gen 6 and later; 64 bits from gen 11)
inline constexpr uint32_t kCtgStolenReserved = 0x10034;  // MMIO (GM45)
inline constexpr uint32_t kElkStolenReserved = 0x10048;  // MMIO (G45 and the other desktop G4x)
inline constexpr uint32_t kMtlPcodeStolenAccess = 0x138914;
inline constexpr uint32_t kMtlGscPsmiBaseLow = 0x880c, kMtlGscPsmiBaseHigh = 0x8810;   // media GT
inline constexpr uint32_t kXehpTile0AddrRange = 0x4900;  // multicast; bits 15:8 local memory size in GiB (DG2)
inline constexpr uint32_t kPgtblCtl = 0x2020;
inline constexpr uint32_t kPgtblCtl2 = 0x20c4;
inline constexpr uint64_t kGsmBytes = 8 * kMiB;          // Meteor Lake and later: the GSM at the start of BAR 2

// The GMCH control word: where it lives on this platform.
enum class GmchSource : uint8_t {
  Bridge,         // host bridge config 0x52 (gen 2 to 5)
  Device,         // graphics device config 0x50 (gen 6 to 12.10, and DG1)
  Ggc,            // MMIO 0x108040 (Meteor Lake and later, integrated)
  Fixed,          // 12.50 and later discrete: an 8 MiB GTT, stolen from DSMBASE
};
GmchSource gmch_source(const IntelMemDevice& device);

// 9.1: the stolen size the GMS field gives. Invalid for a code the document does not list. On i830/i845G code 1 ("local memory") gives 0.
[[nodiscard]] MemStatus decode_stolen_size(const IntelMemDevice& device, uint32_t control, uint64_t* bytes);
// 9.1: the size of the GTT itself (the table, in bytes). `pgtbl_ctl` is read on 965 only; `aperture_bytes` is the aperture BAR's length
// (i85x, i865, gen 3), ignored where the control word decides.
[[nodiscard]] MemStatus decode_gtt_size(const IntelMemDevice& device, uint32_t control, uint32_t pgtbl_ctl, uint64_t aperture_bytes, uint64_t* gtt_bytes);
// i830 and i845G: the aperture is 64 MiB when bit 0 of the control word is set, else 128 MiB.
constexpr uint64_t i830_aperture_bytes(uint32_t control) { return (control & 1u) ? 64 * kMiB : 128 * kMiB; }
// Entries (GTT size / entry size) and the GGTT address space (entries x 4 KiB, capped at 4 GiB).
uint64_t ggtt_entries(const IntelMemDevice& device, uint64_t gtt_bytes);
uint64_t ggtt_address_space(const IntelMemDevice& device, uint64_t gtt_bytes);
// 965 PGTBL_CTL bits 3:1 size code (5.2), and the inverse used on G4x and Ironlake to rewrite it. 0 / false for a code with no size.
uint64_t pgtbl_size_bytes(uint32_t code);
[[nodiscard]] bool pgtbl_size_code(uint64_t gtt_bytes, uint32_t* code);
// The GTT's bus address from PGTBL_CTL: bits 31:12, plus bits 7:4 as address bits 35:32 on gen 4 and later.
uint64_t pgtbl_gtt_address(const IntelMemDevice& device, uint32_t pgtbl_ctl);
// 8: the GuC WOPCM size from STOLEN_RESERVED bits 9:7 (the xe-era parts). Invalid for codes 4 and 7.
[[nodiscard]] MemStatus decode_wopcm_size(uint64_t stolen_reserved, uint64_t* bytes);

struct StolenSources {
  driver::IRegisterSpace* bridge = nullptr;            // 00:00.0 configuration space (gen 2 to 5)
  driver::IRegisterSpace* bridge_function1 = nullptr;  // 00:00.1 configuration space (i85x: DRB3)
  driver::IRegisterSpace* device = nullptr;            // the graphics device's configuration space
  IntelMemUncore* media = nullptr;                     // the media GT (Meteor Lake and Arrow Lake: the GSC PSMI buffer)
  uint64_t aperture_bytes = 0;                         // length of the aperture BAR (gen 2 except i830/i845G, gen 3)
  uint64_t bar2_base = 0;                              // Meteor Lake and later integrated: bus address of BAR 2 (GSM, then stolen)
  uint64_t local_memory_bytes = 0;                     // DG1: the length of BAR 2. DG2 and later: 0 to read XEHP_TILE0_ADDR_RANGE
  bool virtualized = false;                            // the device is assigned to a virtual machine
};

struct StolenLayout {
  uint32_t control = 0;                // the GMCH control word as read (0 for Fixed)
  uint64_t gtt_bytes = 0;              // the table itself
  uint64_t ggtt_entries = 0;
  uint64_t ggtt_bytes = 0;             // the GGTT address space
  uint64_t stolen_base = 0;            // a bus address; on discrete parts an offset into local memory
  uint64_t stolen_bytes = 0;           // after the GTT exclusion (gen 2 to 4)
  bool stolen_in_local_memory = false; // DG1, DG2 and later discrete
  bool stolen_through_bar2 = false;    // Meteor Lake and later: reached through BAR 2 only
  bool direct_stolen_access = false;   // Wa_22018444074: reached at GSMBASE + 8 MiB instead
  uint64_t gsm_base = 0;               // GSMBASE when direct_stolen_access
  bool stolen_usable = false;          // false in a virtual machine, with VT-d before gen 8, with no stolen memory, or a bad reserved range
  uint64_t reserved_base = 0;          // the firmware's area at the top of stolen memory: [reserved_base, stolen end)
  uint64_t reserved_bytes = 0;
  uint64_t gtt_in_stolen_base = 0;     // gen 2 to 4: the GTT inside stolen memory, taken out
  uint64_t gtt_in_stolen_bytes = 0;
  uint64_t wopcm_bytes = 0;            // xe-era parts: the GuC WOPCM size; 0 elsewhere
  uint64_t stolen_end() const { return stolen_base + stolen_bytes; }
  // What a driver may allocate from: stolen memory below the reserved area.
  uint64_t allocatable_bytes() const { return stolen_usable ? (reserved_bytes ? reserved_base - stolen_base : stolen_bytes) : 0; }
};

// Reads the memory configuration (7 step 4). Gen 2 to 5 need `bridge` (and `bridge_function1` on i85x); gen 3 and later need `device`
// (not on Meteor Lake and later or discrete 12.50+). On G4x and Ironlake this also rewrites PGTBL_CTL bits 3:1 to the GMCH size, after
// clearing PGTBL_CTL2 bit 0 (9.1). Dead if a register reads all-ones, Invalid for an unknown size code.
[[nodiscard]] MemStatus probe_stolen(const IntelMemDevice& device, IntelMemUncore& uncore, const StolenSources& sources, StolenLayout* out);

}  // namespace hardware::intel_mem
