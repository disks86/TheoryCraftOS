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

// The memory side of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md sections 4 and 9), on top of the memory-and-submission unit:
//
//   4    BAR 0 split at 8 MiB into registers and GGTT entries; the GMCH control word at configuration offset 0x50 (GGTT and stolen size
//        codes) and the stolen base at 0x5C, read through IntelMemStolen; the first 4 KiB of stolen memory left alone.
//   9.1  The GGTT configuration for IntelMemGgtt: entries from the size code, the aperture as the mappable part, the write-combined
//        mapping with its GFX_FLSH_CNTL flush on big core and the uncached mapping without it on LP, the GuC top, the firmware
//        framebuffer's entries kept.
//   9.2  The page-walker writes (0x4080, 0x4024, 0x4DD4) through IntelMemQuirks, then read back (6.2).
//   9.3  The private PAT through IntelMemPat, then read back against the values of the document's table.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

// Section 4: BAR 0.
inline constexpr uint64_t kBar0Bytes = 16ull << 20;
inline constexpr uint64_t kRegisterBytes = 8ull << 20;   // offsets 0 to 0x7FFFFF: registers
inline constexpr uint64_t kGttOffset = 8ull << 20;       // offsets 0x800000 to 0xFFFFFF: the GGTT entries
inline constexpr uint64_t kGttWindowBytes = 8ull << 20;
// Configuration space of device 0:2.0.
inline constexpr uint32_t kConfigCommand = 0x04;
inline constexpr uint16_t kCommandMemory = 1u << 1, kCommandBusMaster = 1u << 2;
inline constexpr uint32_t kConfigGmchControl = 0x50;     // 16 bits
inline constexpr uint32_t kConfigStolenBase = 0x5C;      // 32 bits: bits 31:20 the physical address of the first megabyte
inline constexpr uint64_t kStolenGuardBytes = 4096;      // "The first 4 KiB must not be used"

// BAR 0 cut into its two halves. Build it only over a space of at least kBar0Bytes (bar0_splittable).
class IntelSklBar0 {
 public:
  explicit IntelSklBar0(driver::IRegisterSpace& bar0) : registers_(bar0, 0, kRegisterBytes), gtt_(bar0, kGttOffset, kGttWindowBytes) {}
  static bool splittable(const driver::IRegisterSpace& bar0) { return bar0.length() >= kBar0Bytes; }
  driver::IRegisterSpace& registers() { return registers_; }
  driver::IRegisterSpace& gtt() { return gtt_; }

 private:
  driver::RegisterWindow registers_;
  driver::RegisterWindow gtt_;
};

// The two fields of the GMCH control word (section 4).
struct IntelSklGmch {
  uint32_t ggtt_code = 0;          // bits 7:6
  uint32_t stolen_code = 0;        // bits 15:8
  uint64_t ggtt_table_bytes = 0;   // (1 << n) MiB
  uint64_t ggtt_entries = 0;       // 1 << (n + 17)
  uint64_t ggtt_address_bytes = 0; // entries x 4 KiB
  uint64_t stolen_bytes = 0;       // v * 32 MiB below 0xF0, (v - 0xF0) * 4 MiB + 4 MiB from 0xF0
};
// Decodes the control word through IntelMemStolen's decoders. Invalid when the code says there is no GGTT (n = 0): the unit cannot
// drive such a device.
[[nodiscard]] intel_mem::MemStatus decode_gmch(const IntelSklIdentity& identity, uint16_t control, IntelSklGmch* out);
// The stolen base from configuration word 0x5C.
constexpr uint64_t stolen_base_from(uint32_t bsm) { return uint64_t{bsm & 0xFFF00000u}; }

// Reads the memory configuration of the device (IntelMemStolen's probe with the configuration space as its source, and the reserved
// area at the top of stolen memory from STOLEN_RESERVED). Invalid when there is no GGTT. Dead when the configuration space reads
// all-ones.
[[nodiscard]] intel_mem::MemStatus read_memory_layout(const IntelSklIdentity& identity, intel_mem::IntelMemUncore& uncore,
                                                      driver::IRegisterSpace& config_space, intel_mem::StolenLayout* out);
// What a driver may take from stolen memory: from 4 KiB past its start up to the reserved area. False when nothing is usable.
[[nodiscard]] bool stolen_allocatable(const intel_mem::StolenLayout& layout, uint64_t* start, uint64_t* bytes);

// Section 9.1: the GGTT the device instance sets up.
struct IntelSklGgttOptions {
  uint64_t scratch_bus = 0;              // bus address of the scratch page every unused entry points at (page aligned)
  uint64_t aperture_bytes = 0;           // length of BAR 2 (0: the aperture is not used)
  uint64_t framebuffer_start = 0;        // the firmware framebuffer's GGTT range, kept as it is (bytes 0: none)
  uint64_t framebuffer_bytes = 0;
  bool guc = false;                      // a GuC will address GGTT objects: [0xFEE00000, top) is kept away from them
  uint64_t guc_wopcm_bytes = 0;          // with the GuC: its objects lie at or above this
  bool guc_submission = false;           // the GuC's TLB is invalidated too (GEN8_GTCR)
};
// Fills `out` for IntelMemGgtt::initialize. BadArgument for an unaligned scratch page, a framebuffer range outside the GGTT or a
// GuC without a WOPCM size; Invalid for a layout with no GGTT.
[[nodiscard]] intel_mem::MemStatus ggtt_config(const IntelSklIdentity& identity, const intel_mem::StolenLayout& layout,
                                               const IntelSklGgttOptions& options, intel_mem::GgttConfig* out);
// Big core maps the entry array write-combined and flushes with GFX_FLSH_CNTL; LP maps it uncached and writes no flush.
inline bool ggtt_write_combined(const IntelSklIdentity& identity) { return identity.big_core(); }

// Section 9.3.
struct IntelSklPat {
  uint32_t low = 0, high = 0;   // 0x40E0, 0x40E4
};
IntelSklPat pat_values(const IntelSklIdentity& identity);
// Programs the PAT through IntelMemPat and reads both registers back. Invalid when a value did not stick, Dead for all-ones, NoWake
// when the GT well could not be woken.
[[nodiscard]] intel_mem::MemStatus program_pat(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity);
[[nodiscard]] intel_mem::MemStatus verify_pat(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity);

// Section 9.2: the page-walker setup that goes with the page sizes. Gen9 uses 4 KiB and 64 KiB pages (64 KiB needs the GAMW bits;
// 2 MiB pages, which the unit never maps, would need the GTT cache off).
inline constexpr uint32_t kGamwEcoDevRwIa = 0x4080, kGamw64KMask = 0xF;
inline constexpr uint32_t kGttCacheEnable = 0x4024, kGttCacheValue = 0xF0007FFFu;
inline constexpr uint32_t kL3LraGpgpu = 0x4DD4, kL3LraBigCore = 0x67F1427Fu, kL3LraLp = 0x5FF101FFu;
struct IntelSklWalkerValues {
  uint32_t l3_lra = 0;        // 0x4DD4
  uint32_t gtt_cache = 0;     // 0x4024
  bool gamw_64k = false;      // 0x4080 bits 3:0 = 0xF
};
IntelSklWalkerValues walker_values(const IntelSklIdentity& identity, bool uses_64k_pages, bool uses_2m_pages);
// Writes them through IntelMemQuirks, then reads them back.
[[nodiscard]] intel_mem::MemStatus apply_walker_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity,
                                                            bool uses_64k_pages, bool uses_2m_pages);
[[nodiscard]] intel_mem::MemStatus verify_walker_workarounds(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity,
                                                             bool uses_64k_pages, bool uses_2m_pages);

}  // namespace hardware::intel_skl
