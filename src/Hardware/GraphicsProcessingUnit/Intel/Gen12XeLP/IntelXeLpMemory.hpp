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

// Bus resources and memory management of docs/Hardware/Intel/Gen12XeLP.md sections 4 and 9.1 to 9.3, 9.6, on top of the wave 1 unit
// (IntelMemStolen, IntelMemGgtt, IntelMemPat, IntelMemPpgtt, IntelMemTlb):
//
//  - the BAR 0 layout (2 MiB of registers, 4 MiB on DG1; the GGTT at 8 MiB, mapped write-combined), the GMCH control word of config 0x50
//    and the stolen-memory probe of the wave 1 unit, checked against the Xe-LP facts (4.1);
//  - DG1 local memory (4.1): GSM and DSM bases read from MMIO, LMEM from 1 MiB to the GSM base, stolen from the DSM base to the BAR end
//    rounded down to 1 MiB, inconsistent values refused;
//  - the GGTT configuration of 9.1 (no cache bits in an entry, scratch for unused entries, GFX_FLSH_CNTL after updates);
//  - the cache-level to PAT index choice of 9.2;
//  - the per-process GTT of 9.3: four levels, 48 bits, 47 on DG1 (Wa_16011227922), local memory only on DG1, 4 KiB, 64 KiB and 2 MiB pages;
//  - TLB invalidation of 9.6 for the engines a topology has.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemTlb.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

inline constexpr uint64_t kMiB = 1024 * 1024;

// ---------------------------------------------------------------- 4.1 BAR 0 and the GMCH control word
struct XeLpBarLayout {
  uint64_t bar0_bytes = 16 * kMiB;     // GTTMMADR
  uint64_t register_bytes = 0;         // the part the driver maps for registers: 2 MiB, 4 MiB on DG1
  uint64_t ggtt_offset = 8 * kMiB;     // the upper half of BAR 0
  uint64_t ggtt_window_bytes = 8 * kMiB;
  bool ggtt_write_combined = true;     // the GGTT half is mapped write-combined (4.1, 9.1)
  bool bar2_local_memory = false;      // DG1: BAR 2 is LMEM; integrated: the GMADR aperture
};
XeLpBarLayout bar_layout(const XeLpFeatures& features);

inline constexpr uint32_t kGmchControl = 0x50;   // config, 16 bits
inline constexpr uint32_t kBdsmLow = 0xc0, kBdsmHigh = 0xc4;
struct XeLpGmch {
  uint32_t ggms = 0;              // bits 7:6
  uint32_t gms = 0;               // bits 15:8, the stolen size code
  uint64_t gtt_bytes = 0;         // (1 << GGMS) MiB of entries
  uint64_t ggtt_entries = 0;      // 8-byte entries
  uint64_t ggtt_address_space = 0;  // entries x 4 KiB: 1, 2 or 4 GiB
};
// Decodes the GMCH control word (4.1). Invalid for GGMS 0 (no GGTT) and Dead for an all-ones word.
[[nodiscard]] intel_mem::MemStatus decode_gmch(uint32_t control, XeLpGmch* out);

// ---------------------------------------------------------------- 4.1 DG1 local memory
inline constexpr uint32_t kGsmBase = 0x108100, kDsmBase = 0x1080c0;   // MMIO, 64 bits
inline constexpr uint64_t kBaseMask = ~uint64_t{0xFFFFF};            // bits 63:20
inline constexpr uint64_t kLmemReserved = 1 * kMiB;                  // legacy VGA memory at the start of LMEM

struct XeLpLocalMemory {
  uint64_t bar_bytes = 0;       // the length of BAR 2
  uint64_t gsm_base = 0;        // masked to bits 63:20
  uint64_t dsm_base = 0;
  uint64_t lmem_start = kLmemReserved;
  uint64_t lmem_end = 0;        // the GSM base: LMEM is [lmem_start, lmem_end)
  uint64_t stolen_start = 0;    // the DSM base
  uint64_t stolen_bytes = 0;    // (BAR end - DSM base) rounded down to 1 MiB
  // What may be handed out as ordinary local memory: LMEM below the stolen part where the two overlap (status file).
  uint64_t allocatable_end() const { return stolen_start < lmem_end ? stolen_start : lmem_end; }
  uint64_t allocatable_bytes() const { return allocatable_end() - lmem_start; }
};
// From the two raw register values. Dead if either reads all-ones; Invalid if the BAR is not a whole number of MiB above the reserved
// first MiB, the GSM base lies at or below 1 MiB or past the BAR, or the DSM base lies below 1 MiB or at or past the BAR end.
[[nodiscard]] intel_mem::MemStatus decode_dg1_local_memory(uint64_t gsm_raw, uint64_t dsm_raw, uint64_t bar2_bytes, XeLpLocalMemory* out);
// Reads GSM and DSM (low dword first) and decodes them. NoWake if a register could not be read.
[[nodiscard]] intel_mem::MemStatus read_dg1_local_memory(intel_mem::IntelMemUncore& uncore, uint64_t bar2_bytes, XeLpLocalMemory* out);

// ---------------------------------------------------------------- 4.1 the memory probe (7.1 steps 2 and 7)
struct XeLpMemory {
  XeLpBarLayout bar;
  XeLpGmch gmch;
  intel_mem::StolenLayout stolen;   // the wave 1 probe; on DG1 its stolen size is the rounded one of 4.1
  XeLpLocalMemory local;            // DG1 only
  bool has_local = false;
  uint64_t aperture_bytes = 0;      // integrated: the BAR 2 length (CPU window onto the GGTT); DG1: 0
};
// `config` is the device's configuration space, `bar2_bytes` the length of BAR 2. Integrated parts: the wave 1 probe through config 0x50
// and 0xc0/0xc4, and the GGTT size it found must be the one GGMS gives. DG1: the local-memory layout first, then the wave 1 probe, whose
// stolen range must be the DSM base, and the stolen size rounded down to 1 MiB. Invalid when the two disagree; BadArgument without
// config space or (DG1) without a BAR 2 length.
[[nodiscard]] intel_mem::MemStatus probe_memory(const XeLpIdentity& identity, intel_mem::IntelMemUncore& uncore, driver::IRegisterSpace* config,
                                                uint64_t bar2_bytes, XeLpMemory* out);

// ---------------------------------------------------------------- 9.1 GGTT
// The wave 1 GGTT configuration for Xe-LP: every entry on the scratch page, the GTT window write-combined (so GFX_FLSH_CNTL is written
// after every update), the aperture as the mappable part on integrated parts, and the GuC's WOPCM and top-of-GGTT rules when the GuC runs.
intel_mem::GgttConfig ggtt_config(const XeLpMemory& memory, uint64_t scratch_bus, bool scratch_local, bool guc, bool guc_running);
// One GGTT entry (9.1): present, local memory (DG1 only: BadArgument elsewhere), address bits 45:12. No cache bits exist.
[[nodiscard]] intel_mem::MemStatus ggtt_entry(const XeLpIdentity& identity, uint64_t address, bool local, uint64_t* entry);

// ---------------------------------------------------------------- 9.2 PAT
// The private PAT index for a cache level (9.2): uncached 3, cached 0, write-through/display 2.
uint32_t pat_index(intel_mem::CacheLevel cache);
// Mesa's choice for user buffers: index 0 for ordinary buffers, 1 for scan-out and write-combined mappings.
constexpr uint32_t mesa_pat_index(bool scanout_or_write_combined) { return scanout_or_write_combined ? 1u : 0u; }
// The eight PAT_INDEX values (0x4800 + 4i).
inline constexpr uint32_t kPatIndex = 0x4800;
inline constexpr uint32_t kPatValues[8] = {3, 1, 2, 0, 3, 3, 3, 3};

// ---------------------------------------------------------------- 9.3 PPGTT
enum class XeLpPageSize : uint8_t { Size4K, Size64K, Size2M };
struct XeLpMapping {
  intel_mem::CacheLevel cache = intel_mem::CacheLevel::Cached;
  int16_t pat_index = -1;     // -1: pat_index(cache); else 0 to 7
  bool local = false;         // DG1 only
};
class XeLpPpgtt {
 public:
  XeLpPpgtt(const XeLpIdentity& identity, allocators::IAllocator& allocator);
  XeLpPpgtt(const XeLpPpgtt&) = delete;
  XeLpPpgtt& operator=(const XeLpPpgtt&) = delete;

  [[nodiscard]] intel_mem::MemStatus initialize();
  // 48 bits, 47 on DG1.
  uint32_t address_bits() const { return address_bits_; }
  uint64_t limit() const { return uint64_t{1} << address_bits_; }
  uint64_t root() const { return tables_.root(); }
  // BadArgument when the range leaves [0, limit()) or wraps, a PAT index above 7, or `local` on an integrated part. Read-only mappings
  // (9.3 bit 1 clear) are not offered: the wave 1 tables refuse them from gen 11 (integration request R1 in the status file).
  [[nodiscard]] intel_mem::MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, const XeLpMapping& mapping,
                                         XeLpPageSize size = XeLpPageSize::Size4K);
  [[nodiscard]] intel_mem::MemStatus unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const { return tables_.translate(address); }
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry, uint32_t* level) const { return tables_.entry_for(address, entry, level); }
  intel_mem::IntelMemPpgtt& tables() { return tables_; }

 private:
  [[nodiscard]] bool in_range(uint64_t address, uint64_t bytes) const;
  XeLpIdentity identity_;
  intel_mem::IntelMemPpgtt tables_;
  uint32_t address_bits_ = 48;
  bool local_ok_ = false;
};

// ---------------------------------------------------------------- 9.6 TLB invalidation
// The engines of a topology (render, blitter, the present video and video-enhancement boxes) that `awake` marks: bit 0 render, bit 1
// blitter, bits 8 + n video box n, bits 16 + n video enhancement box n. At most 8 entries.
uint32_t tlb_engines(const XeLpTopology& topology, uint32_t awake, intel_mem::EngineInstance (&out)[8]);
inline constexpr uint32_t kAwakeRender = 1u << 0, kAwakeCopy = 1u << 1;
constexpr uint32_t awake_video(uint32_t box) { return 1u << (8 + box); }
constexpr uint32_t awake_video_enhance(uint32_t box) { return 1u << (16 + box); }
// Requests for every awake engine, then Wa_2207587034 (0xceec), then the completion polls (100 us busy, 4 ms in all), through the wave 1
// IntelMemTlb with every forcewake domain held. BadArgument if `awake` names an engine the topology does not have.
[[nodiscard]] intel_mem::MemStatus invalidate_tlbs(intel_mem::IntelMemTlb& tlb, const XeLpTopology& topology, uint32_t awake);

// ---------------------------------------------------------------- 15.1 timestamp frequency
// The frequency TIMESTAMP, CTX_TIMESTAMP and the RPS/RC6 interval registers tick at: CTC_MODE bit 0 picks the divide logic
// (0x44074: (bits 9:0 + 1) MHz + 1 MHz / (bits 15:12 + 1)) or the crystal (RPM_CONFIG0 bits 5:3: 24, 19.2, 38.4, 25 MHz, shifted right
// by 3 - bits 2:1), through the wave 1 decode. The context timestamp ticks at the same rate on Xe-LP. BadArgument for an uncore that is
// not an Xe-LP device (graphics IP 12.0 or 12.10); Invalid for an unlisted crystal; Dead for all-ones registers.
[[nodiscard]] intel_mem::MemStatus timestamp_clock(intel_mem::IntelMemUncore& uncore, intel_mem::GtClock* out);

}  // namespace hardware::intel_xelp
