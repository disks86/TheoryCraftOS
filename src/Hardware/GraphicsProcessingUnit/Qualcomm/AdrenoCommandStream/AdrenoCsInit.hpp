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

// CP initialisation pieces (docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.5, 7, 7.1): the CP_ME_INIT packet of each generation, the register
// protection entries in both formats with the programming order of each generation, and the CP_APRIV_CNTL values.
//
// The per-chip protection tables are the family units' (they live in the per-generation documents); this code encodes and programs them.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_cs {

// --- CP_ME_INIT (7.1) ---
inline constexpr uint32_t kMeInitMaskA2xx = 0x3ff, kMeInitMaskA3xx = 0x3f7, kMeInitMaskA5xx = 0x2f, kMeInitMaskA7xx = 0x14b;
inline constexpr uint32_t kMeInitNoDms = 1u << 11;              // A7xx [KGSL] on chips without DMS
inline constexpr uint32_t kMeInitErrorDetection = 0x20000000;
inline constexpr uint32_t kMeInitA2xxProtection = 0x200001f2;
inline constexpr uint32_t kMeInitPowerUpListDynamic = 0x80000000;
inline constexpr uint32_t kA5xxWorkaroundTokenEndSync = 0x01, kA5xxWorkaroundsA530 = 0x0b;

struct MeInitParams {
  // A2xx: the eight context-shadow register offsets (register - 0x2000, from the A2xx document) and the chip facts that change the payload.
  uint32_t a2xx_context_shadow[8] = {};
  bool a2xx_a225 = false;           // shader partition 0x80000300 instead of 0x80000180
  bool a2xx_protection = true;      // false with a legacy PM4 image (version word 0) or with the IOMMU (dword 15 = 0, no CP_SET_PROTECTED_MODE)
  // A3xx/A4xx: send 0x20000000 in dword 14 (the vendor drivers' value) instead of Linux's 0.
  bool a3xx_error_checking = false;
  // A5xx: the chip ID decides the microcode workaround dword.
  uint32_t chip_id = 0;
  // A7xx/A8xx: the power-up register list and the DMS flag.
  uint64_t power_up_list = 0;
  bool no_dms = false;
};
// The A5xx workaround dword: 0x0b on A505, A506, A530; 0x01 on A510; 0 otherwise.
uint32_t a5xx_ucode_workarounds(uint32_t chip_id);
// Writes CP_ME_INIT as the generation sends it: A7xx/A8xx after CP_THREAD_CONTROL(CONCURRENT_BIN_DISABLE), A2xx with protection followed by
// CP_SET_PROTECTED_MODE 1. Errors stay in the writer.
void write_me_init(StreamWriter& writer, const MeInitParams& params);

// --- Register protection (5.5) ---
// Old format (A3xx to A5xx): 0x60000000 (trap reads and writes) | log2(count) << 24 | register << 2. Empty when the count is not a power of two up to
// 2^31, the base is not aligned to it, or the byte address does not fit 20 bits.
[[nodiscard]] Optional<uint32_t> protect_entry_old(uint32_t first_register, uint32_t count);
// New format (A6xx and later): first register | (count - 1) << 18 | block_reads << 31. Empty when the register is over 0x3ffff or count is 0 or
// over 0x2000 (Linux's 14-bit mask would spill into the read bit).
[[nodiscard]] Optional<uint32_t> protect_entry_new(uint32_t first_register, uint32_t count, bool block_reads);

inline constexpr uint32_t kProtectCtrlOld = 7, kProtectCntlA6xx = 0xb, kProtectCntlA8xxPipe = 0xffff000b;

// A8xx per-pipe registers are reached through the pipe aperture (A8xx document): the family unit selects the pipe.
enum class CpPipe : uint8_t { Br, Bv, Lpac, Aqe0, Aqe1, Dde0, Dde1 };
class IPipeAperture {
 public:
  virtual void select(CpPipe pipe) = 0;

 protected:
  ~IPipeAperture() = default;
};

enum class InitError : uint8_t { None, NotInGeneration, TooManyEntries, NoPipeAperture };
const char* init_error_name(InitError error);
// Programs the control register and the table in the generation's order. A3xx-A5xx: control 7, entry i in slot i. A6xx/A7xx: control 0xb, entries
// 0..n-2 (zeros skipped) in slots 0..n-2, the last entry in slot 31. A8xx: every non-zero entry in CP_PROTECT_GLOBAL(i), then for BR and BV the
// pipe control 0xffff000b and the last non-zero entry in CP_PROTECT_PIPE(15). TooManyEntries when the table has more entries than slots.
[[nodiscard]] InitError program_protect(driver::IRegisterSpace& registers, Generation generation, ArrayView<const uint32_t> table,
                                        IPipeAperture* pipes = nullptr);

// --- CP_APRIV_CNTL (5.5) ---
inline constexpr uint32_t kAprivIcache = 1u << 0, kAprivRbFetch = 1u << 1, kAprivRbPackets = 1u << 2, kAprivRptrShadow = 1u << 3,
                          kAprivScratch = 1u << 4, kAprivCrashDumpRead = 1u << 5, kAprivCrashDumpWrite = 1u << 6;
inline constexpr uint32_t kAprivA6xx = 0x6e, kAprivBr = 0x6f, kAprivOtherPipe = 0x0f;
static_assert(kAprivA6xx == (kAprivCrashDumpWrite | kAprivCrashDumpRead | kAprivRptrShadow | kAprivRbPackets | kAprivRbFetch));
// Writes the APRIV values of a chip with APRIV: A6xx 0x6e; A7xx BR 0x6f, BV and LPAC 0x0f; A8xx BR 0x6f and 0x0f for each pipe of `other_pipes`
// (the family unit lists them: every pipe up to the DDE pipes, LPAC excluded). Nothing for chips without APRIV (and A2xx-A5xx).
[[nodiscard]] InitError program_apriv(driver::IRegisterSpace& registers, Generation generation, bool has_apriv, IPipeAperture* pipes = nullptr,
                                      ArrayView<const CpPipe> other_pipes = ArrayView<const CpPipe>());

}  // namespace hardware::adreno_cs
