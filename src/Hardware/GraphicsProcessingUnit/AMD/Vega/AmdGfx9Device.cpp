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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Device.hpp"

namespace hardware::amd_gfx9 {
namespace {

constexpr uint16_t kPciRevisionOffset = 0x08;    // class code / revision dword; the revision is the low byte
constexpr uint16_t kPciSubsystemOffset = 0x2C;   // subsystem vendor (low half), subsystem device (high half)
constexpr uint32_t kNbioSegment2 = 2;
constexpr uint32_t kRccConfigMemsize = 0x0C3;    // NBIO segment 2 (7.1a, 7.2 step 3): VRAM size in MiB

// The chip whose NBIO layout decides where the strap is, before the strap revision is known.
Chip provisional_chip(PciChip pci) {
  switch (pci) {
    case PciChip::kVega12: return Chip::kVega12;
    case PciChip::kVega20: return Chip::kVega20;
    case PciChip::kArcturus: return Chip::kArcturus;
    case PciChip::kAldebaran: return Chip::kAldebaran;
    case PciChip::kRaven: return Chip::kRaven;
    case PciChip::kPicasso: return Chip::kPicasso;
    case PciChip::kRenoir: return Chip::kRenoir;
    case PciChip::kGreenSardine: return Chip::kGreenSardine;
    case PciChip::kVega10:
    case PciChip::kNone: break;
  }
  return Chip::kVega10;
}

}  // namespace

AmdGfx9Device::AmdGfx9Device(const driver::DriverBindContext& context) : context_(context) { (void)name_.assign("AMD GFX9 GPU"); }

bool AmdGfx9Device::fail(const char* status) {
  status_ = status;
  gc_ = UniquePointer<AmdGfx9Gc>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  started_ = false;
  return false;
}

bool AmdGfx9Device::start() {
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  if (pci.vendor_id != kAmdVendorId || pci_chip(pci.device_id) == PciChip::kNone) [[unlikely]] return fail("not a GFX9 device");
  const uint64_t base = services.pci->memory_bar(pci.address, kRegisterBar);
  if (base == 0) [[unlikely]] return fail("no register BAR");
  bar_ = driver::driver_register_space(services, base, kRegisterBarBytes, mmio_storage_);
  if (!bar_) [[unlikely]] return fail("cannot map the registers");
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>::make(*services.allocator, *bar_, *services.time);
  if (!mmio_) [[unlikely]] return fail("out of memory");
  facts_ = DeviceFacts();
  if (!read_facts()) [[unlikely]] return fail("not answering");
  const Chip chip = facts_.identity.chip;
  gc_ = UniquePointer<AmdGfx9Gc>::make(*services.allocator, *mmio_, chip, bases(chip));
  if (!gc_) [[unlikely]] return fail("out of memory");
  facts_.gb_addr_config = gc_->read_gb_addr_config();
  name_.clear();
  if (!name_.append("AMD ") || !name_.append(chip_name(chip)) || !name_.append(" (GFX9)")) [[unlikely]] (void)name_.assign(chip_name(chip));
  status_ = "identified";
  started_ = true;
  return true;
}

bool AmdGfx9Device::read_facts() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  const Bases provisional = bases(provisional_chip(pci_chip(pci.device_id)));
  const uint32_t nbio2 = provisional.nbio[kNbioSegment2];
  const uint32_t strap = mmio_->read(nbio2 + strap0_index(provisional_chip(pci_chip(pci.device_id))));
  const uint32_t memsize = mmio_->read(nbio2 + kRccConfigMemsize);
  // A device that fell off the bus (or never woke) reads all ones everywhere.
  if (strap == 0xFFFFFFFFu || memsize == 0xFFFFFFFFu) [[unlikely]] return false;
  const uint8_t pci_revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevisionOffset) & 0xFF);
  Identity identity;
  if (!identify(pci.vendor_id, pci.device_id, rev_id_from_strap(strap), pci_revision, &identity)) [[unlikely]] return false;
  const uint32_t subsystem = services.pci->read32(pci.address, kPciSubsystemOffset);
  identity.subsystem_vendor = static_cast<uint16_t>(subsystem & 0xFFFF);
  identity.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  facts_.identity = identity;
  facts_.external_revision = external_revision(identity.chip, identity.rev_id);
  facts_.vram_bytes = uint64_t{memsize} << 20;
  return true;
}

void AmdGfx9Device::stop() {
  // Nothing was enabled: give the window back.
  gc_ = UniquePointer<AmdGfx9Gc>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  started_ = false;
  status_ = "stopped";
}

bool AmdGfx9Device::resume() {
  if (!mmio_ || !gc_) [[unlikely]] return false;
  const Chip before = facts_.identity.chip;
  // The probe keeps nothing in the device; read the facts again (the GPU may have been powered off) and check it answers.
  if (!read_facts() || facts_.identity.chip != before) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  facts_.gb_addr_config = gc_->read_gb_addr_config();
  status_ = "identified";
  return true;
}

}  // namespace hardware::amd_gfx9
