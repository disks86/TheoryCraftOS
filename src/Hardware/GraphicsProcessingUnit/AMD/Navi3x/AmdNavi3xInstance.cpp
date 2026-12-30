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
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSmu.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint16_t kCommand = 0x04, kRevisionDword = 0x08;
constexpr uint32_t kMemoryDecode = 1u << 1, kBusMaster = 1u << 2;

ArrayView<const uint32_t> bases_of(const amd_core::IpEntry& entry) {
  return ArrayView<const uint32_t>(entry.base, entry.base_count);
}

// The bytes of a mapped VRAM window. The region is the kernel's mapping of `length()` bytes at `address()` (IRegisterMapper), valid for as
// long as the instance keeps its MmioRegisterSpace; bytes have no alignment requirement. (The mapping is uncached: correct on x86-64, and
// an integration request for a write-combined mapping covers the other architectures, status file R9.)
ByteView window_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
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
    case StartError::kBringUp: return "bring-up";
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
  // The INFO answers and the kernel rings first (they read the bring-up), then the bring-up: it uses the register window, the VRAM view
  // and the PCI function.
  detach_info();
  detach_engines();
  // The user queues before the bring-up that owns their memory and MES. Every process's manager is gone by now (the render-node files
  // that own them hold the device open), so fini() finds no queue.
  if (userq_) (void)userq_->fini();
  userq_ = UniquePointer<AmdNavi3xUserqDevice>();
  bring_up_ = UniquePointer<AmdNavi3xBringUp>();
  post_ = UniquePointer<AmdNavi3xPost>();
  reset_host_ = UniquePointer<AmdNavi3xResetHost>();
  vbios_ = UniquePointer<AmdNavi3xVbios>();
  vram_cpu_ = ByteView();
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
  vram_cpu_ = aperture_ == &aperture_storage_ ? window_bytes(aperture_storage_.region()) : ByteView();
  return true;
}

void AmdNavi3xInstance::check_reset() {
  // 7.2 step 6, discrete chips only, cold start (the S3 form belongs to the resume path of the bring-up).
  if (facts_.chip->apu) return;
  const amd_core::IpEntry* mp0 = table_->find(amd_core::Ip::kMp0);
  if (!mp0 || mp0->base_count == 0) [[unlikely]] return;
  const Optional<bool> needed = AmdNavi3xNbio::needs_reset_before_init(*core_, mp0->base[0], false, *context_.services.time);
  if (!needed.has_value()) [[unlikely]] return;
  facts_.reset_checked = true;
  facts_.reset_needed = needed.value();
}

void AmdNavi3xInstance::measure_scanout() {
  ScanoutInputs in;
  in.table = table_.get();
  in.chip = facts_.chip;
  in.external_revision = facts_.external_revision;
  in.pci_device = context_.pci_device.device_id;
  in.vram_bytes = facts_.vram_bytes;
  facts_.scanout = measure_scanout_reservation(*registers_, in);
}

bool AmdNavi3xInstance::fetch_vbios() {
  facts_.vbios = VbiosError::kNoImage;
  if (!options_.vbios) return true;
  if (!vbios_) {
    vbios_ = UniquePointer<AmdNavi3xVbios>::make(*context_.services.allocator, *context_.services.allocator);
    if (!vbios_) [[unlikely]] return fail(StartError::kOutOfMemory, "video BIOS");
  }
  VbiosSources sources;
  sources.apu = facts_.chip->apu;
  sources.vram_bytes = vram_cpu_;
  sources.vram_space = aperture_;
  sources.registers = registers_;
  sources.mmio = core_.get();
  sources.table = table_.get();
  sources.pci = context_.services.pci;
  sources.address = context_.pci_device.address;
  sources.services = &context_.services;
  facts_.vbios = vbios_->fetch(sources);
  // Out of memory fails the start like every other allocation; a GPU without a readable image is still driven (header comment).
  if (facts_.vbios == VbiosError::kNoMemory) [[unlikely]] return fail(StartError::kOutOfMemory, "video BIOS");
  if (facts_.vbios != VbiosError::kNone) return true;
  facts_.vbios_source = vbios_->source();
  facts_.vbios_bytes = static_cast<uint32_t>(vbios_->image().size());
  facts_.bios_scratch_base = vbios_->scratch_base();
  facts_.vbios_needs_post = vbios_->needs_post();
  return true;
}

bool AmdNavi3xInstance::make_reset_host() {
  reset_host_ = UniquePointer<AmdNavi3xResetHost>::make(*context_.services.allocator, *core_, *function_, *table_, *context_.services.time,
                                                        facts_.bios_scratch_base);
  if (!reset_host_) [[unlikely]] return fail(StartError::kOutOfMemory, "reset host");
  post_ = UniquePointer<AmdNavi3xPost>::make(*context_.services.allocator, vbios(), *core_, context_.services.pci, context_.pci_device.address,
                                             *reset_host_, *context_.services.time, *context_.services.allocator);
  if (!post_) [[unlikely]] return fail(StartError::kOutOfMemory, "POST");
  return true;
}

bool AmdNavi3xInstance::enable_bus_mastering() {
  return function_ && function_->set_bus_master(true) == amd_core::PciStatus::kOk;
}

const char* AmdNavi3xInstance::bring_up_blocker() {
  // 9.2 step 4: the firmware's frame buffer stays out of the kernel's VRAM. Without a measurement only the option can say how much.
  const ScanoutStatus scanout = facts_.scanout.status;
  if (scanout != ScanoutStatus::kOk && scanout != ScanoutStatus::kNoDisplay && options_.reserved_vram_bytes == 0) {
    return scanout_status_name(scanout);
  }
  if (!options_.vram_view_byte_access) return "VRAM window mapped uncached (no byte access on this architecture)";
  if (vram_cpu_.empty()) return "no CPU view of VRAM";
  if (!context_.services.firmware) return "no firmware source";
  const uint64_t measured = facts_.scanout.stolen.total();
  facts_.reserved_vram = measured > options_.reserved_vram_bytes ? measured : options_.reserved_vram_bytes;
  return nullptr;
}

bool AmdNavi3xInstance::start_bring_up() {
  if (options_.bring_up == BringUpMode::kOff) return true;
  const driver::DriverServices& s = context_.services;
  if (const char* blocked = bring_up_blocker()) {
    if (options_.bring_up == BringUpMode::kRequired) [[unlikely]] return fail(StartError::kBringUp, blocked);
    facts_.bring_up_skipped = blocked;
    return true;
  }
  // AmdgpuCore.md 7.5 rule 5: a GPU the boot firmware did not post is POSTed first. A chip that needs the reset of 7.2 step 6 is POSTed
  // after that reset, inside the bring-up (rule 4).
  if (facts_.vbios_needs_post && !facts_.reset_needed) {
    const bool posted = post_->post_if_needed();
    facts_.post = post_->status();
    if (!posted) [[unlikely]] return fail(StartError::kBringUp, post_status_name(facts_.post));
  }
  bring_up_ = UniquePointer<AmdNavi3xBringUp>::make(*s.allocator, *core_, *registers_, static_cast<IIhBusMaster&>(*this), *s.time,
                                                    *s.allocator);
  if (!bring_up_) [[unlikely]] return fail(StartError::kOutOfMemory, "bring-up");
  BringUpConfig config;
  config.chip = facts_.chip;
  config.table = table_.get();
  config.device_id = context_.pci_device.device_id;
  config.pci_revision = facts_.pci_revision;
  config.vram_mib = static_cast<uint32_t>(facts_.vram_bytes >> 20);
  config.vram_cpu = vram_cpu_;
  config.reserved_bytes = facts_.reserved_vram;
  config.doorbells = doorbells_;
  config.doorbell_bus = facts_.bars.doorbells.base;
  config.firmware = s.firmware;
  config.reset_host = reset_host_.get();
  config.post = post_.get();
  config.bios_scratch0_dword = facts_.bios_scratch_base;
  config.kernel_queues_disabled = !kernel_queues_enabled(options_.queue_mode);
  if (const AmdNavi3xVbios* v = vbios()) config.smc_dpm_info = v->smc_dpm_info();
  if (!bring_up_->init(config)) [[unlikely]] {
    const BringUpError e = bring_up_->error();
    return fail(StartError::kBringUp, bring_up_error_name(e));
  }
  // 7.1 step 11: the late init of the blocks (fault interrupts, clock and power gating) and the reset magic of 15.4.
  if (!bring_up_->late_init()) [[unlikely]] return fail(StartError::kBringUp, "late init");
  return attach_engines() && attach_info();
}

bool AmdNavi3xInstance::attach_engines() {
  detach_engines();
  if (!bring_up_ || !bring_up_->running()) [[unlikely]] return fail(StartError::kBringUp, "kernel rings: not running");
  allocators::IAllocator& allocator = *context_.services.allocator;
  AmdNavi3xGcBlock* gc = bring_up_->gc_block();
  AmdNavi3xIh* ih = bring_up_->ih();
  if (gc == nullptr || ih == nullptr) [[unlikely]] return fail(StartError::kBringUp, "kernel rings: no GC or IH");
  kernel_rings_ = UniquePointer<AmdNavi3xKernelRings>::make(allocator, gc->gc(), allocator, *context_.services.time);
  if (!kernel_rings_) [[unlikely]] return fail(StartError::kOutOfMemory, "kernel rings");
  for (uint32_t i = 0; i < gc->ring_count(); ++i) {
    amd_core::AmdCoreRing* ring = gc->ring(i);
    const GcHostRing* host = gc->host_ring(i);
    if (ring == nullptr || host == nullptr || !kernel_rings_->add_cp_ring(*ring, host->slot)) [[unlikely]] {
      return fail(StartError::kBringUp, "kernel rings: a CP ring refused");
    }
  }
  if (AmdNavi3xSdmaBlock* sdma = bring_up_->sdma_block()) {
    for (uint32_t i = 0; i < sdma->instances(); ++i) {
      amd_core::AmdCoreRing* ring = sdma->ring(i);
      if (ring == nullptr || !kernel_rings_->add_sdma_ring(*ring, i)) [[unlikely]] return fail(StartError::kBringUp, "kernel rings: an SDMA ring refused");
    }
  }
  interrupts_ = UniquePointer<AmdNavi3xInterrupts>::make(allocator, *kernel_rings_, ih->plan().init.retry_cam, gc->gfxhub(), bring_up_->mmhub());
  if (!interrupts_) [[unlikely]] return fail(StartError::kOutOfMemory, "interrupts");
  if (!interrupts_->init()) [[unlikely]] return fail(StartError::kBringUp, "interrupts: router refused");
  if (!attach_recovery()) [[unlikely]] return false;
  if (!attach_cs()) [[unlikely]] return false;
  if (!attach_user_queues()) [[unlikely]] return false;
  attach_line();
  return true;
}

// Step 14: command submission through the kernel queues (17.3), over the kernel rings just built.
bool AmdNavi3xInstance::attach_cs() {
  // 16.5 user queues only: the kernel rings are the kernel's own (no DRM_AMDGPU_CS on them), and the recovery has no CS scheduler.
  if (!kernel_queues_enabled(options_.queue_mode)) return true;
  allocators::IAllocator& allocator = *context_.services.allocator;
  AmdNavi3xGcBlock* gc = bring_up_->gc_block();
  if (gc == nullptr) [[unlikely]] return fail(StartError::kBringUp, "command submission: no GC block");
  CsDeviceConfig config;
  config.gc = facts_.gc;
  const AmdNavi3xFirmwareSet& files = bring_up_->firmware();
  config.f32_firmware = files.loaded() && files.gc().cp == CpArchitecture::kF32;
  const GcStepFacts* steps = gc->step_facts();
  config.total_cus = steps != nullptr ? steps->constants.units.cu_count : 0;
  cs_ = UniquePointer<AmdNavi3xCs>::make(allocator, allocator, *kernel_rings_, gc->gc(), gc->gfxhub(), *context_.services.time,
                                         static_cast<ICsHost&>(*this), config);
  if (!cs_) [[unlikely]] return fail(StartError::kOutOfMemory, "command submission");
  if (!cs_->init()) [[unlikely]] {
    cs_ = UniquePointer<AmdNavi3xCs>();
    return fail(StartError::kBringUp, "command submission: no scheduler");
  }
  recovery_->set_schedulers(cs_.get());
  return true;
}

bool AmdNavi3xInstance::accel_working() {
  return bring_up_ && bring_up_->running() && kernel_rings_ && !(recovery_ && recovery_->lost());
}

// Step 13: the user queues' device side (17.2), built once, its MES set again after every resume.
bool AmdNavi3xInstance::attach_user_queues() {
  if (!user_queues_enabled(options_.queue_mode)) return true;
  AmdNavi3xMesBlock* mes_block = bring_up_->mes_block();
  amd_core::AmdCoreMes* mes = mes_block != nullptr && mes_block->running() ? mes_block->mes() : nullptr;
  if (mes == nullptr) [[unlikely]] return fail(StartError::kBringUp, "user queues: the MES does not run");
  if (!userq_) {
    UserqDeviceConfig config;
    config.va_bits = kVmVaBits;
    userq_ = UniquePointer<AmdNavi3xUserqDevice>::make(*context_.services.allocator, *context_.services.allocator, bring_up_->memory(), mes,
                                                       *context_.services.time, config);
    if (!userq_) [[unlikely]] return fail(StartError::kOutOfMemory, "user queues");
    UserqRegisterDefaults defaults;
    AmdNavi3xGcBlock* gc_block = bring_up_->gc_block();
    if (gc_block == nullptr) [[unlikely]] return fail(StartError::kBringUp, "user queues: no GC block");
    defaults.sdma_ib_cntl = read_sdma_ib_cntl(gc_block->gc());
    if (userq_->init(defaults) != UserqDeviceStatus::kOk) [[unlikely]] {
      userq_ = UniquePointer<AmdNavi3xUserqDevice>();
      return fail(StartError::kBringUp, "user queues: no seq64 area");
    }
  } else {
    userq_->set_mes(mes);
  }
  interrupts_->set_user_queues(userq_.get());
  return true;
}

// Step 12: the recovery over the kernel rings, the blocks' sequencer and the reset host (15.4).
bool AmdNavi3xInstance::attach_recovery() {
  allocators::IAllocator& allocator = *context_.services.allocator;
  amd_core::AmdCoreBringUp* blocks = bring_up_->sequencer();
  if (blocks == nullptr || !reset_host_ || !post_) [[unlikely]] return fail(StartError::kBringUp, "recovery: no sequencer or reset host");
  recovery_config_ = RecoveryDeviceConfig{};
  recovery_config_.chip = facts_.chip;
  recovery_config_.reset_host = reset_host_.get();
  recovery_config_.post = post_.get();
  recovery_config_.vram_lost = &vram_lost_;
  recovery_engines_ = UniquePointer<AmdNavi3xRecoveryEngines>::make(allocator, *bring_up_, *kernel_rings_, *core_, *context_.services.time,
                                                                     recovery_config_);
  if (!recovery_engines_) [[unlikely]] return fail(StartError::kOutOfMemory, "recovery engines");
  if (!recovery_engines_->init()) [[unlikely]] return fail(StartError::kBringUp, "recovery: no IB-test page");
  const AmdNavi3xSmu* smu = bring_up_->smu();
  const bool baco = smu != nullptr && smu->baco_usable();
  const amd_core::ResetMethod method = core_reset_method(choose_reset_method(facts_.mp1, baco, options_.reset_method));
  recovery_ = UniquePointer<AmdNavi3xRecovery>::make(allocator, *kernel_rings_, *recovery_engines_, *blocks, bring_up_->magic(),
                                                     *context_.services.time, method);
  if (!recovery_) [[unlikely]] return fail(StartError::kOutOfMemory, "recovery");
  return true;
}

Optional<RecoveryReport> AmdNavi3xInstance::recover_if_needed() {
  if (!recovery_ || !interrupts_) return {};
  // The user queues' MES traffic waits for the whole recovery: a full reset rebuilds the MES block's AmdCoreMes.
  if (userq_) userq_->pause_mes();
  const Optional<RecoveryReport> report = run_recovery();
  if (userq_) {
    AmdNavi3xMesBlock* mes_block = bring_up_ ? bring_up_->mes_block() : nullptr;
    userq_->resume_mes(mes_block != nullptr && mes_block->running() ? mes_block->mes() : nullptr);
  }
  return report;
}

Optional<RecoveryReport> AmdNavi3xInstance::run_recovery() {
  if (interrupts_->fatal()) {
    const RecoveryReport report = recovery_->recover(amd_core::RecoveryTrigger::kRasFatal);
    interrupts_->clear_fatal();
    return report;
  }
  // A user queue without progress within its job time-out, or one the MES could not remove: the full reset (AmdgpuCore.md 15.2).
  if (userq_) {
    (void)userq_->check_watchdog();
    if (userq_->take_reset_request()) return recovery_->recover(amd_core::RecoveryTrigger::kUserQueueHang);
  }
  return recovery_->check();
}

// The IH raises one message (14.2). On x86-64 an MSI aimed at the boot core; elsewhere (or with no line, no MSI capability) the owner polls.
void AmdNavi3xInstance::attach_line() {
#if defined(__x86_64__)
  driver::IInterruptLines* lines = context_.services.interrupts;
  AmdNavi3xIh* ih = bring_up_ ? bring_up_->ih() : nullptr;
  if (lines == nullptr || context_.services.pci == nullptr || ih == nullptr || !interrupts_) return;
  const uint64_t destination = kernel::core_hardware_id(0);
  if (destination > 0xFF) return;   // not an 8-bit destination: no message form for it
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value() || message.value().vector > 0xFF) return;
  msi_ = UniquePointer<PciMsi>::make(*context_.services.allocator, *context_.services.pci);
  if (!msi_) [[unlikely]] return;
  if (!msi_->enable(context_.pci_device.address, 0xFEE00000ull | (destination << 12), static_cast<uint16_t>(message.value().vector))) {
    msi_ = UniquePointer<PciMsi>();
    return;
  }
  if (!interrupts_->attach(*ih, *lines, message.value().number)) {
    msi_->disable();
    msi_ = UniquePointer<PciMsi>();
  }
#endif
}

void AmdNavi3xInstance::detach_engines() {
  // The line first (no work thread runs the router afterwards), then the message off, then the timelines (unfinished jobs fail). The
  // user queues keep their device side but lose the MES (it goes with the MES block's suspend).
  if (interrupts_) interrupts_->set_user_queues(nullptr);
  if (userq_) userq_->set_mes(nullptr);
  if (interrupts_) interrupts_->detach();
#if defined(__x86_64__)
  if (msi_) msi_->disable();
  msi_ = UniquePointer<PciMsi>();
#endif
  // The schedulers before the rings they emit to: their jobs still queued or in flight finish (ENODEV through the store, or the rings'
  // forced completion).
  if (recovery_) recovery_->set_schedulers(nullptr);
  cs_ = UniquePointer<AmdNavi3xCs>();
  recovery_ = UniquePointer<AmdNavi3xRecovery>();
  recovery_engines_ = UniquePointer<AmdNavi3xRecoveryEngines>();
  interrupts_ = UniquePointer<AmdNavi3xInterrupts>();
  kernel_rings_ = UniquePointer<AmdNavi3xKernelRings>();
}

uint32_t AmdNavi3xInstance::service_interrupts() {
  AmdNavi3xIh* ih = bring_up_ ? bring_up_->ih() : nullptr;
  if (!interrupts_ || ih == nullptr) return 0;
  const uint32_t handled = interrupts_->poll(*ih);
  // The CS schedulers retire what the interrupts signalled and emit what can run, before and after a recovery.
  if (cs_) cs_->run();
  if (Optional<RecoveryReport> report = recover_if_needed()) {
    last_recovery_ = report;
    if (cs_) cs_->run();
  }
  return handled;
}

void AmdNavi3xInstance::detach_info() {
  info_.detach();
  info_host_ = UniquePointer<AmdNavi3xInfoHost>();
}

bool AmdNavi3xInstance::attach_info() {
  detach_info();
  if (!bring_up_ || !bring_up_->running()) [[unlikely]] return fail(StartError::kBringUp, "device information: not running");
  AmdNavi3xGcBlock* gc_block = bring_up_->gc_block();
  const AmdNavi3xMesBlock* mes = bring_up_->mes_block();
  InfoFactsInputs in;
  in.chip = facts_.chip;
  in.table = table_.get();
  in.discovery_binary = binary_ ? binary_->view() : ConstByteView();
  in.device_id = context_.pci_device.device_id;
  in.pci_revision = facts_.pci_revision;
  in.silicon_revision = facts_.silicon_revision;
  in.gc = gc_block ? gc_block->step_facts() : nullptr;
  const AmdNavi3xFirmwareSet& files = bring_up_->firmware();
  in.firmware.gc = files.loaded() ? &files.gc() : nullptr;
  in.firmware.sos = files.psp_container();
  in.firmware.ta = files.ta();
  in.firmware.sos_version = bring_up_->psp() ? bring_up_->psp()->report().sos_version : 0;
  in.firmware.mes_word = mes ? mes->version_word() : 0;
  in.firmware.mes_kiq_word = mes ? mes->kiq_version_word() : 0;
  in.mes_running = mes && mes->running();
  in.smu = bring_up_->smu();
  in.vbios = vbios();
  // BIOS_SCRATCH_4 (AtomBios.md 5.1) picks the vram_info module.
  in.bios_scratch4 = facts_.bios_scratch_base ? core_->read(facts_.bios_scratch_base + 4) : 0;
  in.passthrough = options_.passthrough;
  InfoDeviceFacts info_facts;
  const InfoFactsError e = build_info_facts(in, &info_facts);
  if (e != InfoFactsError::kNone) [[unlikely]] return fail(StartError::kBringUp, info_facts_error_name(e));
  InfoHostConfig host;
  if (const amd_core::IpEntry* smuio = table_->find(amd_core::Ip::kSmuio); smuio && smuio->base_count > 1) host.smuio_segment1 = smuio->base[1];
  host.real_vram = facts_.vram_bytes;
  host.visible_vram = facts_.window.visible_bytes;
  host.vram_lost = &vram_lost_;
  host.queue_mode = options_.queue_mode;
  info_host_ = UniquePointer<AmdNavi3xInfoHost>::make(*context_.services.allocator, *bring_up_, *registers_, host);
  if (!info_host_) [[unlikely]] return fail(StartError::kOutOfMemory, "device information");
  if (!info_.attach(info_facts, *info_host_)) [[unlikely]] return fail(StartError::kBringUp, "device information: attach");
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
  if (!fetch_vbios() || !make_reset_host()) [[unlikely]] return false;
  check_reset();
  measure_scanout();
  if (!start_bring_up()) [[unlikely]] return false;
  started_ = true;
  status_.clear();
  (void)status_.append("identified ");
  (void)status_.append(facts_.chip->name);
  if (bring_up_) {
    (void)status_.append(" (memory, interrupts, firmware, GC, SDMA, MES and kernel rings up; no display, H1)");
  } else if (facts_.bring_up_skipped != nullptr) {
    (void)status_.append(" (probe only: bring-up not safe here: ");
    (void)status_.append(facts_.bring_up_skipped);
    (void)status_.append(")");
  } else {
    (void)status_.append(" (probe only: bring-up off)");
  }
  if (facts_.reset_needed) (void)status_.append(" [PSP bootloader already ran: reset needed before init]");
  return true;
}

void AmdNavi3xInstance::stop() {
  if (!started_) return;
  release();
  (void)status_.assign("stopped");
}

bool AmdNavi3xInstance::suspend() {
  if (!started_) return true;
  // The INFO answers and the kernel rings stop first; the blocks (7.1 in reverse: PSP, IH, GMC, COMMON), then the configuration space.
  detach_info();
  detach_engines();
  if (bring_up_ && !bring_up_->suspend()) [[unlikely]] return false;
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
  // 15.4: the GART table's magic (recorded at late init) gone before the blocks resume means VRAM was lost: VRAM_LOST_COUNTER.
  const bool lost = bring_up_ && bring_up_->reset_magic_recorded() && !bring_up_->reset_magic_intact();
  if (bring_up_ && !bring_up_->resume()) [[unlikely]] {
    (void)fail(StartError::kBringUp, "resume");
    return false;
  }
  if (bring_up_) {
    vram_lost_ += lost;
    if (!attach_engines() || !attach_info()) [[unlikely]] return false;
  }
  return true;
}

}  // namespace hardware::amd_navi3x
