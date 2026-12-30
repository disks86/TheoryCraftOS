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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_navi4x {
namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint16_t kRevisionDword = 0x08;   // class code and revision; the revision is the low byte
constexpr uint16_t kBarDword0 = 0x10;

const char* error_text(StartError error) {
  switch (error) {
    case StartError::kNone: return "running";
    case StartError::kServices: return "missing services";
    case StartError::kNotAmd: return "not an AMD device";
    case StartError::kGone: return "device gone";
    case StartError::kDecode: return "memory decoding stays off";
    case StartError::kNoRegisterBar: return "no register BAR";
    case StartError::kRegisterBarSize: return "register BAR too small";
    case StartError::kMapRegisters: return "cannot map the registers";
    case StartError::kNoDoorbellBar: return "no doorbell BAR";
    case StartError::kMapDoorbells: return "cannot map the doorbells";
    case StartError::kNoFrameBufferBar: return "no frame-buffer BAR";
    case StartError::kMapAperture: return "cannot map the frame-buffer BAR";
    case StartError::kOutOfMemory: return "out of memory";
    case StartError::kAllOnes: return "registers read all ones";
    case StartError::kDiscovery: return "no IP discovery table";
    case StartError::kNoGc: return "no graphics core in discovery";
    case StartError::kNotNavi4x: return "not GC 12.0.x";
    case StartError::kMissingBlock: return "no bases for block";
    case StartError::kVramNotReady: return "video memory not ready";
    case StartError::kNoFirmware: return "no firmware";
    case StartError::kBringup: return "bring-up failed";
    case StartError::kNoVbios: return "no video BIOS";
    case StartError::kReset: return "reset failed";
  }
  return "failed";
}

IpVersion version_of(const amd_core::DiscoveryTable& table, amd_core::Ip ip) {
  const amd_core::IpEntry* entry = table.find(ip, 0);
  return entry ? entry->version : IpVersion{};
}

uint32_t instances_of(const amd_core::DiscoveryTable& table, amd_core::Ip ip) {
  return table.instance_count(amd_core::kIpHardwareId[static_cast<uint32_t>(ip)]);
}

}  // namespace

uint64_t pci_bar_bytes(const IPciBus& bus, PciAddress address, uint8_t bar) {
  if (bar > 5) [[unlikely]] return 0;
  const uint16_t offset = static_cast<uint16_t>(kBarDword0 + 4 * bar);
  const uint32_t low = bus.read32(address, offset);
  if (low == kAllOnes || (low & 1u) != 0) [[unlikely]] return 0;   // gone, or an I/O BAR
  const bool wide = ((low >> 1) & 3u) == 2u;
  if (wide && bar == 5) [[unlikely]] return 0;                      // a 64-bit BAR needs the next dword
  const uint32_t command = bus.read32(address, amd_core::pcicfg::kCommand);
  if (command == kAllOnes) [[unlikely]] return 0;
  // The status half is written as zero: its bits are write-one-to-clear and stay as they are.
  const uint32_t control = command & 0xFFFFu;
  const bool decoding = (control & amd_core::pcicfg::kCommandMemory) != 0;
  if (decoding) bus.write32(address, amd_core::pcicfg::kCommand, control & ~amd_core::pcicfg::kCommandMemory);
  bus.write32(address, offset, kAllOnes);
  const uint32_t mask_low = bus.read32(address, offset) & ~0xFu;
  bus.write32(address, offset, low);
  uint32_t mask_high = kAllOnes;
  if (wide) {
    const uint32_t high = bus.read32(address, static_cast<uint16_t>(offset + 4));
    bus.write32(address, static_cast<uint16_t>(offset + 4), kAllOnes);
    mask_high = bus.read32(address, static_cast<uint16_t>(offset + 4));
    bus.write32(address, static_cast<uint16_t>(offset + 4), high);
  }
  if (decoding) bus.write32(address, amd_core::pcicfg::kCommand, control);
  const uint64_t mask = uint64_t{mask_high} << 32 | mask_low;
  if (mask_low == 0 && (!wide || mask_high == 0)) [[unlikely]] return 0;   // unimplemented
  const uint64_t bytes = ~mask + 1;
  if (bytes == 0 || (bytes & (bytes - 1)) != 0) [[unlikely]] return 0;    // not a size a BAR can have
  return bytes;
}

AmdNavi4xDevice::AmdNavi4xDevice(const driver::DriverBindContext& context, VideoClientFactory video)
    : context_(context), pcie_config_(context_.services.pci, context_.pci_device.address), video_factory_(video) {
  (void)name_.assign("AMD Navi 4x GPU");
  (void)status_.assign("not started");
}

void AmdNavi4xDevice::release() {
  // The engines first (they use the register, doorbell and aperture windows), with the interrupt line detached inside their stop().
  close_graphics();   // before the ring and the GART it runs on go
  if (engines_) {
    facts_.gpu_resets = engines_->gpu_resets();   // the ring recoveries of these engines stay counted
    engines_->stop();
  }
  detach_interrupt();
  engines_ = UniquePointer<AmdNavi4xEngines>();
  vbios_ = UniquePointer<AmdNavi4xVbios>();
  if (master_switched_on_ && context_.services.pci) {
    amd_core::AmdCorePciFunction function(*context_.services.pci, context_.pci_device.address);
    (void)function.set_bus_master(false);
  }
  master_switched_on_ = false;
  mmio_ = UniquePointer<AmdNavi4xMmio>();
  binary_ = UniquePointer<ByteBuffer>();
  table_ = UniquePointer<amd_core::DiscoveryTable>();
  core_ = UniquePointer<amd_core::AmdCoreMmio>();
  registers_ = doorbells_ = aperture_ = nullptr;
  if (decode_switched_on_ && context_.services.pci) {
    amd_core::AmdCorePciFunction function(*context_.services.pci, context_.pci_device.address);
    (void)function.set_memory_decode(false);   // as the firmware left it; a gone device cannot be told anything
  }
  decode_switched_on_ = false;
  started_ = false;
}

bool AmdNavi4xDevice::fail(StartError error, const char* detail) {
  release();
  error_ = error;
  status_.clear();
  (void)status_.append(error_text(error));
  if (detail != nullptr) {
    (void)status_.append(": ");
    (void)status_.append(detail);
  }
  return false;
}

bool AmdNavi4xDevice::start() {
  kernel::ScopedMutex guard(lifecycle_);
  if (started_) return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail(StartError::kServices);
  const PciDeviceInfo& pci = context_.pci_device;
  if (pci.vendor_id != amd_core::kAmdVendorId) [[unlikely]] return fail(StartError::kNotAmd);
  const uint32_t vram_lost = facts_.vram_lost;   // the counters outlive a stop and a new start (user space compares them)
  const uint32_t gpu_resets = facts_.gpu_resets;
  facts_ = DeviceFacts();
  facts_.vram_lost = vram_lost;
  facts_.gpu_resets = gpu_resets;
  error_ = StartError::kNone;

  amd_core::AmdCorePciFunction function(*services.pci, pci.address);
  if (!function.present()) [[unlikely]] return fail(StartError::kGone);
  facts_.pci_revision = static_cast<uint8_t>(services.pci->read32(pci.address, kRevisionDword) & 0xFFu);
  if ((services.pci->read32(pci.address, amd_core::pcicfg::kCommand) & amd_core::pcicfg::kCommandMemory) == 0) {
    if (function.set_memory_decode(true) != amd_core::PciStatus::kOk) [[unlikely]] return fail(StartError::kDecode);
    decode_switched_on_ = true;
  }
  if (!map_bars()) [[unlikely]] return false;

  core_ = UniquePointer<amd_core::AmdCoreMmio>::make(*services.allocator, *registers_, *services.time);
  if (!core_) [[unlikely]] return fail(StartError::kOutOfMemory);
  // A function that fell off the bus answers all ones everywhere: the two fixed registers read before discovery decide it.
  if (core_->read(amd_core::fixed_reg::kRccConfigMemsize) == kAllOnes && core_->read(amd_core::fixed_reg::kMp0SmnC2pmsg33) == kAllOnes)
      [[unlikely]] {
    return fail(StartError::kAllOnes);
  }
  if (!identify()) [[unlikely]] return false;
  if (!read_facts()) [[unlikely]] return false;

  name_.clear();
  if (!name_.append("AMD ") || !name_.append(facts_.product) || !name_.append(" (") || !name_.append(chip_name(facts_.chip)) ||
      !name_.append(")")) [[unlikely]] {
    (void)name_.assign(chip_name(facts_.chip));
  }
  if (amd_core::sriov_is_vf(facts_.virtualization)) {
    // 15.9: the VF bring-up (REQ_GPU_INIT_ACCESS through the mailbox, the host's init data, the RLCG register path, the PSP ring on
    // C2PMSG_101..103, the VF forms of SDMA, MES, GFX and SMU) is not implemented. Programming the blocks as a physical function would write
    // registers the host owns, so the function is identified only and its engines are left to the host.
    (void)status_.assign("identified (SR-IOV virtual function: engines not started)");
    started_ = true;
    return true;
  }
  if (!context_.services.firmware) {
    // An image without a file system (AArch64, RISC-V today) can never load the firmware: the GPU stays an identification probe, and a
    // chip that needs the 7.1 reset is left as it is (a reset without a bring-up after it gains nothing). A source that exists but lacks
    // a file fails start() below, so the pool offers the device again once the files are there.
    (void)status_.assign(facts_.reset_needed ? "identified (security OS alive: reset needed before bring-up)"
                                             : "identified (no firmware source: engines not started)");
    started_ = true;
    return true;
  }
  // Section 18 step 2: the video BIOS, then the reset 7.1 asks for.
  if (!read_vbios()) [[unlikely]] return false;
  if (facts_.reset_needed && !reset_chip()) [[unlikely]] return false;
  if (!bring_up()) [[unlikely]] return false;
  started_ = true;
  return true;
}

bool AmdNavi4xDevice::enable_bus_mastering() {
  if (!context_.services.pci) [[unlikely]] return false;
  amd_core::AmdCorePciFunction function(*context_.services.pci, context_.pci_device.address);
  if (function.bus_master()) return true;
  if (function.set_bus_master(true) != amd_core::PciStatus::kOk) [[unlikely]] return false;
  master_switched_on_ = true;
  return true;
}

bool AmdNavi4xDevice::read_vbios() {
  const driver::DriverServices& services = context_.services;
  vbios_ = UniquePointer<AmdNavi4xVbios>::make(*services.allocator, *services.allocator);
  if (!vbios_) [[unlikely]] return fail(StartError::kOutOfMemory);
  VbiosSourceInputs in;
  in.mmio = mmio_.get();
  in.aperture = aperture_;
  in.services = &context_.services;
  in.function = context_.pci_device.address;
  in.smuio = facts_.smuio;
  in.nbio = facts_.nbio;
  AmdNavi4xVbiosSources sources(in);
  // AtomBios.md 7.4 rule 7: a valid RCC_CONFIG_MEMSIZE (read_facts() refused anything else) says the card was posted, so its video
  // memory holds the VBIOS copy.
  const bool posted = !amd_atom::needs_post_memsize(static_cast<uint32_t>(facts_.vram_bytes >> 20));
  const VbiosStatus status = vbios_->read(sources, posted);
  if (status != VbiosStatus::kOk) [[unlikely]] {
    return fail(status == VbiosStatus::kOutOfMemory ? StartError::kOutOfMemory : StartError::kNoVbios, vbios_status_name(status));
  }
  return true;
}

// 7.1 / 15.4 / AmdgpuCore.md 15.3: the mode-1 reset, then ASIC_Init from the video BIOS (7.6 v2.1, memflag 0), then the identification
// facts that the reset can change read again.
bool AmdNavi4xDevice::reset_chip() {
  const driver::DriverServices& services = context_.services;
  if (!vbios_ || !vbios_->valid()) [[unlikely]] return fail(StartError::kNoVbios, vbios_status_name(VbiosStatus::kNotRead));
  AmdNavi4xAtomHost host(*mmio_, *services.pci, context_.pci_device.address);
  AmdNavi4xMode1 mode1(*mmio_, *core_, *services.pci, context_.pci_device.address, host);
  Mode1Inputs in;
  in.mp0 = facts_.mp0;
  in.mp1 = facts_.mp1;
  in.vram_bytes = facts_.vram_bytes;
  in.scratch_base = vbios_->scratch_base();
  const Mode1Step step = mode1.run(in);
  if (step != Mode1Step::kNone) [[unlikely]] return fail(StartError::kReset, mode1_step_name(step));
  ++facts_.resets;
  const VbiosStatus posted = vbios_->post_after_reset(host, *services.time);
  if (posted != VbiosStatus::kOk) [[unlikely]] return fail(StartError::kReset, vbios_status_name(posted));
  // The reset stops the security OS (7.1): one still alive means the reset did not happen.
  facts_.sos_alive = sos_alive(*mmio_);
  if (facts_.sos_alive) [[unlikely]] return fail(StartError::kReset, "security OS still alive after reset");
  const uint32_t mib = vram_mib(*mmio_);
  if (mib == 0 || mib == kAllOnes) [[unlikely]] return fail(StartError::kVramNotReady);
  facts_.vram_bytes = uint64_t{mib} << 20;
  facts_.reset_needed = false;
  return true;
}

bool AmdNavi4xDevice::bring_up() {
  const driver::DriverServices& services = context_.services;
  engines_ = UniquePointer<AmdNavi4xEngines>::make(*services.allocator, *mmio_, *core_, *doorbells_, *aperture_, *services.allocator,
                                                   static_cast<IIhBusMaster&>(*this));
  if (!engines_) [[unlikely]] return fail(StartError::kOutOfMemory);
  // H6b: the upper video interface, made once; without memory for it the GPU runs without video_codec().
  if (video_factory_ != nullptr && !video_client_ && services.time != nullptr) {
    VideoCodecFacts video;
    video.has_gpu = true;
    video.gpu = context_.pci_device.address;
    video.vram_bytes = facts_.vram_bytes;
    video_client_ = video_factory_(*services.allocator, *services.time, video);
  }
  if (video_client_) engines_->set_video_client(video_client_.get());
  EngineInputs inputs;
  inputs.video_mapper = services.registers;
  inputs.aperture_physical = facts_.aperture_physical;
  inputs.firmware = facts_.firmware;
  inputs.gc = facts_.gc;
  inputs.mp0 = facts_.mp0;
  inputs.lsdma = facts_.lsdma;
  inputs.pci_revision = facts_.pci_revision;
  inputs.silicon_revision = facts_.silicon_revision;
  inputs.vram_bytes = facts_.vram_bytes;
  inputs.doorbell_bus = facts_.doorbell_bus;
  inputs.doorbell_bar_bytes = facts_.doorbell_bar_bytes;
  inputs.gc_info = facts_.gc_info;
  inputs.table = table_.get();
  inputs.gpu_resets = facts_.gpu_resets;
  inputs.pcie = &pcie_config_;
  {
    // 18 step 15: the VCN instances the harvest table turns off (every one when VCN and JPEG are both harvested).
    amd_core::PciIdentity identity;
    identity.vendor = amd_core::kAmdVendorId;
    identity.device = context_.pci_device.device_id;
    identity.revision = facts_.pci_revision;
    const amd_core::HarvestState harvest = amd_core::discovery_harvest(*table_, identity);
    inputs.vcn_harvest = harvest.vcn_jpeg_disabled ? uint16_t{0xFFFF} : harvest.vcn;
  }
  // What the video BIOS says about the board (read again: a reset may have posted another image): the BIOS scratch base the BACO exit
  // clears, the boot clocks of the DPM-off clocks, and the memory ECC that decides the RAS coverage.
  EngineConfig config = engine_config_;
  board_ = VbiosBoardFacts();
  if (vbios_ && vbios_->valid()) {
    const uint32_t scratch4 = mmio_->read_word(vbios_->scratch_base() + 4);
    board_ = read_vbios_board_facts(vbios_->image(), scratch4);
    inputs.bios_scratch0 = vbios_->scratch_base();
  }
  inputs.ras_ta.dynamic_boot_config = board_.dynamic_boot_config;
  inputs.ras_ta.default_ecc_enabled = board_.memory_ecc_default_on;
  inputs.ras_ta.vram_type = board_.gddr6 ? static_cast<uint8_t>(amd_core::uapi::drm::kAmdgpuVramTypeGddr6) : 0;
  static_assert(kVbiosBootClocks == kDpmClocks, "the board facts give one boot clock per DPM clock");
  for (uint32_t i = 0; i < kDpmClocks; ++i) inputs.boot_mhz[i] = board_.boot_mhz[i];
  // 15.8: the blocks RAS covers come from the PSP or the video BIOS flags. Memory ECC (umc_info) covers UMC and DF, so the UMC counters
  // and the ATHUB fatal-error event follow it; a board without ECC memory has neither (status file: the block mapping is amdgpu's).
  config.ras = engine_config_.ras && board_.memory_ecc_capable;
  config.ras_df = config.ras;
  // FirmwarePspSmu 8.12: the PSP's runtime database at video memory size - 1 MiB decides SCPM (the PSP then delivers the power-play
  // table) and, with GDDR6 memory and a training area in the discovery table, the memory training of the PSP load (8.11).
  training_ = MemoryTrainingPlan();
  if (config.load == FirmwareLoad::kPsp) {
    AmdNavi4xVramAccess vram(*core_, aperture_, facts_.vram_bytes);
    MemoryTrainingFacts training;
    training.mp0 = facts_.mp0;
    training.vram_bytes = facts_.vram_bytes;
    training.gddr6 = board_.gddr6;
    training.table = table_.get();
    if (!plan_memory_training(vram, *services.allocator, training, &training_)) [[unlikely]] return fail(StartError::kOutOfMemory);
    config.scpm = engine_config_.scpm || training_.database.decision.scpm_enabled;
    inputs.memory_training = training_.run();
    inputs.training_area = training_.area;
  }
  const EngineStep step = engines_->start(inputs, *services.firmware, config, &report_);
  if (step != EngineStep::kNone) [[unlikely]] {
    if (step == EngineStep::kNoFirmware) {
      return fail(StartError::kNoFirmware, report_.name.empty() ? "unnamed image" : report_.name.c_str());
    }
    if (step == EngineStep::kOutOfMemory) return fail(StartError::kOutOfMemory);
    return fail(StartError::kBringup, engine_step_name(step));
  }
  attach_interrupt();
  open_graphics();
  (void)status_.assign(line_attached_ ? "running" : "running (interrupts polled)");
  return true;
}

void AmdNavi4xDevice::open_graphics() {
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
  close_graphics();
  const driver::DriverServices& services = context_.services;
  AmdNavi4xCpRing* ring = engines_ && engines_->running() ? engines_->gfx_ring() : nullptr;
  if (!ring || !services.allocator || !services.time) [[unlikely]] {
    graphics_status_ = GdDeviceStatus::kNoTarget;
    return;
  }
  gd_queue_ = UniquePointer<AmdNavi4xGdRingQueue>::make(*services.allocator, *services.allocator, engines_->memory().gart(), *ring,
                                                        *services.time);
  if (!gd_queue_) [[unlikely]] {
    graphics_status_ = GdDeviceStatus::kNoMemory;
    return;
  }
  // 7.6: the engines and render backends the graphics bring-up read (the harvested ones left out of the backend mask).
  GdDeviceConfig config;
  config.gc_major = facts_.gc.major;
  config.gc_minor = facts_.gc.minor;
  config.gc_revision = facts_.gc.revision;
  config.shader_engines = facts_.gc_info.num_se;
  config.rb_mask = engines_->topology().rb_mask;
  config.name = facts_.product;
  graphics_ = UniquePointer<AmdNavi4xGraphicsDevice>::make(*services.allocator, *services.allocator, *gd_queue_, config);
  graphics_status_ = graphics_ ? graphics_->initialize() : GdDeviceStatus::kNoMemory;
  if (graphics_status_ != GdDeviceStatus::kOk) [[unlikely]] close_graphics();
#endif
}

void AmdNavi4xDevice::close_graphics() {
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
  graphics_ = UniquePointer<AmdNavi4xGraphicsDevice>();
  gd_queue_ = UniquePointer<AmdNavi4xGdRingQueue>();
#endif
}

#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
graphics::IGraphicsDevice* AmdNavi4xDevice::graphics_device() {
  kernel::ScopedMutex guard(lifecycle_);
  return graphics_ && engines_ && engines_->running() ? graphics_.get() : nullptr;
}
#endif

// 14.2: the IH raises one message. On x86-64 an MSI aimed at the boot core (PciMsi, the 0xFEE00000 | id << 12 address form); elsewhere the
// message address depends on the interrupt controller, which the shared layer does not describe yet, so the IH is polled (status file).
void AmdNavi4xDevice::attach_interrupt() {
#if defined(__x86_64__)
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci || !engines_) return;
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
  if (!engines_->attach_interrupts(*lines, message.value().number)) {
    msi_->disable();
    msi_ = UniquePointer<PciMsi>();
    return;
  }
  line_ = message.value().number;
  line_attached_ = true;
#endif
}

void AmdNavi4xDevice::detach_interrupt() {
  // The engines detach the line in their stop(); the message is switched off after it.
#if defined(__x86_64__)
  if (msi_) msi_->disable();
  msi_ = UniquePointer<PciMsi>();
#endif
  line_attached_ = false;
  line_ = 0;
}

bool AmdNavi4xDevice::map_bars() {
  const driver::DriverServices& services = context_.services;
  const IPciBus& bus = *services.pci;
  const PciAddress address = context_.pci_device.address;

  const uint64_t register_base = bus.memory_bar(address, kRegisterBar);
  if (register_base == 0) [[unlikely]] return fail(StartError::kNoRegisterBar);
  const uint64_t register_bytes = pci_bar_bytes(bus, address, kRegisterBar);
  if (register_bytes < kRegisterWindowMinBytes) [[unlikely]] return fail(StartError::kRegisterBarSize);
  facts_.register_window = register_bytes < kRegisterWindowMaxBytes ? register_bytes : kRegisterWindowMaxBytes;
  registers_ = driver::driver_register_space(services, register_base, facts_.register_window, register_storage_);
  if (!registers_) [[unlikely]] return fail(StartError::kMapRegisters);

  facts_.doorbell_bus = bus.memory_bar(address, kDoorbellBar);
  if (facts_.doorbell_bus == 0) [[unlikely]] return fail(StartError::kNoDoorbellBar);
  facts_.doorbell_bar_bytes = pci_bar_bytes(bus, address, kDoorbellBar);
  if (facts_.doorbell_bar_bytes < kKernelDoorbellBytes) [[unlikely]] return fail(StartError::kNoDoorbellBar);
  doorbells_ = driver::driver_register_space(services, facts_.doorbell_bus, kKernelDoorbellBytes, doorbell_storage_);
  if (!doorbells_) [[unlikely]] return fail(StartError::kMapDoorbells);

  const uint64_t aperture_base = bus.memory_bar(address, kFrameBufferBar);
  if (aperture_base == 0) [[unlikely]] return fail(StartError::kNoFrameBufferBar);
  // The Resizable BAR control gives the current size without touching the BAR; the sizing probe only where there is none.
  amd_core::AmdCorePciFunction function(bus, address);
  const Optional<uint64_t> resized = function.rebar_size();
  facts_.aperture_physical = aperture_base;
  facts_.aperture_bytes = resized.has_value() ? resized.value() : pci_bar_bytes(bus, address, kFrameBufferBar);
  if (facts_.aperture_bytes == 0) [[unlikely]] return fail(StartError::kNoFrameBufferBar);
  facts_.aperture_mapped = facts_.aperture_bytes < kApertureMapMaxBytes ? facts_.aperture_bytes : kApertureMapMaxBytes;
  aperture_ = driver::driver_register_space(services, aperture_base, facts_.aperture_mapped, aperture_storage_);
  if (!aperture_) [[unlikely]] return fail(StartError::kMapAperture);
  return true;
}

bool AmdNavi4xDevice::identify() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  table_ = UniquePointer<amd_core::DiscoveryTable>::make(*services.allocator);
  binary_ = UniquePointer<ByteBuffer>::make(*services.allocator, *services.allocator);
  if (!table_ || !binary_) [[unlikely]] return fail(StartError::kOutOfMemory);

  amd_core::DiscoveryLoadInputs inputs;
  inputs.identity.vendor = pci.vendor_id;
  inputs.identity.device = pci.device_id;
  inputs.identity.revision = facts_.pci_revision;
  inputs.identity.class_code = pci.class_code;
  inputs.identity.subclass = pci.subclass;
  inputs.chip = amd_core::match_pci(inputs.identity).chip;
  inputs.firmware = services.firmware;
  inputs.locate.aperture = aperture_;
  const amd_core::DiscoveryLoadResult loaded = amd_core::load_discovery(*core_, inputs, *binary_, *table_);
  if (loaded.error == amd_core::DiscoveryLoadError::kOutOfMemory) [[unlikely]] return fail(StartError::kOutOfMemory);
  if (loaded.error != amd_core::DiscoveryLoadError::kNone || !table_->valid) [[unlikely]] {
    const char* detail = loaded.error == amd_core::DiscoveryLoadError::kParse ? amd_core::discovery_error_name(loaded.parse) : nullptr;
    if (loaded.error == amd_core::DiscoveryLoadError::kLocate) {
      detail = loaded.locate == amd_core::LocateError::kPspNotReady ? "PSP boot not done"
               : loaded.locate == amd_core::LocateError::kNotReady  ? "memory not ready"
                                                                    : "not found";
    }
    return fail(StartError::kDiscovery, detail);
  }

  const amd_core::IpEntry* gc = table_->find(amd_core::Ip::kGc, 0);
  if (!gc) [[unlikely]] return fail(StartError::kNoGc);
  const Optional<Chip> chip = chip_for_gc(gc->version);
  if (!chip.has_value()) [[unlikely]] {
    FixedString<16> version;
    (void)version.append_uint(gc->version.major);
    (void)version.push_back('.');
    (void)version.append_uint(gc->version.minor);
    (void)version.push_back('.');
    (void)version.append_uint(gc->version.revision);
    return fail(StartError::kNotNavi4x, version.c_str());
  }
  facts_.chip = chip.value();

  SegmentBases bases;
  reg::Block missing = reg::Block::kGc;
  if (!bases_from_discovery(*table_, &bases, &missing)) [[unlikely]] {
    return fail(StartError::kMissingBlock, reg::kBlockNames[static_cast<uint32_t>(missing)]);
  }
  mmio_ = UniquePointer<AmdNavi4xMmio>::make(*services.allocator, *registers_, *services.time, bases);
  if (!mmio_) [[unlikely]] return fail(StartError::kOutOfMemory);
  return true;
}

bool AmdNavi4xDevice::read_facts() {
  const amd_core::DiscoveryTable& table = *table_;
  AmdNavi4xMmio& m = *mmio_;
  facts_.gc = version_of(table, amd_core::Ip::kGc);
  facts_.sdma = version_of(table, amd_core::Ip::kSdma0);
  facts_.mp0 = version_of(table, amd_core::Ip::kMp0);
  facts_.mp1 = version_of(table, amd_core::Ip::kMp1);
  facts_.vcn = version_of(table, amd_core::Ip::kVcn);
  facts_.dcn = version_of(table, amd_core::Ip::kDce);
  facts_.nbio = version_of(table, amd_core::Ip::kNbio);
  facts_.osssys = version_of(table, amd_core::Ip::kOsssys);
  facts_.hdp = version_of(table, amd_core::Ip::kHdp);
  facts_.mmhub = version_of(table, amd_core::Ip::kMmhub);
  facts_.smuio = version_of(table, amd_core::Ip::kSmuio);
  facts_.lsdma = version_of(table, amd_core::Ip::kLsdma);
  facts_.sdma_engines = instances_of(table, amd_core::Ip::kSdma0) + instances_of(table, amd_core::Ip::kSdma1);
  facts_.vcn_instances = instances_of(table, amd_core::Ip::kVcn);
  facts_.gc_info = table.gc;

  const uint32_t mib = vram_mib(m);
  if (mib == 0 || mib == kAllOnes) [[unlikely]] return fail(StartError::kVramNotReady);
  facts_.vram_bytes = uint64_t{mib} << 20;
  const uint32_t strap = m.read(reg::kRccStrap0RccDev0Epf0Strap0);
  if (strap == kAllOnes) [[unlikely]] return fail(StartError::kAllOnes);
  facts_.silicon_revision = silicon_revision_from_strap(strap);
  facts_.external_revision = external_revision(facts_.chip, facts_.silicon_revision);
  facts_.product = product_name(context_.pci_device.device_id, facts_.pci_revision);
  // 15.9: a virtual function. The shared layer does not say whether a hypervisor is present, so a passed-through function reads as bare
  // metal (status file); that changes nothing here, since 15.9's differences are those of a VF.
  facts_.virtualization = virtualization_caps(m, false);
  // 7.1: every Navi 4x is a discrete card, so a live security OS means a reset before bring-up. A VF never resets the chip: the host
  // owns the PSP and the SMU, and its security OS is always alive.
  facts_.sos_alive = sos_alive(m);
  facts_.reset_needed = facts_.sos_alive && !amd_core::sriov_is_vf(facts_.virtualization);

  FirmwareTarget& target = facts_.firmware;
  target.chip = facts_.chip;
  target.sdma = facts_.sdma;
  target.mp0 = facts_.mp0;
  target.mp1 = facts_.mp1;
  target.vcn = facts_.vcn;
  target.dcn = facts_.dcn;
  target.device = context_.pci_device.device_id;
  target.pci_revision = facts_.pci_revision;
  return true;
}

bool AmdNavi4xDevice::reset_requested() const {
  kernel::ScopedMutex guard(lifecycle_);
  return started_ && engines_ && engines_->running() && engines_->events().reset_requested;
}

bool AmdNavi4xDevice::reset_gpu() {
  kernel::ScopedMutex guard(lifecycle_);
  if (!started_ || !engines_ || !engines_->running()) [[unlikely]] return false;
  // The submissions end and every block stops (stop(): ENODEV for the jobs, the kernel queues removed, the PSP and IH off), so nothing
  // touches the chip while the SMU resets it. The interrupt line goes with the engines and comes back with the new ones.
  facts_.gpu_resets = engines_->gpu_resets() + 1;
  close_graphics();
  engines_->stop();
  engines_ = UniquePointer<AmdNavi4xEngines>();
  detach_interrupt();
  facts_.reset_needed = true;
  // reset_chip() and bring_up() release the device and name the step when they fail.
  if (!reset_chip() || !bring_up()) [[unlikely]] return false;
  ++facts_.vram_lost;   // mode 1 loses video memory (15.4)
  return true;
}

void AmdNavi4xDevice::stop() {
  kernel::ScopedMutex guard(lifecycle_);
  release();
  (void)status_.assign("stopped");
}

bool AmdNavi4xDevice::suspend() {
  kernel::ScopedMutex guard(lifecycle_);
  if (!started_) [[unlikely]] return false;
  if (!engines_ || !engines_->running()) return true;   // an identification-only probe enables nothing
  close_graphics();   // its objects are gone with it: the engines and video memory are not kept across the sleep (15.5)
  if (engines_->suspend(&report_) != EngineStep::kNone) [[unlikely]] {
    (void)status_.assign("suspend failed");
    return false;
  }
  (void)status_.assign("suspended");
  return true;
}

bool AmdNavi4xDevice::runtime_pm_available() const {
  kernel::ScopedMutex guard(lifecycle_);
  return started_ && engines_ && engines_->runtime_pm_available();
}

bool AmdNavi4xDevice::runtime_suspend(bool audio) {
  kernel::ScopedMutex guard(lifecycle_);
  if (!started_ || !engines_ || !engines_->runtime_pm_available()) [[unlikely]] return false;
  close_graphics();
  const EngineStep step = engines_->runtime_suspend(audio, &report_);
  if (step != EngineStep::kNone) [[unlikely]] {
    // The blocks may be down already (the SMU refused BACO): resume() brings them back as from S3.
    (void)status_.assign(engines_->suspended() ? "suspended (BACO refused)" : "runtime suspend failed");
    return false;
  }
  (void)status_.assign(audio ? "runtime suspended (BACO armed for D3)" : "runtime suspended (BACO)");
  return true;
}

bool AmdNavi4xDevice::runtime_resume() {
  kernel::ScopedMutex guard(lifecycle_);
  if (!started_ || !engines_ || !engines_->runtime_suspended()) [[unlikely]] return false;
  const EngineStep step = engines_->runtime_resume(&report_);
  if (step != EngineStep::kNone) [[unlikely]] {
    (void)status_.assign("runtime resume failed");
    return false;
  }
  ++facts_.vram_lost;   // the suspend path takes video memory as lost (BACO without MACO loses it)
  open_graphics();
  (void)status_.assign(line_attached_ ? "running" : "running (interrupts polled)");
  return true;
}

int32_t AmdNavi4xDevice::temperature_millicelsius() {
  kernel::ScopedMutex guard(lifecycle_);
  AmdNavi4xSmu* smu = engines_ && engines_->running() ? engines_->smu() : nullptr;
  return smu ? smu->temperature_millicelsius() : -1;
}

bool AmdNavi4xDevice::resume() {
  kernel::ScopedMutex guard(lifecycle_);
  if (!started_ || !mmio_ || !core_) [[unlikely]] return false;
  // The GPU may have lost power: it must still answer, and be the device identified at start().
  const uint32_t mib = vram_mib(*mmio_);
  const uint32_t strap = mmio_->read(reg::kRccStrap0RccDev0Epf0Strap0);
  if (mib == kAllOnes || strap == kAllOnes || mib == 0) [[unlikely]] {
    (void)status_.assign("not answering after resume");
    return false;
  }
  facts_.vram_bytes = uint64_t{mib} << 20;
  facts_.silicon_revision = silicon_revision_from_strap(strap);
  facts_.external_revision = external_revision(facts_.chip, facts_.silicon_revision);
  if (engines_ && engines_->runtime_suspended()) {
    // A system sleep taken while in BACO: the chip comes out of BACO and the blocks come back as from runtime suspend.
    if (engines_->runtime_resume(&report_) != EngineStep::kNone) [[unlikely]] {
      (void)status_.assign("resume failed");
      return false;
    }
    ++facts_.vram_lost;
    open_graphics();
    (void)status_.assign(line_attached_ ? "running" : "running (interrupts polled)");
    return true;
  }
  if (engines_ && engines_->suspended()) {
    // 15.5: the engines make the S3 check of 7.1 themselves before anything else.
    const EngineStep step = engines_->resume(&report_);
    if (step == EngineStep::kResetNeeded) {
      // The security OS kept running across the sleep (7.1): the engines are stopped; the chip is reset and brought up from the start
      // (15.4: after a reset every block is initialised again from 7.2; video memory is lost).
      facts_.reset_needed = true;
      facts_.gpu_resets = engines_->gpu_resets();
      engines_ = UniquePointer<AmdNavi4xEngines>();
      detach_interrupt();
      if (!reset_chip() || !bring_up()) [[unlikely]] {
        // fail() has released the device and named the step.
        return false;
      }
      ++facts_.vram_lost;
      return true;
    }
    if (step != EngineStep::kNone) [[unlikely]] {
      (void)status_.assign("resume failed");
      return false;
    }
    ++facts_.vram_lost;
    open_graphics();
    (void)status_.assign(line_attached_ ? "running" : "running (interrupts polled)");
    return true;
  }
  if (amd_core::sriov_is_vf(facts_.virtualization)) {
    // 15.9: the host owns the chip's reset and power; a VF has nothing to check or redo.
    (void)status_.assign("identified (SR-IOV virtual function: engines not started)");
    return true;
  }
  // 7.1: on resume from S3 the security OS check is the double read 100 ms apart.
  facts_.sos_alive = sos_changed_across_resume(*mmio_);
  facts_.reset_needed = facts_.sos_alive;
  (void)status_.assign(facts_.reset_needed       ? "identified (security OS alive: reset needed before bring-up)"
                       : context_.services.firmware ? "identified"
                                                  : "identified (no firmware source: engines not started)");
  return true;
}

void AmdNavi4xDevice::device_state(amd_core::AmdInfoDeviceState& out) const {
  out = amd_core::AmdInfoDeviceState();
  out.device_id = context_.pci_device.device_id;
  out.chip_rev = facts_.silicon_revision;
  out.external_rev = facts_.external_revision;
  out.pci_rev = facts_.pci_revision;
  out.family = amd_core::uapi::drm::kAmdgpuFamilyGc1200;
  out.max_shader_engines = facts_.gc_info.num_se;
  out.max_sh_per_se = facts_.gc_info.num_sa_per_se;
  out.max_backends_per_se = facts_.gc_info.num_rb_per_se;
  out.max_cu_per_sh = facts_.gc_info.max_cu_per_sa;
  out.max_texture_channel_caches = facts_.gc_info.num_gl2c;
  out.gl2c_per_gpu = facts_.gc_info.num_gl2c;
  out.wave_front_size = facts_.gc_info.wave_size;
  out.max_gprs = facts_.gc_info.num_gprs;
  out.max_hw_contexts = kGcLimits.hw_contexts;
  out.va_bits = static_cast<uint8_t>(kGcLimits.va_bits);
  out.max_pfn = uint64_t{1} << (kGcLimits.va_bits - 12);
  out.cpu_page_size = 4096;
}

void AmdNavi4xDevice::device_state(amd_core::AmdInfoDeviceState& out, const Topology& topology) const {
  device_state(out);
  fill_cu_info(topology, facts_.gc_info.num_se, facts_.gc_info.num_sa_per_se, out);
}

void fill_cu_info(const Topology& topology, uint32_t shader_engines, uint32_t arrays_per_engine, amd_core::AmdInfoDeviceState& out) {
  constexpr uint32_t kRows = 4, kColumns = 4;
  for (uint32_t& word : out.cu_bitmap) word = 0;
  const uint32_t ses = shader_engines < kMaxShaderEngines ? shader_engines : kMaxShaderEngines;
  const uint32_t sas = arrays_per_engine < kMaxArraysPerEngine ? arrays_per_engine : kMaxArraysPerEngine;
  uint32_t count = 0;
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sa = 0; sa < sas; ++sa) {
      const uint32_t column = sa + (se / kRows) * kMaxArraysPerEngine;
      if (column >= kColumns) continue;   // a ninth engine has no place in the [4][4] table
      const uint32_t bits = topology.cu_bitmap[se][sa];
      out.cu_bitmap[(se % kRows) * kColumns + column] = bits;
      count += static_cast<uint32_t>(__builtin_popcount(bits));
    }
  }
  out.cu_active_number = count;
  out.cu_ao_mask = 0;
  for (uint32_t& word : out.cu_ao_bitmap) word = 0;
  out.backend_enable_mask = topology.rb_mask;
}

}  // namespace hardware::amd_navi4x
