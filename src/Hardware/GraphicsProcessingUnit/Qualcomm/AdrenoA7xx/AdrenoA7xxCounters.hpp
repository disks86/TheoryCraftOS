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

// Counters, system cache and CCU carve-outs of the A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md):
//
//   read_time_ticks() / read_busy_ticks()   section 15.5: the 19.2 MHz always-on counter (GMU_CX_AO_COUNTER on the A750 family, else
//                                           GMU_ALWAYS_ON_COUNTER; the A702's GMU-wrapper window has the same registers) read high, low,
//                                           high, and the GX busy counter XOCLK_0; ticks_to_us() = ticks x 10 / 192
//   bind_system_cache()                     section 9.5 through adreno_gmu::AdrenoGmuLlc (GPU and GPUHTW slices, GBIF_SCACHE_CNTL1/0)
//   ccu_layout() / rb_ccu_cache_cntl()      section 11.4: where the depth and color CCUs (and the A750 attribute buffer) sit in GMEM for
//                                           sysmem and GMEM rendering, and the RB_CCU_CACHE_CNTL value that places them
//   perf_registers()                        the performance-counter groups (PerfCounters companion, tables::kPerfGroups): the select
//                                           and counter registers of one counter and the CP_APERTURE_CNTL_HOST value of its pipe
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuLlc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"

namespace hardware::adreno_a7xx {

// ------------------------------------------------------------------------------------------------------------------- 15.5

inline constexpr uint32_t kCounterHz = 19'200'000;
// A 64-bit counter split over a low and a high dword, read high, low, high until both high reads agree (at most this many tries; the low half
// wraps every 224 s, so two wraps within one try mean a dead or all-ones device).
inline constexpr uint32_t kSplitReadTries = 4;
// The always-on time in 19.2 MHz ticks. False when the high reads never agreed.
[[nodiscard]] bool read_time_ticks(adreno_gmu::AdrenoGmuRegisterMap& map, uint64_t* ticks);
// GX busy ticks (XOCLK_0, its select written in init step 30). False on the A702 (the GMU wrapper has no GMU power counters: the document gives
// no busy counter for it) or when the reads never agreed.
[[nodiscard]] bool read_busy_ticks(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, uint64_t* ticks);
// ticks x 10 / 192 without overflow for any 64-bit tick count.
constexpr uint64_t ticks_to_us(uint64_t ticks) { return ticks / 192 * 10 + ticks % 192 * 10 / 192; }
static_assert(ticks_to_us(19'200'000) == 1'000'000);
static_assert(ticks_to_us(191) == 9 && ticks_to_us(~uint64_t{0}) > ~uint64_t{0} / 20);

// ------------------------------------------------------------------------------------------------------------------- 9.5

// Binds the GMU unit's LLC code for the chip (GMU chips only: the A702 does not use the LLC; `llcc` null: the SoC has none). The A7xx has no
// MMU-500 write-allocate split.
void bind_system_cache(adreno_gmu::AdrenoGmuLlc& llc, adreno_gmu::IAdrenoGmuLlcc* llcc, const ChipConfig& chip,
                       const adreno_gmu::ChipInfo& gmu_chip);

// ------------------------------------------------------------------------------------------------------------------- 11.4

enum class CcuCacheSize : uint8_t { Full = 0, Half = 1, Quarter = 2, Eighth = 3 };
struct CcuLayout {
  uint32_t depth_offset = 0, depth_bytes = 0;     // depth_bytes 0: the depth CCU is not carved out (GMEM rendering before the A750)
  uint32_t color_offset = 0, color_bytes = 0;
  uint32_t attr_offset = 0, attr_bytes = 0;       // A750 only
  CcuCacheSize depth_size = CcuCacheSize::Full, color_size = CcuCacheSize::Full;
  uint32_t free_bytes = 0;                        // GMEM rendering: the bytes below the carve-outs, free for tiles
};
inline constexpr uint32_t kCcuDepthBytesPerCcu = 256 * 1024, kCcuColorBytesPerCcu = 64 * 1024;
inline constexpr uint32_t kAttrSysmemBytesPerCcu = 0x20000, kAttrGmemBytesPerCcu = 0xc000;
// False for the A702 (an A6xx CCU) and when the carve-outs do not fit the chip's GMEM.
[[nodiscard]] bool ccu_layout(const ChipConfig& chip, bool gmem_rendering, CcuLayout* out);
// RB_CCU_CACHE_CNTL for the layout: offsets in 4 KiB units, offset bit 21 in the _HI bits. False for an offset that is not 4 KiB aligned or
// does not fit 22 bits.
[[nodiscard]] bool rb_ccu_cache_cntl(const CcuLayout& layout, uint32_t* value);

// ------------------------------------------------------------------------------------------------- performance counters

enum class PerfStatus : uint8_t {
  Ok,
  BadGroup,      // no such group
  BadCounter,    // the group has fewer counters
  Reserved,      // the kernel's own counter (CP 0, ALWAYS_COUNT for the submission statistics)
  NoPipe,        // a BV group on a chip without the BV pipe
  Unsupported,   // the A702: an A6xx counter block that the A7xx database does not describe
  NotPowered,    // the GPU is off (selects are reprogrammed at the next power-up)
  GxTimeout,     // the GMU did not grant GX
  Busy,          // the CP held the power-up list lock for the whole second
  Full,          // no room left in the power-up list (or in the device's table of selections)
  NotSelected,   // release of a counter that was not selected
  Unstable,      // the high half changed on every one of kSplitReadTries reads
};
const char* perf_status_name(PerfStatus status);

struct PerfRegisters {
  uint32_t select = 0;     // dword offset of the select register
  uint32_t counter = 0;    // dword offset of the counter's low half (the high half follows)
  uint32_t aperture = 0;   // CP_APERTURE_CNTL_HOST to write the select with; 0 for a global group
  Pipe pipe = Pipe::None;
};
// `for_read`: the reserved counter may be read (only not selected).
[[nodiscard]] PerfStatus perf_registers(const ChipConfig& chip, uint32_t group, uint32_t counter, PerfRegisters* out, bool for_read = false);

}  // namespace hardware::adreno_a7xx
