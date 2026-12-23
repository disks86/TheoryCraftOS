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

// Bus resources and memory of a Gen11 GT (docs/Hardware/Intel/Gen11IceLake.md sections 4, 9.1 to 9.3), on intel_mem's stolen probe,
// GGTT, PPGTT and TLB code:
//
//  - the BAR 0 layout (16 MiB: MMIO in the lower 8 MiB, the GGTT's 8-byte entries in the upper 8 MiB) and the BAR 2 aperture;
//  - the memory probe (GMCH control at config 0x50, BDSM at config 0xC0/0xC4, STOLEN_RESERVED 0x1082C0) with the Gen11 checks: the GGTT
//    fits the upper half of BAR 0, the first stolen page is left unused;
//  - the GGTT configuration: plain uncached 64-bit stores (never write-combined, 4), the firmware framebuffer's entries kept, the
//    aperture as the mappable part;
//  - the 39-bit DMA limit on every address handed to the GPU (4);
//  - the per-process tables: 4 levels on every part, addresses below 2^48 on Ice Lake and below 2^36 (64 GiB) on Elkhart/Jasper Lake, the
//    PAT index of each cache level (cached 4, uncached 3, display 2), no read-only mappings (9.1);
//  - the per-engine TLB invalidation registers of 9.3.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

namespace hardware::intel_icl {

// Section 4.
inline constexpr uint64_t kBar0Bytes = 16 * intel_mem::kMiB;
inline constexpr uint64_t kMmioBytes = 8 * intel_mem::kMiB;      // registers: BAR 0 + 0 .. 8 MiB
inline constexpr uint64_t kGttWindowOffset = 8 * intel_mem::kMiB; // GGTT entry n at BAR 0 + 8 MiB + 8n
inline constexpr uint64_t kGttWindowBytes = 8 * intel_mem::kMiB;
inline constexpr uint32_t kGgttEntryBytes = 8;
inline constexpr uint32_t kDmaAddressBits = 39;
inline constexpr uint64_t kDmaLimit = uint64_t{1} << kDmaAddressBits;
inline constexpr uint32_t kGmchControl = 0x50;                    // config, 16 bits: GGMS 7:6, GMS 15:8
inline constexpr uint32_t kBdsmLow = 0xC0, kBdsmHigh = 0xC4;      // config: base of data stolen memory (low 20 bits are flags)
inline constexpr uint32_t kDsmBaseMirror = 0x1080C0;              // MMIO copy of BDSM
inline constexpr uint64_t kWopcmBytes = 2 * intel_mem::kMiB;      // with the GuC: the first 2 MiB of the GGTT (4, 8)
inline constexpr uint64_t kStolenPage = 4096;

// Whether [address, address + bytes) lies below 2^39 (section 4: every page handed to the GPU). False for an empty or wrapping range.
constexpr bool dma_range_ok(uint64_t address, uint64_t bytes) {
  return bytes != 0 && address < kDmaLimit && bytes <= kDmaLimit - address;
}

// What the family unit knows about the PCI function before the probe.
struct IclBusResources {
  uint64_t bar0_bytes = 0;            // must be 16 MiB
  uint64_t bar2_bytes = 0;            // the aperture (0: not assigned)
  driver::IRegisterSpace* config = nullptr;   // the function's configuration space
};

struct IclMemoryLayout {
  intel_mem::StolenLayout stolen;
  uint64_t aperture_bytes = 0;        // the mappable part of the GGTT (at most the GGTT itself)
  uint64_t stolen_first_usable = 0;   // the first stolen byte a driver allocates from (the first page skipped), 0 when none
  uint64_t stolen_usable_bytes = 0;
};

// Section 4 and 9.1. BadArgument without a configuration space or with a BAR 0 that is not 16 MiB; Invalid when GGMS asks for more GGTT
// than the upper half of BAR 0 holds or for none at all; the probe's own status otherwise (Dead for an all-ones BDSM).
[[nodiscard]] intel_mem::MemStatus probe_memory(const IclDevice& device, intel_mem::IntelMemUncore& uncore, const IclBusResources& bus,
                                                IclMemoryLayout* out);

// The GGTT configuration (7.1 step 7): every entry from the probe, the aperture mappable, scratch pages for the unused entries, no
// write combining, and the firmware framebuffer's range [fb_start, fb_start + fb_bytes) kept (fb_bytes 0: none). `guc` reserves WOPCM.
intel_mem::GgttConfig ggtt_config(const IclMemoryLayout& layout, uint64_t scratch_bus, uint64_t fb_start, uint64_t fb_bytes, bool guc);

// 9.1: the PAT index a leaf uses for a cache level (bits 7, 4, 3 of the leaf entry: PAT, PCD, PWT).
uint32_t pat_index(intel_mem::CacheLevel cache);
// The usable PPGTT addresses: 48 bits on Ice Lake, 36 on Elkhart/Jasper Lake (the tables are 4-level on all three).
uint64_t ppgtt_limit(IclPlatform platform);

// One per-process address space.
class IntelIclPpgtt {
 public:
  IntelIclPpgtt(const IclDevice& device, allocators::IAllocator& allocator);
  IntelIclPpgtt(const IntelIclPpgtt&) = delete;
  IntelIclPpgtt& operator=(const IntelIclPpgtt&) = delete;

  // Scratch structure and PML4. OutOfMemory when the tables cannot be allocated.
  [[nodiscard]] intel_mem::MemStatus initialize();
  // BadArgument for an address range past the platform's limit or a physical range past 2^39, or a read-only request (9.1: read-only
  // mappings fault incorrectly on Gen11); otherwise the mapping as intel_mem makes it with the PAT index of `cache`.
  [[nodiscard]] intel_mem::MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, intel_mem::CacheLevel cache,
                                         intel_mem::PageSize size = intel_mem::PageSize::Size4K, bool read_only = false);
  [[nodiscard]] intel_mem::MemStatus unmap(uint64_t address, uint64_t bytes);
  // PDP0 of the context image (10.2): the PML4 address.
  uint64_t pml4() const { return tables_.root(); }
  uint64_t limit() const { return limit_; }
  intel_mem::IntelMemPpgtt& tables() { return tables_; }

 private:
  intel_mem::IntelMemPpgtt tables_;
  uint64_t limit_;
};

// 9.3: the TLB invalidation register of an engine (bit 0 written, then polled until it clears). False for an engine the topology lacks.
// The document names two video registers (0x4264, 0x4268) for at most two VDBOXes, VCS0 and VCS2: the first present VDBOX takes the
// first register, the second the second (status file, readings).
[[nodiscard]] bool tlb_register(const IclTopology& topology, IclEngine engine, uint32_t* offset);
// Invalidates the TLBs of every engine present (intel_mem's sequence with all wells held: write, then 100 us busy plus 4 ms poll).
[[nodiscard]] intel_mem::MemStatus invalidate_tlbs(intel_mem::IntelMemTlb& tlb, const IclTopology& topology);

// The GTT workarounds of 7.1 step 8 and 9.3, once at start: L3_LRA_1_GPGPU (0x4DD4) = 0x67F1427F, then GTT_CACHE_EN (0x4024) = 0.
// intel_mem writes 0xF0007FFF to GTT_CACHE_EN unless the caller uses 2 MiB pages; Gen11 always wants 0, so that is what is passed.
// NoWake when the GT well cannot be woken.
[[nodiscard]] intel_mem::MemStatus apply_gtt_workarounds(intel_mem::IntelMemUncore& uncore);
inline constexpr uint32_t kL3LraGpgpu = 0x4DD4, kL3LraGpgpuValue = 0x67F1427F;
inline constexpr uint32_t kGttCacheEnable = 0x4024, kGttCacheEnableValue = 0;

}  // namespace hardware::intel_icl
