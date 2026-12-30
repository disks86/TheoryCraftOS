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

// The PSP firmware load of 7.1 step 4 as the device sequencer sees it: an interface over AmdNavi1xPspLoad that names no type of the firmware
// unit's AmdFwPsp.hpp. AmdFwPsp.hpp and AmdFwSmuPower.hpp cannot be included in one file (both define amd_fw::kMode1WaitUs: integration
// request R2 in the status file), and the device includes the memory layer, which includes the SMU headers; so the device holds the load
// through this header, and only AmdNavi1xPspLoad.cpp, which creates it, includes the PSP headers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPsp.hpp"
#include "Allocators/IAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi1x {

// What the caller knows about this load.
struct PspLoadContext {
  bool virtual_function = false;   // a Navi 12 VF: the host loads RLC and SMC (the image list leaves them out), the buffer goes to VRAM
  bool in_reset = false;           // reloading after a GPU reset
  bool resume = false;             // reloading after suspend
  bool runtime_pm_baco = false;    // the PMFW kept running through runtime BACO: its image is not sent again (7.2 step 10)
};

enum class PspLoadStatus : uint8_t {
  kOk,
  kNotPspPath,     // the firmware was read for the direct path (Cyan Skillfish without a discovery table)
  kNoImages,       // a required image is missing from the firmware set, or more images than the list holds
  kLayout,         // the firmware buffer layout overflowed, or an image does not fit its place
  kNoMemory,       // the firmware buffer could not be allocated
  kLoadFailed,     // the PSP load stopped; failed_step() and psp_result() say where and why
  kIncomplete,     // the PSP accepted the load but an image the bring-up needs is not loaded (SMC, RLC_G, or no AUTOLOAD_RLC)
};
const char* psp_load_status_name(PspLoadStatus status);

class IAmdNavi1xPspFirmware {
 public:
  virtual ~IAmdNavi1xPspFirmware() = default;

  // AmdNavi1xPspLoad::load: the images of `firmware` placed in the firmware buffer and loaded through the PSP.
  [[nodiscard]] virtual PspLoadStatus load(const ChipInfo& chip, const AmdNavi1xFirmware& firmware, const PspLoadContext& context) = 0;
  // FirmwarePspSmu.md 7.2 suspend: the TAs, the ASD and the TMR taken down, the ring stopped. kOk or the PSP's refusal.
  [[nodiscard]] virtual PspResult suspend_firmware() = 0;
  // After a kLoadFailed: the step of FirmwarePspSmu.md 7.2 that stopped ("none" otherwise) and how the PSP answered.
  virtual const char* failed_step() const = 0;
  virtual PspResult psp_result() const = 0;
  // After kOk: the MC address the PSP answered for an image of this load (where the engine's window 0 points, VideoCodecs 9.2), 0 when the
  // image was not loaded.
  virtual uint64_t image_address(amd_fw::UcodeId id) const = 0;

 protected:
  constexpr IAmdNavi1xPspFirmware() = default;
};

// The load over `psp` (AmdNavi1xPsp::psp(), initialised by AmdNavi1xPsp::create with `mp0`). Null when memory ran out.
[[nodiscard]] UniquePointer<IAmdNavi1xPspFirmware> create_psp_firmware(allocators::IAllocator& allocator, amd_fw::IAmdFwDevice& device,
                                                                       amd_fw::AmdFwPsp& psp, amd_fw::IpVersion mp0);

}  // namespace hardware::amd_navi1x
