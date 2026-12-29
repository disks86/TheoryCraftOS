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

// The AGX GPU as a driver instance (docs/Hardware/DriverArchitecture.md 3.14): one per `apple,agx-*` node of the platform bus.
//
// start() is the kernel side of Agx.md 7.2 from the top:
//   1. the devicetree the firmware published (the UEFI configuration table), and this device's node in it: the binding needs the
//      `reserved-memory` regions (no bus devices, Integration request R1) and the power properties of 15.2 (OPP tables behind phandles);
//   2. the binding (4.1, 4.2: windows, mailbox, interrupts, the six regions, the firmware ABI) and the power configuration;
//   3. the `ps_gfx` power domain through the platform's resource control (left as the bootloader set it when there is none);
//   4. the `asc` window, which must hold the mailbox at +0x8000 (4.2), and the `sgx` window;
//   5. the regions where the bootloader placed them (the kernel reaches RAM through its identity map; the register mapper refuses RAM),
//      the calibration blobs cut to m1n1's `debug,*-size`;
//   6. AgxGpu::start (7.2 steps 2 and 4 to 16) with the render-node device as its listener, then AgxDevice::attach.
// A failure at any step leaves nothing behind (the device is offered to the next unit), and status() names the step.
//
// What it offers upward: probe() (the chip's name; the GPU has no memory of its own and reports no temperature through any interface the
// document describes). The render node itself (device()) is reached by the DRM file layer, which is not part of the unit (R3); the
// graphics device and shader backend need the instruction encoder (G5, G6).
//
// Suspend is refused: no source restarts the GPU firmware after an RTKit sleep (15.3, Open gaps), so the GPU stays up, as the Asahi driver
// keeps it.
#pragma once
#include <stdint.h>
#include "AgxBinding.hpp"
#include "AgxCpu.hpp"
#include "AgxDevice.hpp"
#include "AgxGpu.hpp"
#include "AgxPower.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/Fdt.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::agx {

class AgxInstance final : public driver::IDriverInstance {
 public:
  // `context.services` must have an allocator and a time source and `cpu` both members (the factory checks).
  AgxInstance(const driver::DriverBindContext& context, const AgxCpu& cpu);
  ~AgxInstance() { stop(); }
  AgxInstance(const AgxInstance&) = delete;
  AgxInstance& operator=(const AgxInstance&) = delete;

  const char* name() const override { return "Apple AGX GPU"; }
  const char* status() const override;
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }

  bool running() const { return started_; }
  // The render node's device-wide half (nullptr unless running), for the DRM file layer.
  AgxDevice* device() { return started_ && device_.has_value() ? &*device_ : nullptr; }
  AgxGpu& gpu() { return gpu_; }
  const AgxBinding& binding() const { return binding_; }
  const AgxPowerConfig& power() const { return power_; }
  // The chip's product name ("G13G B1"), empty unless running.
  StringView product() const { return product_.view(); }

 private:
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(AgxInstance& owner) : owner_(owner) {}
    const char* name() const override { return owner_.product_.empty() ? "Apple AGX GPU" : owner_.product_.c_str(); }
    const char* status() const override { return owner_.status(); }
    [[nodiscard]] bool start() override { return owner_.started_ && !owner_.gpu_.has_crashed(); }
    [[nodiscard]] bool resume() override { return start(); }
    // Unified memory: the GPU has none of its own.
    uint64_t vram_bytes() const override { return 0; }
    // Agx.md describes no temperature reading (the firmware's statistics carry power only, 10.9).
    int32_t temperature_millicelsius() override { return -1; }

   private:
    AgxInstance& owner_;
  };

  // A step failed: `what` (and `detail`, when given) for status(); everything brought up so far is taken down.
  bool fail(const char* what, const char* detail = nullptr);
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool find_node(driver::FdtNode* out) const;
  [[nodiscard]] bool map_windows();
  void take_down();

  driver::DriverServices services_;
  const driver::PlatformDevice* device_node_ = nullptr;
  AgxCpu cpu_;
  driver::FdtReader tree_;
  AgxBinding binding_;
  AgxPowerConfig power_;
  AgxPowerDomain domain_;
  bool domain_on_ = false;
  driver::MmioRegisterSpace asc_storage_, sgx_storage_;
  driver::IRegisterSpace* asc_ = nullptr;
  driver::IRegisterSpace* sgx_ = nullptr;
  AgxGpu gpu_;
  Optional<AgxDevice> device_;   // (after gpu_: destroyed first)
  Probe probe_{*this};
  FixedString<64> product_;
  FixedString<160> status_;
  bool started_ = false;
};

}  // namespace hardware::agx
