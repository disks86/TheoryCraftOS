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

// One GFX10.3 GPU (docs/Hardware/AMD/Navi2x.md 7.1, 18). start() runs, in order:
//   identify()   7.1 step 1: BAR 5 mapped (512 KiB), the IP discovery table read from the top of video memory (amd_core::load_discovery),
//                the chip and block versions (AmdNavi2xIdentify), the silicon and external revision, the product and the VRAM size;
//   the windows  BAR 0, the frame-buffer aperture (size from the Resizable BAR control or the BAR sizing probe, mapped up to the VRAM
//                size), or on an APU the carve-out at GCMC_VM_FB_OFFSET << 24 mapped uncached (4, 9.1); BAR 2, the doorbells (4.1);
//   the engines  AmdNavi2xEngines: the VBIOS and its post, the SMU, the reset before init, the power-play table, the PSP and every block
//                of the bring-up through late init.
// A failure at any step leaves the device as the firmware left it (the engines undo themselves) and status() names the step or the
// missing firmware file; start() is offered again once the file system with the firmware is mounted (DriverArchitecture.md 12).
// stop(), suspend() and resume() go through the engines (15.7); the probe's temperature is the SMU's edge temperature while it runs.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPciBars.hpp"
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
// The doorbell BAR mapped: the doorbells of 4.1 end at 64-bit doorbell 0x18B (byte 0xC58); the window is capped at 8 MiB.
inline constexpr uint64_t kDoorbellWindowMaxBytes = 8ull << 20;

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
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override { return engines_ ? engines_->temperature_millicelsius() : -1; }

  // The first step of start() on its own: identification, nothing written to the device. False: status() says why (nothing kept).
  [[nodiscard]] bool identify();
  const DeviceFacts& facts() const { return facts_; }
  amd_core::AmdCoreMmio* mmio() { return mmio_ ? mmio_.get() : nullptr; }
  AmdNavi2xEngines* engines() { return engines_ ? engines_.get() : nullptr; }
  // 17: the render node's INFO device while the engines run (null otherwise); AmdgpuCore's amd_info_ioctl answers from it.
  amd_core::IAmdInfoDevice* info_device() { return started_ && engines_ && engines_->info().attached() ? &engines_->info() : nullptr; }
  const PciBar& frame_buffer_bar_info() const { return fb_bar_; }
  const PciBar& doorbell_bar_info() const { return doorbell_bar_; }
  ByteView vram_cpu() const { return vram_cpu_; }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();
  [[nodiscard]] bool map_windows();

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<96> status_text_;   // a status built at run time (the engines' failure); status_ points here then
  FixedString<64> name_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  UniquePointer<amd_core::AmdCoreMmio> mmio_;
  UniquePointer<amd_core::DiscoveryTable> table_;
  UniquePointer<ByteBuffer> binary_;
  DeviceFacts facts_;
  PciBar fb_bar_, doorbell_bar_;
  MmioRegion vram_region_;
  ByteView vram_cpu_;
  driver::MmioRegisterSpace doorbell_storage_;
  driver::IRegisterSpace* doorbells_ = nullptr;
  UniquePointer<AmdNavi2xEngines> engines_;
  bool suspended_ = false;
};

UniquePointer<driver::IDriverInstance> create_amd_navi2x(const driver::DriverBindContext& context);
void register_amd_navi2x(driver::DriverRegistry& registry);

}  // namespace hardware::amd_navi2x
