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

// The msm render-node parameters of an A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 17), over the shared parameter code of AdrenoCommandStream
// (AdrenoCsUapi.hpp):
//
//   GPU_ID      revn (305, 307, 308, 320, 330; 0 for A305B)      GMEM_SIZE    the chip's GMEM (0 when GMEM in OCMEM could not be set up)
//   CHIP_ID     the chip ID; for A305B (no revn) the speed bin in bits 63:32
//   MAX_FREQ    the highest operating point in Hz                 GMEM_BASE    0x100000 (a user-space convention: GMEM is not mapped, 9.1)
//   PRIORITIES  1 ring * the scheduler priorities per ring        PP_PGTABLE   0 (one address space, 9.1)
//   FAULTS      the GPU's faults (hangs and error interrupts)     SUSPENDS     the power-downs
//
// TIMESTAMP (no always-on counter readout on A3xx) and VA_START / VA_SIZE (no per-process page tables) fail with EINVAL, as do the parameters of
// later generations (0x10 and above), which the document does not list for A3xx. SET_PARAM takes SYSPROF (applied to the GPU: 2 keeps it powered),
// COMM and CMDLINE; everything else is EINVAL.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"

namespace hardware::adreno_a3xx {

class AdrenoA3xxGpu;

inline constexpr uint64_t kMsmGmemBase = 0x100000;   // 9.1, 17

// The fixed part. `gmem_available` false (GMEM in OCMEM could not be allocated) reports GMEM_SIZE 0 so that user space renders in bypass mode.
// `speed_bin` is placed in CHIP_ID bits 63:32 only for a part without a revn (A305B).
adreno_cs::uapi::DeviceInfo msm_device_info(const ChipConfig& chip, const OperatingPoints& points, bool gmem_available, uint32_t speed_bin);

// The run-time part, from the running GPU.
class AdrenoA3xxParamSource final : public adreno_cs::uapi::IParamSource {
 public:
  explicit AdrenoA3xxParamSource(const AdrenoA3xxGpu& gpu) : gpu_(gpu) {}
  // A3xx has no always-on counter readout (17): TIMESTAMP is refused.
  bool read_always_on(uint64_t*) override { return false; }
  uint64_t global_faults() override;
  uint64_t suspends() override;

 private:
  const AdrenoA3xxGpu& gpu_;
};

// GET_PARAM for an A3xx: the shared code for the parameters section 17 lists, EINVAL for the rest. `file.per_process_vm` must be false on A3xx.
[[nodiscard]] adreno_cs::uapi::Err msm_get_param(const adreno_cs::uapi::ParamArgs& args, const adreno_cs::uapi::DeviceInfo& device,
                                                 const adreno_cs::uapi::FileState& file, adreno_cs::uapi::IParamSource& source, uint64_t* value);

// SET_PARAM for an A3xx: SYSPROF (needs perfmon capability: EPERM; above 2: EINVAL; then applied to `gpu`: EBUSY when level 2 cannot power the
// GPU up, and the file keeps its old level), COMM and CMDLINE (the caller copies the string), EN_VM_BIND refused (no per-process VM on A3xx: EINVAL).
[[nodiscard]] adreno_cs::uapi::Err msm_set_param(const adreno_cs::uapi::ParamArgs& args, adreno_cs::uapi::FileState& file, AdrenoA3xxGpu* gpu,
                                                 adreno_cs::uapi::SetAction* action);
// A file is closed: its SYSPROF level is given back to `gpu`.
void msm_release_file(adreno_cs::uapi::FileState& file, AdrenoA3xxGpu* gpu);

}  // namespace hardware::adreno_a3xx
