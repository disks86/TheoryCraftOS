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

// One R600/R700 GPU as the driver registry binds it (docs/Hardware/AMD/R600R700.md 1.2, 1.3, 4, 9.1, 15.6; contract
// docs/Hardware/DriverArchitecture.md 3.14 and 4.1). This pass offers the identification and sensor probe (IGpuProbe): the chip from
// the PCI device id and the bus capabilities (AGP, PCI Express), the product name, the video memory of CONFIG_MEMSIZE with the bus
// width, and the temperature. The probe only reads registers (the RS780/RS880 memory-controller index pair excepted, which is how
// those registers are read): it leaves the card as the firmware set it up, so the GPU may lose its power between uses (GpuProbe.hpp).
// Mode setting, acceleration and UVD (AmdR600Asic) are offered through display(), graphics_device() and video_codec() once mode
// setting (12) exists; until then the firmware's framebuffer stays the screen (status file, L2).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r600 {

// PCI configuration space (PCI Local Bus specification): the subsystem ids and the capability ids of section 4.
inline constexpr uint16_t kPciSubsystemOffset = 0x2C;
inline constexpr uint8_t kPciCapabilityAgp = 0x02, kPciCapabilityPciExpress = 0x10;
inline constexpr uint16_t kAmdVendorId = 0x1002;

// The probe facts of a PCI function: the device id, the subsystem ids and the AGP / PCI Express capabilities.
AmdR600ProbeFacts read_probe_facts(const IPciBus& pci, const PciDeviceInfo& device);

class AmdR600Device final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdR600Device(const driver::DriverBindContext& context);
  AmdR600Device(const AmdR600Device&) = delete;
  AmdR600Device& operator=(const AmdR600Device&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  // The probe keeps no state in the device and enables no interrupt: nothing to quiesce.
  [[nodiscard]] bool suspend() override { return true; }
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return memory_.vram_bytes; }
  int32_t temperature_millicelsius() override;

  const AmdR600Chip& chip() const { return chip_; }
  const AmdR600MemoryConfig& memory() const { return memory_; }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<96> name_;
  bool started_ = false;
  AmdR600Chip chip_;
  driver::MmioRegisterSpace register_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  UniquePointer<AmdR600Mmio> mmio_;
  AmdR600MemoryConfig memory_;
};

UniquePointer<driver::IDriverInstance> create_amd_r600(const driver::DriverBindContext& context);
// The unit's entry in the registry (Driver.unit `register:`): one PCI pattern per device id of the PciIds companion.
void register_amd_r600(driver::DriverRegistry& registry);

}  // namespace hardware::amd_r600
