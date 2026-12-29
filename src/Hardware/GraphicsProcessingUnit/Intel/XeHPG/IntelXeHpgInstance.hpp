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

// The driver instance of an Xe-HPG / Xe-LPG GPU (DriverArchitecture.md 3.14) and its probe (4.1), over IntelXeHpgDevice.
//
// start() runs the device bring-up of docs/Hardware/Intel/XeHPG.md 7.1 (IntelXeHpgDevice); suspend() and resume() are 15.7; stop() the
// unload of 15.4. The instance offers probe(): the part, the memory it has, the package temperature of the discrete cards (15.6). The
// display (section 12) belongs to the display unit and the 3D / compute device (section 17) is not offered yet: status items J1 and I5.
//
// status() is a static text: "running (execlists)", or "failed: <step of 7.1>" with the step that stopped the bring-up.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xehpg {

// The PCI matches of the device table of 1.2: vendor 0x8086, display class, one row per device ID.
ArrayView<const driver::PciMatch> xehpg_pci_matches();

class IntelXeHpgInstance;

class IntelXeHpgProbe final : public IGpuProbe {
 public:
  explicit IntelXeHpgProbe(IntelXeHpgInstance& owner) : owner_(owner) {}
  const char* name() const override;
  const char* status() const override;
  // The instance has brought the GPU up already: true while it runs.
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  // DG2 / ATS-M: the usable local memory (below the flat-CCS store, 9.1); Meteor Lake / Arrow Lake: the stolen memory (9.2).
  uint64_t vram_bytes() const override;
  // 15.6: the package temperature of DG2 / ATS-M; -1 on Meteor Lake / Arrow Lake (no GPU sensor, 15.6) or when it cannot be read.
  int32_t temperature_millicelsius() override;

 private:
  IntelXeHpgInstance& owner_;
};

class IntelXeHpgInstance final : public driver::IDriverInstance {
 public:
  explicit IntelXeHpgInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~IntelXeHpgInstance() { stop(); }
  IntelXeHpgInstance(const IntelXeHpgInstance&) = delete;
  IntelXeHpgInstance& operator=(const IntelXeHpgInstance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return running() ? &probe_ : nullptr; }

  bool running() const { return device_ && device_->running(); }
  IntelXeHpgDevice* device() { return device_.get(); }
  const IntelXeHpgDevice* device() const { return device_.get(); }

 private:
  void set_failed(DeviceStep step);

  driver::DriverBindContext context_;
  IntelXeHpgProbe probe_;
  const char* status_ = "not started";
  UniquePointer<IntelXeHpgDevice> device_;
};

void register_intel_xehpg(driver::DriverRegistry& registry);

}  // namespace hardware::intel_xehpg
