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

// The device instance and the registration of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md sections 4, 7, 18.1).
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr uint32_t kPciCommand = 0x04;
constexpr uint32_t kPciDeviceId = 0x02;
constexpr uint32_t kPciRevision = 0x08;
constexpr uint64_t kFlushPageBytes = 4096;

// Section 1 / the device table: vendor 0x8086, class 0x03 (display), one entry per device ID.
constexpr driver::PciMatch kDevices[] = {
    {0x8086, 0x2972, 0xFFFF, 0x03}, {0x8086, 0x2982, 0xFFFF, 0x03}, {0x8086, 0x2992, 0xFFFF, 0x03}, {0x8086, 0x29A2, 0xFFFF, 0x03},
    {0x8086, 0x2A02, 0xFFFF, 0x03}, {0x8086, 0x2A12, 0xFFFF, 0x03}, {0x8086, 0x2A42, 0xFFFF, 0x03}, {0x8086, 0x2E02, 0xFFFF, 0x03},
    {0x8086, 0x2E12, 0xFFFF, 0x03}, {0x8086, 0x2E22, 0xFFFF, 0x03}, {0x8086, 0x2E32, 0xFFFF, 0x03}, {0x8086, 0x2E42, 0xFFFF, 0x03},
    {0x8086, 0x2E92, 0xFFFF, 0x03}, {0x8086, 0x0042, 0xFFFF, 0x03}, {0x8086, 0x0046, 0xFFFF, 0x03},
};
static_assert(sizeof(kDevices) / sizeof(kDevices[0]) == kDeviceCount, "one match per device-table row");

PciAddress bridge_address(PciAddress graphics) { return PciAddress{graphics.bus, 0, 0}; }

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return nullptr;
  if (!services.registers && !services.register_spaces) [[unlikely]] return nullptr;
  if (!context.is_pci() || !find_device(context.pci_device.device_id)) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<IntelGen4Instance>(*services.allocator, context);
}

}  // namespace

const char* intel_gen4_start_failure(CoreStep step) {
  switch (step) {
    case CoreStep::None: return "start failed";
    case CoreStep::Config: return "start failed: configuration (BAR 0, GTT size or aperture)";
    case CoreStep::FlushPage: return "start failed: no chipset flush page";
    case CoreStep::FirmwareMemory: return "start failed: firmware memory layout";
    case CoreStep::Buffers: return "start failed: out of memory";
    case CoreStep::Gt: return "start failed: GT bring-up";
    case CoreStep::StolenHole: return "start failed: stolen reserved area";
    case CoreStep::Resume: return "resume failed: GTT not enabled";
    case CoreStep::Running: return "running";
  }
  return "start failed";
}

IntelGen4Instance::IntelGen4Instance(const driver::DriverBindContext& context)
    : context_(context),
      bridge_config_(*context.services.pci, bridge_address(context.pci_device.address)),
      device_config_(*context.services.pci, context.pci_device.address) {}

bool IntelGen4Instance::fail(const char* status) {
  video_ = UniquePointer<IntelGen4VideoCodecDevice>();
  core_ = UniquePointer<IntelGen4Core>();
  restore_command();
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  mmio_ = nullptr;
  status_ = status;
  return false;
}

void IntelGen4Instance::enable_command() {
  const uint16_t command = device_config_.read16(kPciCommand);
  if (!command_changed_) saved_command_ = command;
  device_config_.write16(kPciCommand, static_cast<uint16_t>(command | kPciCommandMemory | kPciCommandBusMaster | kPciCommandIntxDisable));
  command_changed_ = true;
}

void IntelGen4Instance::restore_command() {
  if (!command_changed_) return;
  device_config_.write16(kPciCommand, saved_command_);
  command_changed_ = false;
}

driver::IRegisterSpace* IntelGen4Instance::map_flush_page(uint64_t bus) {
  return driver::driver_register_space(context_.services, bus, kFlushPageBytes, flush_storage_);
}

bool IntelGen4Instance::start() {
  if (core_) [[unlikely]] return false;
  const driver::DriverServices& services = context_.services;
  row_ = find_device(context_.pci_device.device_id);
  if (!row_) [[unlikely]] return fail("not a 965/G4X/Ironlake device");
  // 18.1: the graphics device ID must be paired with one of its host bridges at 00:00.0.
  const uint16_t bridge_id = bridge_config_.read16(kPciDeviceId);
  if (bridge_id == 0xFFFFu) [[unlikely]] return fail("host bridge does not answer");
  if (!host_bridge_matches(*row_, bridge_id)) [[unlikely]] return fail("host bridge does not belong to this graphics device");
  if (device_config_.read16(kPciDeviceId) != context_.pci_device.device_id) [[unlikely]] return fail("device does not answer");
  const uint8_t revision = device_config_.read8(kPciRevision);

  // Section 4: BAR 0 (registers and GTT), the aperture size from MSAC.
  PciMemoryBar bar0;
  if (!probe_memory_bar(device_config_, reg::kConfigBar0, &bar0)) [[unlikely]] return fail("BAR 0 not assigned");
  const Bar0Layout layout = bar0_layout(row_->group);
  if (bar0.bytes < layout.expected_bytes) [[unlikely]] return fail("BAR 0 smaller than the registers and the GTT");
  mmio_ = driver::driver_register_space(services, bar0.base, bar0.bytes, mmio_storage_);
  if (!mmio_) [[unlikely]] return fail("BAR 0 not mapped");
  if (!aperture_from_msac(device_config_.read8(reg::kConfigMsac), &aperture_bytes_)) [[unlikely]] {
    // An MSAC value the table does not list: the aperture BAR's own size decides.
    PciMemoryBar bar2;
    if (!probe_memory_bar(device_config_, reg::kConfigBar2, &bar2)) [[unlikely]] return fail("aperture size unknown");
    aperture_bytes_ = bar2.bytes;
  }

  enable_command();
  claim_device_dma(context_.pci_device.address);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  IntelGen4CoreConfig config;
  config.row = row_;
  config.revision = revision;
  config.vtd_active = false;   // the driver layer does not say whether the IOMMU translates for this function (integration request R5)
  config.bar0 = mmio_;
  config.bridge = &bridge_config_;
  config.device_config = &device_config_;
  config.aperture_bytes = aperture_bytes_;
  config.free_bus_page = 0;    // no bus-address allocator for IFPADDR (integration request R2): the firmware's page is used
  config.flush_mapper = this;
  config.allocator = services.allocator;
  config.time = services.time;
  core_ = IntelGen4Core::create(config);
  if (!core_) [[unlikely]] return fail("out of memory");
  const intel_mem::MemStatus status = core_->start();
  if (status != intel_mem::MemStatus::Ok) [[unlikely]] return fail(intel_gen4_start_failure(core_->failed_step()));
  // The video device where the chip has VLD mode (I1c); without one (the 965G, or no memory for it) the GPU still runs.
  video_ = UniquePointer<IntelGen4VideoCodecDevice>::make(*services.allocator, *services.allocator, *core_);
  if (video_ && !video_->initialize()) video_ = UniquePointer<IntelGen4VideoCodecDevice>();
  status_ = "running";
  return true;
}

void IntelGen4Instance::stop() {
  if (!core_ && !command_changed_ && !dma_claimed_) return;
  video_ = UniquePointer<IntelGen4VideoCodecDevice>();
  core_ = UniquePointer<IntelGen4Core>();   // stops the rings and interrupts, returns the GGTT ranges and frees the buffers
  restore_command();
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  mmio_ = nullptr;
  status_ = "stopped";
}

bool IntelGen4Instance::suspend() {
  if (!core_) [[unlikely]] return false;
  if (core_->suspend() != intel_mem::MemStatus::Ok) [[unlikely]] {
    status_ = "suspend refused: requests still outstanding";
    return false;
  }
  status_ = "suspended";
  return true;
}

bool IntelGen4Instance::resume() {
  if (!core_) [[unlikely]] return false;
  // The configuration space may have been lost with power: decoding and bus mastering first (7.6 needs the BAR).
  enable_command();
  if (core_->resume() != intel_mem::MemStatus::Ok) [[unlikely]] {
    const char* text = intel_gen4_start_failure(core_->failed_step());
    (void)fail(text);
    return false;
  }
  status_ = "running";
  return true;
}

const char* IntelGen4Probe::name() const { return owner_.name(); }
const char* IntelGen4Probe::status() const { return owner_.status(); }

bool IntelGen4Probe::start() {
  const IntelGen4Core* core = owner_.core();
  return core != nullptr && core->running();
}

bool IntelGen4Probe::resume() {
  const IntelGen4Core* core = owner_.core();
  return core != nullptr && core->running();
}

uint64_t IntelGen4Probe::vram_bytes() const {
  const IntelGen4Core* core = owner_.core();
  if (core == nullptr || !core->stolen().stolen_usable) return 0;
  return core->stolen().allocatable_bytes();
}

int32_t IntelGen4Probe::temperature_millicelsius() {
  IntelGen4Core* core = owner_.core();
  if (core == nullptr || !core->running() || core->group() != Group::Ironlake) return -1;
  int32_t celsius = 0;
  if (core->energy().mch_temperature(&celsius) != intel_mem::MemStatus::Ok) [[unlikely]] return -1;
  return celsius * 1000;
}

ArrayView<const driver::PciMatch> intel_gen4_pci_matches() { return ArrayView<const driver::PciMatch>(kDevices); }

void register_intel_gen4(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "intel-gen4";
  description.kind = driver::DriverKind::Gpu;
  description.pci = intel_gen4_pci_matches();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::intel_gen4
