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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint16_t kIntel = 0x8086;
constexpr PciAddress kBridge{0, 0, 0}, kBridgeFunction1{0, 0, 1}, kGraphics{0, 2, 0};   // section 1, 4.2
constexpr uint64_t kGen2RegisterBytes = reg::kGen2GttOffset + 128 * 1024;   // 4.1: 64 KiB of registers, then the GTT (at most 128 MiB / 4 KiB entries)

bool same(PciAddress a, PciAddress b) { return a.bus == b.bus && a.device == b.device && a.function == b.function; }

}  // namespace

const char* intel_gen3_start_failure(DeviceStep step) {
  switch (step) {
    case DeviceStep::Memory: return "start failed: stolen memory or GTT size";
    case DeviceStep::Mchbar: return "start failed: MCHBAR window";
    case DeviceStep::FlushPage: return "start failed: no chipset flush page (firmware left none, no bus space to make one)";
    case DeviceStep::Gtt: return "start failed: GTT";
    case DeviceStep::GttEnable: return "start failed: GTT enable did not stick";
    case DeviceStep::Fences: return "start failed: fence registers";
    case DeviceStep::ClockGating: return "start failed: clock gating";
    case DeviceStep::Allocation: return "start failed: out of memory for the status page or ring";
    case DeviceStep::RingStart: return "start failed: ring did not start";
    case DeviceStep::FirstRequest: return "start failed: first request did not complete";
    case DeviceStep::Resume: return "resume failed";
    case DeviceStep::None: break;
  }
  return "start failed";
}

bool IntelGen3Instance::fail(const char* status) {
  graphics_ = UniquePointer<IntelGen3GraphicsDevice>();
  backend_ = UniquePointer<IntelGen3ShaderBackend>();
  gem_ = UniquePointer<IntelGen3Gem>();
  device_ = UniquePointer<IntelGen3Device>();
  restore_command();
  if (dma_claimed_) release_device_dma(kGraphics);
  dma_claimed_ = false;
  mmio_ = gtt_ = flush_ = nullptr;
  status_ = status;
  return false;
}

void IntelGen3Instance::restore_command() {
  if (!command_changed_) return;
  device_config_.write16(kPciCommand, saved_command_);
  command_changed_ = false;
}

driver::IRegisterSpace* IntelGen3Instance::map(uint64_t physical, uint64_t bytes) {
  if (flush_) return flush_;   // one window: the flush page
  flush_ = driver::driver_register_space(context_.services, physical, bytes, flush_storage_);
  return flush_;
}

bool IntelGen3Instance::map_bars() {
  // 4.1: Gen2 MMADR (BAR1) holds the registers and, at 0x10000, the GTT; Gen3 MMADR (BAR0, 512 KiB), GMADR (BAR2), GTTADR (BAR3).
  const BarLayout bars = chip_.bars();
  const IPciBus& pci = *context_.services.pci;
  uint64_t mmio_size = 0;
  const uint64_t mmio_base = pci.memory_bar(kGraphics, bars.registers);
  if (mmio_base == 0 || !pci_memory_bar_size(device_config_, bars.registers, &mmio_size)) [[unlikely]] return false;
  const uint64_t mmio_bytes = chip_.gen2() ? kGen2RegisterBytes : bars.register_bytes;
  if (mmio_size < mmio_bytes) [[unlikely]] return false;
  mmio_ = driver::driver_register_space(context_.services, mmio_base, mmio_bytes, mmio_storage_);
  if (!mmio_) [[unlikely]] return false;
  if (chip_.gen2()) {
    gtt_ = mmio_;
  } else {
    uint64_t gtt_size = 0;
    const uint64_t gtt_base = pci.memory_bar(kGraphics, static_cast<uint8_t>(bars.gtt));
    if (gtt_base == 0 || !pci_memory_bar_size(device_config_, static_cast<uint8_t>(bars.gtt), &gtt_size)) [[unlikely]] return false;
    gtt_ = driver::driver_register_space(context_.services, gtt_base, gtt_size, gtt_storage_);
    if (!gtt_) [[unlikely]] return false;
    // 4.1: the aperture size is the size of GMADR on Gen3 (Gen2 reads it from GMCH_CTRL).
    if (!pci_memory_bar_size(device_config_, bars.aperture, &aperture_bytes_)) [[unlikely]] return false;
  }
  return true;
}

bool IntelGen3Instance::start() {
  if (device_) return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || (!services.registers && !services.register_spaces)) [[unlikely]] {
    return fail("start failed: a driver service is missing");
  }
  // 7 step 1: the graphics device at 0:2.0 and the host bridge at 0:0.0; the chip class from the device ID.
  const PciDeviceInfo& info = context_.pci_device;
  if (!context_.is_pci() || info.vendor_id != kIntel || !identify(info.device_id, &chip_)) [[unlikely]] return fail("start failed: not a Gen2/Gen3 device");
  if (!same(info.address, kGraphics)) [[unlikely]] return fail("start failed: not at 0:2.0");
  bridge_config_ = IntelGen3PciConfig(*services.pci, kBridge);
  bridge_function1_config_ = IntelGen3PciConfig(*services.pci, kBridgeFunction1);
  device_config_ = IntelGen3PciConfig(*services.pci, kGraphics);
  const uint32_t bridge_id = bridge_config_.read32(0);
  if (bridge_id == 0xFFFFFFFFu || (bridge_id & 0xFFFFu) != kIntel) [[unlikely]] return fail("start failed: no Intel host bridge at 0:0.0");
  if (!bridge_matches(chip_, static_cast<uint16_t>(bridge_id >> 16))) [[unlikely]] return fail("start failed: host bridge does not pair with the device");
  if (chip_.is(ChipClass::I85x) && (bridge_function1_config_.read32(0) & 0xFFFFu) != kIntel) [[unlikely]] {
    return fail("start failed: no host bridge function 1");
  }
  // 7 step 2: the BARs.
  if (!map_bars()) [[unlikely]] return fail("start failed: BARs missing or not mappable");
  const uint16_t command = device_config_.read16(kPciCommand);
  if (command == 0xFFFF) [[unlikely]] return fail("start failed: device does not answer");
  saved_command_ = command;
  device_config_.write16(kPciCommand, static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  command_changed_ = true;
  claim_device_dma(kGraphics);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  DeviceParts parts;
  parts.chip = chip_;
  parts.mmio = mmio_;
  parts.gtt_table = gtt_;
  parts.gtt_table_offset = chip_.gen2() ? reg::kGen2GttOffset : 0;
  parts.bridge = &bridge_config_;
  parts.bridge_function1 = chip_.is(ChipClass::I85x) ? &bridge_function1_config_ : nullptr;
  parts.device_config = &device_config_;
  parts.aperture_bytes = aperture_bytes_;
  parts.vtd_active = __atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE) != nullptr;   // 9.1: no stolen memory under an IOMMU
  parts.allocator = services.allocator;
  parts.time = services.time;
  parts.windows = this;
  if (!device_parts_complete(parts)) [[unlikely]] return fail("start failed: incomplete device");
  device_ = UniquePointer<IntelGen3Device>::make(*services.allocator, parts);
  if (!device_) [[unlikely]] return fail("start failed: out of memory");
  const Status s = device_->initialize();
  if (s != Status::Ok) [[unlikely]] return fail(intel_gen3_start_failure(device_->failed_step()));
  backend_ = UniquePointer<IntelGen3ShaderBackend>::make(*services.allocator, *services.allocator);
  if (!backend_) [[unlikely]] return fail("start failed: out of memory");
  gem_ = UniquePointer<IntelGen3Gem>::make(*services.allocator, *device_);
  if (!gem_ || !gem_->initialize()) [[unlikely]] return fail("start failed: out of memory");
  if (chip_.gen3()) {
    graphics_ = UniquePointer<IntelGen3GraphicsDevice>::make(*services.allocator, *services.allocator, *gem_);
    if (!graphics_ || !graphics_->initialize()) [[unlikely]] return fail("start failed: out of memory");
  }
  status_ = "running (polled: no INTx line)";
  return true;
}

void IntelGen3Instance::stop() {
  if (!device_ && !command_changed_ && !dma_claimed_) return;
  graphics_ = UniquePointer<IntelGen3GraphicsDevice>();
  backend_ = UniquePointer<IntelGen3ShaderBackend>();
  gem_ = UniquePointer<IntelGen3Gem>();
  device_ = UniquePointer<IntelGen3Device>();   // its destructor drains nothing: shutdown() stops the ring and frees the buffers
  restore_command();
  if (dma_claimed_) release_device_dma(kGraphics);
  dma_claimed_ = false;
  mmio_ = gtt_ = flush_ = nullptr;
  status_ = "stopped";
}

bool IntelGen3Instance::suspend() {
  if (!device_) return true;
  const Status s = device_->suspend(kSuspendDrainUs);
  if (s != Status::Ok) [[unlikely]] {
    status_ = s == Status::Timeout ? "suspend failed: ring did not drain" : "suspend failed";
    return false;
  }
  status_ = "suspended";
  return true;
}

bool IntelGen3Instance::resume() {
  if (!device_) return true;
  // 15.4: PCI state first (memory decode, bus mastering, INTx off), then the device.
  const uint16_t command = device_config_.read16(kPciCommand);
  if (command == 0xFFFF) [[unlikely]] {
    status_ = "resume failed: device does not answer";
    return false;
  }
  device_config_.write16(kPciCommand, static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  const Status s = device_->resume();
  if (s != Status::Ok) [[unlikely]] {
    status_ = intel_gen3_start_failure(DeviceStep::Resume);
    return false;
  }
  status_ = "running (polled: no INTx line)";
  return true;
}

}  // namespace hardware::intel_gen3
