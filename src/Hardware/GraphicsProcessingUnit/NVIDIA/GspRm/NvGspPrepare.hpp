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

// What every boot does before the firmware runs (docs/Hardware/Nvidia/GspRm.md sections 7 and 7.1, 7.2 step 1, 15.1): wait for the GPU
// firmware's own boot (Turing to Ada), refuse a GPU on which a previous driver left WPR2 set, and register the sysmem flush page in the
// chip's flush registers (5.2) before any falcon reset.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"

namespace hardware::nv_gsp {

enum class NvGspPrepareStatus : uint8_t {
  Ok,
  Timeout,        // the GPU firmware did not finish its boot
  Wpr2Set,        // WPR2 is still set: the GPU needs a function-level or bus reset first (7.2 step 1, 15.1)
  DeviceDead,     // the register reads all-ones
  OutOfMemory,
  AddressTooHigh, // the flush page lies above what the chip's register can hold
};
[[nodiscard]] const char* nv_gsp_prepare_status_name(NvGspPrepareStatus status);

// Polls every 1 ms for at most 4 s (TuringAndLater.md 7.1, VideoBios.md) until NV_PGC6_AON_SECURE_SCRATCH_GROUP_05_PRIV_LEVEL_MASK bit 0 is
// set and then GROUP_05(0) bits 7:0 read 0xff; GROUP_05(0) is read only once the mask allows it. GH100 and later: Ok at once (FSP boots
// the GPU; its own wait is part of the FSP boot, 7.3 step 1).
inline constexpr uint64_t kGfwBootTimeoutUs = 4'000'000;
inline constexpr uint64_t kGfwBootPollUs = 1'000;
[[nodiscard]] NvGspPrepareStatus nv_gsp_wait_gfw_boot(const NvGspChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// Wpr2Set when NV_PFB_PRI_MMU_WPR2_ADDR_HI is non-zero (DeviceDead when it reads all-ones), Ok otherwise.
[[nodiscard]] NvGspPrepareStatus nv_gsp_check_wpr2_clear(driver::IRegisterSpace& bar0);

// The sysmem flush page (7.1 step 1): one page of DMA memory whose address goes to the chip's flush registers. Kept for as long as the GPU
// runs; registered again after a resume.
class NvGspFlushPage {
 public:
  NvGspFlushPage() = default;
  // Allocates the page (below 4 GiB on Turing, whose register holds address bits 39:8 only) and programs it. Nothing stays allocated on
  // failure.
  [[nodiscard]] NvGspPrepareStatus setup(allocators::IAllocator& allocator, const NvGspChip& chip, driver::IRegisterSpace& bar0);
  // Programs the kept page again (resume).
  [[nodiscard]] NvGspPrepareStatus program(const NvGspChip& chip, driver::IRegisterSpace& bar0) const;
  void release() { page_.release(); }
  bool valid() const { return page_.valid(); }
  uint64_t address() const { return page_.bus(); }

 private:
  driver::DmaBuffer page_;
};

// Writes `address` to the flush registers of `chip` (exposed for tests and for a caller that owns its own page).
[[nodiscard]] NvGspPrepareStatus nv_gsp_program_flush_page(const NvGspChip& chip, driver::IRegisterSpace& bar0, uint64_t address);

}  // namespace hardware::nv_gsp
