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

// The GFX RAS (EDC) parts of docs/Hardware/AMD/Vega.md 15.8 and Vega.Ras.md, for the chips with GFX RAS (Vega 20, Arcturus, Aldebaran):
//   - the counter query: every counter register of the chip for each SE and instance the companion lists, through GRBM_GFX_INDEX (SE j,
//     SH 0, instance k), each SEC field added to the correctable and each DED field to the uncorrectable total; Vega 20 and Arcturus
//     clear by the read, Aldebaran by writing 0 after each read; full broadcast restored afterwards;
//   - the translation-cache (UTC) counters through their index / count pairs: the Vega 20 / Arcturus preamble (index 255, count 0),
//     the per-memory reads and the index 255 restore; the Aldebaran banked groups with the WRITE_COUNTERS clear after each read;
//   - the counter reset (the same walk without looking at the values);
//   - the Aldebaran error-status registers (GCEA_ERR_STATUS per instance, the three UTC ECC status registers) with their clears;
//   - the Aldebaran MMHUB 1.7 counters and MMEAn_ERR_STATUS registers (Vega.Ras.md 6);
//   - the GDS clear of 15.8 (GDS_VMID0 window and a DMA_DATA fill on compute ring 0, cold boot only).
// The GPR initialisation and the fault cleaner of 15.8 need the shader binaries, which the document describes but does not reproduce
// (status file K4, G-RASSHADERS).
//
// Locking: one kernel::Mutex for a whole query or reset, so that two callers never interleave on the UTC index / count pairs or the
// clear-on-read counters; the SE / instance selection is an AmdGfx9Gc::IndexSelection (the GRBM_GFX_INDEX lock), taken inside it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9RasTables.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_gfx9 {

// Where a counted error was found.
enum class RasSource : uint8_t {
  kGfxCounter,   // a field of a GC counter register (index: the chip's field table)
  kUtc,          // a UTC memory (index: the chip's UTC group table)
  kMmhub,        // a field of an MMHUB 1.7 counter register (index: the MMHUB field table)
};

// One non-zero counter. For kGfxCounter `se` / `instance` are the selection; for kUtc `instance` is the memory index written to the
// group's index register (on Aldebaran bank / way / block are decoded from it, see utc_instance_place); for kMmhub both are 0.
struct RasHit {
  RasSource source = RasSource::kGfxCounter;
  uint16_t index = 0;
  uint8_t se = 0;
  uint16_t instance = 0;
  uint32_t correctable = 0;
  uint32_t uncorrectable = 0;
};

struct RasCounts {
  uint64_t correctable = 0;
  uint64_t uncorrectable = 0;
};

// The result of a query: the totals, how many non-zero counters there were (may exceed the output given for them).
struct RasQuery {
  RasCounts counts;
  uint32_t hits = 0;
};

// Aldebaran error status (Vega.Ras.md 5 and 6).
struct RasErrorStatus {
  uint32_t gcea_in_error = 0;      // bit k: GCEA_ERR_STATUS instance k reported a read/write response or data-parity error
  uint32_t mmea_in_error = 0;      // bit n: MMEAn_ERR_STATUS did
  bool vml2 = false;               // VML2_MEM_ECC_STATUS non-zero
  bool vml2_walker = false;        // VML2_WALKER_MEM_ECC_STATUS non-zero
  bool utcl2 = false;              // UTCL2_MEM_ECC_STATUS non-zero
};

// Aldebaran UTC instance j of a group: memory = j mod blocks, way = (j / blocks) mod ways, bank = j / (blocks x ways).
struct UtcPlace {
  uint32_t bank = 0, way = 0, block = 0;
};
constexpr UtcPlace utc_instance_place(const ras::UtcGroupBanked& group, uint32_t j) {
  return UtcPlace{j / (uint32_t{group.blocks} * group.ways), (j / group.blocks) % group.ways, j % group.blocks};
}

// GCEA_ERR_STATUS / MMEAn_ERR_STATUS fields (Vega.Ras.md 5).
inline constexpr reg::Field kEaErrStatus_SdpRdrspStatus{0, 4};
inline constexpr reg::Field kEaErrStatus_SdpWrrspStatus{4, 4};
inline constexpr reg::Field kEaErrStatus_SdpRdrspDataparityError{10, 1};
inline constexpr reg::Field kEaErrStatus_ClearErrorStatus{11, 1};
inline constexpr uint32_t kUtcEccStatusClear = 0x3;
inline constexpr uint32_t kUtcIndexIdle = 255;                // Vega 20 / Arcturus: the index value outside a query
inline constexpr uint32_t kGceaErrStatusInstances = 16;
inline constexpr uint32_t kMmeaBlocks = 6;

// The value of a counter field (shift, width; width 0 reads 0).
constexpr uint32_t ras_field(uint32_t value, uint8_t shift, uint8_t width) {
  return width == 0 ? 0u : (value >> shift) & ((width >= 32 ? 0u : (1u << width)) - 1u);
}

class AmdGfx9Ras {
 public:
  explicit AmdGfx9Ras(AmdGfx9Gc& gc) : gc_(gc) {}
  AmdGfx9Ras(const AmdGfx9Ras&) = delete;
  AmdGfx9Ras& operator=(const AmdGfx9Ras&) = delete;

  // True on the chips with GFX RAS (Vega 20, Arcturus, Aldebaran).
  static bool supported(Chip chip);

  // 15.8 counter query: the GC counters and the UTC counters. The non-zero counters go to `hits` (at most hits.size()). kBadArgument on
  // a chip without GFX RAS; kBadRegister when a register lies in a segment the chip's bases do not have (nothing is then read).
  [[nodiscard]] GcStatus query(RasQuery* out, ArrayView<RasHit> hits);
  // Clears every GC and UTC counter (the query's walk without looking at the values).
  [[nodiscard]] GcStatus reset();

  // Aldebaran only (kBadArgument elsewhere): the error-status registers of Vega.Ras.md 5 (GCEA and the UTC ECC status) and 6 (MMEA),
  // each one in error cleared; every GCEA / MMEA instance is written back with CLEAR_ERROR_STATUS whether in error or not.
  [[nodiscard]] GcStatus query_error_status(RasErrorStatus* out);
  // Aldebaran only: the MMHUB 1.7 counters (read once each, not cleared by the read) and their reset (0 to every counter register).
  // kBadRegister when the chip's bases have no MMHUB.
  [[nodiscard]] GcStatus query_mmhub(RasQuery* out, ArrayView<RasHit> hits);
  [[nodiscard]] GcStatus reset_mmhub();

  // 15.8 GDS clear (cold boot only: the CP firmware of several boards does not move the read pointer when it runs during resume).
  // GDS_VMID0_BASE = 0, GDS_VMID0_SIZE = the chip's GDS size (11.8), a DMA_DATA fill of the GDS with 0 on `ring` (compute ring 0), a
  // wait of up to `timeout_us` for the ring's read pointer to reach its write pointer, GDS_VMID0_SIZE = 0 (also after a time-out). kOk
  // with nothing done on a chip without GDS. kBadArgument on a chip without GFX RAS, for a ring that is not a ready compute ring or that
  // has no room (nothing is then written); kTimeout when the CP does not finish.
  [[nodiscard]] GcStatus clear_gds(amd_core::AmdCoreRing& ring, uint64_t timeout_us = kUsualTimeoutUs);
  // The seven words of that DMA_DATA packet (15.8) for `bytes` (at most 26 bits).
  static void gds_clear_packet(uint32_t bytes, uint32_t (&words)[7]);

  // The sub-block name of a hit (the companion's "Sub-block" or "Memory group" column); "" for an index out of range.
  static const char* hit_name(Chip chip, const RasHit& hit);

 private:
  struct Tables {
    ArrayView<const ras::CounterRegister> registers;
    ArrayView<const ras::CounterField> fields;
  };
  static Tables tables(Chip chip);
  [[nodiscard]] bool registers_mapped(const Tables& t) const;
  [[nodiscard]] bool mmhub_word(uint16_t offset, uint32_t* word) const;
  // The walks; `out` null means a reset (values ignored).
  void walk_counters(const Tables& t, RasQuery* out, ArrayView<RasHit> hits);
  void walk_utc_legacy(ArrayView<const ras::UtcGroup> groups, RasQuery* out, ArrayView<RasHit> hits);
  void walk_utc_banked(RasQuery* out, ArrayView<RasHit> hits);
  bool ea_status_in_error(uint32_t value) const;

  AmdGfx9Gc& gc_;
  kernel::Mutex mutex_;
};

}  // namespace hardware::amd_gfx9
