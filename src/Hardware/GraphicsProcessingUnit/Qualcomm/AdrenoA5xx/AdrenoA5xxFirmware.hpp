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

// The A5xx firmware files and their GPU buffers (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 probe step 6, 8):
//
//   CP microcode   `a530_pm4.fw` (ME) and `a530_pfp.fw` (PFP), looked up as `qcom/<name>` first: the file without its first dword is copied into a
//                  buffer mapped read-only for the GPU, whose address goes to CP_ME_INSTR_BASE / CP_PFP_INSTR_BASE. The PFP image tells whether the
//                  microcode has CP_WHERE_AM_I (adreno_cs::check_a5xx_pfp).
//   GPMU load IB   A530/A540: the `.fw2` file is checked (AdrenoA5xxGpmu) and its load IB built into a read-only buffer. A missing file is fatal;
//                  a file that fails the checks leaves no IB (the GPMU load and start are skipped).
//
// Files are untrusted input; they are parsed through adreno_cs::FirmwareImage and GpmuFirmware, which check every offset.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGpmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxMemory.hpp"

namespace hardware::adreno_a5xx {

enum class FirmwareStatus : uint8_t {
  Ok,
  NoSource,      // no firmware source (an image without a file system)
  Missing,       // the file is in neither place; missing() names it
  BadImage,      // a CP image is empty, not whole dwords, only a header, or over 16 MiB
  OutOfMemory,   // a buffer could not be allocated or mapped
};
const char* firmware_status_name(FirmwareStatus status);

class AdrenoA5xxFirmware {
 public:
  AdrenoA5xxFirmware() = default;

  // Reads and loads the CP microcode and, on A530/A540, the GPMU IB. Does nothing when already loaded (the files are read once; a debug reset
  // calls release() first so that the next start reads them again). On failure nothing is kept.
  [[nodiscard]] FirmwareStatus load(driver::IFirmwareSource* source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const ChipInfo& chip);
  // Unmaps and frees every buffer. False when an unmap failed (that buffer is kept).
  [[nodiscard]] bool release(IAdrenoA5xxGpuMap& map);

  bool loaded() const { return loaded_; }
  // The name of the file that was missing at the last failed load() (without the qcom/ prefix), or nullptr.
  const char* missing() const { return missing_; }
  uint64_t pm4_address() const { return pm4_.gpu_address(); }
  uint64_t pfp_address() const { return pfp_.gpu_address(); }
  // The PFP microcode implements CP_WHERE_AM_I (read-pointer shadow, more than one ring).
  bool where_am_i() const { return where_am_i_; }
  // The GPMU load IB (A530/A540 with a valid file): its address and length in dwords; 0 when there is none.
  uint64_t gpmu_ib_address() const { return gpmu_ib_dwords_ ? gpmu_ib_.gpu_address() : 0; }
  uint32_t gpmu_ib_dwords() const { return gpmu_ib_dwords_; }
  // Why the GPMU file was refused (GpmuImageError::None when there is an IB or the chip has no GPMU).
  GpmuImageError gpmu_error() const { return gpmu_error_; }
  // The buffers (for the tests and the crash report).
  const AdrenoA5xxGpuBuffer& pm4_buffer() const { return pm4_; }
  const AdrenoA5xxGpuBuffer& pfp_buffer() const { return pfp_; }
  const AdrenoA5xxGpuBuffer& gpmu_buffer() const { return gpmu_ib_; }

 private:
  [[nodiscard]] FirmwareStatus load_cp_image(driver::IFirmwareSource& source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const char* name,
                                             AdrenoA5xxGpuBuffer& out, bool* where_am_i);
  [[nodiscard]] FirmwareStatus load_gpmu(driver::IFirmwareSource& source, allocators::IAllocator& allocator, IAdrenoA5xxGpuMap& map, const char* name);

  AdrenoA5xxGpuBuffer pm4_, pfp_, gpmu_ib_;
  uint32_t gpmu_ib_dwords_ = 0;
  GpmuImageError gpmu_error_ = GpmuImageError::None;
  const char* missing_ = nullptr;
  bool where_am_i_ = false;
  bool loaded_ = false;
};

}  // namespace hardware::adreno_a5xx
