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
// Loading the CP, RLC and SDMA firmware through the SMU 8 of Carrizo and Stoney (docs/Hardware/AMD/VolcanicIslandsPolaris.md 8.3, which
// points at FirmwarePspSmu.md 8.6): the firmware buffer of 8.6.1 (every image 4 KiB aligned, the MEC jump table at ALIGN(MEC ucode size,
// page) after the MEC image), the scratch areas and the 4 KiB job-list TOC (built by the FirmwarePspSmu unit's smu8_build_toc), the
// load sequence (AmdFwSmu8::load_firmware) and pointing the MEC at its image. Everything lives in GPU memory through the GART.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu8.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"

namespace hardware::amd_polaris {

// A parsed image: the payload and, for the gfx v1.0 images, the jump table's place in it (dwords).
struct Smu8Image {
  ConstByteView payload;
  uint32_t jt_offset = 0, jt_size = 0;
};
struct Smu8Images {
  Smu8Image ce, pfp, me, mec, rlc, sdma0, sdma1;   // sdma1 unused on Stoney
};

enum class Smu8LoadStatus : uint8_t {
  Done,
  BadImages,      // a missing image, a jump table outside its payload, an MEC without a jump table
  OutOfMemory,
  NoSpace,        // the GART window is full (or the mapping failed)
  NotPrepared,
  NotSmu8,        // the chip is not Carrizo or Stoney
  TocFailed,      // smu8_build_toc refused the inputs
  MessageFailed,  // the SMU refused or did not answer a message
  Timeout,        // UcodeLoadStatus never showed every image
};
const char* smu8_load_status_name(Smu8LoadStatus status);

class AmdPolarisSmu8Loader {
 public:
  AmdPolarisSmu8Loader() = default;
  AmdPolarisSmu8Loader(const AmdPolarisSmu8Loader&) = delete;
  AmdPolarisSmu8Loader& operator=(const AmdPolarisSmu8Loader&) = delete;

  // 8.6.1 and 8.6.2: the firmware buffer, the scratch areas and the TOC. Nothing is kept on failure.
  [[nodiscard]] Smu8LoadStatus prepare(allocators::IAllocator& allocator, AmdPolarisGart& gart, const Smu8Images& images, Chip chip);
  // The load sequence of 8.6.2, under the SMC pair lock of `access`, then the MEC pointed at its image.
  [[nodiscard]] Smu8LoadStatus load(AmdPolarisAccess& access);
  void release();

  bool prepared() const { return firmware_.valid(); }
  // GPU addresses of the copies (0 when absent) and the buffers.
  uint64_t image_address(amd_fw::Smu8FwId id) const { return images_[static_cast<uint32_t>(id)].address; }
  uint32_t image_bytes(amd_fw::Smu8FwId id) const { return images_[static_cast<uint32_t>(id)].bytes; }
  uint64_t mec_address() const { return mec_address_; }
  uint64_t toc_address() const { return toc_.gpu_address(); }
  uint64_t scratch_address() const { return scratch_.gpu_address(); }
  ConstByteView firmware() const { return firmware_.view(); }
  ConstByteView toc_bytes() const { return toc_.view(); }
  const amd_fw::Smu8Toc& toc() const { return toc_info_; }

 private:
  AmdPolarisGartBuffer firmware_, toc_, scratch_;
  amd_fw::Smu8Image images_[amd_fw::kSmu8FwIdCount] = {};
  amd_fw::Smu8Toc toc_info_;
  uint64_t mec_address_ = 0;
  bool stoney_ = false;
  Chip chip_ = Chip::Count;
};

}  // namespace hardware::amd_polaris
