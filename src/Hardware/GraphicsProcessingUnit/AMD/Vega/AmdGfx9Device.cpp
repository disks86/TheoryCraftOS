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
  // Reverse order of creation: the engines first (7.12), then the GTT unbinds through the GART, which writes through the VRAM access.
  stop_engines(GfxFiniReason::kUnload);
  video_ = UniquePointer<AmdGfx9Video>();
  bring_up_ = UniquePointer<AmdGfx9BringUp>();
  engine_platform_ = UniquePointer<AmdGfx9DeviceEngines>();
  fw_ = UniquePointer<AmdGfx9FwDevice>();
  gtt_ = UniquePointer<AmdGfx9Gtt>();
  vbios_ = UniquePointer<Gfx9Vbios>();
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
  if (!facts_.vbios_tried) read_vbios();   // VRAM was not placed: the ROM port only
  fw_->attach(nbio_.get(), gmc_.get(), gtt_ ? gtt_.get() : nullptr);
  name_.clear();
  if (!name_.append("AMD ") || !name_.append(chip_name(chip)) || !name_.append(" (GFX9)")) [[unlikely]] (void)name_.assign(chip_name(chip));
  status_ = facts_.memory_placed ? "identified" : memory_note_;
  started_ = true;
  if (facts_.memory_placed) start_engines();
  return true;
}

void AmdGfx9Device::set_engine_status(const char* what, const char* detail) {
  status_text_.clear();
  if (!status_text_.append(what) || !status_text_.append(detail)) [[unlikely]] {
    status_ = what;
    return;
  }
  status_ = status_text_.c_str();
}

void AmdGfx9Device::start_engines() {
  const driver::DriverServices& services = context_.services;
  allocators::IAllocator& allocator = *services.allocator;
  const Chip chip = facts_.identity.chip;
  facts_.engines_tried = true;
  if (!doorbells_) [[unlikely]] {
    facts_.engine_blocker = "no doorbell BAR";
    return;
  }
  engine_platform_ = UniquePointer<AmdGfx9DeviceEngines>::make(allocator, allocator, *services.time, *gtt_, *fw_, *gc_, services.firmware,
                                                                services.pci, context_.pci_device.address, facts_.identity,
                                                                facts_.external_revision);
  if (!engine_platform_) [[unlikely]] {
    status_ = "identified, out of memory: engines not started";
    return;
  }
  engine_platform_->set_vram(heap_.get(), vram_.get(), facts_.layout.vram_start, nbio_.get());
  // 9.8 / D57: RAS on a RAS chip whose VBIOS reports memory or SRAM ECC (AtomBios.md 9.3).
  amd_atom::AtomEccInfo ecc;
  const bool have_ecc = vbios_ && facts_.vbios_read && amd_atom::ecc_from_umc_info(vbios_->image, &ecc) == amd_atom::AtomError::None;
  facts_.ras = gfx9_ras_config(chip, facts_.vbios_read ? &facts_.vbios : nullptr, have_ecc ? &ecc : nullptr);
  engine_platform_->set_ras_config(facts_.ras);
  facts_.engine_blocker = engine_platform_->blocker();
  if (facts_.engine_blocker != nullptr) {
    // Nothing written: the probe stays "identified" and facts().engine_blocker says what is missing.
    engine_platform_ = UniquePointer<AmdGfx9DeviceEngines>();
    return;
  }
  bring_up_ = UniquePointer<AmdGfx9BringUp>::make(allocator, allocator, *mmio_, *gc_, *nbio_, *gmc_, doorbells_, *engine_platform_,
                                                  engine_platform_->sdma_power());
  if (!bring_up_) [[unlikely]] {
    engine_platform_ = UniquePointer<AmdGfx9DeviceEngines>();
    status_ = "identified, out of memory: engines not started";
    return;
  }
  BringUpParams p;
  p.identity = facts_.identity;
  p.gc_config = gc_config_for(chip, facts_.gb_addr_config, discovery_ ? &discovery_->gc : nullptr);
  facts_.gc_config = p.gc_config;
  p.layout = facts_.layout;
  p.gart_pde = gart_.pde();
  p.doorbell_bus_address = services.pci->memory_bar(context_.pci_device.address, kDoorbellBar);
  p.doorbell_aperture_bytes = kMinDoorbellApertureBytes;
  p.gfx_ras = AmdGfx9Ras::supported(chip);   // 15.8 / 18 step 11 on Vega 20, Arcturus, Aldebaran
  // 7.5 step 4: the TCP hash copies the DF 3.6 hash settings (the bring-up writes it on GC 9.4.1 / 9.4.2 only).
  const Optional<UmcDfHash> df_hash = read_df_hash(*mmio_, chip, bases(chip));
  if (df_hash.has_value()) {
    p.tcp_hash_64k = df_hash->hash_64k;
    p.tcp_hash_2m = df_hash->hash_2m;
    p.tcp_hash_1g = df_hash->hash_1g;
  }
  if (!bring_up_->init(p, &facts_.bring_up)) [[unlikely]] {
    facts_.microcode = engine_platform_->microcode_error();
    const bool microcode = facts_.bring_up.failed == BringUpStage::kMicrocode && facts_.microcode != MicrocodeError::kNone;
    set_engine_status("identified, engines stopped at ", microcode ? microcode_error_name(facts_.microcode)
                                                                   : bring_up_stage_name(facts_.bring_up.failed));
    return;
  }
  facts_.engines_running = true;
  status_ = "running";
  start_video();
}

void AmdGfx9Device::start_video() {
  // 18 step 9 (13.2): only the chips whose video engine this unit builds (VCN 1.0, UVD 7); the others are I1.
  if (!engine_platform_ || !mmio_ || (!vcn1_chip(facts_.identity.chip) && !uvd7_chip(facts_.identity.chip))) return;
  facts_.video_tried = true;
  if (!video_) {
    video_ = UniquePointer<AmdGfx9Video>::make(*context_.services.allocator, mmio_->space(), *context_.services.time, *engine_platform_);
    if (!video_) [[unlikely]] {
      facts_.video = VideoReport();
      facts_.video.step = VideoStep::kOutOfMemory;
      facts_.video_running = false;
      return;
    }
  }
  // D60: a video engine that does not come up is reported and left off; the graphics, compute and SDMA engines keep running.
  facts_.video_running = video_->start(engine_platform_->video_inputs(facts_.gb_addr_config), &facts_.video) == VideoStep::kNone;
}

void AmdGfx9Device::stop_video(bool keep_buffers) {
  if (video_) video_->stop(keep_buffers);
  facts_.video_running = false;
}

void AmdGfx9Device::stop_engines(GfxFiniReason reason) {
  stop_video(false);   // the video engine before the blocks it uses (amdgpu: IP blocks fini in reverse order)
  if (bring_up_ && bring_up_->running()) (void)bring_up_->fini(reason);
  facts_.engines_running = bring_up_ && bring_up_->running();
}

bool AmdGfx9Device::suspend() {
  if (!started_) [[unlikely]] return false;
  if (bring_up_ && bring_up_->running()) {
    stop_video(true);
    const bool ok = bring_up_->suspend();
    return ok;
  }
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
  read_vbios();   // before the GART table is written: the VRAM copy of the image is at offset 0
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

void AmdGfx9Device::read_vbios() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  const Chip chip = facts_.identity.chip;
  facts_.vbios_tried = true;
  facts_.vbios_read = false;
  vbios_ = UniquePointer<Gfx9Vbios>::make(allocator, allocator);
  if (!vbios_) [[unlikely]] {
    facts_.vbios_error = amd_atom::AtomError::OutOfMemory;
  } else {
    // RCC_CONFIG_MEMSIZE is not 0: the VBIOS ran, so the VRAM copy is a candidate (AtomBios.md 7.1.1).
    const amd_atom::AtomFetchResult fetched =
        fetch_vbios(allocator, *bar_, vram_ ? vram_.get() : nullptr, chip, facts_.vram_bytes != 0, vbios_->bytes, &vbios_->image);
    amd_atom::AtomError error = fetched.error;
    if (fetched.ok()) error = read_vbios_facts(vbios_->image, *bar_, chip, &facts_.vbios);
    if (error == amd_atom::AtomError::None) {
      facts_.vbios_read = true;
      facts_.vbios_source = fetched.source;
    } else {
      facts_.vbios_error = error;
      facts_.vbios = VbiosFacts();
      vbios_ = UniquePointer<Gfx9Vbios>();
    }
  }
  // 9.8: the VBIOS width, else the data fabric's HBM channel count (the driver binds bare-metal functions only, so no VF rule).
  facts_.vram_width = vram_width(chip, false, facts_.vbios_read ? &facts_.vbios : nullptr, read_df_hbm_channels(*mmio_, chip));
}

bool AmdGfx9Device::gart_changed() {
  // 10.4: what the CPU wrote to VRAM reaches memory through the HDP; the TLB is flushed only once the GART is enabled (9.6).
  if (nbio_) nbio_->hdp_flush();
  if (!gmc_ || !bring_up_ || !bring_up_->gart_enabled()) return true;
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
  if (facts_.memory_placed && !rebuild_gart()) [[unlikely]] {
    status_ = "GART table not restored";
    return false;
  }
  status_ = facts_.memory_placed ? "identified" : memory_note_;
  if (facts_.engines_running && bring_up_) {
    if (!bring_up_->resume(&facts_.bring_up)) [[unlikely]] {
      facts_.engines_running = false;
      set_engine_status("engines not resumed: ", bring_up_stage_name(facts_.bring_up.failed));
      return false;
    }
    status_ = "running";
    start_video();
  }
  return true;
}

bool AmdGfx9Device::rebuild_gart() {
  return gart_.attach_vram(*vram_, facts_.gart_table_offset, facts_.layout.vram_start + facts_.gart_table_offset, facts_.layout.gart_start,
                           facts_.layout.gart_bytes) == GmcStatus::kOk &&
         gtt_->restore() == GttStatus::kOk;
}

bool AmdGfx9Device::read_gart_magic(uint8_t (&bytes)[amd_core::kResetMagicBytes]) {
  if (!facts_.memory_placed || !vram_) [[unlikely]] return false;
  for (uint32_t i = 0; i < amd_core::kResetMagicBytes; i += 4) {
    uint32_t word = 0;
    if (!vram_->read32(facts_.gart_table_offset + i, &word)) [[unlikely]] return false;
    bytes[i] = static_cast<uint8_t>(word);
    bytes[i + 1] = static_cast<uint8_t>(word >> 8);
    bytes[i + 2] = static_cast<uint8_t>(word >> 16);
    bytes[i + 3] = static_cast<uint8_t>(word >> 24);
  }
  return true;
}

ResetStatus AmdGfx9Device::reset_failed(ResetStatus status, ResetReport* report) {
  report->status = status;
  facts_.engines_running = bring_up_ && bring_up_->running();
  set_engine_status("reset failed: ", reset_status_name(status));
  return status;
}

ResetStatus AmdGfx9Device::reset_asic(const ResetRequest& request, ResetReport* report) {
  *report = ResetReport();
  if (!started_ || !engine_platform_ || !bring_up_ || !bring_up_->running()) [[unlikely]] return ResetStatus::kNotRunning;
  const Identity& identity = facts_.identity;
  // 15.6: the Raven-family parts whose ASIC reset does not work; nothing is touched.
  if (!asic_reset_performed(identity, request.aborted_s3_resume)) {
    report->status = ResetStatus::kDropped;
    return ResetStatus::kDropped;
  }
  // 15.6 table. BACO needs the SMU's BACO support, which only the started discrete SMU reports (FirmwarePspSmu.md 15.8, F4): this
  // unit does not start it (G-SMUVRAM), so the table gives mode 1 there (D52).
  ResetInputs inputs;
  inputs.smu_supports_baco = false;
  const ResetMethod method = request.forced.has_value() ? *request.forced : reset_method(identity.chip, inputs);
  report->method = method;
  const bool apu = chip_info(identity.chip).apu;
  if (method == ResetMethod::kBaco || method == ResetMethod::kNone || (method == ResetMethod::kMode2) != apu) [[unlikely]] {
    report->status = ResetStatus::kNotSupported;
    return ResetStatus::kNotSupported;
  }
  // The reset magic before anything changes (AmdgpuCore.md 15.3).
  amd_core::ResetMagic magic;
  uint8_t before[amd_core::kResetMagicBytes] = {};
  if (read_gart_magic(before)) (void)magic.record(ConstByteView(before, amd_core::kResetMagicBytes));
  // 15.4 step 2: every block stopped in the 7.12 order (the video engine first); the PSP stays for the reset.
  stop_video(true);
  report->fini_clean = bring_up_->fini(method == ResetMethod::kMode2 ? GfxFiniReason::kApuMode2Reset : GfxFiniReason::kReset);
  facts_.engines_running = false;
  // Step 3.
  const driver::DriverServices& services = context_.services;
  const Bases chip_bases = bases(identity.chip);
  AmdGfx9AtomHost atom(*mmio_, services.pci, context_.pci_device.address);
  ResetTarget target;
  target.mmio = mmio_.get();
  target.pci = services.pci;
  target.address = context_.pci_device.address;
  target.atom = vbios_ && facts_.vbios_read ? &atom : nullptr;
  target.scratch_base = facts_.vbios.scratch_base;
  target.memsize_dword = chip_bases.nbio[kNbioSegment2] + kRccConfigMemsize;
  const ResetStatus reset = method == ResetMethod::kMode1 ? gfx9_mode1_reset(target, *engine_platform_)
                                                          : gfx9_mode2_reset(target, *engine_platform_);
  if (reset != ResetStatus::kOk) [[unlikely]] return reset_failed(reset, report);
  // Step 4: POST (amd_core::need_post is always true right after a reset).
  if (!vbios_ || !facts_.vbios_read) [[unlikely]] return reset_failed(ResetStatus::kNoVbios, report);
  const ResetStatus posted = post_after_gfx9_reset(*services.allocator, *services.time, vbios_->image, atom, facts_.vbios.scratch_base,
                                                   &report->post);
  if (posted != ResetStatus::kOk) [[unlikely]] return reset_failed(posted, report);
  // Step 5: VRAM lost? Mode 1 always; mode 2 by the magic.
  uint8_t after[amd_core::kResetMagicBytes] = {};
  const bool readable = read_gart_magic(after);
  const amd_core::ResetMethod core_method = method == ResetMethod::kMode1 ? amd_core::ResetMethod::kMode1 : amd_core::ResetMethod::kMode2;
  report->vram_lost = !readable || amd_core::vram_lost_after_reset(core_method, magic, ConstByteView(after, amd_core::kResetMagicBytes));
  if (report->vram_lost) ++vram_lost_count_;
  // The GART table is in VRAM: rebuilt and the GTT bound again in every case (a kept table is rewritten with the same entries).
  if (facts_.memory_placed && !rebuild_gart()) [[unlikely]] return reset_failed(ResetStatus::kResumeFailed, report);
  // Step 6: firmware reloaded in reset, then every block again (the MQDs restored, 10.5).
  engine_platform_->set_in_reset(true);
  const bool resumed = bring_up_->resume(&report->bring_up);
  engine_platform_->set_in_reset(false);
  facts_.bring_up = report->bring_up;
  if (!resumed) [[unlikely]] return reset_failed(ResetStatus::kResumeFailed, report);
  facts_.engines_running = true;
  status_ = "running";
  start_video();
  report->status = ResetStatus::kOk;
  return ResetStatus::kOk;
}

}  // namespace hardware::amd_gfx9
