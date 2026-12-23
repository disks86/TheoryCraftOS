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

// The Gen8 memory facts of docs/Hardware/Intel/Gen8Broadwell.md sections 4.1 and 9, on top of the memory-and-submission unit:
//
//  - 4.1 stolen memory and the GGTT size: the Gen8 sources for intel_mem::probe_stolen (the device's configuration space; Gen8 has
//    no bridge rows), the VGA-disable bit, and the GGTT configuration derived from the layout;
//  - 9.1 canonical 48-bit addresses;
//  - 9.3 IntelGen8AddressSpace: a context group's PPGTT, 4 levels (48 bits) on Broadwell with the PML4 in PDP0, 3 levels (32 bits) on
//    Cherryview with the four directories allocated at creation, the PAT indices of 9.3 per cache level, read-only pages, scratch at
//    every level (IntelMemPpgtt builds the tables);
//  - 9.4 the private PAT values the memory-and-submission unit programs (checked by the tests against IntelMemPat);
//  - 9.5 out-of-band TLB invalidation for the awake Gen8 engines through IntelMemTlb.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

namespace hardware::intel_gen8 {

using intel_mem::CacheLevel;
using intel_mem::MemStatus;

// ---------------------------------------------------------------- 4.1
inline constexpr uint32_t kGmchControl = 0x50;              // GGC, 16 bits
inline constexpr uint32_t kBdsm = 0x5c;                     // bits 31:20: base of stolen memory
inline constexpr uint16_t kGmchVgaDisable = 1u << 1;
inline constexpr uint64_t kBar0Bytes = 16ull << 20;         // registers below 8 MiB, GGTT entries above
inline constexpr uint64_t kGgttWindowOffset = 8ull << 20;
inline constexpr uint64_t kGgttWindowBytes = 8ull << 20;

constexpr bool gen8_vga_disabled(uint16_t gmch_control) { return (gmch_control & kGmchVgaDisable) != 0; }

// Stolen memory and the GGTT size of 4.1 from the device's configuration space (`config`: offsets 0x50 and 0x5c) and
// GEN6_STOLEN_RESERVED through `uncore`. `aperture_bytes`: the length of BAR 2. `virtualized`: the device is assigned to a virtual machine
// (stolen memory is then not usable). The decode is intel_mem::probe_stolen's; the status is its.
[[nodiscard]] MemStatus gen8_probe_stolen(const intel_mem::IntelMemDevice& device, intel_mem::IntelMemUncore& uncore, driver::IRegisterSpace& config,
                                          uint64_t aperture_bytes, bool virtualized, intel_mem::StolenLayout* out);

// The GGTT of a probed layout (9.2): every entry, the mappable part is BAR 2, unused entries point at `scratch_bus`, the window is mapped
// write-combining (so updates end with the GFX_FLSH_CNTL write), the firmware framebuffer's entries [preserve_start, + preserve_bytes)
// kept. No GuC on Gen8.
intel_mem::GgttConfig gen8_ggtt_config(const intel_mem::StolenLayout& layout, uint64_t aperture_bytes, uint64_t scratch_bus, uint64_t preserve_start = 0,
                                       uint64_t preserve_bytes = 0);

// ---------------------------------------------------------------- 9.1
inline constexpr uint64_t kGen8PpgttBytesBroadwell = 1ull << 48;
inline constexpr uint64_t kGen8PpgttBytesCherryview = 1ull << 32;
// The canonical form of a 48-bit address: bits 63:48 copies of bit 47.
constexpr uint64_t gen8_canonical(uint64_t address) {
  // C++20 defines the right shift of a negative value as arithmetic: bit 47 (now bit 63) is copied down.
  return static_cast<uint64_t>(static_cast<int64_t>(address << 16) >> 16);
}
// The 48-bit address a canonical one stands for; false if `address` is not canonical.
[[nodiscard]] constexpr bool gen8_decanonical(uint64_t address, uint64_t* out) {
  if (gen8_canonical(address) != address) [[unlikely]] return false;
  *out = address & ((1ull << 48) - 1);
  return true;
}

// ---------------------------------------------------------------- 9.4
inline constexpr uint32_t kPatBroadwellLow = 0x000a0907, kPatBroadwellHigh = 0x3b2b1b0b;
inline constexpr uint32_t kPatCherryviewLow = 0x00000040, kPatCherryviewHigh = 0x40404040;
struct Gen8Pat {
  uint32_t low, high;   // PRIVATE_PAT 0x40e0 (entries 0 to 3), 0x40e4 (4 to 7)
};
constexpr Gen8Pat gen8_pat(Gen8Platform platform) {
  return platform == Gen8Platform::Broadwell ? Gen8Pat{kPatBroadwellLow, kPatBroadwellHigh} : Gen8Pat{kPatCherryviewLow, kPatCherryviewHigh};
}
// The PAT entry a PTE selects for a cache level (9.3): 4 cached (LLC, Cherryview snooped), 3 uncached, 2 write-through for display.
constexpr uint32_t gen8_pat_index(CacheLevel cache) {
  return cache == CacheLevel::Cached ? 4u : cache == CacheLevel::Uncached ? 3u : 2u;
}
// The PTE cache bits of a PAT index: bit 3 PWT (index bit 0), bit 4 PCD (bit 1), bit 7 (bit 2).
constexpr uint64_t gen8_pte_pat_bits(uint32_t index) {
  return (uint64_t{index & 1u} << 3) | (uint64_t{(index >> 1) & 1u} << 4) | (uint64_t{(index >> 2) & 1u} << 7);
}

// ---------------------------------------------------------------- 9.5
// Out-of-band invalidation after pages that will be freed were unmapped: bit 0 of each awake engine's TLB control register (RTCR,
// M1TCR, M2TCR, BTCR, VTCR), then the poll (100 us busy, 4 ms in all). An empty mask does nothing. BadArgument for an engine the
// device lacks; NoWake, Timeout or Dead from the hardware.
[[nodiscard]] MemStatus gen8_invalidate_tlbs(intel_mem::IntelMemTlb& tlb, const Gen8DeviceInfo& device, Gen8EngineMask awake);

// ---------------------------------------------------------------- 9.3
class IntelGen8AddressSpace {
 public:
  IntelGen8AddressSpace(const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device, allocators::IAllocator& allocator);
  IntelGen8AddressSpace(const IntelGen8AddressSpace&) = delete;
  IntelGen8AddressSpace& operator=(const IntelGen8AddressSpace&) = delete;

  // The scratch structure and the root (Broadwell: the PML4; Cherryview: the four directories as well). OutOfMemory on failure, with
  // nothing left allocated.
  [[nodiscard]] MemStatus initialize();
  bool ready() const { return ready_; }

  // 2^48 bytes (Broadwell) or 2^32 (Cherryview).
  uint64_t space_bytes() const { return cherryview_ ? kGen8PpgttBytesCherryview : kGen8PpgttBytesBroadwell; }
  // Context descriptor addressing mode (10.3): 1 legacy 32-bit (Cherryview), 3 legacy 64-bit (Broadwell).
  bool legacy_32bit() const { return cherryview_; }

  // Maps [address, address + bytes) to contiguous physical memory with 4 KiB pages (1.3: the only page size Gen8 uses). `address` may be
  // given in canonical form. BadArgument for a range outside the space, unaligned, empty or wrapping; AlreadyMapped-style failures come
  // from IntelMemPpgtt (nothing is changed on failure).
  [[nodiscard]] MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache, bool read_only = false);
  // Back to scratch. The caller invalidates the TLBs (gen8_invalidate_tlbs) before it frees the pages.
  [[nodiscard]] MemStatus unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const;
  // The PTE over `address` (scratch when unmapped); false outside the space.
  [[nodiscard]] bool pte(uint64_t address, uint64_t* entry) const;

  // The four PDP values of the context image (10.5): Broadwell PDP0 = the PML4, PDP1..3 = 0; Cherryview the four directories.
  // False before initialize().
  [[nodiscard]] bool context_pdps(uint64_t (&pdp)[4]) const;

  intel_mem::IntelMemPpgtt& tables() { return tables_; }

 private:
  [[nodiscard]] bool range_ok(uint64_t address, uint64_t bytes, uint64_t* start) const;

  bool cherryview_;
  intel_mem::IntelMemPpgtt tables_;
  bool ready_ = false;
};

}  // namespace hardware::intel_gen8
