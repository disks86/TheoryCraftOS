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

// The A5xx chips and what the driver needs to know about each (docs/Hardware/Qualcomm/AdrenoA5xx.md 1, 7, 8, 9, 15, 16):
//
//   kChips / find_chip()     the catalogue, matched exactly by chip ID (an unknown A5xx ID is not driven)
//   chip_id_from_*()         the chip ID from the GPU node: `qcom,adreno-XYZ.W`, `qcom,adreno-%08x`, the old `qcom,chipid` property
//   speed bins and OPPs      the `opp-supported-hw` filter of the speed-bin fuse and the fast rate
//   highest bank bit         the per-SoC table, with an SMEM value taking precedence
//
// Everything here is a pure function of its inputs: no registers, no allocation.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_a5xx {

enum class ChipKind : uint8_t { A505, A506, A508, A509, A510, A512, A530, A540 };

// The quirks and per-chip workarounds of section 16 (and the conditions of section 7 that are not quirks by name).
namespace quirk {
inline constexpr uint32_t kTwoPassUseWfi = 1u << 0;        // PC_DBG_ECO_CNTL bit 8 (A505, A506, A530)
inline constexpr uint32_t kFaultDetectMask = 1u << 1;      // RBBM_INTERFACE_HANG_MASK_CNTL11..18 (A530)
inline constexpr uint32_t kLmLoadKillDisable = 1u << 2;    // VPC_DBG_ECO_CNTL bit 23, HLSQ_DBG_ECO_CNTL bit 18 cleared
inline constexpr uint32_t kRbSamplerDp2 = 1u << 3;         // RB_DBG_ECO_CNTL bit 9 (A505, A506, A508, A509, A512)
inline constexpr uint32_t kCcuContextDoneFix = 1u << 4;    // RB_DBG_ECO_CNTL bit 11 cleared (A510)
inline constexpr uint32_t kVbifFifoReset = 1u << 5;        // RBBM_BLOCK_SW_RESET_CMD before power collapse (A510, A530)
inline constexpr uint32_t kStatEvent = 1u << 6;            // CP_EVENT_WRITE 0x10 after CP_ME_INIT (A530)
inline constexpr uint32_t kCpzRetention = 1u << 7;         // no zap-shader resume call (A506)
inline constexpr uint32_t kGateOffWrreq = 1u << 8;         // VBIF_GATE_OFF_WRREQ_EN = 9 and UCHE_DBG_ECO_CNTL_2 = hbb - 13 (A509, A512, A540)
inline constexpr uint32_t kSpDbgEcoHigh = 1u << 9;         // SP_DBG_ECO_CNTL = 0x40000800 in Mesa's restore state (A510, A530)
inline constexpr uint32_t kHlsqDbgEcoZero = 1u << 10;      // HLSQ_DBG_ECO_CNTL = 0 in Mesa's restore state (A540)
inline constexpr uint32_t kCcuCacheFull = 1u << 11;        // RB_CCU_CNTL cache sizes FULL in GMEM mode (A505, A506, A510)
}  // namespace quirk

// The clock-gating table variant (15).
enum class ClockGating : uint8_t {
  Full,     // A510, A530, A540: four SP/TP/RB/CCU instances
  Small,    // A505, A506, A508: instance 0 only; the UCHE registers in the order CNTL2, CNTL3, CNTL4, CNTL; HYST_UCHE 0x00FFFFF4
  Medium,   // A509, A512: instances 0 and 1
};

struct CpQueueSizes {
  uint32_t meq_thresholds, merciu_size, roq_thresholds_2, roq_thresholds_1;
};

struct ChipInfo {
  ChipKind kind;
  uint16_t gpu_id;                  // MSM_PARAM_GPU_ID: 505 ... 540
  uint32_t chip_ids[2];             // A530 has two revisions
  uint8_t chip_id_count;
  uint32_t gmem_bytes;
  uint8_t sp_cores;
  uint8_t default_hbb;              // Mesa's highest bank bit (the kernel's comes from the SoC, see highest_bank_bit())
  uint8_t register_file_vec4;       // per fiber (compiler occupancy only)
  uint8_t wave_granularity;
  uint32_t quirks;
  ClockGating clock_gating;
  uint8_t vbif_xin_mask;            // 0x7 with three XIN ports, else 0xF
  uint16_t autosuspend_ms;          // 66 on A505, 250 otherwise
  uint8_t rings;                    // 4, 1 on A510
  CpQueueSizes cp_queues;           // 7 step 11
  uint16_t pc_primitive_a, pc_primitive_b;   // 7 step 12: PC_DBG_ECO_CNTL = a << 11 | b << 22
  const char* gpmu_firmware;        // A530/A540, else nullptr
  const char* zap_image;            // nullptr: none in the table (A505, A510)

  bool has(uint32_t q) const { return (quirks & q) != 0; }
  bool has_gpmu() const { return gpmu_firmware != nullptr; }
  // Highest instance count of the per-block clock-gating registers.
  uint8_t gating_instances() const { return clock_gating == ClockGating::Full ? 4 : clock_gating == ClockGating::Medium ? 2 : 1; }
};

inline constexpr uint32_t kKiB = 1024;
inline constexpr ChipInfo kChips[] = {
    {ChipKind::A505, 505, {0x05000500, 0}, 1, 136 * kKiB, 1, 14, 64, 1,
     quirk::kTwoPassUseWfi | quirk::kLmLoadKillDisable | quirk::kRbSamplerDp2 | quirk::kCcuCacheFull, ClockGating::Small, 0x7, 66, 4,
     {0x20, 0x400, 0x40000030, 0x20100D0A}, 0x100, 0x100, nullptr, nullptr},
    {ChipKind::A506, 506, {0x05000600, 0}, 1, 136 * kKiB, 1, 14, 64, 1,
     quirk::kTwoPassUseWfi | quirk::kLmLoadKillDisable | quirk::kRbSamplerDp2 | quirk::kCpzRetention | quirk::kCcuCacheFull, ClockGating::Small, 0x7,
     250, 4, {0x20, 0x400, 0x40000030, 0x20100D0A}, 0x100, 0x100, nullptr, "a506_zap.mdt"},
    {ChipKind::A508, 508, {0x05000800, 0}, 1, 136 * kKiB, 1, 14, 64, 2, quirk::kLmLoadKillDisable | quirk::kRbSamplerDp2, ClockGating::Small, 0x7,
     250, 4, {0x20, 0x400, 0x40000030, 0x20100D0A}, 0x100, 0x100, nullptr, "a508_zap.mdt"},
    {ChipKind::A509, 509, {0x05000900, 0}, 1, 272 * kKiB, 2, 14, 96, 1, quirk::kLmLoadKillDisable | quirk::kRbSamplerDp2 | quirk::kGateOffWrreq,
     ClockGating::Medium, 0xF, 250, 4, {0x40, 0x400, 0x80000060, 0x40201B16}, 0x200, 0x200, nullptr, "a512_zap.mdt"},
    {ChipKind::A510, 510, {0x05010000, 0}, 1, 256 * kKiB, 2, 14, 64, 1,
     quirk::kCcuContextDoneFix | quirk::kVbifFifoReset | quirk::kSpDbgEcoHigh | quirk::kCcuCacheFull, ClockGating::Full, 0x7, 250, 1,
     {0x20, 0x20, 0x40000030, 0x20100D0A}, 0x200, 0x200, nullptr, nullptr},
    {ChipKind::A512, 512, {0x05010200, 0}, 1, 272 * kKiB, 2, 14, 96, 1, quirk::kLmLoadKillDisable | quirk::kRbSamplerDp2 | quirk::kGateOffWrreq,
     ClockGating::Medium, 0xF, 250, 4, {0x40, 0x400, 0x80000060, 0x40201B16}, 0x200, 0x200, nullptr, "a512_zap.mdt"},
    {ChipKind::A530, 530, {0x05030002, 0x05030004}, 2, 1024 * kKiB, 4, 15, 64, 2,
     quirk::kTwoPassUseWfi | quirk::kFaultDetectMask | quirk::kVbifFifoReset | quirk::kStatEvent | quirk::kSpDbgEcoHigh, ClockGating::Full, 0xF, 250,
     4, {0x40, 0x40, 0x80000060, 0x40201B16}, 0x400, 0x300, "a530v3_gpmu.fw2", "a530_zap.mdt"},
    {ChipKind::A540, 540, {0x05040001, 0}, 1, 1024 * kKiB, 4, 15, 96, 2, quirk::kLmLoadKillDisable | quirk::kGateOffWrreq | quirk::kHlsqDbgEcoZero,
     ClockGating::Full, 0xF, 250, 4, {0x40, 0x400, 0x80000060, 0x40201B16}, 0x400, 0x300, "a540_gpmu.fw2", "a540_zap.mdt"},
};
inline constexpr uint32_t kChipCount = sizeof(kChips) / sizeof(kChips[0]);

// The CP microcode of every A5xx (8).
inline constexpr const char* kPm4Firmware = "a530_pm4.fw";
inline constexpr const char* kPfpFirmware = "a530_pfp.fw";

// The catalogue entry whose chip ID is exactly `chip_id`; nullptr for an unknown ID.
const ChipInfo* find_chip(uint32_t chip_id);
const char* chip_name(ChipKind kind);

// --- Identification (1) ---
// `qcom,adreno-XYZ.W` (three decimal digits, a decimal patch level up to 255) or `qcom,adreno-%08x`. Empty for anything else (`qcom,adreno` itself).
[[nodiscard]] Optional<uint32_t> chip_id_from_compatible(StringView compatible);
// The old `qcom,chipid` property: one 32-bit big-endian cell.
[[nodiscard]] Optional<uint32_t> chip_id_from_property(ConstByteView property);
// The chip ID's patch level (passed to the A540 GPMU firmware, 8).
constexpr uint8_t chip_patch_level(uint32_t chip_id) { return static_cast<uint8_t>(chip_id & 0xff); }

// --- Speed bins and operating points (1, 4) ---
struct OperatingPoint {
  uint64_t hz = 0;
  uint32_t microvolt = 0;          // 0 where the OPP carries an `opp-level` instead (MSM8998, SDM630/636/660)
  uint32_t level = 0;              // RPM corner
  uint32_t peak_kbps = 0;          // `opp-peak-kBps` of the `gfx-mem` path
  uint32_t supported_hw = 0;       // `opp-supported-hw`
  bool has_supported_hw = false;   // an OPP without the property is valid for every bin
};
// The mask the speed-bin byte selects: 1 << bin, or 0x80 without the fuse cell (only the entries valid for every bin).
constexpr uint32_t speed_bin_mask(bool has_fuse, uint8_t bin) { return has_fuse ? (bin < 32 ? 1u << bin : 0) : 0x80u; }
constexpr bool opp_enabled(const OperatingPoint& opp, uint32_t bin_mask) { return !opp.has_supported_hw || (opp.supported_hw & bin_mask) != 0; }
// The fast rate: the highest enabled point. Empty when no point is enabled.
[[nodiscard]] Optional<OperatingPoint> fast_rate(ArrayView<const OperatingPoint> opps, uint32_t bin_mask);
// The voltage in mV of the enabled point at exactly `hz` (the AGC message, 8 and 15); 0 when there is none.
uint32_t millivolts_at(ArrayView<const OperatingPoint> opps, uint32_t bin_mask, uint64_t hz);
inline constexpr uint64_t kParkingRateHz = 27'000'000;   // the core clock while suspended (4, 15)
inline constexpr uint64_t kRbbmTimerHz = 19'200'000;

// --- Highest bank bit (9) ---
// The HBB of the SoC whose machine (root) compatible is `machine` (14 or 15), or 0 for the SoCs the kernel lists without one (MSM8956, MSM8976)
// and for an unknown SoC.
uint8_t soc_highest_bank_bit(StringView machine);
// The value used: an SMEM value in the valid range (13 to 16) wins, else the SoC table. Empty when neither gives one of at least 13 (A510 on
// MSM8956/8976 without SMEM: Linux stops with a BUG; the unit refuses to start).
[[nodiscard]] Optional<uint8_t> highest_bank_bit(StringView machine, uint8_t smem_hbb);

}  // namespace hardware::adreno_a5xx
