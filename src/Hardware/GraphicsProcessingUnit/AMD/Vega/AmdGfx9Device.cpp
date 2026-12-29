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
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscoveryLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9PreOs.hpp"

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

constexpr bool renoir_family(Chip chip) { return chip == Chip::kRenoir || chip == Chip::kGreenSardine; }

}  // namespace

AmdGfx9Device::AmdGfx9Device(const driver::DriverBindContext& context) : context_(context) { (void)name_.assign("AMD GFX9 GPU"); }

void AmdGfx9Device::release_all() {
  // Reverse order of creation: the GTT unbinds through the GART, which writes through the VRAM access.
  fw_ = UniquePointer<AmdGfx9FwDevice>();
  gtt_ = UniquePointer<AmdGfx9Gtt>();
  gart_ = AmdGfx9Gart();
  heap_ = UniquePointer<AmdGfx9VramHeap>();
  vram_ = UniquePointer<AmdGfx9VramAccess>();
  gmc_ = UniquePointer<AmdGfx9Gmc>();
  nbio_ = UniquePointer<AmdGfx9Nbio>();
  discovery_ = UniquePointer<amd_core::DiscoveryTable>();
  gc_ = UniquePointer<AmdGfx9Gc>();
  mmio_ = UniquePointer<amd_core::AmdCoreMmio>();
  bar_ = nullptr;
  vram_aperture_ = nullptr;
  doorbells_ = nullptr;
  gart_enabled_ = false;
  started_ = false;
}

bool AmdGfx9Device::fail(const char* status) {
  status_ = status;
  release_all();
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
  const Bases chip_bases = bases(chip);
  gc_ = UniquePointer<AmdGfx9Gc>::make(*services.allocator, *mmio_, chip, chip_bases);
  if (!gc_) [[unlikely]] return fail("out of memory");
  map_apertures();
  if (renoir_family(chip) && !check_discovery_table()) [[unlikely]] return false;   // status set by the check
  facts_.gb_addr_config = gc_->read_gb_addr_config();
  nbio_ = UniquePointer<AmdGfx9Nbio>::make(*services.allocator, *mmio_, chip, chip_bases, false);
  gmc_ = UniquePointer<AmdGfx9Gmc>::make(*services.allocator, *mmio_, chip, facts_.identity.rev_id, chip_bases, false);
  fw_ = UniquePointer<AmdGfx9FwDevice>::make(*services.allocator, *mmio_, chip, chip_bases, facts_.vram_bytes);
  if (!nbio_ || !gmc_ || !fw_) [[unlikely]] return fail("out of memory");
  memory_note_ = "identified";
  if (const char* failure = place_memory()) [[unlikely]] return fail(failure);
  fw_->attach(nbio_.get(), gmc_.get(), gtt_ ? gtt_.get() : nullptr);
  name_.clear();
  if (!name_.append("AMD ") || !name_.append(chip_name(chip)) || !name_.append(" (GFX9)")) [[unlikely]] (void)name_.assign(chip_name(chip));
  status_ = facts_.memory_placed ? "identified" : memory_note_;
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

void AmdGfx9Device::map_apertures() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  // BAR 0: only at a size the device itself reports (the Resizable BAR capability); never more than VRAM.
  const uint64_t vram_base = services.pci->memory_bar(pci.address, kVramBar);
  uint64_t vram_window = bar_bytes_from_rebar(*services.pci, pci.address, kVramBar);
  vram_window = vram_window < facts_.vram_bytes ? vram_window : facts_.vram_bytes;
  if (vram_base != 0 && vram_window != 0) {
    vram_aperture_ = driver::driver_register_space(services, vram_base, vram_window, vram_storage_);
  }
  facts_.vram_aperture_bytes = vram_aperture_ ? vram_aperture_->length() : 0;
  // BAR 2: the doorbells (4.1, 4.3).
  const uint64_t doorbell_base = services.pci->memory_bar(pci.address, kDoorbellBar);
  if (doorbell_base != 0) doorbells_ = driver::driver_register_space(services, doorbell_base, kDoorbellMapBytes, doorbell_storage_);
  facts_.doorbells_mapped = doorbells_ != nullptr;
}

bool AmdGfx9Device::check_discovery_table() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  discovery_ = UniquePointer<amd_core::DiscoveryTable>::make(*services.allocator);
  if (!discovery_) [[unlikely]] return fail("out of memory");
  ByteBuffer binary(*services.allocator);
  amd_core::DiscoveryLoadInputs inputs;
  inputs.chip = amd_core::Chip::kRenoir;   // AmdgpuCore names Green Sardine's IDs Renoir too (1.1)
  inputs.identity.vendor = pci.vendor_id;
  inputs.identity.device = pci.device_id;
  inputs.identity.revision = facts_.identity.pci_revision;
  inputs.identity.class_code = pci.class_code;
  inputs.identity.subclass = pci.subclass;
  inputs.firmware = services.firmware;
  inputs.locate.bare_metal = true;
  inputs.locate.aperture = vram_aperture_;
  const amd_core::DiscoveryLoadResult loaded = amd_core::load_discovery(*mmio_, inputs, binary, *discovery_);
  if (loaded.error != amd_core::DiscoveryLoadError::kNone) [[unlikely]] {
    return fail(loaded.error == amd_core::DiscoveryLoadError::kOutOfMemory ? "out of memory" : "IP discovery table not readable");
  }
  facts_.discovery = check_discovery(*discovery_, facts_.identity.chip);
  facts_.discovery_checked = true;
  if (!facts_.discovery.ok()) [[unlikely]] return fail("IP discovery table does not match Vega.md 4.2");
  return true;
}

const char* AmdGfx9Device::place_memory() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  const Chip chip = facts_.identity.chip;
  read_pre_os_display(*bar_, facts_.identity, facts_.external_revision, &facts_.pre_os);
  if (vbios_reservation(chip, facts_.pre_os, facts_.vram_bytes, false, &facts_.stolen) != ReservationError::kNone) [[unlikely]] {
    memory_note_ = "identified, pre-OS display unknown: no VRAM placed";   // the probe still works; no VRAM is handed out
    return nullptr;
  }
  // 7.2 steps 1-4.
  const GmcStatus fb = gmc_->read_fb(*nbio_, &facts_.fb);
  if (fb == GmcStatus::kAbsent) [[unlikely]] {
    memory_note_ = "identified, no MMHUB layout (gap): no VRAM placed";   // Aldebaran's MMHUB 1.7 is in no companion
    return nullptr;
  }
  if (fb != GmcStatus::kOk) [[unlikely]] return "frame-buffer location unreadable";
  if (gmc_->place_windows(facts_.fb, 0, false, false, &facts_.layout) != GmcStatus::kOk) [[unlikely]] return "MC windows do not fit";
  heap_ = UniquePointer<AmdGfx9VramHeap>::make(allocator);
  vram_ = UniquePointer<AmdGfx9VramAccess>::make(allocator, *mmio_, vram_aperture_, facts_.fb.vram_bytes);
  if (!heap_ || !vram_) [[unlikely]] return "out of memory";
  if (!heap_->init(facts_.fb.vram_bytes, facts_.stolen)) [[unlikely]] return "VRAM smaller than the pre-OS reservation";
  const uint64_t table_bytes = AmdGfx9Gart::table_bytes(facts_.layout.gart_bytes);
  const Optional<uint64_t> table = heap_->allocate(table_bytes, 0x1000);
  if (!table) [[unlikely]] return "no VRAM for the GART table";
  facts_.gart_table_offset = *table;
  if (gart_.attach_vram(*vram_, *table, facts_.layout.vram_start + *table, facts_.layout.gart_start, facts_.layout.gart_bytes) !=
      GmcStatus::kOk) [[unlikely]] {
    return "GART table not writable";
  }
  gtt_ = UniquePointer<AmdGfx9Gtt>::make(allocator, allocator, gart_, static_cast<IGartFlush&>(*this));
  if (!gtt_) [[unlikely]] return "out of memory";
  if (gtt_->init() != GttStatus::kOk) [[unlikely]] return "GTT not usable";
  fw_->set_vram_bytes(amd_core::user_visible_vram(facts_.fb.vram_bytes));
  facts_.memory_placed = true;
  return nullptr;
}

bool AmdGfx9Device::gart_changed() {
  // 10.4: what the CPU wrote to VRAM reaches memory through the HDP; the TLB is flushed only once the GART is enabled (9.6).
  if (nbio_) nbio_->hdp_flush();
  if (!gart_enabled_ || !gmc_) return true;
  return gmc_->flush_vmid_all_hubs(0, FlushType::kLegacy) == HubStatus::kOk;
}

int32_t AmdGfx9Device::temperature_millicelsius() {
  int32_t value = -1;
  if (!started_ || !fw_ || !fw_->temperature_millicelsius(&value)) return -1;
  return value;
}

void AmdGfx9Device::stop() {
  release_all();
  status_ = "stopped";
}

bool AmdGfx9Device::resume() {
  if (!started_ || !mmio_ || !gc_) [[unlikely]] return false;
  const Chip before = facts_.identity.chip;
  // Read the facts again (the GPU may have been powered off) and check that it answers.
  const DeviceFacts kept = facts_;
  if (!read_facts() || facts_.identity.chip != before) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  facts_.gb_addr_config = gc_->read_gb_addr_config();
  // The rest of what start() learned stays (the placement does not change over a suspend).
  const Identity identity = facts_.identity;
  const uint32_t gb = facts_.gb_addr_config;
  facts_ = kept;
  facts_.identity = identity;
  facts_.gb_addr_config = gb;
  // VRAM may have lost its content: clear the GART table again and bind the live GTT buffers once more.
  if (facts_.memory_placed) {
    if (gart_.attach_vram(*vram_, facts_.gart_table_offset, facts_.layout.vram_start + facts_.gart_table_offset, facts_.layout.gart_start,
                          facts_.layout.gart_bytes) != GmcStatus::kOk ||
        gtt_->restore() != GttStatus::kOk) [[unlikely]] {
      status_ = "GART table not restored";
      return false;
    }
  }
  status_ = facts_.memory_placed ? "identified" : memory_note_;
  return true;
}

}  // namespace hardware::amd_gfx9
