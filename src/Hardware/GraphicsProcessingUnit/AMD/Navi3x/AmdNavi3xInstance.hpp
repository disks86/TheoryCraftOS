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

// One GC 11 GPU (N1): the driver instance the registry builds for a PCI function (AmdNavi3xRegistration.cpp). start() does step 1 of
// Navi3x.md section 18 and the bus resources of section 4 (A7):
//
//   1. the function must answer; memory decoding and bus mastering are switched on (and off again by stop() or a failed start() when
//      start() switched them on);
//   2. BAR 5 (registers, at least 512 KiB), BAR 2 (doorbells) and BAR 0 are sized by the standard probe and the register and doorbell
//      windows mapped (driver_register_space);
//   3. the IP discovery table is located and read (amd_core::load_discovery: the frame-buffer aperture is not mapped yet, so MM_INDEX);
//   4. the GC version must be one of this document (chip_info), otherwise start() fails and the host offers the function to the next unit;
//   5. the facts of section 1 / 4 are read: the NBIO model, STRAP0 (silicon and external revision), the product name, the DCN model, the
//      VRAM size (RCC_CONFIG_MEMSIZE);
//   6. on a discrete chip BAR 0 is grown to cover VRAM (Resizable BAR, `rebar` option); on an APU the carve-out address is read from the
//      MMHUB (GCMC_VM_FB_OFFSET << 24); the CPU's VRAM window is mapped up to kApertureMapMaxBytes.
//
// The GC bring-up itself (AmdNavi3xGcInit through AmdCore's sequencer) needs the PSP and SMU firmware path, the IH ring and the GART
// memory, which the instance does not yet assemble (status file, N1): until then the instance offers probe() only and leaves the GC as
// the firmware set it up. The temperature needs the SMU metrics table: temperature_millicelsius() answers -1 ("unknown").
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBars.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// The register window mapped: the whole BAR 5 up to 2 MiB (registers beyond it go through the PCIE pair, AmdCoreMmio).
inline constexpr uint64_t kRegisterWindowMaxBytes = 0x200000;
// The kernel's share of the VRAM window (the rest is reached by the GPU only).
inline constexpr uint64_t kApertureMapMaxBytes = 256ull << 20;

enum class StartError : uint8_t {
  kNone,
  kServices,       // allocator, time or PCI bus missing
  kNotPci,
  kGone,           // the configuration space reads all-ones
  kEnable,         // memory decoding or bus mastering could not be switched on
  kBars,           // a BAR is missing, of the wrong kind or too small
  kMapRegisters,
  kMapDoorbells,
  kOutOfMemory,
  kAllOnes,        // the register BAR reads all-ones
  kDiscovery,      // no usable IP discovery table
  kNotNavi3x,      // the GC is not one of this document's versions
  kNoNbio,         // the discovery table lacks the NBIO block, or its model is not one of 1.1
  kVram,           // no VRAM size, or no CPU window onto it
  kMapAperture,
};
const char* start_error_name(StartError error);

struct DeviceFacts {
  const ChipInfo* chip = nullptr;
  amd_core::IpVersion gc, nbio, mmhub, mp0, mp1, dcn;
  NbioModel nbio_model = NbioModel::kUnknown;
  DcnModel dcn_model = DcnModel::kUnknown;
  uint8_t pci_revision = 0;
  bool strap_read = false;            // STRAP0 had an index for this NBIO model
  uint8_t silicon_revision = 0;
  uint8_t external_revision = 0;
  const char* product = "AMD Radeon (GC 11)";
  uint64_t vram_bytes = 0;
  GpuBars bars;
  bool aperture_resized = false;
  amd_core::PciStatus resize_status = amd_core::PciStatus::kOk;
  VramWindow window;
  uint64_t aperture_mapped = 0;
};

struct InstanceOptions {
  bool rebar = true;          // grow BAR 0 to cover VRAM (AmdgpuCore 4.1)
  bool passthrough = false;   // an APU passed through to a guest: VRAM through BAR 0
};

class AmdNavi3xInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdNavi3xInstance(const driver::DriverBindContext& context, const InstanceOptions& options = InstanceOptions());
  AmdNavi3xInstance(const AmdNavi3xInstance&) = delete;
  AmdNavi3xInstance& operator=(const AmdNavi3xInstance&) = delete;

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  // The probe keeps no state in the device: suspend saves the configuration space, resume restores it (15.3) and checks that the
  // function still answers with the same GC.
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }

  StartError error() const { return error_; }
  bool started() const { return started_; }
  const DeviceFacts& facts() const { return facts_; }
  const amd_core::DiscoveryTable* discovery() const { return table_ ? table_.get() : nullptr; }
  driver::IRegisterSpace* registers() { return registers_; }
  driver::IRegisterSpace* doorbells() { return doorbells_; }
  driver::IRegisterSpace* aperture() { return aperture_; }

 private:
  [[nodiscard]] bool fail(StartError error, const char* detail = nullptr);
  void release();
  [[nodiscard]] bool enable_function();
  [[nodiscard]] bool map_windows();
  [[nodiscard]] bool identify();
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool map_vram();

  driver::DriverBindContext context_;
  InstanceOptions options_;
  FixedString<64> name_;
  FixedString<96> status_;
  StartError error_ = StartError::kNone;
  bool started_ = false;
  bool decode_switched_on_ = false, master_switched_on_ = false;
  driver::MmioRegisterSpace register_storage_, doorbell_storage_, aperture_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  driver::IRegisterSpace* doorbells_ = nullptr;
  driver::IRegisterSpace* aperture_ = nullptr;
  UniquePointer<amd_core::AmdCorePciFunction> function_;
  UniquePointer<amd_core::AmdCoreMmio> core_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  DeviceFacts facts_;
};

UniquePointer<driver::IDriverInstance> create_amd_navi3x(const driver::DriverBindContext& context);
void register_amd_navi3x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi3x
