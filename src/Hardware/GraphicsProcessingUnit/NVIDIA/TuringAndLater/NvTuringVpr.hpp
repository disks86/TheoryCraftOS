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

// The VPR scrub of 7.2 step 2 and 16 (docs/Hardware/Nvidia/TuringAndLater.md) on TU10x, TU11x and GA102 to GA107 without GSP-RM: when
// 0x1fa80c bit 4 says the video protected region still locks VRAM, the `nvdec/scrubber.bin` HS ucode runs on NVDEC0's falcon (mailbox 0
// = 0), and the bit is read again; still set is an I/O error. A missing image is only reported (nouveau warns and goes on). The falcon
// side (the HS v1 PIO load on Turing, the HS v2 DMA load verified by the boot ROM on GA102 and later, the MAILBOX0 check) is the Falcon
// unit's nv_falcon_vpr_scrub (Falcon.md 13.2); this file finds NVDEC0 in the device information table, prepares the image and maps the
// outcome. The image copy the falcon loads from is allocated for the run and freed after it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_turing {

enum class NvTuringVprStatus : uint8_t {
  Ok,
  Unsupported,   // GSP-RM owns VPR on this chip (Hopper, Blackwell, GA100, Ada) or the chip has no NVDEC
  Dead,          // BAR0 answered all-ones
  Blocked,       // the VPR register read as a priv-bus error
  NoEngine,      // VRAM is locked but the device information table names no NVDEC0
  BadImage,      // the scrubber file breaks a rule of its format (Falcon.md 8.2)
  OutOfMemory,   // no memory for the image copy
  IoError,       // the scrubber failed (MAILBOX0 not 0) or VRAM is still locked after it (7.2 step 2: EIO)
  Timeout,       // the falcon did not halt
  Failed,        // another refusal of the falcon layer
};
[[nodiscard]] const char* nv_turing_vpr_status_name(NvTuringVprStatus status);

struct NvTuringVprResult {
  bool locked = false;            // 0x1fa80c bit 4 was set at the start
  bool ran = false;               // the scrubber ran
  bool image_missing = false;     // locked, but no scrubber image was given (TU117 has none; 8): VRAM stays locked, as nouveau leaves it
  uint32_t mailbox0 = 0;          // the scrubber's answer
};

// 7.2 step 2. `scrubber` is the file `nvdec/scrubber.bin` (empty: not available). `allocator` gives the copy the falcon loads from
// (device memory, 256-byte aligned for the GA102 DMA load). Unsupported on chips without the non-GSP path.
[[nodiscard]] NvTuringVprStatus nv_turing_vpr_scrub(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                    allocators::IAllocator& allocator, const NvTuringEngines& engines, ConstByteView scrubber,
                                                    NvTuringVprResult* out);

}  // namespace hardware::nv_turing
