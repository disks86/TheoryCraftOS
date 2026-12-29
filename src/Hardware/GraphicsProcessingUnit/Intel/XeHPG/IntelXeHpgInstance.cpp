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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInstance.hpp"

namespace hardware::intel_xehpg {

namespace {

// The matches, one per row of the table of 1.2, built from it at compile time so that the two cannot drift.
struct MatchTable {
  driver::PciMatch rows[kDeviceCount];
};

constexpr MatchTable make_matches() {
  MatchTable table{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    table.rows[i] = driver::PciMatch{kIntelVendor, kDevices[i].id, 0xFFFF, kDisplayClass, 0xFF};
  }
  return table;
}

constexpr MatchTable kMatches = make_matches();

// "failed: <step>" for each step of 7.1, as static texts (status() must not point at a buffer that changes).
const char* failed_text(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "failed";
    case DeviceStep::Pci: return "failed: PCI function";
    case DeviceStep::Map: return "failed: register mapping";
    case DeviceStep::Identify: return "failed: identification";
    case DeviceStep::Flr: return "failed: driver FLR";
    case DeviceStep::BootFirmware: return "failed: boot firmware or local memory";
    case DeviceStep::DeviceWorkarounds: return "failed: device workarounds";
    case DeviceStep::Tiles: return "failed: tile count";
    case DeviceStep::Forcewake: return "failed: forcewake";
    case DeviceStep::Steering: return "failed: MCR steering";
    case DeviceStep::Memory: return "failed: memory probe";
    case DeviceStep::Pat: return "failed: PAT";
    case DeviceStep::Ggtt: return "failed: GGTT";
    case DeviceStep::Engines: return "failed: engine list";
    case DeviceStep::GtWorkarounds: return "failed: GT workarounds";
    case DeviceStep::Mocs: return "failed: MOCS";
    case DeviceStep::EngineSetup: return "failed: engine setup";
    case DeviceStep::Compute: return "failed: compute engines";
    case DeviceStep::Interrupts: return "failed: interrupts";
    case DeviceStep::DefaultContext: return "failed: default context recording";
    case DeviceStep::Power: return "failed: power management";
    case DeviceStep::Running: return "running (execlists)";
  }
  return "failed";
}

}  // namespace

ArrayView<const driver::PciMatch> xehpg_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches.rows, kDeviceCount); }

// ---------------------------------------------------------------- probe

const char* IntelXeHpgProbe::name() const { return owner_.name(); }
const char* IntelXeHpgProbe::status() const { return owner_.status(); }
bool IntelXeHpgProbe::start() { return owner_.running(); }
bool IntelXeHpgProbe::resume() { return owner_.running(); }

uint64_t IntelXeHpgProbe::vram_bytes() const {
  const IntelXeHpgDevice* device = owner_.device();
  return device ? device->vram_bytes() : 0;
}

int32_t IntelXeHpgProbe::temperature_millicelsius() {
  IntelXeHpgDevice* device = owner_.device();
  return device ? device->temperature_millicelsius() : -1;
}

// ---------------------------------------------------------------- instance

const char* IntelXeHpgInstance::name() const {
  if (!device_ || !device_->identity().valid()) return "Intel Xe-HPG";
  return device_->identity().entry->name;
}

void IntelXeHpgInstance::set_failed(DeviceStep step) { status_ = failed_text(step); }

bool IntelXeHpgInstance::start() {
  if (running()) return true;
  if (!context_.services.allocator) [[unlikely]] {
    status_ = "failed: no allocator";
    return false;
  }
  if (!device_) {
    device_ = UniquePointer<IntelXeHpgDevice>::make(*context_.services.allocator, context_.services, context_.pci_device, XeHpgDeviceOptions{});
    if (!device_) [[unlikely]] {
      status_ = "failed: out of memory";
      return false;
    }
  }
  if (device_->start() != XeHpgStatus::Ok) [[unlikely]] {
    set_failed(device_->failed_step());
    device_.reset();
    return false;
  }
  status_ = failed_text(DeviceStep::Running);
  return true;
}

void IntelXeHpgInstance::stop() {
  if (!device_) return;
  device_->stop();
  device_.reset();
  status_ = "stopped";
}

bool IntelXeHpgInstance::suspend() {
  if (!running()) return true;
  if (device_->suspend() != XeHpgStatus::Ok) [[unlikely]] {
    // The registers did not all answer: the device is suspended all the same (everything that could be switched off is off).
    status_ = "suspended (with errors)";
    return true;
  }
  status_ = "suspended";
  return true;
}

bool IntelXeHpgInstance::resume() {
  if (!device_) return false;
  if (!device_->suspended()) return device_->running();
  if (device_->resume() != XeHpgStatus::Ok) [[unlikely]] {
    set_failed(device_->failed_step());
    return false;
  }
  status_ = failed_text(DeviceStep::Running);
  return true;
}

}  // namespace hardware::intel_xehpg
