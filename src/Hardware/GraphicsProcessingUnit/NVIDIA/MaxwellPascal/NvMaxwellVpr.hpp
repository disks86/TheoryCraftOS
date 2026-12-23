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

// The VPR scrub of GP102..GP108 (docs/Hardware/Nvidia/MaxwellPascal.md section 7.6 and 7 step 5): video-protected memory still locked from
// the previous boot or a VBIOS run is released by nvidia/<chip>/nvdec/scrubber.bin, an HS image loaded without boot loader on NVDEC (8.7)
// that must end with mailbox 0 = 0. The query (0x100cd0 = 2, bit 4), the HS load and run and the falcon are the Falcon unit's
// (nv_falcon_vpr_scrub); this part finds the NVDEC falcon from the PTOP engine list, reads and parses the file, and reports the outcome.
//
// When the scrub fails, `locked` stays set in the report: the device must then leave the top of VRAM unused (7.6). The size of the locked
// region is not in the document (status file, open gaps).
//
// Not synchronized: the bring-up and resume run it before anything else uses VRAM.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFalconStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"

namespace hardware::nv_maxwell {

struct NvMaxwellVprReport {
  bool applies = false;     // GP102..GP108
  bool needed = false;      // VPR was locked before the scrub
  bool ran = false;         // the scrubber was started
  bool locked = false;      // VPR is still locked: the top of VRAM must stay unused
  nv_falcon::NvFalconStatus falcon = nv_falcon::NvFalconStatus::Ok;   // the Falcon unit's last result
  nv_falcon::NvFalconBootResult boot;                                 // the scrubber's mailboxes
};

// Runs 7.6 on GP102..GP108 (Ok with `applies` false elsewhere, nothing touched). `engines` is the PTOP list of 7.7 step 4: it must name NVDEC
// instance 0 with its falcon base. Ok when VPR was not locked (the file is not read then) or the scrub released it; NoFirmware without
// scrubber.bin; BadFirmware for a file that is not an HS v1 image; FirmwareError when the scrubber ends with another mailbox 0 or leaves VPR
// locked; BadArgument without NVDEC in `engines`; Timeout / DeviceLost / PrivError from the query or the run. `allocator` holds the file and
// the writable copy the signature is patched into for the length of the call.
[[nodiscard]] NvMaxwellStatus nvmaxwell_vpr_scrub(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                  const NvMaxwellFifoInfo& engines, driver::IFirmwareSource* firmware,
                                                  allocators::IAllocator& allocator, NvMaxwellVprReport* report);

}  // namespace hardware::nv_maxwell
