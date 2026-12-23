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

// The A8xx chip catalog (docs/Hardware/Qualcomm/AdrenoA8xx.md sections 1, 4, 8, 10 and 16): the seven chips of the Linux table, which this unit
// drives, with the GPU-side facts the family needs (slices, GMEM, KGSL revision, speed-bin fuse lists, preemption-record sizes, the CP protection
// and non-context lists of the Catalog companion, the quirks of section 16). GMU-side facts (firmware names, GMU chip id, IFPC, CLX, the power-up,
// IFPC, dynamic and GBIF lists, the clock-gating triple) are the AdrenoGmu catalog's: every entry here is joined to its entry there.
//
// Chips that only Mesa or only KGSL list (A812, A825, A829, A831, X2-45, KGSL 8.4/8.5/8.6/8.8/8.9/8.17) have no Linux list set and are not
// matched; identify() reports them as UnknownChip (status file, open gaps).
//
// Everything here is constant data and pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a8xx {

enum class Chip : uint8_t {
  A810,    // 0x44010000, KGSL 8.3
  A830,    // 0x44050001 (SM8750), KGSL 8.0
  A840,    // 0x44050a01 (Kaanapali), KGSL 8.2
  A845,    // 0x44041400, KGSL 8.14
  A850,    // 0x44051401, KGSL 8.11
  X285,    // 0x44060000 (x285 family), KGSL 8.10
  X2,      // 0x44070001 (Glymur, X2-85 / X2-90), KGSL 8.1
};

// The CP pipes of section 3, by pipe id (the PIPEID field of the aperture registers).
enum class Pipe : uint8_t { None = 0, Br = 1, Bv = 2, Lpac = 3, Aqe0 = 4, Aqe1 = 5, DdeBr = 6, DdeBv = 7 };
inline constexpr uint32_t kPipeCount = 8;
constexpr uint8_t pipe_bit(Pipe pipe) { return static_cast<uint8_t>(1u << static_cast<uint32_t>(pipe)); }
const char* pipe_name(Pipe pipe);

struct ChipInfo {
  uint32_t chip_id;              // as the device tree and the Linux table carry it (slice nibble 0)
  Chip chip;
  const char* name;
  bool gen2;                     // ADRENO_8XX_GEN2 (partial slice configurations, the slice nibble)
  uint8_t max_slices;
  uint32_t gmem_bytes;           // with every slice enabled
  uint8_t kgsl_minor;            // KGSL revision 8.<minor> (section 1): the SQE record table and GMU_GENERAL_10 key
  uint32_t record_kib;           // the fixed preemption-record size per ring (section 10), KiB
  ArrayView<const adreno_gmu::SpeedBinEntry> speed_bins;   // section 1 "Speed bins", (0 -> 0) included
  const tables::ProtectTable* protect;
  const tables::NonContextList* non_context;
};

ArrayView<const ChipInfo> chip_catalog();
// The entry for `chip_id`; the slice nibble (bits 7:4) is ignored, so a chip id already fixed up by chip_id_with_slices() matches too. nullptr: not a
// chip of the Linux table.
const ChipInfo* find_chip(uint32_t chip_id);
// The AdrenoGmu catalog entry of the same chip (never null for a catalog entry: the test checks every one).
const adreno_gmu::ChipInfo* gmu_chip(const ChipInfo& chip);

// --- Identification from the device tree (section 1) ---
enum class IdentifyStatus : uint8_t {
  Ok,
  NotAdreno,      // no `qcom,adreno-*` compatible with a chip id
  NotA8xx,        // a chip id whose core byte is not 0x44
  UnknownChip,    // an A8xx chip id without a Linux catalog entry (Mesa-only and KGSL-only parts)
  NoGmuEntry,     // the AdrenoGmu catalog has no entry for it (cannot happen with the shipped catalogs)
};
const char* identify_status_name(IdentifyStatus status);
struct Identity {
  const ChipInfo* chip = nullptr;
  const adreno_gmu::ChipInfo* gmu = nullptr;
  uint32_t chip_id = 0;          // from the compatible
};
// The GPU node's compatibles, most specific first (`qcom,adreno-44050001`, then `qcom,adreno`).
[[nodiscard]] IdentifyStatus identify(ArrayView<const StringView> compatibles, Identity* out);
// The GMU node is an A8xx GMU (`qcom,adreno-gmu-830.1`, `-840.1`, `-810.0`, `-x285.0`, `-x285.1`, `-x290.1`, then `qcom,adreno-gmu`).
bool is_a8xx_gmu_compatible(StringView compatible);

// --- Slices and GMEM (sections 1 and 16) ---
// (1 << max_slices) - 1.
constexpr uint32_t all_slices(const ChipInfo& chip) { return (1u << chip.max_slices) - 1u; }
// The enabled-slice mask from CX_MISC_SLICE_ENABLE_FINAL: ANDed with all_slices() on GEN2; always all slices on GEN1 (no partial configurations).
// A GEN2 mask of 0 (a fuse that reads nothing) is kept as 0: the caller refuses the device (enabled_slices_valid()).
constexpr uint32_t enabled_slices(const ChipInfo& chip, uint32_t slice_enable_final) {
  return chip.gen2 ? (slice_enable_final & all_slices(chip)) : all_slices(chip);
}
constexpr bool enabled_slices_valid(uint32_t mask) { return mask != 0; }
// The lowest enabled slice (KGSL's "first slice", used for the aperture). `mask` must be non-zero.
constexpr uint32_t first_slice(uint32_t mask) { return static_cast<uint32_t>(__builtin_ctz(mask)); }
constexpr uint32_t slice_count(uint32_t mask) { return static_cast<uint32_t>(__builtin_popcount(mask)); }
// Usable GMEM: (table GMEM / max_slices) * enabled slices.
constexpr uint32_t gmem_bytes(const ChipInfo& chip, uint32_t mask) { return (chip.gmem_bytes / chip.max_slices) * slice_count(mask & all_slices(chip)); }
// The chip id with the slice count in bits 7:4 on GEN2 parts; GEN1 ids are left as they are.
constexpr uint32_t chip_id_with_slices(const ChipInfo& chip, uint32_t chip_id, uint32_t mask) {
  return chip.gen2 ? (chip_id & ~0xf0u) | ((slice_count(mask) & 0xfu) << 4) : chip_id;
}

// --- Speed bin (section 1) ---
// The OPP supported-hardware mask for a fuse value: BIT(bin) for a listed value, BIT(0) for one that is not listed (`known` false).
struct SpeedBinMatch {
  bool known;
  uint32_t bin;
  uint32_t supported_hw;
};
SpeedBinMatch match_speed_bin(const ChipInfo& chip, uint32_t fuse);

// --- Quirks (section 16) ---
bool is_a850_family(const ChipInfo& chip);              // A845, A850: GX status from CX_MISC, BV without RTWROVF, thin memory
bool writes_cgc_0_pc(const ChipInfo& chip);              // x285 family and A830: RBBM_CGC_0_PC = 0x702 when enabling clock gating
bool rpmh_stop_bit30(const ChipInfo& chip);              // A840 and the A850 family poll RSC_STATUS0_DRV0 bit 30 (others bit 16)
bool has_ifpc(const ChipInfo& chip);                     // the GMU idle level is IFPC (not the x285 family)
bool has_aqe(const ChipInfo& chip);                      // an AQE image exists for the chip (not the A810)
bool has_clx(const ChipInfo& chip);                      // CLX and limits tables (X2 0x44070001, A840)

// CP_INTERRUPT_STATUS_MASK_PIPE for one pipe (section 7 step 20): 0x07e83f7f, the BV pipe of the A850 family 0x07683f7f (RTWROVF removed).
inline constexpr uint32_t kCpInterruptPipeMask = 0x07e83f7f, kCpInterruptPipeMaskNoRtwrovf = 0x07683f7f;
uint32_t cp_interrupt_pipe_mask(const ChipInfo& chip, Pipe pipe);

// --- Preemption record size (section 10) ---
// The size of one ring's preemption record in bytes from the fixed per-chip value (rounded up to a page).
constexpr uint64_t fixed_record_bytes(const ChipInfo& chip) { return (uint64_t{chip.record_kib} * 1024 + 4095) & ~uint64_t{4095}; }

}  // namespace hardware::adreno_a8xx
