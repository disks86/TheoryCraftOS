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

// The CPU view of a mapped window of memory (BAR 0, or an APU's carve-out). The mapper maps [address, address + length) for as long as the
// device runs; bytes have no alignment requirement and the view is bounds-checked, so the one cast here is the whole of the unsafety.
ByteView memory_view(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

}  // namespace

AmdNavi2xDevice::AmdNavi2xDevice(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign("AMD GFX10.3 GPU");
}

bool AmdNavi2xDevice::fail(const char* status) {
  status_ = status;
  engines_ = UniquePointer<AmdNavi2xEngines>();   // first: it refers to the identity and the windows
  vram_cpu_ = ByteView();
  vram_region_ = MmioRegion();
  doorbells_ = nullptr;
  fb_bar_ = PciBar();
  doorbell_bar_ = PciBar();
  binary_ = UniquePointer<ByteBuffer>();
  table_ = UniquePointer<amd_core::DiscoveryTable>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  started_ = false;
  suspended_ = false;
  return false;
}

bool AmdNavi2xDevice::identify() {
  const driver::DriverServices& services = context_.services;
  engines_ = UniquePointer<AmdNavi2xEngines>();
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
  return true;
}

bool AmdNavi2xDevice::map_windows() {
  const driver::DriverServices& services = context_.services;
  const IPciBus& bus = *services.pci;
  const PciAddress address = context_.pci_device.address;
  const uint64_t vram = facts_.vram_bytes;
  if (vram == 0) [[unlikely]] return fail("no video memory");
  if (facts_.identity.info->apu) {
    // 4, 9.1: the carve-out is system memory at GCMC_VM_FB_OFFSET << 24, which UEFI maps write-back: map it uncached for the GPU's sake.
    McLocation location;
    if (read_mc_location(*mmio_, facts_.identity.gc_bases, vram, &location) != GpuMemoryStatus::kOk) [[unlikely]] {
      return fail("no frame-buffer location");
    }
    if (!services.registers || !services.registers->map_uncached(location.fb_offset, vram, &vram_region_)) [[unlikely]] {
      return fail("cannot map video memory");
    }
  } else {
    amd_core::AmdCorePciFunction function(bus, address);
    if (frame_buffer_bar(bus, function, &fb_bar_) != BarStatus::kOk) [[unlikely]] return fail("no frame-buffer BAR");
    const uint64_t visible = fb_bar_.bytes < vram ? fb_bar_.bytes : vram;
    if (!services.registers || !services.registers->map_registers(fb_bar_.base, visible, &vram_region_)) [[unlikely]] {
      return fail("cannot map video memory");
    }
  }
  vram_cpu_ = memory_view(vram_region_);
  if (probe_memory_bar(bus, address, kDoorbellBar, &doorbell_bar_) != BarStatus::kOk) [[unlikely]] return fail("no doorbell BAR");
  const uint64_t doorbell_bytes = doorbell_bar_.bytes < kDoorbellWindowMaxBytes ? doorbell_bar_.bytes : kDoorbellWindowMaxBytes;
  doorbells_ = driver::driver_register_space(services, doorbell_bar_.base, doorbell_bytes, doorbell_storage_);
  if (!doorbells_) [[unlikely]] return fail("cannot map the doorbells");
  return true;
}

bool AmdNavi2xDevice::start() {
  if (started_) stop();
  if (!identify()) [[unlikely]] return false;
  const driver::DriverServices& services = context_.services;
  // DriverArchitecture.md 12: bound before the file system is mounted; offered again afterwards.
  if (!services.firmware) [[unlikely]] return fail("no firmware source");
  if (!map_windows()) [[unlikely]] return false;

  EnginesConfig config;
  config.table = table_.get();
  config.address = context_.pci_device.address;
  config.firmware = services.firmware;
  config.services = &context_.services;
  config.vram_bytes = facts_.vram_bytes;
  config.vram_cpu = vram_cpu_;
  config.doorbells = doorbells_;
  config.doorbell_bar_physical = doorbell_bar_.base;
  config.device_id = context_.pci_device.device_id;
  config.pci_revision = facts_.pci_revision;
  config.strap_revision = facts_.strap_revision;
  engines_ = UniquePointer<AmdNavi2xEngines>::make(*services.allocator, *mmio_, facts_.identity, *services.pci, *services.allocator,
                                                   *services.time, config);
  if (!engines_) [[unlikely]] return fail("out of memory");
  if (!engines_->start()) [[unlikely]] {
    if (!status_text_.assign(StringView(engines_->status()))) [[unlikely]] (void)status_text_.assign(engines_step_name(engines_->step()));
    (void)fail("");
    status_ = status_text_.c_str();
    return false;
  }
  status_ = "running";
  started_ = true;
  suspended_ = false;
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
  // The engines' teardown leaves every block down and every buffer given back; then the windows go.
  (void)fail("stopped");
}

bool AmdNavi2xDevice::suspend() {
  if (!started_ || !engines_) [[unlikely]] return false;
  if (suspended_) return true;
  // The driver host's system sleep is S3: every block is torn down to the state 15.7 keeps.
  if (!engines_->suspend(false)) [[unlikely]] {
    (void)status_text_.assign(StringView(engines_->status()));
    status_ = status_text_.c_str();
    return false;
  }
  suspended_ = true;
  status_ = "suspended";
  return true;
}

bool AmdNavi2xDevice::resume() {
  if (!started_ || !engines_ || !mmio_) [[unlikely]] return false;
  if (!suspended_) return true;
  // The GPU may have lost power: it must answer before anything is written.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  if (!engines_->resume(false)) [[unlikely]] {
    (void)status_text_.assign(StringView(engines_->status()));
    status_ = status_text_.c_str();
    return false;
  }
  suspended_ = false;
  status_ = "running";
  return true;
}

}  // namespace hardware::amd_navi2x
