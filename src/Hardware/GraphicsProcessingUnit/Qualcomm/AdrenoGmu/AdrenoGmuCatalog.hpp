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

// The chip catalog of the Adreno GMU unit (docs/Hardware/Qualcomm/AdrenoGmu.md, sections 1, 7.4, 10.9, 15.2, 15.4, 15.9 and 16): which chip a
// device-tree node is, how its power is controlled (legacy GMU, GMU with HFI v2, GMU wrapper, RGMU), its firmware names, the GMU chip id it is
// given at boot, and the per-chip values the sequences need (clock-gating triple, BCM description, CLX and limits tables, idle level, the lists of
// AdrenoGmu.Tables.md). Everything here is constant data and pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_gmu {

// The register-layout generation (which offsets of AdrenoGmuRegisters.hpp apply). The A702 has an A7xx chip id but is an A6xx-like part.
enum class Generation : uint8_t { A6xx, A7xx, A8xx };

// The catalog families (main document section 1.1).
enum class Family : uint8_t { A6xxGen1, A6xxGen2, A6xxGen3, A6xxGen4, A7xxGen1, A7xxGen2, A7xxGen3, A8xxGen1, A8xxGen2 };

// How the host reaches power control (section 1.1).
enum class PowerControl : uint8_t {
  LegacyGmu,   // A630 family: GMU firmware with HFI v1, host-driven SPTPRAC, GX rail and DCVS through registers
  Gmu,         // GMU firmware with HFI v2: the firmware owns power sequencing
  Wrapper,     // no GMU firmware: only the register window (A610, A702, the A619 "holi" variant)
  Rgmu,        // A612: the reduced GMU (section 15.12)
};

enum class Chip : uint8_t {
  A610, A612, A615, A618, A619, A621, A623, A630, Adreno7c3, A640, A650, A660, A663, A680, A690, A702,
  A730, A722, Gen71500, A740, X185, A750, A810, A830, X285Family, X285, A840, A845, A850,
};

// The per-chip flags (section 1.1 notes, 7.1 step 8, 15.9).
enum ChipFlag : uint32_t {
  kFlagIfpc = 1u << 0,                // idle level IFPC (X185, A750, A810, A830, A840, A845, A850)
  kFlagSoftFuse = 1u << 1,            // speed bin from CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS when no nvmem cell (X285 family)
  kFlagSecureInit = 1u << 2,          // the GPU init-registers SCM call once per system boot (A750, A8xx)
  kFlagRayTracingAlways = 1u << 3,    // ray tracing without reading the fuse (A740)
  kFlagWfiConfig = 1u << 4,           // clock gating also writes GMU_CX_GMU_WFI_CONFIG = 3 (KGSL gen7_9_x, the A750)
};

// One BCM of a chip whose catalog lists BCMs (section 15.2). `fixed`: votes only the performance-mode flag (ACV).
struct BcmInfo {
  const char* name;
  uint32_t bus_width;
  bool fixed;
  uint32_t perfmode;   // the flag a fixed BCM votes
};
struct BcmSet {
  BcmInfo bcm[3];
  uint32_t count = 0;           // 0: the chip lists no BCMs
  uint32_t perfmode_threshold = 0;  // kBps; 0: none (A6xx and A623 always vote performance mode)
};

// One CLX domain of CLX_TBL (section 10.9).
struct ClxDomain {
  uint32_t data;      // bits 15:0 migration time, 21:16 rating, 27:22 phases, 28 path, 31:29 extra
  uint32_t clxt, clxh, urgent_mode, leakage_enable, budget;
};
// One element of the limits TABLE (section 10.9).
struct LimitsEntry {
  uint8_t feature;   // 0 IFF, 1 PCLX
  uint8_t domain;    // 0 GX, 1 MX
  uint32_t enable, sid, mitigation_time_us, limit_ma;
};
struct ClxTable {
  ClxDomain domains[2];        // GX, then MX
  LimitsEntry limits[4];
  uint32_t limit_count;
};

// The AO clock-gating triple written to CGC_MODE_CNTL / CGC_DELAY_CNTL / CGC_HYST_CNTL (section 15.4).
struct CgcTriple {
  uint32_t mode, delay, hyst;
};

struct ChipInfo {
  uint32_t chip_id{};
  const char* soc{};               // top-level machine compatible this entry is limited to, or nullptr
  Chip chip{};
  const char* name{};
  Family family{};
  PowerControl power{};
  const char* sqe_firmware{};
  const char* gmu_firmware{};      // nullptr: no GMU image (wrapper chips)
  const char* zap_firmware{};      // nullptr: the catalog names none (a device tree can still name one)
  const char* aqe_firmware{};      // A8xx with an AQE
  uint32_t gmu_chip_id{};          // 0: derived from the GPU chip id (section 7.4 step 9)
  uint8_t max_slices{};            // A8xx; 0 elsewhere
  uint8_t thin_memory_config{};    // FEATURE_CTRL(THINMEM_CFG) config, 0: none
  uint32_t flags{};                // ChipFlag
  CgcTriple cgc{};
  BcmSet bcms{};
  const ClxTable* clx{};           // nullptr: no CLX table
  const tables::ValueList* clock_gating{};   // nullptr: no list (global CGC load on A750 and A8xx; untouched on the generic A618 entry)
  const tables::ValueList* gbif{};
  const tables::RegisterList* power_up{};    // IFPC-and-preemption static list
  const tables::RegisterList* ifpc{};        // IFPC-only static list
  const tables::DynamicList* dynamic{};
  const tables::FixedBandwidthTable* fixed_bandwidth{};
};

// Every catalog entry, in match order (SoC-specific entries precede the generic one of the same chip id).
ArrayView<const ChipInfo> chip_catalog();

// The entry for `chip_id` on the machine whose top-level compatibles are `machine` (the first matching entry wins: a SoC-limited entry matches only
// when one of `machine` equals its SoC). nullptr: the chip is not covered by this document.
const ChipInfo* find_chip(uint32_t chip_id, ArrayView<const StringView> machine);

// Chip id from one GPU-node compatible (section 1.2): "qcom,adreno-XYZ.W" (decimal digits: core X, major Y, minor Z, patch W) or
// "qcom,adreno-%08x". False for anything else (the generic "qcom,adreno" included).
[[nodiscard]] bool chip_id_from_compatible(StringView compatible, uint32_t* chip_id);
// The legacy `qcom,chipid` property: one big-endian 32-bit cell.
[[nodiscard]] bool chip_id_from_property(ConstByteView property, uint32_t* chip_id);

// What a GMU device-tree node is (section 1.3).
enum class GmuNodeKind : uint8_t { None, Gmu, Wrapper, Rgmu };
GmuNodeKind gmu_node_kind(StringView compatible);

// The power control a chip uses on this node: the catalog's, except that a wrapper node (the A619 "holi") makes any chip a wrapper chip.
PowerControl power_control(const ChipInfo& chip, GmuNodeKind node);

// The GMU chip id written at boot (section 7.4 step 9): the catalog's override, or derived from the GPU chip id.
uint32_t gmu_chip_id(const ChipInfo& chip);
constexpr uint32_t derive_gmu_chip_id(uint32_t chip_id) { return (chip_id & 0xffff0000u) | ((chip_id << 4) & 0xf000u) | ((chip_id << 8) & 0x0f00u); }

Generation generation(const ChipInfo& chip);

// The family groups of section 1.2 and the quirk conditions of section 16.
bool is_a610_family(const ChipInfo& chip);    // A610, A612, A702
bool is_a615_family(const ChipInfo& chip);    // A618, A619
bool is_a630_family(const ChipInfo& chip);    // 6XX_GEN1 chips that have a GMU (legacy HFI)
bool is_a640_family(const ChipInfo& chip);    // 6XX_GEN2
bool is_a650_family(const ChipInfo& chip);    // 6XX_GEN3 and 6XX_GEN4
bool is_a660_family(const ChipInfo& chip);    // 6XX_GEN4
bool is_a740_family(const ChipInfo& chip);    // 7XX_GEN2 and 7XX_GEN3
bool is_a750_family(const ChipInfo& chip);    // 7XX_GEN3
bool is_a850_family(const ChipInfo& chip);    // A845, A850
// RSCC with ten TCSs whose status registers lie 4 dwords higher (A740 family, A722, A8xx; section 15.6 step 4, 16).
bool has_extended_rscc_tcs(const ChipInfo& chip);
// RSCC sequencer memory at 0x154 and hidden TCS command 2 data 0x80000021 (A740 family, A722; section 15.8).
bool has_a740_rscc_sequencer(const ChipInfo& chip);
// The `hub` clock rate before boot: 200 MHz on the A740 family, 150 MHz elsewhere (section 7.2 step 2).
uint32_t hub_clock_hz(const ChipInfo& chip);
inline constexpr uint32_t kGmuClockHz = 200'000'000;
// RSC stop polls RSC_STATUS0_DRV0 bit 30 instead of 16 on the A840 and the A850 family (section 15.8).
uint32_t rsc_stop_status_bit(const ChipInfo& chip);
// The PDC is programmed by the host (A6xx before the A650 family; section 15.8).
bool host_programs_pdc(const ChipInfo& chip);
// The RSCC base: the `rscc` resource, the GPU block + 0x50000 bytes, or the `gmu` mapping + 0x23000 bytes (section 4.1).
enum class RsccLocation : uint8_t { Resource, GpuBlock, GmuWindow };
RsccLocation rscc_location(const ChipInfo& chip);
// The GMU addresses of the TCMs (section 8.4).
uint32_t dtcm_gmu_address(const ChipInfo& chip);
inline constexpr uint32_t kItcmGmuAddress = 0;
inline constexpr uint32_t kTcmBytes = 16 * 1024;
// GEMNoC workaround at collapse: A7xx, A621, 7c3 (section 16).
bool needs_gemnoc_workaround(const ChipInfo& chip);
// FAL10 veto at boot: A650 family, A7xx, A8xx (section 16).
bool needs_fal10_veto(const ChipInfo& chip);
// No GPU software reset: A610 and A8xx (section 15.7).
bool has_software_reset(const ChipInfo& chip);
// The chip has a GBIF (all but A630; section 7.5 step 2, 15.7).
bool has_gbif(const ChipInfo& chip);
// RBBM_CLOCK_CNTL target when clock gating is enabled (section 15.4 step 4).
uint32_t clock_control_target(const ChipInfo& chip);

}  // namespace hardware::adreno_gmu
