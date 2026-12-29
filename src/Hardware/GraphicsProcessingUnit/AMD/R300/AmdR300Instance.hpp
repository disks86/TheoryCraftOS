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

// The R300-R500 / RS4xx-RS7xx unit as the driver registry binds it (docs/Hardware/DriverArchitecture.md 3.14, 4.1; R300.md 1, 4, 7):
// the chip from the PCI function (device ID, AGP and PCI Express capabilities, multifunction bit, subsystem IDs), BAR 2 for the
// registers (lent by the host test, or mapped), BAR 0 for the frame-buffer aperture (mapped through the register mapper; its size from
// the base-register probe), the kernel's video BIOS sources (AmdR300BiosSources), the CP microcode from the firmware source, and then
// AmdR300Device's start. It offers IGpuProbe (identification and video memory; these chips have no temperature sensor, 15.2), and
// display() once a connector is lit (AmdR300DeviceScreen: connectors from the BIOS, detection, the mode, the frame buffer). A card
// with nothing connected stays a probe. graphics_device() offers the 3D device (AmdR300GraphicsDevice over the GTT buffers and the
// indirect buffers of the device; not on AArch64, whose kernel cannot compile the interface's floats), presenting on display().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300BiosSources.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300DeviceScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r300 {

namespace pci_cfg {
inline constexpr uint16_t kVendorAti = 0x1002;
inline constexpr uint16_t kHeaderType = 0x0C;          // the dword holding the header-type byte (bits 23:16)
inline constexpr uint32_t kMultifunction = 1u << 23;
inline constexpr uint16_t kBar0 = 0x10;
inline constexpr uint16_t kSubsystem = 0x2C;
inline constexpr uint8_t kCapabilityAgp = 0x02, kCapabilityPciExpress = 0x10;
inline constexpr uint8_t kApertureBar = 0, kRegisterBar = 2;
inline constexpr uint64_t kRegisterBytes = 0x10000;    // the register window mapped (4: the rest through MM_INDEX)
}  // namespace pci_cfg

struct PciBarSize {
  uint64_t base = 0;
  uint64_t bytes = 0;
};
// The memory BAR `index` (0-5) of a function: its base and size from the base-register probe (PCI Local Bus specification 6.2.5.1),
// memory decode off while the register holds all ones and every register put back. False for an I/O BAR or one that is not there.
[[nodiscard]] bool probe_memory_bar(const IPciBus& pci, PciAddress function, uint8_t index, PciBarSize* out);
// The bus facts of 1.3 and 4 for a function.
BusFacts read_bus_facts(const IPciBus& pci, PciAddress function);

class AmdR300Instance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdR300Instance(const driver::DriverBindContext& context);
  AmdR300Instance(const AmdR300Instance&) = delete;
  AmdR300Instance& operator=(const AmdR300Instance&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override;
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return device_ && device_->running() ? this : nullptr; }
  IGraphicsProcessingUnit* display() override;
#if defined(AMD_R300_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override;
#endif

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return device_ ? device_->memory().real_size : 0; }
  int32_t temperature_millicelsius() override { return -1; }   // no on-chip sensor is read on these families (15.2)

  AmdR300Device* device() { return device_.get(); }
  AmdR300DeviceScreen* screen() { return screen_.get(); }
  const AmdR300Chip& chip() const { return chip_; }

 private:
  [[nodiscard]] bool fail(const char* status);

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<96> name_;
  AmdR300Chip chip_;
  driver::MmioRegisterSpace register_storage_;
  driver::IRegisterSpace* registers_ = nullptr;
  ByteView aperture_;
  Optional<AmdR300BiosSources> bios_sources_;
  UniquePointer<AmdR300Device> device_;
  UniquePointer<AmdR300DeviceScreen> screen_;   // destroyed before the device (declared after it)
#if defined(AMD_R300_GRAPHICS_DEVICE)
  // The 3D device and its backend: made at the first graphics_device() call, destroyed before the screen and the device.
  void drop_graphics();
  UniquePointer<AmdR300DeviceGdBackend> gd_backend_;
  UniquePointer<AmdR300GraphicsDevice> graphics_;
  bool graphics_failed_ = false;
#endif
  uint64_t hotplug_seen_ = 0;
};

UniquePointer<driver::IDriverInstance> create_amd_r300(const driver::DriverBindContext& context);
// The unit's entry in the registry (Driver.unit `register:`): one PCI pattern per device ID of the PciIds companion.
void register_amd_r300(driver::DriverRegistry& registry);

}  // namespace hardware::amd_r300
