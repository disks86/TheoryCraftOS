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

#include "Hardware/Iommu/DmaProtection.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
constexpr uint64_t kPage = IommuPageTable::kPage;
constexpr uint8_t kClassBridge = 0x06, kSubclassPci = 0x04;
constexpr uint8_t kCapabilityExpress = 0x10;
constexpr uint64_t kLaterFunctions = 64;   // room for functions that appear later and go to the firmware's drivers
constexpr uint16_t kExtendedAccessControl = 0x0D, kExtendedTranslationServices = 0x0F;

uint16_t requester_id(PciAddress a) { return static_cast<uint16_t>(a.bus << 8 | (a.device & 31) << 3 | (a.function & 7)); }
bool same(PciAddress a, PciAddress b) { return requester_id(a) == requester_id(b); }
}  // namespace

class DmaProtection::Tables final : public IDmaRemappingVisitor {
 public:
  explicit Tables(DmaProtection& owner) : owner_(owner) {}
  void reserved_memory(uint16_t segment, uint64_t base, uint64_t bytes) override {
    if (segment == 0) ok &= owner_.reserved_.push_back(Range{base, bytes});
  }
  void device_settings(uint16_t segment, uint16_t first, uint16_t last, uint8_t settings) override {
    if (segment == 0 && settings) owner_.devices_.set_message_settings(first, last, settings);
  }
  void device_alias(uint16_t segment, uint16_t first, uint16_t last, uint16_t alias) override {
    if (segment == 0) ok &= owner_.aliases_.push_back(Alias{first, last, alias});
  }
  bool ok = true;

 private:
  DmaProtection& owner_;
};

DmaProtection::DmaProtection(allocators::IAllocator& allocator, const ICentralProcessingUnit& cpu)
    : allocator_(allocator), lock_(cpu), units_(allocator), firmware_(allocator), reserved_(allocator), aliases_(allocator) {}

DmaProtection::~DmaProtection() { stop(); }

void DmaProtection::drop() {
  units_.clear();
  devices_.shutdown();
  device_memory_.shutdown(allocator_);
  everything_.shutdown(allocator_);
  firmware_.clear();
  reserved_.clear();
  aliases_.clear();
}

void DmaProtection::stop() {
  if (__atomic_load_n(&g_dma_ownership, __ATOMIC_ACQUIRE) == this) __atomic_store_n(&g_dma_ownership, static_cast<IDmaOwnership*>(nullptr), __ATOMIC_RELEASE);
  if (!on_) return;
  on_ = false;
  for (uint64_t i = 0; i < units_.count(); ++i) units_[i]->stop();
  if (!broken()) drop();   // (a unit that hangs may still walk the tables)
}

// The ids that requests of a function can carry: its own, what the IVRS says, and those of the bridges to conventional PCI on the way up, which send
// the requests of everything behind them under an id of their own.
DmaProtection::Requesters DmaProtection::requesters(PciAddress function) const {
  Requesters out{};
  auto add = [&out](uint16_t id) {
    for (uint32_t i = 0; i < out.count; ++i)
      if (out.id[i] == id) return;
    if (out.count < kMostRequesters) out.id[out.count++] = id;
  };
  const uint16_t own = requester_id(function);
  add(own);
  for (uint64_t i = 0; i < aliases_.count(); ++i)
    if (own >= aliases_[i].first && own <= aliases_[i].last) add(aliases_[i].alias);
  uint8_t bus = function.bus;
  for (int depth = 0; bus != 0 && depth < 32; ++depth) {
    PciDeviceInfo bridge;
    bool found = false;
    for (uint32_t i = 0; !found && pci_->pci_device(i, &bridge); ++i)
      found = bridge.class_code == kClassBridge && bridge.subclass == kSubclassPci && ((pci_->read32(bridge.address, 0x18) >> 8) & 0xFF) == bus;
    if (!found || bridge.address.bus >= bus) break;
    const uint16_t express = pci_->find_capability(bridge.address, kCapabilityExpress);
    const uint32_t port = express ? (pci_->read32(bridge.address, express) >> 20) & 0xF : 0;
    if (!express || port == 8) {              // conventional PCI on its upper side: the bridge's own id
      add(requester_id(bridge.address));
    } else if (port == 7) {                   // PCI Express to conventional PCI: function 0 of the bus below
      add(static_cast<uint16_t>(bus << 8));
      add(requester_id(bridge.address));
    }
    bus = bridge.address.bus;
  }
  return out;
}

bool DmaProtection::firmware_has(uint16_t requester) const {
  for (uint64_t f = 0; f < firmware_.count(); ++f) {
    const Requesters r = requesters(firmware_[f]);
    for (uint32_t i = 0; i < r.count; ++i)
      if (r.id[i] == requester) return true;
  }
  return false;
}

// Brings the table in line with firmware_ for every id the function's requests can carry. (An id shared with a function that the firmware still runs keeps
// reaching everything.)
void DmaProtection::update(PciAddress function, ArrayView<ArrayView<uint64_t>> spares) {
  const Requesters r = requesters(function);
  for (uint32_t i = 0; i < r.count; ++i) {
    const DmaAccess want = firmware_has(r.id[i]) ? DmaAccess::Everything : DmaAccess::DeviceMemory;
    if (devices_.access(r.id[i]) == want) continue;
    ArrayView<uint64_t> none;
    if (!devices_.set(r.id[i], want, i < spares.size() ? &spares[i] : &none)) [[unlikely]] continue;   // (no memory: the function keeps the smaller reach, and its faults say so)
    for (uint64_t u = 0; u < units_.count(); ++u)
      if (!units_[u]->flush_requester(r.id[i])) [[unlikely]] __atomic_store_n(&broken_, true, __ATOMIC_RELAXED);
  }
}

void DmaProtection::claim(PciAddress function) {
  ScopedLock guard(lock_);
  if (!on_) return;
  for (uint64_t i = 0; i < firmware_.count(); ++i) {
    if (!same(firmware_[i], function)) continue;
    firmware_.remove_at(i);
    update(function, {});   // (a smaller reach is what a page that does not exist yet says already)
    return;
  }
}

void DmaProtection::release(PciAddress function) {
  ArrayView<uint64_t> spares[kMostRequesters];
  if (on_ && kind_ == DmaRemappingUnit::Kind::VtD)
    for (ArrayView<uint64_t>& spare : spares) spare = IommuDeviceTable::allocate_spare(allocator_);
  {
    ScopedLock guard(lock_);
    bool known = !on_ || firmware_.count() == firmware_.capacity();   // (full, after many devices that came later: the function keeps the smaller reach)
    for (uint64_t i = 0; !known && i < firmware_.count(); ++i) known = same(firmware_[i], function);
    if (!known && firmware_.push_back(function)) update(function, spares);
  }
  for (ArrayView<uint64_t>& spare : spares) release_view(allocator_, spare);
}

DmaProtection::Result DmaProtection::map_into(IommuPageTable& table, uint64_t base, uint64_t bytes) {
  const uint64_t first = base & ~(kPage - 1), end = (base + bytes + kPage - 1) & ~(kPage - 1);
  for (uint32_t n = table.tables_for(first, end - first); n > 0; --n) {
    uint64_t* fresh = IommuPageTable::allocate_table(allocator_);
    if (!fresh) [[unlikely]] return Result::NoMemory;
    table.add_table(fresh);
  }
  return table.map(first, end - first) == IommuPageTable::Result::Done ? Result::On : Result::Unsupported;
}

// Memory for tables is taken without the lock (the allocator may come back here, giving device memory away to make room), so mapping goes in rounds.
bool DmaProtection::grant(uint64_t base, uint64_t bytes) {
  for (;;) {
    IommuPageTable::Result result;
    {
      ScopedLock guard(lock_);
      if (!on_) return true;
      result = device_memory_.map(base, bytes);
      if (result == IommuPageTable::Result::Done) {
        bool ok = !broken();
        for (uint64_t u = 0; ok && u < units_.count(); ++u) ok = units_[u]->pages_added(kIommuDomainDeviceMemory, base, bytes);
        if (!ok) [[unlikely]] __atomic_store_n(&broken_, true, __ATOMIC_RELAXED);
        return true;   // (a broken unit: what it does with these pages is not known, and the device's driver will tell)
      }
      if (result == IommuPageTable::Result::BadRange) [[unlikely]] return false;
    }
    uint64_t* fresh = IommuPageTable::allocate_table(allocator_);
    if (!fresh) [[unlikely]] {
      (void)revoke(base, bytes);   // (the part that was mapped; the caller still has the frames, and no device was told about them)
      return false;
    }
    ScopedLock guard(lock_);
    device_memory_.add_table(fresh);
  }
}

bool DmaProtection::revoke(uint64_t base, uint64_t bytes) {
  ScopedLock guard(lock_);
  if (!on_) return true;
  bool ok = device_memory_.unmap(base, bytes);
  for (uint64_t u = 0; u < units_.count(); ++u) ok &= units_[u]->flush_pages(kIommuDomainDeviceMemory, base, bytes);
  if (broken()) return false;
  if (!ok) [[unlikely]] {
    for (uint64_t u = 0; u < units_.count(); ++u)
      if (units_[u]->broken()) __atomic_store_n(&broken_, true, __ATOMIC_RELAXED);
  }
  return ok;
}

// Requests have to come through the unit, untranslated: devices keep no translations of their own (ATS; a device that claims an address is translated
// would be believed), and switches send requests up instead of straight to a neighbour (ACS).
void DmaProtection::set_up_paths(const IPcieBus& pcie) const {
  PciDeviceInfo device;
  for (uint32_t i = 0; pcie.pci_device(i, &device); ++i) {
    if (const uint16_t ats = pcie.find_extended_capability(device.address, kExtendedTranslationServices)) {
      const uint32_t control = pcie.read32(device.address, static_cast<uint16_t>(ats + 4));
      if (control >> 31) pcie.write32(device.address, static_cast<uint16_t>(ats + 4), control & ~(1u << 31));
    }
    if (device.class_code != kClassBridge || device.subclass != kSubclassPci) continue;
    if (const uint16_t acs = pcie.find_extended_capability(device.address, kExtendedAccessControl)) {
      // source validation, request redirect, completion redirect, upstream forwarding: those that the port has
      const uint32_t word = pcie.read32(device.address, static_cast<uint16_t>(acs + 4)), wanted = word & 0x1D;
      if (((word >> 16) & wanted) != wanted) pcie.write32(device.address, static_cast<uint16_t>(acs + 4), word | (wanted << 16));
    }
  }
}

DmaProtection::Result DmaProtection::start(const Machine& machine) {
  if (on_ || !machine.mapper || !machine.pci) [[unlikely]] return Result::Unsupported;
  DmaRemappingUnit found[kMaxDmaRemappingUnits];
  const uint32_t count = find_dma_remapping_units(machine.ivrs, machine.dmar, found);
  if (count == 0) return Result::NoUnits;
  pci_ = machine.pci;
  pcie_ = machine.pcie;
  left_on_ = 0;
  broken_ = false;
  Result result = set_up(machine, ArrayView<const DmaRemappingUnit>(found, count));
  if (result == Result::On) {
    on_ = true;
    __atomic_store_n(&g_dma_ownership, static_cast<IDmaOwnership*>(this), __ATOMIC_RELEASE);
    return result;
  }
  // Devices reach everything then, which every driver can work with; half of it would be worse.
  bool stuck = false;
  for (uint64_t i = 0; i < units_.count(); ++i) units_[i]->stop();
  for (uint32_t i = 0; i < count; ++i) {
    MmioRegion window;
    if (machine.mapper->map_registers(found[i].base, kDmaRemappingRegisterBytes, &window)) stuck |= turn_off_dma_remapping(found[i].kind, window) == DmaRemappingOutcome::Stuck;
  }
  if (stuck) return Result::Stuck;
  drop();
  return result;
}

DmaProtection::Result DmaProtection::set_up(const Machine& machine, ArrayView<const DmaRemappingUnit> found) {
  kind_ = found[0].kind;
  const bool amd = kind_ == DmaRemappingUnit::Kind::AmdVi;
  IommuPageFormat format;
  format.entries = amd ? IommuPageFormat::Entries::AmdVi : IommuPageFormat::Entries::VtD;
  // What every unit can do: they share the tables.
  uint8_t widths = 0x1F;
  bool pass_through = true;
  uint32_t used = 0;
  MmioRegion windows[kMaxDmaRemappingUnits];
  for (uint64_t i = 0; i < found.size(); ++i) {
    if (found[i].kind != kind_) [[unlikely]] return Result::Unsupported;
    if (!machine.mapper->map_registers(found[i].base, amd ? AmdViUnit::kRegisterBytes : kDmaRemappingRegisterBytes, &windows[i])) [[unlikely]] return Result::NoRegisters;
    left_on_ += (windows[i].read32(amd ? 0x18 : 0x1C) & (amd ? 1u : 1u << 31)) != 0;
    if (let_interrupt_messages_pass(kind_, windows[i]) == DmaRemappingOutcome::Stuck) [[unlikely]] return Result::Stuck;
    if (found[i].segment != 0) {   // a PCI segment whose devices this kernel does not see: its unit is off
      if (turn_off_dma_remapping(kind_, windows[i]) == DmaRemappingOutcome::Stuck) [[unlikely]] return Result::Stuck;
      continue;
    }
    ++used;
    if (amd) continue;
    const VtdUnit::Capabilities c = VtdUnit::capabilities(windows[i]);
    if (c.register_bytes > windows[i].length() && !machine.mapper->map_registers(found[i].base, c.register_bytes, &windows[i])) [[unlikely]] return Result::NoRegisters;
    widths &= c.widths;
    format.large_pages &= c.large_pages;
    format.coherent &= c.coherent;
    pass_through &= c.pass_through;
  }
  if (used == 0) return Result::NoUnits;
  if (!amd) {
    if (!(widths & 6)) [[unlikely]] return Result::Unsupported;
    format.levels = (widths & 4) ? 4 : 3;
  }

  uint64_t* root = IommuPageTable::allocate_table(allocator_);
  if (!root) [[unlikely]] return Result::NoMemory;
  device_memory_.initialize(format, root);
  if (!pass_through) {
    root = IommuPageTable::allocate_table(allocator_);
    if (!root) [[unlikely]] return Result::NoMemory;
    everything_.initialize(format, root);
    uint64_t end = machine.memory_end > (uint64_t{1} << 32) ? machine.memory_end : uint64_t{1} << 32;
    end = end < everything_.limit() ? end : everything_.limit();
    if (const Result r = map_into(everything_, 0, end); r != Result::On) [[unlikely]] return r;
  }
  if (!devices_.initialize(allocator_, format, device_memory_, everything_)) [[unlikely]] return Result::NoMemory;
  Tables tables(*this);
  visit_dma_remapping_tables(machine.ivrs, machine.dmar, tables);
  if (!tables.ok) [[unlikely]] return Result::NoMemory;
  for (uint64_t i = 0; i < reserved_.count(); ++i) {
    // (one that lies beyond what the tables can say is no device's anyway)
    const Range r = reserved_[i];
    if (r.base >= device_memory_.limit() || r.bytes > device_memory_.limit() - r.base) continue;
    if (const Result mapped = map_into(device_memory_, r.base, r.bytes); mapped != Result::On) [[unlikely]] return mapped;
  }

  PciDeviceInfo device;
  uint32_t functions = 0;
  while (machine.pci->pci_device(functions, &device)) ++functions;
  if (!firmware_.reserve(uint64_t{functions} + kLaterFunctions)) [[unlikely]] return Result::NoMemory;   // (release() must not make it grow)
  for (uint32_t i = 0; machine.pci->pci_device(i, &device); ++i) {
    const bool driven = i < machine.firmware_driven.size() && machine.firmware_driven[i];
    const bool bridge = device.class_code == kClassBridge;
    const bool master = machine.pci->read32(device.address, 0x04) & 4;   // (switched on for something that used it)
    if (!bridge && (driven || master) && !firmware_.push_back(device.address)) [[unlikely]] return Result::NoMemory;
  }
  for (uint64_t f = 0; f < firmware_.count(); ++f) {
    const Requesters r = requesters(firmware_[f]);
    for (uint32_t i = 0; i < r.count; ++i)
      if (!devices_.set(r.id[i], DmaAccess::Everything)) [[unlikely]] return Result::NoMemory;
  }
  if (pcie_) set_up_paths(*pcie_);

  for (uint64_t i = 0; i < found.size(); ++i) {
    if (found[i].segment != 0) continue;
    UniquePointer<IIommuUnit> unit;
    if (amd) unit = UniquePointer<AmdViUnit>::make(allocator_, found[i], windows[i]);
    else unit = UniquePointer<VtdUnit>::make(allocator_, windows[i], format.coherent);
    if (!unit) [[unlikely]] return Result::NoMemory;
    IIommuUnit& started = *unit;
    if (!units_.push_back(util::move(unit))) [[unlikely]] return Result::NoMemory;
    if (!started.start(devices_.root(), allocator_)) [[unlikely]] return started.broken() ? Result::Stuck : Result::NoMemory;
  }
  return Result::On;
}

uint32_t DmaProtection::firmware_functions() const {
  ScopedLock guard(lock_);
  return static_cast<uint32_t>(firmware_.count());
}

DmaAccess DmaProtection::access(PciAddress function) const {
  ScopedLock guard(lock_);
  return on_ ? devices_.access(requester_id(function)) : DmaAccess::Everything;
}

bool DmaProtection::reachable(uint64_t address) const {
  ScopedLock guard(lock_);
  return !on_ || device_memory_.is_mapped(address);
}

bool DmaProtection::next_fault(IommuFault* fault, bool* lost) {
  ScopedLock guard(lock_);
  if (!on_) return false;
  for (uint64_t u = 0; u < units_.count(); ++u)
    if (units_[u]->next_fault(fault, lost)) return true;
  return false;
}

}  // namespace hardware
