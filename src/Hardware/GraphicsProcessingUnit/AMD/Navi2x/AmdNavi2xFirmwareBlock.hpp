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

// The PSP block of the GFX10.3 bring-up (docs/Hardware/AMD/Navi2x.md 7.1 step 4, 8, 18 item 5) as the bring-up sees it.
//
// The PSP block lives in its own files (AmdNavi2xPspBlock) behind this interface because FirmwarePspSmu's AmdFwPsp.hpp and
// AmdFwSmuPower.hpp both define amd_fw::kMode1WaitUs, so no file may include both the PSP's and the SMU's headers; the bring-up, which
// holds the SMU, reaches the PSP only through this header (integration request in docs/Hardware/Status/AMD/Navi2x.md).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPspReset.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {

class IAmdNavi2xPspBlock : public amd_core::IAmdBlock {
 public:
  // Before the sequencer's suspend or resume: whether the transition is S0ix (15.7: the PSP is then neither suspended nor loaded again).
  virtual void set_s0ix(bool s0ix) = 0;
  // The firmware is in place (set by hardware init and resume, cleared by suspend and hardware fini).
  virtual bool loaded() const = 0;
  // The last load put the SMU image in (FirmwarePspSmu.md 7.2 step 11).
  virtual bool smu_image_loaded() const = 0;
  // The function the PSP request describes (a virtual function's PSP skips what the host loads).
  virtual bool for_virtual_function() const = 0;
  // 13 (VideoCodecs.md 9.2, 7.7): the MC address at which the last load placed the VCN image of an instance (window 0 of its VCPU),
  // 0 when it is not loaded; and the indirect DPG start's SRAM records of an instance (LOAD_IP_FW of type VCN0_RAM / VCN1_RAM, `bytes`
  // at MC address `address`). False: not loaded, a bad argument, or the PSP refused.
  virtual uint64_t vcn_tmr_address(uint32_t instance) const = 0;
  // The VCN image software init staged (its ucode_size_bytes and ucode_version). False: no VCN file was read.
  [[nodiscard]] virtual bool vcn_image(uint32_t* ucode_bytes, uint32_t* ucode_version) const = 0;
  [[nodiscard]] virtual bool load_vcn_sram(uint32_t instance, uint64_t address, uint32_t bytes) = 0;
  // 12 / DisplayCore.md 8.1: the DMCUB file software init read (the whole file, of which the PSP loads inst_const), empty when none was
  // read; valid until software fini. And the PSP version the DMCUB is told (DMCUB_SCRATCH15, 8.1 step 7): the sOS FW_VERSION of the
  // file that was read (0 when none was).
  virtual ConstByteView dmcub_file() const = 0;
  virtual uint32_t psp_version() const = 0;

 protected:
  constexpr IAmdNavi2xPspBlock() = default;
  ~IAmdNavi2xPspBlock() = default;
};

// What the device knows when it loads firmware.
struct PspFirmwareRequest {
  IpVersion mp0;                  // the PSP version of the discovery table
  IpVersion gc;                   // selects the DMCUB image of DCN 3.0.0 (8)
  IpVersion vcn;                  // instance 0's VCN version (selects the image on GC 10.3.7)
  IpVersion dcn;                  // the display version
  bool virtual_function = false;
  bool display = true;            // a DCN block is present (DMCUB image, the HDCP and DTM TAs)
  uint8_t vcn_instances = 0;      // VCN instances of the discovery table (0: no VCN)
  uint8_t vcn_harvest = 0;        // bit i: VCN instance i harvested (its image is not loaded)
  bool memory_training = false;   // a GDDR6 board with a long-training request (FirmwarePspSmu 8.11)
  bool ras = false;               // RAS is enabled: the RAS TA is started
};

// Told the versions of the files the PSP read in its software init (8), before any hardware init runs: the graphics core's cleaner-shader
// gate (7.10) and the SDMA gating gates (8) depend on them.
//
// `entries` are the FW_VERSION answers (AmdgpuCore.Uapi.md AMDGPU_INFO_FW_*) of the files that were read, in the reference driver's form
// (status file, "FW_VERSION of the PSP files"): a file with a common header only gives its ucode_version; the standalone PSP v1 files
// (ASD, TOC, CAP, a v1 sOS container) give the header's ucode_version and, as the feature, the first word after the header; a v2 sOS
// container and every TA descriptor give the descriptor's version as both; the RLC parts their header fields; DMCUB its ucode_version
// and feature 0. `read[i]` says whether entry i comes from a file (an image the chip does not have stays zero and unread).
inline constexpr uint32_t kPspFileFirmwareKinds = static_cast<uint32_t>(amd_core::InfoFirmware::kVpe) + 1;
struct PspFileVersions {
  CpFirmwareVersions cp;        // the graphics core's gates (7.10, 8, 11.7, 16)
  uint32_t sdma_version = 0;    // the one SDMA 5.2 image's ucode version (the gating gates of 8)
  amd_core::AmdInfoFirmware entries[kPspFileFirmwareKinds] = {};
  bool read[kPspFileFirmwareKinds] = {};

  void set(amd_core::InfoFirmware which, uint32_t version, uint32_t feature) {
    const uint32_t i = static_cast<uint32_t>(which);
    if (i >= kPspFileFirmwareKinds) [[unlikely]] return;
    entries[i] = amd_core::AmdInfoFirmware{version, feature};
    read[i] = true;
  }
  // The entry of a file that was read; null otherwise.
  const amd_core::AmdInfoFirmware* find(amd_core::InfoFirmware which) const {
    const uint32_t i = static_cast<uint32_t>(which);
    return i < kPspFileFirmwareKinds && read[i] ? &entries[i] : nullptr;
  }
};

class IFirmwareVersionSink {
 public:
  virtual void firmware_read(const PspFileVersions& versions) = 0;

 protected:
  constexpr IFirmwareVersionSink() = default;
  ~IFirmwareVersionSink() = default;
};

// The device's PSP: an AmdNavi2xPsp over the device's firmware access, the load hooks of FirmwarePspSmu 7.2 (memory training, the MP1
// unload notice, the TA initialisation of 8.9) and the bring-up block over both, built in AmdNavi2xPspOwner.cpp so that the device's own
// files never include the PSP's headers.
class IAmdNavi2xPspOwner {
 public:
  virtual IAmdNavi2xPspBlock& block() = 0;
  virtual IPspMode1Reset& mode1() = 0;
  // The last outcome as text ("ok", "missing file", ...), the file that was missing (empty if none) and the load step that failed.
  virtual const char* status_name() const = 0;
  virtual StringView missing_file() const = 0;
  virtual const char* failed_step_name() const = 0;
  // The TAs whose initialisation the hooks ran and accepted (a bit per amd_fw::TaImage).
  virtual uint32_t started_tas() const = 0;

 protected:
  constexpr IAmdNavi2xPspOwner() = default;
  ~IAmdNavi2xPspOwner() = default;
};

// Builds the PSP owner. Every reference must outlive it; `sink` (may be null) is called after a software init that read the files.
// Empty when the allocation fails.
UniquePointer<IAmdNavi2xPspOwner> make_navi2x_psp(allocators::IAllocator& allocator, driver::IFirmwareSource& source,
                                                  amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, const ChipInfo& chip,
                                                  const PspFirmwareRequest& request, IFirmwareVersionSink* sink);

}  // namespace hardware::amd_navi2x
