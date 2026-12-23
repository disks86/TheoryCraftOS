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

// The user-space parameters of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md section 17, 18 item 12): the A6xx values of the MSM
// GET_PARAM interface, answered through adreno_cs::uapi::get_param (the parameter set and its error codes are AdrenoCommandStream's 17.1).
//
//   GPU_ID          revn (0 for parts identified by chip id only)        GMEM_SIZE      the catalog's GMEM bytes (1.2)
//   CHIP_ID         chip id; speed bin in bits 47:32 when revn is 0      MAX_FREQ       the highest operating point
//   TIMESTAMP       the always-on counter (the device's IParamSource)    GMEM_BASE      0x100000 on GEN1/GEN2, 0 on GEN3/GEN4
//   PRIORITIES      rings x 3 = 3 (one ring)                             FAULTS/SUSPENDS counters (IParamSource)
//   VA_START/SIZE   0x100000000 and 4 GiB or 2^IAS - 4 GiB, only with a per-process page table (EINVAL otherwise)
//   HIGHEST_BANK_BIT, UBWC_SWIZZLE, MACROTILE_MODE: the UBWC row's values (7.5), ENOENT when the platform has no UBWC configuration entry
//   UCHE_TRAP_BASE  0x0001fffffffff000
//   RAYTRACING, HAS_PRR, AQE: 0 (A6xx has none of them; 9.1 item 5: A6xx does not use PRR)
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a6xx {

// The fixed part of the parameters. `ubwc`: the program built from the SoC's UBWC row, empty when the platform has no row. `max_freq_hz`: the highest
// operating point of the GPU's frequency table.
struct ParamDevice {
  adreno_cs::uapi::DeviceInfo info;
  bool has_ubwc_config = false;
};
ParamDevice param_device(const ChipInfo& chip, const Optional<UbwcProgram>& ubwc, const adreno_gmu::SpeedBin& bin, uint64_t max_freq_hz);

// The VA range of a file whose context has its own page table (9.1, 17): VA_START 0x100000000, VA_SIZE from user_va_size(). `ias`: the input-address
// size of the SMMU's TTBR1 configuration (0: unknown, 4 GiB). False (the file is left unchanged) for an ias user_va_size() refuses.
[[nodiscard]] bool set_per_process_range(const ChipEntry& chip, uint32_t ias, adreno_cs::uapi::FileState* file);

// MSM GET_PARAM on an A6xx. The UBWC parameters answer NoEnt without a UBWC configuration entry; everything else is adreno_cs::uapi::get_param.
[[nodiscard]] adreno_cs::uapi::Err get_param(const adreno_cs::uapi::ParamArgs& args, const ParamDevice& device, const adreno_cs::uapi::FileState& file,
                                             adreno_cs::uapi::IParamSource& source, uint64_t* value);

}  // namespace hardware::adreno_a6xx
