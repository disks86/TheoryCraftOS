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

// One GFX9 GPU (docs/Hardware/AMD/Vega.md). This pass offers identification and the probe (IGpuProbe): the chip from the PCI ID and the
// NBIO strap revision (1.1, 1.2), the external revision, the GB_ADDR_CONFIG word (5.3) and the video memory size (7.2 step 3). The probe
// only reads: it leaves the device as the firmware set it up. The engine bring-up of section 7 is built on AmdGfx9Gc in later passes
// (status file).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_gfx9 {

inline constexpr uint8_t kRegisterBar = 5;                 // 4.1: the register BAR of SOC15 parts
inline constexpr uint64_t kRegisterBarBytes = 0x80000;     // 512 KiB
inline constexpr uint8_t kPciClassDisplay = 0x03;

// What start() learned.
struct DeviceFacts {
  Identity identity;
  uint32_t external_revision = 0;
  uint32_t gb_addr_config = 0;
  uint64_t vram_bytes = 0;
};

class AmdGfx9Device final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit AmdGfx9Device(const driver::DriverBindContext& context);
  AmdGfx9Device(const AmdGfx9Device&) = delete;
  AmdGfx9Device& operator=(const AmdGfx9Device&) = delete;

  // --- IDriverInstance and IGpuProbe
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  bool suspend() override { return true; }   // the probe keeps no device state and enables nothing
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  // --- IGpuProbe
  uint64_t vram_bytes() const override { return facts_.vram_bytes; }
  // The THM reading goes through FirmwarePspSmu's thermal block, which this pass does not wire up yet (status file): unknown.
  int32_t temperature_millicelsius() override { return -1; }

  const DeviceFacts& facts() const { return facts_; }
  AmdGfx9Gc* gc() { return gc_ ? gc_.get() : nullptr; }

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
  UniquePointer<AmdGfx9Gc> gc_;
  DeviceFacts facts_;
};

UniquePointer<driver::IDriverInstance> create_amd_gfx9(const driver::DriverBindContext& context);
void register_amd_gfx9(driver::DriverRegistry& registry);

}  // namespace hardware::amd_gfx9
