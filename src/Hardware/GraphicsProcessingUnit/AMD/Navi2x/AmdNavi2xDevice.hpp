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

// One GFX10.3 GPU (docs/Hardware/AMD/Navi2x.md). This pass offers the identification probe (IGpuProbe): the IP discovery table read from
// the top of video memory (amd_core::load_discovery), the chip and block versions from it (AmdNavi2xIdentify), the silicon and external
// revision, the product name and the video-memory size. The probe only reads: it leaves the device as the firmware set it up. The engine
// bring-up is built on AmdNavi2xGfx, AmdNavi2xNbio72 and the clear-state streams in later passes.
//
// The temperature needs the SMU (FirmwarePspSmu), which this unit does not drive yet: temperature_millicelsius() answers -1, the value
// IGpuProbe defines for "unknown".
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi2x {

// The register BAR mapped: 512 KiB (the HDP remap page of 7.2 step 3 is its last 4 KiB page); registers beyond it go through
// PCIE_INDEX2 / PCIE_DATA2 (AmdCoreMmio).
inline constexpr uint64_t kRegisterWindowBytes = 0x80000;
inline constexpr uint8_t kRegisterBar = 5;
inline constexpr uint32_t kConfigMemsizeWord = 0x0378C / 4;   // RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE (NBIO 2.3/3.3 and 7.x alike)

struct DeviceFacts {
  Navi2xIdentity identity;
  uint8_t pci_revision = 0;
  uint32_t strap_revision = 0;      // STRAP_ATI_REV_ID [27:24]
  uint32_t external_revision = 0;
  const char* product = nullptr;    // libdrm's name, or nullptr
  uint64_t vram_bytes = 0;
};

class AmdNavi2xDevice final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdNavi2xDevice(const driver::DriverBindContext& context);
  AmdNavi2xDevice(const AmdNavi2xDevice&) = delete;
  AmdNavi2xDevice& operator=(const AmdNavi2xDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  bool suspend() override { return true; }   // the probe keeps no device state and enables no interrupt
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return -1; }   // unknown: no SMU yet (see the header comment)

  const DeviceFacts& facts() const { return facts_; }
  amd_core::AmdCoreMmio* mmio() { return mmio_ ? mmio_.get() : nullptr; }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<64> name_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  DeviceFacts facts_;
};

UniquePointer<driver::IDriverInstance> create_amd_navi2x(const driver::DriverBindContext& context);
void register_amd_navi2x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi2x
