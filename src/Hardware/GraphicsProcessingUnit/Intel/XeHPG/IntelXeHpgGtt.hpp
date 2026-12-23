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

// The GTT rules of this family on top of the memory-and-submission unit (docs/Hardware/Intel/XeHPG.md 9.3, 9.4, 9.5, 9.8):
//
//  - GGTT (9.3): the IntelMemGgtt configuration (a 4 GiB table at BAR 0 + 8 MiB, every unused entry on a scratch page, GuC objects in
//    [WOPCM, 0xfee00000), the uncached GTT mapping), the placement of objects (64 KiB granularity for local memory on DG2), the entry
//    encoding with the device-memory and PAT bits, and the invalidation after valid entries changed: GUC_TLB_INV_CR (0xcee8 bit 0) on
//    each GT before the GuC is up, the GuC's "TLB invalidation, GuC/GGTT" request through IXeHpgGucTlb once it runs;
//  - PPGTT (9.4): the options (48 bits, four levels, a scratch page behind unmapped addresses: Wa_22014953428) and the page-size rule
//    for local memory (64 KiB or larger; IntelMemPpgtt sets PS64 and never uses compact tables on 12.55 and later);
//  - PAT (9.5): the expected table of each GT, programmed through IntelMemPat and verified by reading every entry back;
//  - TLB invalidation by register (9.8) for the awake engines of a GT, through IntelMemTlb (which holds every forcewake domain, writes
//    the per-class register, multicast on the primary GT, and polls 100 us busy then up to 4 ms).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgEngines.hpp"

namespace hardware::intel_mem {
class IntelMemTlb;
class IntelMemMcr;
class IntelMemUncore;
}

namespace hardware::intel_xehpg {

inline constexpr uint64_t kGgttBar0Offset = 8ull << 20;      // the GGTT entries start at BAR 0 + 8 MiB (4.1, 9.3)
inline constexpr uint64_t kGgttEntries = 1ull << 20;         // 8 MiB of 64-bit entries: a 4 GiB GGTT
inline constexpr uint64_t kGgttGucTop = 0xfee00000;
inline constexpr uint64_t kWopcmBytes = 4ull << 20;          // the WOPCM size both drivers assume on every part of the family (8.2)
inline constexpr uint64_t kLocalPage = 64 * 1024;
inline constexpr uint32_t kGucTlbInvCr = 0xcee8;

// --- 9.3 GGTT
// The IntelMemGgtt configuration. `scratch` is the scratch page: a local-memory offset (64 KiB aligned) on DG2 / ATS-M, a bus address
// (4 KiB aligned, below 2^46) on Meteor Lake / Arrow Lake. BadArgument otherwise.
[[nodiscard]] XeHpgStatus ggtt_config(const XeHpgIdentity& identity, uint64_t scratch, intel_mem::GgttConfig* out);
// Where an object of `bytes` goes: always in the GuC-addressable range (the simplest rule of 8.2); local memory on DG2 at 64 KiB
// granularity. `*rounded` is the size to allocate. BadArgument for 0 bytes or local memory on a part without it.
[[nodiscard]] XeHpgStatus ggtt_placement(const XeHpgIdentity& identity, uint64_t bytes, bool local, intel_mem::GgttPlacement* out,
                                         uint64_t* rounded);
// The entry for one page. DG2: the device-memory bit for local pages (64 KiB-aligned runs are the caller's: ggtt_placement); no PAT
// bits. Meteor Lake: PAT bits 52/53 for the cache level, no local memory. BadArgument from the encoder.
[[nodiscard]] XeHpgStatus ggtt_entry(const XeHpgIdentity& identity, uint64_t address, bool local, intel_mem::CacheLevel cache, uint64_t* entry);

// The GuC's GGTT invalidation request (owned by the GuC unit once it runs; a test double in the tests).
class IXeHpgGucTlb {
 public:
  [[nodiscard]] virtual XeHpgStatus invalidate_ggtt(GtKind gt) = 0;

 protected:
  ~IXeHpgGucTlb() = default;
};
// After valid GGTT entries changed: with `guc` (the GuC runs) its request for each GT, else GUC_TLB_INV_CR bit 0 on each GT (`media`
// null on DG2). NoWake when a GT does not wake; the GuC's status otherwise.
[[nodiscard]] XeHpgStatus invalidate_ggtt(intel_mem::IntelMemUncore& primary, intel_mem::IntelMemUncore* media, IXeHpgGucTlb* guc);

// --- 9.4 PPGTT
intel_mem::PpgttOptions ppgtt_options(const XeHpgIdentity& identity);
// Whether a mapping of `size` may map memory that is `local`: on DG2 / ATS-M local memory needs 64 KiB pages or larger (9.1, 16.1).
bool ppgtt_page_size_ok(const XeHpgIdentity& identity, intel_mem::PageSize size, bool local);
// IntelMemPpgtt::map with that rule checked first (BadArgument), and local memory refused on a part without it.
[[nodiscard]] XeHpgStatus ppgtt_map(const XeHpgIdentity& identity, intel_mem::IntelMemPpgtt& ppgtt, uint64_t address, uint64_t physical,
                                    uint64_t bytes, const intel_mem::PpgttMapping& mapping, intel_mem::PageSize size);

// --- 9.5 PAT
struct PatTable {
  uint32_t values[8] = {};
  uint32_t count = 0;
};
// The table of 9.5 for a GT: DG2 3, 1, 2, 0; Meteor Lake 0x0, 0x4, 0xc, 0x2, 0x3 (both GTs).
PatTable expected_pat(const XeHpgIdentity& identity);
// The PAT index 9.5 tells a driver to use: DG2 0 normal, 1 scanout / write-combined, 3 uncached; Meteor Lake 0 normal (not coherent),
// 3 CPU-cached (one-way coherent), 1 scanout, 2 uncached.
enum class PatUse : uint8_t { Normal, CpuCached, Scanout, Uncached };
uint32_t pat_index(const XeHpgIdentity& identity, PatUse use);
// Programs the PAT of a GT with the values of 9.5, checked against IntelMemPat::table (multicast where 9.5 says MCR: DG2, the Meteor
// Lake media GT; plain on the Meteor Lake primary GT) and reads every entry back
// (steered on those). Invalid when IntelMemPat's table differs from 9.5 or an entry does not read back; Dead on all-ones; NoWake.
[[nodiscard]] XeHpgStatus program_pat(const XeHpgIdentity& identity, intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemMcr& mcr);

// --- 9.8 TLB invalidation by register
// Invalidates the TLBs of the engines in `engines` whose bit is set in `awake` (bit i: engines.engines[i]). Nothing to do for an empty
// mask (Ok). BadArgument for a bit past the list; the IntelMemTlb status otherwise (Timeout after 4 ms, NoWake).
[[nodiscard]] XeHpgStatus invalidate_engine_tlbs(const XeHpgEngineList& engines, uint32_t awake, intel_mem::IntelMemTlb& tlb);

}  // namespace hardware::intel_xehpg
