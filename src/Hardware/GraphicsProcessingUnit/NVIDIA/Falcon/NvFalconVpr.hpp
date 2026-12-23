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

// The VPR scrubber (docs/Hardware/Nvidia/Falcon.md 13.2, checklist item 10): after boot, while the video protected region is still
// locked, the HS image nvdec/scrubber.bin runs on NVDEC (GP102..TU1xx: HS v1 by PIO; GA102+: HS v2 by DMA, verified by the boot ROM) and
// must end with MAILBOX0 = 0; the region must then no longer need a scrub.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconHsLoader.hpp"

namespace hardware::nv_falcon {

// How the chip reports a VPR that still needs a scrub: GP102..GV100 write 0x100cd0 = 2 and test bit 4 of the read-back; TU102+ test
// 0x1fa80c bit 4.
enum class NvFalconVprQuery : uint8_t { None, Gp102, Tu102 };
NvFalconVprQuery nv_falcon_vpr_query(const NvFalconChip& chip);

// Whether VPR still needs a scrub. Unsupported on chips without the scrubber (before GP102, GA100 and later GSP-RM-only parts, Tegra);
// DeviceLost / PrivBlocked when the register reads as such.
[[nodiscard]] NvFalconStatus nv_falcon_vpr_scrub_needed(driver::IRegisterSpace& bar0, const NvFalconChip& chip, bool* needed);

// The scrubber image, ready to run: `v1` on GP102..TU1xx (direct PIO: no bootloader), `v2` on GA102+. The MAILBOX0 check (0) is the
// function's; the rest of the boot request (timeout, IRQSCLR) is taken from the run.
struct NvFalconVprScrub {
  NvFalconHsV1Run v1;
  NvFalconHsV2Run v2;
};

// Runs the scrubber on `nvdec` when the query says VPR needs it (`ran` tells whether it did). FirmwareError when MAILBOX0 is not 0 or
// VPR still needs a scrub afterwards; BadArgument when `nvdec` is not the chip's NVDEC or a v1 run names a bootloader.
[[nodiscard]] NvFalconStatus nv_falcon_vpr_scrub(NvFalcon& nvdec, const NvFalconChip& chip, const NvFalconVprScrub& scrub, bool* ran,
                                                 NvFalconBootResult* result = nullptr);

}  // namespace hardware::nv_falcon
