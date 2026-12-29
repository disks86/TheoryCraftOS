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

// The driver instance of a Gen2/Gen3 graphics device (docs/Hardware/Intel/Gen3.md 4.1, 7 steps 1 and 2, 15.4; DriverArchitecture.md 3.14):
// finds the host bridge and the graphics device, confirms the pairing, sizes and maps the BARs per generation, sets the DMA limit, then runs
// IntelGen3Device. start(), stop(), suspend() and resume() follow IDriverInstance.
//
// Interrupts: section 4.1 forbids MSI on every chip of this document and asks for legacy INTx, which the x86-64 driver layer cannot attach
// yet (DriverArchitecture.md 3.11; integration request 2 in the status file). The instance therefore polls: the device's wait loops run the
// interrupt work themselves, and the function's INTx assertion is switched off in the PCI command register (bit 10) so that the
// level-triggered line is not left asserted for another device that may share it.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3GraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Pci.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen3 {

inline constexpr uint16_t kPciCommandIntxDisable = 1u << 10;
inline constexpr uint64_t kSuspendDrainUs = 500'000;

class IntelGen3Instance final : public driver::IDriverInstance, private IIntelGen3Windows {
 public:
  explicit IntelGen3Instance(const driver::DriverBindContext& context) : context_(context) {}
  ~IntelGen3Instance() { stop(); }
  IntelGen3Instance(const IntelGen3Instance&) = delete;
  IntelGen3Instance& operator=(const IntelGen3Instance&) = delete;

  const char* name() const override { return chip_.id.name ? chip_.id.name : "Intel Gen2/Gen3 graphics"; }
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  // The fragment program compiler (TGSI to the program of 11.10) while the device runs.
  gpu::IShaderBackend* shader_backend() override { return backend_.get(); }
  // The 3D device (graphics::IGraphicsDevice on GEM, IntelGen3GraphicsDevice) while a Gen3 chip runs; null on Gen2 (its blend stages cannot
  // run the programs the interface hands over) and before start() and after stop().
  graphics::IGraphicsDevice* graphics_device() override { return graphics_.get(); }
  IntelGen3GraphicsDevice* gen3_graphics() { return graphics_.get(); }

  // The running device (null before start() and after stop()), for the layers the unit adds on top and for tests.
  IntelGen3Device* device() { return device_.get(); }
  // The buffer objects and services of section 17 while the device runs (a DRM file layer maps the i915 ioctls onto it).
  IntelGen3Gem* gem() { return gem_.get(); }
  const Chip& chip() const { return chip_; }

 private:
  driver::IRegisterSpace* map(uint64_t physical, uint64_t bytes) override;
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool map_bars();
  void restore_command();

  driver::DriverBindContext context_;
  Chip chip_;
  const char* status_ = "not started";
  IntelGen3PciConfig bridge_config_, bridge_function1_config_, device_config_;
  driver::MmioRegisterSpace mmio_storage_, gtt_storage_, flush_storage_;
  driver::IRegisterSpace* mmio_ = nullptr;
  driver::IRegisterSpace* gtt_ = nullptr;
  driver::IRegisterSpace* flush_ = nullptr;
  uint64_t aperture_bytes_ = 0;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false;
  bool dma_claimed_ = false;
  UniquePointer<IntelGen3Device> device_;
  UniquePointer<IntelGen3ShaderBackend> backend_;
  UniquePointer<IntelGen3Gem> gem_;   // (destroyed before device_: its objects are unbound from the device)
  UniquePointer<IntelGen3GraphicsDevice> graphics_;   // (destroyed before gem_: its resources are GEM objects)
};

// The PCI matches of section 1 (16 device IDs, class 0x03), for the registration and its tests.
ArrayView<const driver::PciMatch> intel_gen3_pci_matches();
// The status text of a failed start at `step`.
const char* intel_gen3_start_failure(DeviceStep step);

void register_intel_gen3(driver::DriverRegistry& registry);

}  // namespace hardware::intel_gen3
