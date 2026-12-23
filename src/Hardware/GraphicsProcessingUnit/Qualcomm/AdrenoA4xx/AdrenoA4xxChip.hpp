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

// The A4xx parts and how the kernel learns which one it drives (docs/Hardware/Qualcomm/AdrenoA4xx.md 1, 3, 4, 5, 7, 8, 15, 16).
//
// The GPU has no identification register the drivers trust: the chip ID comes from the device tree (a `qcom,adreno-XYZ.W` compatible, a
// `qcom,adreno-` compatible with eight hex digits, or the legacy `qcom,chipid` property), and the catalog is matched on the whole ID. Every per-part
// difference that the start sequence, power management and recovery need is a field of ChipInfo, so that no code below tests a part by name.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a4xx {

enum class Part : uint8_t { A405, A418, A420, A430 };
const char* part_name(Part part);

// The VBIF programming of section 7 step 1: which of the three tables the part takes.
enum class VbifTable : uint8_t { A405, A420, A430 };

struct ChipInfo {
  uint32_t chip_id;
  Part part;
  uint8_t patch;               // the chip ID's low byte
  uint16_t revn;               // MSM_PARAM_GPU_ID (17)
  uint32_t gmem_bytes;         // 256 KiB internal (A405), else an OCMEM region
  bool uses_ocmem;             // A418, A420, A430 (KGSL USES_OCMEM)
  bool has_ccu;                // RB colour caches (not on A405): the MARB/CCU clock-gating rows
  uint8_t sp_count;            // SP, TPL1, RB instances (1 on A405, 4 otherwise)
  uint8_t protect_slots;       // 24 on A430/A418 (slots 16-23 at CP_PROTECT_REG_10), 16 otherwise
  VbifTable vbif;
  bool microcode_bootstrap;    // KGSL USE_BOOTSTRAP (A420, A430, A418)
  bool warm_start;             // KGSL WARM_START: only the jump tables are reloaded after a soft reset
  bool sptp_power_rail;        // A430, A418: RBBM_POWER_CNTL_IP collapse / un-collapse around the clocks, and after a soft reset
  bool peak_power_detection;   // A430 patch 1 only (KGSL PPD)
  bool power_on_fixup;         // A405, A420: the dummy compute dispatch after every power-up (15)
  bool top_clock_gating_off;   // A430 patch < 2: RBBM_CLOCK_CTL = 0
  bool cp_debug_skip_ib2;      // A420: CP_DEBUG bit 29
  bool bootstrap_chicken_bit;  // every part but A420: CP_DEBUG bit 14 before the bootstrap (kept set on A405, which does not bootstrap)
  bool regfile_sleep;          // every part but A420: RBBM_SP_REGFILE_SLEEP_CNTL_0/1 = 0x441
  bool idle_clocks_ctl2;       // A430 (mainline): RBBM_WAIT_IDLE_CLOCKS_CTL2 = 0x30
  bool hlsq_early_cycle;       // A420: RBBM_CLOCK_DELAY_HLSQ.EARLY_CYC = 2
  bool rb_l1_gating_off;       // A420: RBBM_CLOCK_CTL2_RB[i] = 0x00002020
  bool xpu_protect;            // A420, A430, A418: protect the XPU-violating ranges (5, 16)
  uint8_t cp_state_debug_entries;   // CP_STATE_DEBUG_INDEX/DATA entries in a crash dump: 0x14 on A420, 0x34 otherwise
  bool dump_sp_gating_off;     // A430 patch 1, A418: SP clock gating off before the debug bus is read (15, 16)
  bool dump_sp_after_reset;    // every part but A430: the SP/TPL1 ranges are read only after the CP and HLSQ block resets (15)
  bool dump_a405_ranges;       // A405: the A405 crash-dump ranges (no VMIDMT, no XPU, VBIF 0x20050000); the A420/A430 ranges otherwise
  uint64_t fast_rate_hz;       // the highest operating point of the SoC's OPP table (4): 550 MHz on MSM8939, 600 MHz on the others
};

// The catalog: A405 0x04000500, A418 0x04010800, A420 0x04020000, A430 0x04030000/01/02 (1).
ArrayView<const ChipInfo> chip_catalog();
// The entry of exactly this chip ID, or nullptr (an A4xx not in the catalog is refused: 7 step 1).
const ChipInfo* find_chip(uint32_t chip_id);

// Firmware (8): the same two files for every part.
inline constexpr StringView kPm4Firmware = "a420_pm4.fw";
inline constexpr StringView kPfpFirmware = "a420_pfp.fw";

// Fixed per-family numbers (1, 7, 10, 15).
inline constexpr uint64_t kAutosuspendUs = 66'000;
inline constexpr uint32_t kRingBytes = 32 * 1024;
inline constexpr uint64_t kGpuVaStart = 16ull << 20;     // the low 16 MiB are kept free (9)
inline constexpr uint64_t kGpuVaEnd = 1ull << 32;        // 32-bit GPU addresses
inline constexpr uint64_t kRbbmTimerHz = 19'200'000;
inline constexpr uint64_t kParkedCoreHz = 27'000'000;
inline constexpr uint32_t kHangCheckMs = 500;

// --- Chip ID sources (1) ---
inline constexpr StringView kCompatiblePrefix = "qcom,adreno-";
inline constexpr StringView kKgslCompatible = "qcom,kgsl-3d0";
inline constexpr StringView kChipIdProperty = "qcom,chipid";
// Core X, major Y, minor Z, patch W of `qcom,adreno-XYZ.W` (three decimal digits, a dot, a decimal patch up to 255), or the eight hex digits of
// `qcom,adreno-XXXXXXXX`. Empty for anything else.
[[nodiscard]] Optional<uint32_t> chip_id_from_compatible(StringView compatible);
// The `qcom,chipid` property: one big-endian 32-bit cell. Empty when the property is not exactly four bytes.
[[nodiscard]] Optional<uint32_t> chip_id_from_property(ConstByteView property);

}  // namespace hardware::adreno_a4xx
