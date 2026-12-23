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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDevice.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint16_t kPciRevisionOffset = 0x08;   // class code / revision dword; the revision is the low byte
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

}  // namespace

AmdNavi2xDevice::AmdNavi2xDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD GFX10.3 GPU");
}

bool AmdNavi2xDevice::fail(const char* status) {
  status_ = status;
  binary_ = UniquePointer<ByteBuffer>();
  table_ = UniquePointer<amd_core::DiscoveryTable>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  started_ = false;
  return false;
}

bool AmdNavi2xDevice::start() {
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  if (pci.vendor_id != kAmdVendorId) [[unlikely]] return fail("not an AMD device");
  facts_ = DeviceFacts();
  facts_.pci_revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevisionOffset) & 0xFF);
  const uint64_t base = services.pci->memory_bar(pci.address, kRegisterBar);
  if (base == 0) [[unlikely]] return fail("no register BAR");
  bar_ = driver::driver_register_space(services, base, kRegisterWindowBytes, mmio_storage_);
  if (!bar_) [[unlikely]] return fail("cannot map the registers");
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>::make(*services.allocator, *bar_, *services.time);
  table_ = UniquePointer<amd_core::DiscoveryTable>::make(*services.allocator);
  binary_ = UniquePointer<ByteBuffer>::make(*services.allocator, *services.allocator);
  if (!mmio_ || !table_ || !binary_) [[unlikely]] return fail("out of memory");
  if (mmio_->read(kConfigMemsizeWord) == kAllOnes) [[unlikely]] return fail("not answering");

  amd_core::DiscoveryLoadInputs inputs;
  inputs.identity.vendor = pci.vendor_id;
  inputs.identity.device = pci.device_id;
  inputs.identity.revision = facts_.pci_revision;
  inputs.identity.class_code = pci.class_code;
  inputs.identity.subclass = pci.subclass;
  inputs.chip = amd_core::match_pci(inputs.identity).chip;
  inputs.firmware = services.firmware;
  const amd_core::DiscoveryLoadResult loaded = amd_core::load_discovery(*mmio_, inputs, *binary_, *table_);
  if (loaded.error != amd_core::DiscoveryLoadError::kNone) [[unlikely]] return fail("no IP discovery table");
  const IdentifyStatus identified = identify_from_discovery(*table_, inputs.identity, &facts_.identity);
  if (identified != IdentifyStatus::kOk) [[unlikely]] return fail(identify_status_name(identified));
  if (!read_facts()) [[unlikely]] return fail("not answering");

  name_.clear();
  if (!name_.append("AMD ") || !name_.append(facts_.identity.info->name) || !name_.append(" (RDNA 2)")) [[unlikely]] {
    (void)name_.assign(facts_.identity.info->name);
  }
  status_ = "identified";
  started_ = true;
  return true;
}

bool AmdNavi2xDevice::read_facts() {
  amd_core::AmdCoreMmio& m = *mmio_;
  const uint32_t memsize = m.read(kConfigMemsizeWord);
  const uint32_t strap = m.read(revision_strap_mmio(facts_.identity.nbio) / 4);
  if (memsize == kAllOnes || strap == kAllOnes) [[unlikely]] return false;
  facts_.strap_revision = strap_revision(strap);
  facts_.external_revision = external_revision(facts_.identity.chip, facts_.strap_revision, context_.pci_device.device_id);
  facts_.product = product_name(context_.pci_device.device_id, facts_.pci_revision);
  facts_.vram_bytes = uint64_t{memsize} << 20;
  return true;
}

void AmdNavi2xDevice::stop() {
  // Nothing was enabled: give the window back.
  binary_ = UniquePointer<ByteBuffer>();
  table_ = UniquePointer<amd_core::DiscoveryTable>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  started_ = false;
  status_ = "stopped";
}

bool AmdNavi2xDevice::resume() {
  if (!mmio_ || !facts_.identity.info) [[unlikely]] return false;
  // The probe keeps nothing in the device; read the facts again (the GPU may have lost power) and check it answers.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  status_ = "identified";
  return true;
}

}  // namespace hardware::amd_navi2x
