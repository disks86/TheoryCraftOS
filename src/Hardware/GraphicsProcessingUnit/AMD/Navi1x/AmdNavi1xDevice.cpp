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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xReset.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint16_t kPciCommand = 0x04;
constexpr uint16_t kPciRevision = 0x08;
constexpr uint16_t kPciBar0 = 0x10;
constexpr uint32_t kCommandMemory = 1u << 1;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kPage = 4096;

// The CPU view of a mapped VRAM window. Safe: IRegisterMapper maps the range for the kernel's lifetime (it has no unmap) and the address
// it reports is the mapping's virtual address in this address space; the view's length is the mapped length.
ByteView view_of(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

}  // namespace

uint64_t pci_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index) {
  if (index > 5) [[unlikely]] return 0;
  const uint16_t offset = static_cast<uint16_t>(kPciBar0 + 4 * index);
  const uint32_t low = pci.read32(address, offset);
  if (low == kAllOnes || (low & 1u) != 0) [[unlikely]] return 0;   // absent, or an I/O BAR
  const bool is64 = ((low >> 1) & 3u) == 2u && index < 5;
  const uint32_t high = is64 ? pci.read32(address, static_cast<uint16_t>(offset + 4)) : 0;
  // Memory decode off while the BAR holds all-ones, so the device answers no stray address meanwhile. The upper half of the command dword
  // is the status register, whose error bits clear on a 1: write the command half only.
  const uint32_t command = pci.read32(address, kPciCommand) & 0xFFFFu;
  pci.write32(address, kPciCommand, command & ~kCommandMemory);
  pci.write32(address, offset, kAllOnes);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), kAllOnes);
  const uint32_t size_low = pci.read32(address, offset) & ~0xFu;
  const uint32_t size_high = is64 ? pci.read32(address, static_cast<uint16_t>(offset + 4)) : kAllOnes;
  pci.write32(address, offset, low);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), high);
  pci.write32(address, kPciCommand, command);
  const uint64_t mask = uint64_t{size_high} << 32 | size_low;
  if (size_low == 0 && (!is64 || size_high == 0)) return 0;
  return ~mask + 1;
}

AmdNavi1xDevice::AmdNavi1xDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD Navi 1x GPU");
  (void)status_.assign("not started");
}

bool AmdNavi1xDevice::fail(const char* status, const char* detail) {
  teardown();
  status_.clear();
  if (!status_.append(status) || (detail != nullptr && (!status_.append(": ") || !status_.append(detail)))) [[unlikely]] {
    (void)status_.assign(status);
  }
  return false;
}

void AmdNavi1xDevice::teardown() {
  // Reverse order of start(): the memory controller off before the memory it points at is given back.
  if (gmc_ && gmc_->enabled()) gmc_->disable();
  if (memory_) memory_->set_tlb(nullptr);
  gmc_ = UniquePointer<AmdNavi1xGmc>();
  memory_ = UniquePointer<AmdNavi1xMemory>();
  firmware_ = UniquePointer<AmdNavi1xFirmware>();
  nbio_ = UniquePointer<AmdNavi1xNbio>();
  nbio_core_ = UniquePointer<amd_core::AmdCoreNbio>();
  discovery_table_ = UniquePointer<amd_core::DiscoveryTable>();
  discovery_binary_ = UniquePointer<ByteBuffer>();
  gc_ = UniquePointer<AmdNavi1xGc>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  registers_ = doorbells_ = nullptr;
  vram_cpu_ = ByteView();
  layout_ = IpLayout();
  started_ = false;
}

bool AmdNavi1xDevice::flush_gart_tlb() {
  if (!gmc_ || !gmc_->enabled()) return true;   // the hubs do not run yet: nothing is cached
  const GmcStatus gfx = gmc_->flush_tlb(Hub::kGfx, 0);
  const GmcStatus mm = gmc_->flush_tlb(Hub::kMm, 0);
  return gfx == GmcStatus::kOk && mm == GmcStatus::kOk;
}

bool AmdNavi1xDevice::map_windows() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  const uint64_t registers = services.pci->memory_bar(pci.address, kRegisterBar);
  if (registers == 0) [[unlikely]] return fail("no register BAR");
  registers_ = driver::driver_register_space(services, registers, kRegisterWindowBytes, register_storage_);
  if (registers_ == nullptr) [[unlikely]] return fail("cannot map the registers");
  doorbell_bus_ = services.pci->memory_bar(pci.address, kDoorbellBar);
  if (doorbell_bus_ == 0) [[unlikely]] return fail("no doorbell BAR");
  doorbells_ = driver::driver_register_space(services, doorbell_bus_, kDoorbellWindowBytes, doorbell_storage_);
  if (doorbells_ == nullptr) [[unlikely]] return fail("cannot map the doorbells");
  return true;
}

bool AmdNavi1xDevice::read_firmware() {
  const driver::DriverServices& services = context_.services;
  firmware_ = UniquePointer<AmdNavi1xFirmware>::make(*services.allocator, *services.allocator);
  if (!firmware_) [[unlikely]] return fail("out of memory");
  FirmwareRequest request;
  request.chip = facts_.chip;
  request.device = context_.pci_device.device_id;
  request.pci_revision = facts_.pci_revision;
  request.virtual_function = false;
  const FirmwareStatus status = firmware_->read(services.firmware, request);
  switch (status) {
    case FirmwareStatus::kOk:
      return true;
    case FirmwareStatus::kNoSource:
      return fail("no firmware source");
    case FirmwareStatus::kMissing: {
      FixedString<48> name;
      (void)name.assign(firmware_->failed().view());
      return fail("no firmware", name.c_str());
    }
    case FirmwareStatus::kBadImage: {
      FixedString<48> name;
      (void)name.assign(firmware_->failed().view());
      return fail("bad firmware", name.c_str());
    }
    case FirmwareStatus::kNoMemory:
      return fail("out of memory");
  }
  return fail("firmware");
}

bool AmdNavi1xDevice::bring_up_memory() {
  const driver::DriverServices& services = context_.services;
  McLocation location;
  const McStatus mc = read_mc_location(*gc_, &location);
  if (mc == McStatus::kNotReady) [[unlikely]] return fail("not posted");
  if (mc != McStatus::kOk) [[unlikely]] return fail("not answering");
  amd_core::McLayout windows;
  if (place_mc(location, false, kDefaultGartBytes, &windows) != amd_core::McLayoutError::kNone) [[unlikely]] {
    return fail("no room for the GART");
  }
  facts_.vram_bytes = location.vram_bytes;

  // BAR 0: the CPU-visible part of VRAM (all of it with a resized BAR), mapped write-combined where the platform allows.
  const uint64_t vram_bar = services.pci->memory_bar(context_.pci_device.address, kVramBar);
  uint64_t visible = pci_bar_bytes(*services.pci, context_.pci_device.address, kVramBar);
  visible = visible < location.vram_bytes ? visible : location.vram_bytes;
  visible &= ~(kPage - 1);
  if (vram_bar == 0 || visible == 0 || services.registers == nullptr) [[unlikely]] return fail("no frame-buffer BAR");
  MmioRegion region;
  if (!services.registers->map_registers(vram_bar, visible, &region) || region.address() == 0 || region.length() < visible) [[unlikely]] {
    return fail("cannot map the frame buffer");
  }
  (void)services.registers->combine_writes(vram_bar, visible);   // uncached if refused: slower, never incoherent
  vram_cpu_ = view_of(region).first(visible);
  facts_.visible_vram_bytes = visible;

  // 9.2 step 4: what the firmware left scanning out stays reserved (amd_core's rule; Navi 1x keeps no fixed 9 MiB).
  amd_core::StolenVramInput stolen_input;
  stolen_input.has_display = facts_.chip->display.pipes != 0;
  stolen_input.vram_bytes = location.vram_bytes;
  const amd_core::StolenVram stolen = amd_core::stolen_vram(stolen_input);
  facts_.reserved_vram_bytes = (stolen.total() + kPage - 1) & ~(kPage - 1);

  memory_ = UniquePointer<AmdNavi1xMemory>::make(*services.allocator, *services.allocator);
  gmc_ = UniquePointer<AmdNavi1xGmc>::make(*services.allocator, *gc_);
  if (!memory_ || !gmc_) [[unlikely]] return fail("out of memory");
  MemorySetup setup;
  setup.windows = windows;
  setup.fb_offset = location.fb_offset;
  setup.vram_cpu = vram_cpu_;
  setup.reserved_low = facts_.reserved_vram_bytes;
  const MemoryStatus memory = memory_->init(setup);
  if (memory == MemoryStatus::kNoMemory) [[unlikely]] return fail("out of memory");
  if (memory != MemoryStatus::kOk) [[unlikely]] return fail("frame-buffer BAR too small");

  amd_core::PageTableGeometry geometry;
  if (!page_geometry(&geometry)) [[unlikely]] return fail("no page-table geometry");
  GmcSetup gmc;
  gmc.gfx = memory_->hub_setup(false, geometry.max_pfn);
  gmc.mm = gmc.gfx;
  const GmcStatus enabled = gmc_->enable(gmc);
  if (enabled == GmcStatus::kDeviceLost) [[unlikely]] return fail("not answering");
  if (enabled != GmcStatus::kOk) [[unlikely]] return fail("memory hub did not start");
  memory_->set_tlb(this);
  return true;
}

bool AmdNavi1xDevice::start() {
  teardown();
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  facts_ = DeviceFacts();
  facts_.chip = pci.vendor_id == kAmdVendorId ? chip_for_device(pci.device_id) : nullptr;
  if (facts_.chip == nullptr) [[unlikely]] return fail("not a Navi 1x device");
  facts_.pci_revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevision) & 0xFFu);
  if (!map_windows()) [[unlikely]] return false;

  mmio_ = UniquePointer<amd_core::AmdCoreMmio>::make(*services.allocator, *registers_, *services.time);
  if (!mmio_) [[unlikely]] return fail("out of memory");
  gc_ = UniquePointer<AmdNavi1xGc>::make(*services.allocator, *mmio_);
  discovery_binary_ = UniquePointer<ByteBuffer>::make(*services.allocator, *services.allocator);
  discovery_table_ = UniquePointer<amd_core::DiscoveryTable>::make(*services.allocator);
  if (!gc_ || !discovery_binary_ || !discovery_table_) [[unlikely]] return fail("out of memory");
  if (gc_->read(reg::nbio::kRccDev0Epf0RccConfigMemsize) == kAllOnes) [[unlikely]] return fail("not answering");

  // 7.1 step 1: the IP layout.
  DiscoverInputs inputs;
  inputs.identity.vendor = pci.vendor_id;
  inputs.identity.device = pci.device_id;
  inputs.identity.revision = facts_.pci_revision;
  inputs.identity.class_code = pci.class_code;
  inputs.identity.subclass = pci.subclass;
  inputs.firmware = services.firmware;
  const DiscoveryReport report = discover(*mmio_, inputs, *discovery_binary_, *discovery_table_, &layout_);
  if (report.status != DiscoveryStatus::kOk) [[unlikely]] return fail("IP discovery", discovery_status_name(report.status));

  // 15.1: a PSP that already runs means a previous driver left the chip initialised.
  if (reset_needed(*gc_, *facts_.chip)) [[unlikely]] return fail("needs a reset before initialisation");

  // Section 8: every image, before the device is changed.
  if (!read_firmware()) [[unlikely]] return false;

  // 7.2: NBIO.
  // The whole family takes the NBIO 2.3 code (Navi1x.md opening and 1.3 note 4; Cyan Skillfish's 2.1.1 included): its layout, its bases.
  const amd_core::reg::NbioLayout* nbio_layout = amd_core::nbio_layout(amd_core::IpVersion{2, 3, 0, 0, 0});
  if (nbio_layout == nullptr) [[unlikely]] return fail("no NBIO layout");
  nbio_core_ = UniquePointer<amd_core::AmdCoreNbio>::make(*services.allocator, *mmio_, *nbio_layout,
                                                         ArrayView<const uint32_t>(reg::nbio::kSegmentBases));
  if (!nbio_core_) [[unlikely]] return fail("out of memory");
  nbio_ = UniquePointer<AmdNavi1xNbio>::make(*services.allocator, *mmio_, *nbio_core_);
  if (!nbio_) [[unlikely]] return fail("out of memory");
  // ASPM stays as the firmware left it: the platform's LTR and removable-slot facts come from the PCI layer, which lends none yet.
  if (nbio_->hardware_init(facts_.chip->chip, false, false, false, false) != NbioInitStatus::kOk) [[unlikely]] {
    return fail("NBIO initialisation failed");
  }

  // 9.1 to 9.3: the memory controller.
  if (!bring_up_memory()) [[unlikely]] return false;
  if (nbio_->late_init(doorbell_bus_) != NbioInitStatus::kOk) [[unlikely]] return fail("doorbell aperture refused");

  name_.clear();
  if (!name_.append("AMD ") || !name_.append(facts_.chip->name) || !name_.append(" (RDNA)")) [[unlikely]] {
    (void)name_.assign(facts_.chip->name);
  }
  (void)status_.assign("memory controller up; engines not started");
  started_ = true;
  return true;
}

void AmdNavi1xDevice::stop() {
  teardown();
  (void)status_.assign("stopped");
}

bool AmdNavi1xDevice::suspend() {
  // The hubs stop translating before the memory goes to sleep; resume() runs the sequence again.
  if (gmc_ && gmc_->enabled()) gmc_->disable();
  (void)status_.assign("suspended");
  return true;
}

bool AmdNavi1xDevice::resume() {
  // Power was lost: the memory controller and NBIO lost their state. Start over (the firmware is read again from the cache of the source).
  return start();
}

}  // namespace hardware::amd_navi1x
