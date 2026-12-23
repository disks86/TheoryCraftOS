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

// The WOPCM layout (docs/Hardware/Intel/GuCHuC.md 7.2): how the write-once protected memory at the bottom of the GGTT is split between the
// HuC image, the GuC and the hardware context area, and the two write-once registers that fix it until the next function-level reset.
// The GGTT allocator must never hand out an address below ggtt_floor() for anything the GuC reads, nor at or above kGucGgttTop.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kKiB = 1024;
inline constexpr uint32_t kMiB = 1024 * 1024;
inline constexpr uint32_t kGucGgttTop = 0xFEE00000;   // GGTT addresses at or above this are not reachable by the GuC
inline constexpr uint32_t kWopcmReservedHead = 16 * kKiB;
inline constexpr uint32_t kWopcmGucReserved = 16 * kKiB;
inline constexpr uint32_t kWopcmGucStackReserved = 8 * kKiB;
inline constexpr uint32_t kWopcmGucOffsetAlignment = 16 * kKiB;
inline constexpr uint32_t kWopcmGen9GucOffset = 144 * kKiB;   // the Gen9 dword-gap check

// The WOPCM size of the platform's table (7.2).
uint32_t uc_wopcm_size(const UcPlatform& platform);
// The size assumed when the registers were found locked (xe: the platform's maximum).
uint32_t uc_wopcm_locked_size(const UcPlatform& platform, bool guc_is_privileged);
// The hardware context area at the top of the WOPCM.
uint32_t uc_wopcm_context_reserved(const UcPlatform& platform);

struct UcWopcmLayout {
  uint32_t wopcm_size = 0;
  uint32_t guc_base = 0, guc_size = 0;
  bool was_locked = false;          // the registers already held a layout (firmware or an earlier driver load)
  bool huc_loading_agent = false;   // the GuC DMA engine loads the HuC
  // Nothing the GuC must read may be mapped below this GGTT address.
  uint32_t ggtt_floor() const { return wopcm_size; }
};

enum class UcWopcmError : uint8_t {
  None,
  NoRoom,             // computed or locked values fail a rule of 7.2 step 3
  SizeWriteFailed,    // GUC_WOPCM_SIZE did not read back as written
  OffsetWriteFailed,  // DMA_GUC_WOPCM_OFFSET did not read back as written
};
const char* uc_wopcm_error_name(UcWopcmError error);

// Computes the layout for upload sizes `guc_upload` and `huc_upload` (0: no HuC image) without touching a register (7.2 step 2 and 3).
[[nodiscard]] UcWopcmError uc_wopcm_compute(const UcPlatform& platform, uint32_t wopcm_size, uint32_t guc_upload, uint32_t huc_upload, UcWopcmLayout* out);
// Checks a layout against the rules of 7.2 step 3.
[[nodiscard]] bool uc_wopcm_valid(const UcPlatform& platform, const UcWopcmLayout& layout, uint32_t guc_upload, uint32_t huc_upload);

// The whole of 7.2 on the GT's registers: reads them, takes a locked layout or computes one, validates it, and (if not locked) writes and
// verifies both registers. Do this once per function-level reset. Hold GT forcewake.
[[nodiscard]] UcWopcmError uc_wopcm_program(driver::IRegisterSpace& gt, const UcPlatform& platform, uint32_t guc_upload, uint32_t huc_upload,
                                            UcWopcmLayout* out);

}  // namespace hardware::intel_uc
