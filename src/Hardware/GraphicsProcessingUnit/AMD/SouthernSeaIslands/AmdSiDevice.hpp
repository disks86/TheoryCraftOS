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

// One GFX6 / GFX7 GPU (docs/Hardware/AMD/SouthernSeaIslands.md). This pass offers the identification and sensor probe (IGpuProbe): the chip,
// its revisions and product name, video memory size and type, and the temperature. The probe only reads: it leaves the device as the firmware
// set it up, so the GPU may lose its power between uses (GpuProbe.hpp). Bring-up of the engines is built on the same objects in later passes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

// What start() learned.
struct DeviceFacts {
  Identity identity;
  uint32_t internal_revision = 0;   // CC_DRM_ID_STRAPS bits 31:28
  uint32_t external_revision = 0;
  const char* product = nullptr;    // libdrm's name, or nullptr
  uint64_t vram_bytes = 0;
  MemoryInfo memory;                // discrete cards only
  FbRange fb;
};

class AmdSiDevice final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdSiDevice(const driver::DriverBindContext& context);
  AmdSiDevice(const AmdSiDevice&) = delete;
  AmdSiDevice& operator=(const AmdSiDevice&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  bool suspend() override { return true; }   // the probe keeps no device state (nothing to quiesce: it enables no interrupt)
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  int32_t temperature_millicelsius() override;

  const DeviceFacts& facts() const { return facts_; }
  AmdSiRegisterAccess* registers() { return access_ ? access_.get() : nullptr; }

 private:
  [[nodiscard]] bool fail(const char* status);
  [[nodiscard]] bool read_facts();

  driver::DriverBindContext context_;
  const char* status_ = "not started";
  FixedString<64> name_;
  bool started_ = false;
  driver::MmioRegisterSpace mmio_storage_;
  driver::IRegisterSpace* bar_ = nullptr;
  UniquePointer<AmdSiRegisterAccess> access_;
  UniquePointer<AmdSiSmc> smc_;
  DeviceFacts facts_;
};

UniquePointer<driver::IDriverInstance> create_amd_si(const driver::DriverBindContext& context);
void register_amd_si(driver::DriverRegistry& registry);

}  // namespace hardware::amd_si
