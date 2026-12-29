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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInstance.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPci.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint16_t kCommand = 0x04, kRevisionDword = 0x08;
constexpr uint32_t kMemoryDecode = 1u << 1, kBusMaster = 1u << 2;

ArrayView<const uint32_t> bases_of(const amd_core::IpEntry& entry) {
  return ArrayView<const uint32_t>(entry.base, entry.base_count);
}

}  // namespace

const char* start_error_name(StartError error) {
  switch (error) {
    case StartError::kNone: return "running";
    case StartError::kServices: return "missing services";
    case StartError::kNotPci: return "not a PCI function";
    case StartError::kGone: return "function does not answer";
    case StartError::kEnable: return "memory decoding or bus mastering refused";
    case StartError::kBars: return "BARs";
    case StartError::kMapRegisters: return "register BAR not mappable";
    case StartError::kMapDoorbells: return "doorbell BAR not mappable";
    case StartError::kOutOfMemory: return "out of memory";
    case StartError::kAllOnes: return "registers read all-ones";
    case StartError::kDiscovery: return "no IP discovery table";
    case StartError::kNotNavi3x: return "not a GC 11 part";
    case StartError::kNoNbio: return "no NBIO block";
    case StartError::kVram: return "no VRAM window";
    case StartError::kMapAperture: return "VRAM window not mappable";
  }
  return "unknown";
}

AmdNavi3xInstance::AmdNavi3xInstance(const driver::DriverBindContext& context, const InstanceOptions& options)
    : context_(context), options_(options) {
  (void)name_.assign("AMD GC 11 (Navi 3x)");
  (void)status_.assign("not started");
}

bool AmdNavi3xInstance::fail(StartError error, const char* detail) {
  error_ = error;
  status_.clear();
  (void)status_.append(start_error_name(error));
  if (detail) {
    (void)status_.append(": ");
    (void)status_.append(detail);
  }
  release();
  return false;
}

void AmdNavi3xInstance::release() {
  started_ = false;
  aperture_ = nullptr;
  doorbells_ = nullptr;
  registers_ = nullptr;
  core_ = UniquePointer<amd_core::AmdCoreMmio>();
  // Memory decoding and bus mastering back as the firmware left them.
  if (function_) {
    if (master_switched_on_) (void)function_->set_bus_master(false);
    if (decode_switched_on_) (void)function_->set_memory_decode(false);
  }
  master_switched_on_ = decode_switched_on_ = false;
}

bool AmdNavi3xInstance::enable_function() {
  const IPciBus& bus = *context_.services.pci;
  const PciAddress address = context_.pci_device.address;
  if (!function_) {
    function_ = UniquePointer<amd_core::AmdCorePciFunction>::make(*context_.services.allocator, bus, address);
    if (!function_) [[unlikely]] return fail(StartError::kOutOfMemory, "PCI function");
  }
  if (!function_->present()) [[unlikely]] return fail(StartError::kGone);
  const uint32_t command = bus.read32(address, kCommand);
  if (command == 0xFFFFFFFFu) [[unlikely]] return fail(StartError::kGone);
  facts_.pci_revision = static_cast<uint8_t>(bus.read32(address, kRevisionDword) & 0xFFu);
  if (!(command & kMemoryDecode)) {
    if (function_->set_memory_decode(true) != amd_core::PciStatus::kOk) [[unlikely]] return fail(StartError::kEnable, "memory decode");
    decode_switched_on_ = true;
  }
  // Section 4: interrupts and DMA need bus mastering.
  if (!(command & kBusMaster)) {
    if (function_->set_bus_master(true) != amd_core::PciStatus::kOk) [[unlikely]] return fail(StartError::kEnable, "bus master");
    master_switched_on_ = true;
  }
  return true;
}

bool AmdNavi3xInstance::map_windows() {
  const BarError e = probe_gpu_bars(*context_.services.pci, context_.pci_device.address, &facts_.bars);
  if (e != BarError::kNone) [[unlikely]] return fail(StartError::kBars, bar_error_name(e));
  const BarInfo& r = facts_.bars.registers;
  const uint64_t register_bytes = r.bytes < kRegisterWindowMaxBytes ? r.bytes : kRegisterWindowMaxBytes;
  registers_ = driver::driver_register_space(context_.services, r.base, register_bytes, register_storage_);
  if (!registers_) [[unlikely]] return fail(StartError::kMapRegisters);
  doorbells_ = driver::driver_register_space(context_.services, facts_.bars.doorbells.base, kDoorbellBarMinBytes, doorbell_storage_);
  if (!doorbells_) [[unlikely]] return fail(StartError::kMapDoorbells);
  core_ = UniquePointer<amd_core::AmdCoreMmio>::make(*context_.services.allocator, *registers_, *context_.services.time);
  if (!core_) [[unlikely]] return fail(StartError::kOutOfMemory, "register access");
  // A register BAR that reads all-ones belongs to a device that fell off the bus or is still in reset.
  if (core_->read(amd_core::fixed_reg::kRccConfigMemsize) == 0xFFFFFFFFu && core_->read(0) == 0xFFFFFFFFu) [[unlikely]] {
    return fail(StartError::kAllOnes);
  }
  return true;
}

bool AmdNavi3xInstance::identify() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  if (!table_) {
    table_ = UniquePointer<amd_core::DiscoveryTable>::make(allocator);
    if (!table_) [[unlikely]] return fail(StartError::kOutOfMemory, "discovery table");
  }
  if (!binary_) {
    binary_ = UniquePointer<ByteBuffer>::make(allocator, allocator);
    if (!binary_) [[unlikely]] return fail(StartError::kOutOfMemory, "discovery binary");
  }
  amd_core::DiscoveryLoadInputs inputs;
  inputs.identity.vendor = context_.pci_device.vendor_id;
  inputs.identity.device = context_.pci_device.device_id;
  inputs.identity.revision = facts_.pci_revision;
  inputs.identity.class_code = context_.pci_device.class_code;
  inputs.identity.subclass = context_.pci_device.subclass;
  inputs.chip = amd_core::match_pci(inputs.identity).chip;
  inputs.firmware = context_.services.firmware;
  const amd_core::DiscoveryLoadResult loaded = amd_core::load_discovery(*core_, inputs, *binary_, *table_);
  if (loaded.error != amd_core::DiscoveryLoadError::kNone || !table_->valid) [[unlikely]] return fail(StartError::kDiscovery);
  facts_.vram_bytes = uint64_t{loaded.location.vram_mib} << 20;

  const amd_core::IpEntry* gc = table_->find(amd_core::Ip::kGc);
  if (!gc) [[unlikely]] return fail(StartError::kNotNavi3x, "no GC");
  facts_.gc = gc->version;
  facts_.chip = chip_info(gc->version);
  if (!facts_.chip) [[unlikely]] return fail(StartError::kNotNavi3x);
  if (const amd_core::IpEntry* e = table_->find(amd_core::Ip::kMmhub)) facts_.mmhub = e->version;
  if (const amd_core::IpEntry* e = table_->find(amd_core::Ip::kMp0)) facts_.mp0 = e->version;
  if (const amd_core::IpEntry* e = table_->find(amd_core::Ip::kMp1)) facts_.mp1 = e->version;
  if (const amd_core::IpEntry* e = table_->find(amd_core::Ip::kDce)) facts_.dcn = e->version;
  return true;
}

bool AmdNavi3xInstance::read_facts() {
  const amd_core::IpEntry* nbio = table_->find(amd_core::Ip::kNbio);
  if (!nbio) [[unlikely]] return fail(StartError::kNoNbio);
  facts_.nbio = nbio->version;
  facts_.nbio_model = nbio_model(nbio->version);
  if (facts_.nbio_model == NbioModel::kUnknown) [[unlikely]] return fail(StartError::kNoNbio, "unknown model");
  AmdNavi3xNbio n(*core_, facts_.nbio_model, bases_of(*nbio));
  Strap0 strap{};
  if (n.read_strap0(&strap) == NbioStatus::kOk) {
    facts_.strap_read = true;
    facts_.silicon_revision = strap.silicon_revision;
    if (external_revision(*facts_.chip, strap.silicon_revision, &facts_.external_revision)) {
      facts_.dcn_model = dcn_model(facts_.chip->display_family, facts_.external_revision);
    }
  }
  const uint16_t device = context_.pci_device.device_id;
  if (const char* product = product_name(device, facts_.pci_revision)) {
    facts_.product = product;
  } else if (const pci::Device* d = pci_device(device)) {
    facts_.product = d->name;
  }
  name_.clear();
  (void)name_.append(facts_.product);
  return true;
}

bool AmdNavi3xInstance::map_vram() {
  if (facts_.vram_bytes == 0) [[unlikely]] return fail(StartError::kVram, "size 0");
  const bool apu = facts_.chip->apu;
  const ResizeOutcome resize = grow_aperture(*function_, *context_.services.pci, apu, false, options_.rebar, facts_.vram_bytes,
                                             &facts_.bars.aperture);
  facts_.resize_status = resize.status;
  facts_.aperture_resized = resize.resized;
  VramLocation location;
  if (apu && !options_.passthrough) {
    const amd_core::IpEntry* mmhub = table_->find(amd_core::Ip::kMmhub);
    const reg::hub::HubTable* t = mmhub ? mmhub_table(mmhub->version) : nullptr;
    if (!t) [[unlikely]] return fail(StartError::kVram, "no MMHUB");
    AmdNavi3xHub hub(*registers_, *t, HubKind::kMm, bases_of(*mmhub));
    if (hub.read_vram_location(static_cast<uint32_t>(facts_.vram_bytes >> 20), &location) != HubStatus::kOk) [[unlikely]] {
      return fail(StartError::kVram, "FB location");
    }
  }
  if (!vram_window(apu, options_.passthrough, facts_.bars.aperture, location, facts_.vram_bytes, &facts_.window)) [[unlikely]] {
    return fail(StartError::kVram);
  }
  const uint64_t bytes = facts_.window.visible_bytes < kApertureMapMaxBytes ? facts_.window.visible_bytes : kApertureMapMaxBytes;
  aperture_ = driver::driver_register_space(context_.services, facts_.window.physical, bytes, aperture_storage_);
  if (!aperture_) [[unlikely]] return fail(StartError::kMapAperture);
  facts_.aperture_mapped = bytes;
  return true;
}

bool AmdNavi3xInstance::start() {
  if (started_) return true;
  error_ = StartError::kNone;
  facts_ = DeviceFacts{};
  const driver::DriverServices& s = context_.services;
  if (!s.allocator || !s.time || !s.pci) [[unlikely]] return fail(StartError::kServices);
  if (!context_.is_pci()) [[unlikely]] return fail(StartError::kNotPci);
  if (!enable_function() || !map_windows() || !identify() || !read_facts() || !map_vram()) [[unlikely]] return false;
  started_ = true;
  status_.clear();
  (void)status_.append("identified ");
  (void)status_.append(facts_.chip->name);
  (void)status_.append(" (probe only: GC bring-up not assembled, N1)");
  return true;
}

void AmdNavi3xInstance::stop() {
  if (!started_) return;
  release();
  (void)status_.assign("stopped");
}

bool AmdNavi3xInstance::suspend() {
  if (!started_) return true;
  return function_->save_config();
}

bool AmdNavi3xInstance::resume() {
  if (!started_) return true;
  if (function_->has_saved_config() && function_->restore_config() != amd_core::PciStatus::kOk) [[unlikely]] {
    (void)fail(StartError::kGone, "configuration space not restored");
    return false;
  }
  // The same GC must answer again.
  if (!function_->present() || core_->read(amd_core::fixed_reg::kRccConfigMemsize) == 0xFFFFFFFFu) [[unlikely]] {
    (void)fail(StartError::kGone, "after resume");
    return false;
  }
  return true;
}

}  // namespace hardware::amd_navi3x
