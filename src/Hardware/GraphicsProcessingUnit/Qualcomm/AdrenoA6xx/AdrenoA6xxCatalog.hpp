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

// The Adreno A6xx chip catalog and the per-chip value rules (docs/Hardware/Qualcomm/AdrenoA6xx.md sections 1.2, 1.3, 7.2, 7.3, 9.1, 9.3, 15.4
// and 16): which entry a chip id selects on a machine, its family, revn, GMEM, quirk bits, firmware names, clock-gating triple, primitive FIFO
// threshold and speed-bin list, and every value that hw_init writes differently per chip.
//
// The GMU side of a chip (its power control, HWCG and GBIF lists, bandwidth tables) is the AdrenoGmu unit's adreno_gmu::ChipInfo; chip_info()
// pairs the two. Both catalogs are written from documents that list the same Linux catalog rows, in the same match order.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a6xx {

using adreno_gmu::Chip;

// Section 1.2: the kernel's four families.
enum class Family : uint8_t { Gen1, Gen2, Gen3, Gen4 };
const char* family_name(Family family);

// Section 1.3: the kernel quirk bits (the A5xx-era bits 0-2 are never set on A6xx).
enum Quirk : uint32_t {
  kQuirkHwApriv = 1u << 3,
  kQuirkCachedCoherent = 1u << 4,
  kQuirkPreemption = 1u << 5,
  kQuirk4GbVa = 1u << 6,
  kQuirkIfpc = 1u << 7,
};

struct ChipEntry {
  uint32_t chip_ids[2]{};            // the entry's chip ids (the second is 0 when it has one); chip_ids[0] is what the kernel's "is A702" test reads
  const char* soc{};                 // machine compatible the entry is limited to, or nullptr
  Chip chip{};
  const char* name{};
  Family family{};
  uint16_t revn{};                   // 0: not set (the part is identified by chip id only)
  const char* sqe_firmware{};
  const char* gmu_firmware{};        // nullptr: GMU wrapper (A610, A702)
  const char* zap_firmware{};        // nullptr: none named by the catalog
  uint32_t gmem_bytes{};
  uint32_t quirks{};                 // Quirk bits
  uint32_t gmu_cgc_mode{};
  uint32_t prim_fifo_threshold{};
  ArrayView<const adreno_gmu::SpeedBinEntry> speed_bins;   // empty: the entry has no speed-bin table
  // The rows only Qualcomm's KGSL driver has (section 1.2 "Parts that the Linux catalog lacks", AdrenoA6xx.Kgsl.md section 1). KGSL matches the
  // chip id fields core.major.minor.patch with `*` wildcards and, on some rows, the GPU node's compatible:
  uint32_t match_mask{0xffffffffu};  // the chip-id bits compared: 0xffffff00 for "6.1.6.*", 0 for "*.*.*.*" (any non-zero chip id)
  const char* gpu_compatible{};      // the GPU node must carry this compatible (KGSL `qcom,adreno-gpu-a662`), or nullptr
  const adreno_gmu::ChipInfo* gmu{}; // the GMU side of a KGSL-only row (the AdrenoGmu catalog has only Linux rows); nullptr: adreno_gmu::find_chip
};

// Every entry of section 1.2, in match order (a SoC-limited entry precedes the generic entry of the same chip id; the compatible-limited KGSL
// A662 row comes first, since it matches any chip id).
ArrayView<const ChipEntry> catalog();
// Whether a row comes from KGSL's catalog only (A616, A620, A662).
inline bool is_kgsl_only(const ChipEntry& chip) { return chip.gmu != nullptr; }

// Section 1.1: the first entry whose chip ids contain `chip_id` (under its match mask), whose machine (if any) is one of `machine` and whose GPU
// compatible (if any) is one of `gpu_compatibles`. nullptr: not an A6xx chip of the catalog (an ordinary answer for a probe).
const ChipEntry* find_entry(uint32_t chip_id, ArrayView<const StringView> machine, ArrayView<const StringView> gpu_compatibles = {});

// The entry with the AdrenoGmu catalog's description of the same chip. `gmu` is never null when find_chip() succeeds.
struct ChipInfo {
  const ChipEntry* entry = nullptr;
  const adreno_gmu::ChipInfo* gmu = nullptr;
  uint32_t chip_id = 0;              // the chip id the device tree gave (A704: 0x07000400 on the A702 entry)
};
[[nodiscard]] bool find_chip(uint32_t chip_id, ArrayView<const StringView> machine, ChipInfo* out,
                             ArrayView<const StringView> gpu_compatibles = {});

// --- family and part tests (section 1.2: the A702 test reads the catalog entry, so an A704 is an A702 everywhere) ---
bool is_a702(const ChipEntry& chip);
bool is_a610_family(const ChipEntry& chip);   // A610, A612, A702
bool is_a640_family(const ChipEntry& chip);   // Gen2
bool is_a650_family(const ChipEntry& chip);   // Gen3 and Gen4
bool is_a660_family(const ChipEntry& chip);   // Gen4
bool has_gbif(const ChipEntry& chip);         // all but A630 (VBIF)
inline bool has_quirk(const ChipEntry& chip, Quirk quirk) { return (chip.quirks & quirk) != 0; }

// --- section 15.4: the GMU-side clock-gating triple (Linux's rule) and the RBBM_CLOCK_CNTL target ---
adreno_gmu::CgcTriple cgc_triple(const ChipEntry& chip);
uint32_t clock_control_target(const ChipEntry& chip);

// --- section 7.2 / 7.3 values ---
inline constexpr uint64_t kUcheTrapAddress = 0x0001fffffffff000ull;    // step 11; also MSM_PARAM_UCHE_TRAP_BASE
inline constexpr uint64_t kUcheWriteRangeSpan = 0xfc0;
inline constexpr uint64_t kGmemShaderBase = 0x00100000;             // step 12
inline constexpr uint32_t kUcheFilterValue = 0x804, kUcheCacheWaysValue = 0x4;
inline constexpr uint32_t kGbifQsbSideValue = 0x00071620;            // step 7
inline constexpr uint32_t kVbifGateOffWrreqValue = 0x00000009;          // step 9 (A630)
inline constexpr uint32_t kHangDetectEnable = 1u << 30;              // step 20
inline constexpr uint32_t kUcheClientPfValue = (1u << 7) | 1u;       // step 21
inline constexpr uint32_t kLpacProgFifoSize = 0x20;                  // step 15
inline constexpr uint32_t kBusQos = 3;                               // step 8
inline constexpr uint32_t kBicubicWeights[5] = {0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0};   // step 22

enum class QosRegister : uint8_t { Gbif, Vbif };
QosRegister qos_register(const ChipEntry& chip);                     // step 8
bool writes_uche_gmem_range(const ChipEntry& chip);                  // step 12
struct RoqThresholds {
  uint32_t thresholds_2, thresholds_1;
};
RoqThresholds roq_thresholds(const ChipEntry& chip);                 // step 14
struct MemoryPool {
  uint32_t size;
  bool has_debug_address;
  uint32_t debug_address;
};
MemoryPool memory_pool(const ChipEntry& chip);                       // step 16
uint32_t hang_mask(const ChipEntry& chip);                           // step 20
// Step 25: CP_CHICKEN_DBG, when the chip writes it.
struct OptionalValue {
  bool write;
  uint32_t value;
};
OptionalValue cp_chicken_dbg(const ChipEntry& chip);
OptionalValue uche_cmdq_config(const ChipEntry& chip);               // step 26
// Step 27: CDWRITE | CDREAD | RBRPWB | RBPRIVLEVEL | RBFETCH.
inline constexpr uint32_t kAprivValue = (1u << 6) | (1u << 5) | (1u << 3) | (1u << 2) | (1u << 1);
// Section 7.4: the chip's CP protect table (Tables.md section 2).
const tables::ProtectTable& protect_table(const ChipEntry& chip);

// --- section 9.1 / 9.3 / 16 / 17 ---
inline constexpr uint64_t kUserVaStart = 0x100000000ull;
inline constexpr uint64_t kFourGiB = 0x100000000ull;
// The user address range size: 4 GiB on 4GB_VA parts, else 2^ias - 4 GiB (`ias` 0: the SMMU gives no TTBR1 configuration, 4 GiB again). False
// for an `ias` below 33 or above 64 on a part that uses it.
[[nodiscard]] bool user_va_size(const ChipEntry& chip, uint32_t ias, uint64_t* size);
bool allows_cached_coherent(const ChipEntry& chip);
bool allows_idle_clamp(const ChipEntry& chip);       // section 16: revn 618 and the A635 only
uint64_t gmem_base_parameter(const ChipEntry& chip); // MSM_PARAM_GMEM_BASE: 0x100000 on Gen1/Gen2, 0 on Gen3/Gen4
bool skips_software_reset(const ChipEntry& chip);    // section 16: A610

// --- the Mesa device table (Tables.md section 3) ---
// The row for a GPU id (revn) or, when revn is 0, the chip id (a matcher 0xffffXXXXXXXX ignores the speed bin in bits 47:32). nullptr: none.
const tables::DeviceParams* device_params(uint16_t revn, uint64_t chip_id_with_bin);
const tables::MagicSet* magic_registers(uint16_t revn, uint64_t chip_id_with_bin);
// The row's properties with its templates and override() applied in order (Tables.md section 3, generated as tables::kDeviceProperties). `params`
// must be a row of tables::kDeviceTable (what device_params() returns); anything else gives nullptr.
const tables::DeviceProperties* device_properties(const tables::DeviceParams* params);

// Section 3 for the user-space library: the device-table row and its resolved properties of a chip, found like device_params(). Empty when the
// device table has no row for the chip.
struct UserDevice {
  const tables::DeviceParams* params = nullptr;
  const tables::DeviceProperties* properties = nullptr;
};
Optional<UserDevice> user_device(uint16_t revn, uint64_t chip_id_with_bin);

}  // namespace hardware::adreno_a6xx
