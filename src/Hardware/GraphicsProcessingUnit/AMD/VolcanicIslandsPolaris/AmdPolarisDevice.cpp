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
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAspm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisBaco.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRegisters.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_polaris {
namespace {

constexpr uint16_t kPciRevisionOffset = 0x08;    // class code / revision dword; the revision is the low byte
constexpr uint16_t kPciSubsystemOffset = 0x2C;   // subsystem vendor (15:0), subsystem device (31:16)
constexpr uint64_t kKernelVramAlign = 64 * 1024;

// The function's configuration space for the configuration reset of 15.6.
class PciConfig final : public IPolarisPciConfig {
 public:
  PciConfig(const IPciBus& pci, PciAddress function) : pci_(pci), function_(function) {}
  uint32_t read32(uint16_t offset) override { return pci_.read32(function_, offset); }
  void write32(uint16_t offset, uint32_t value) override { pci_.write32(function_, offset, value); }

 private:
  const IPciBus& pci_;
  PciAddress function_;
};

// The VRAM offset of the unit's own block (the GART table and the MC scratch page): the top of the CPU window, below every block the
// video BIOS keeps for itself (AtomBios.md 7.5). 0 when nothing fits (the caller fails the start).
bool kernel_vram_offset(uint64_t window, uint64_t bytes, const amd_atom::AtomScratchPlan* plan, uint64_t* out) {
  if (bytes > window) [[unlikely]] return false;
  uint64_t offset = (window - bytes) & ~(kKernelVramAlign - 1);
  for (uint32_t round = 0; plan && round < 2; ++round) {   // two reservations at most: two rounds settle every order
    for (uint32_t i = 0; i < plan->reservation_count && i < 2; ++i) {
      const amd_atom::AtomVramReservation& r = plan->reservations[i];
      // (offset + bytes stays inside the window; r.offset + r.bytes comes from the image and may wrap, so it is not formed.)
      const bool overlaps = r.bytes != 0 && (r.offset >= offset ? r.offset - offset < bytes : offset - r.offset < r.bytes);
      if (!overlaps) continue;
      if (r.offset < bytes) [[unlikely]] return false;
      offset = (r.offset - bytes) & ~(kKernelVramAlign - 1);
    }
  }
  *out = offset;
  return true;
}

}  // namespace

int32_t smu7_temperature_millicelsius(uint32_t cg_mult_thermal_status) {
  const uint32_t celsius = (cg_mult_thermal_status & amd_fw::smu7::kCgMultThermalStatusCtfTempMask) >> amd_fw::smu7::kCgMultThermalStatusCtfTempShift;
  return static_cast<int32_t>(celsius) * 1000;
}

AmdPolarisDevice::AmdPolarisDevice(const driver::DriverBindContext& context) : context_(context) { (void)name_.assign("AMD GFX8 GPU"); }

void AmdPolarisDevice::publish(bool running) {
  if (!running) {
    __atomic_store_n(&engines_published_, static_cast<AmdPolarisEngines*>(nullptr), __ATOMIC_RELEASE);
    work_.stop();   // returns once a run in progress has ended
    return;
  }
  __atomic_store_n(&engines_published_, engines_ ? engines_.get() : nullptr, __ATOMIC_RELEASE);
  (void)work_.start("amd-polaris", &AmdPolarisDevice::on_work, this);   // false: poll() from the wait loops
  work_.signal();   // entries that came in while nobody processed them
}

void AmdPolarisDevice::release() {
  publish(false);
  detach_interrupt();
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  // The 3D device before the engines whose GART and ring it uses.
  graphics_ = UniquePointer<AmdPolarisGraphicsDevice>();
  graphics_queue_ = UniquePointer<AmdPolarisDeviceQueue>();
#endif
  // The screen and the display first: the display holds the BIOS's interpreter and scans out of memory the engines map.
  if (screen_) screen_->shutdown();
  screen_ = UniquePointer<AmdPolarisScreen>();
  if (display_) display_->stop();
  display_ = UniquePointer<AmdPolarisDisplayEngine>();
  display_vbios_ = UniquePointer<AmdPolarisDisplayVbios>();
  display_status_ = DisplayEngineStatus::NotStarted;
  if (engines_) engines_->stop();
  if (access_ && command_saved_) {
    // 7.6 "Common": the doorbell aperture off; then the PCI command bits back as the firmware left them.
    common_fini(*access_);
  }
  set_bus_master(false);
  engines_ = UniquePointer<AmdPolarisEngines>();
  bios_ = UniquePointer<AmdPolarisBios>();
  access_ = UniquePointer<AmdPolarisAccess>();
  bar_ = vram_ = doorbells_ = nullptr;
  started_ = false;
}

bool AmdPolarisDevice::fail(const char* status) {
  release();
  status_ = status;
  return false;
}

bool AmdPolarisDevice::start() {
  if (started_) stop();
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  const uint8_t revision = static_cast<uint8_t>(services.pci->read32(pci.address, kPciRevisionOffset) & 0xFF);
  const uint32_t subsystem = services.pci->read32(pci.address, kPciSubsystemOffset);
  Identity identity;
  if (!identify(pci.vendor_id, pci.device_id, revision, static_cast<uint16_t>(subsystem), static_cast<uint16_t>(subsystem >> 16), &identity))
      [[unlikely]] {
    return fail("not a GFX8 device");
  }
  const ChipInfo& info = chip_info(identity.chip);
  const uint64_t base = services.pci->memory_bar(pci.address, kRegisterBar);
  if (base == 0) [[unlikely]] return fail("no register BAR");
  bar_ = driver::driver_register_space(services, base, kRegisterWindowBytes, mmio_storage_);
  if (!bar_) [[unlikely]] return fail("cannot map the registers");
  access_ = UniquePointer<AmdPolarisAccess>::make(*services.allocator, *bar_, *services.time, info);
  if (!access_) [[unlikely]] return fail("out of memory");
  facts_ = DeviceFacts();
  facts_.identity = identity;
  if (!read_facts()) [[unlikely]] return fail("not answering");
  name_.clear();
  if (!name_.append(StringView("AMD ")) || !name_.append(StringView(long_name(identity.chip)))) [[unlikely]] (void)name_.assign(StringView(info.name));
  if (!options_.engines) {
    status_ = "identified";
    started_ = true;
    return true;
  }
  if (!services.firmware) [[unlikely]] return fail("no firmware source");
  // The windows: doorbells (4; Topaz publishes through registers but its KIQ and compute queues still ring doorbells) and VRAM.
  const uint64_t doorbell_base = services.pci->memory_bar(pci.address, kDoorbellBar);
  if (doorbell_base == 0) [[unlikely]] return fail("no doorbell BAR");
  doorbells_ = driver::driver_register_space(services, doorbell_base, kDoorbellWindowBytes, doorbell_storage_);
  if (!doorbells_) [[unlikely]] return fail("cannot map the doorbells");
  const uint64_t vram_window = facts_.vram_bytes < kVramWindowMaxBytes ? facts_.vram_bytes : kVramWindowMaxBytes;
  const uint64_t vram_base = info.apu ? apu_carveout_address(access_->read(reg::kMcVmFbOffset)) : services.pci->memory_bar(pci.address, kFramebufferBar);
  if (vram_base == 0 || vram_window == 0) [[unlikely]] return fail("no VRAM window");
  vram_bus_base_ = vram_base;
  vram_ = driver::driver_register_space(services, vram_base, vram_window, vram_storage_);
  if (!vram_) [[unlikely]] return fail("cannot map VRAM");
  // The firmware files first (8.1): a machine without them is left untouched.
  engines_ = UniquePointer<AmdPolarisEngines>::make(*services.allocator, *services.allocator, *access_, doorbells_, services.firmware);
  if (!engines_) [[unlikely]] return fail("out of memory");
  const FirmwareSetStatus firmware = engines_->load_firmware(facts_.variants);
  if (firmware != FirmwareSetStatus::Done) [[unlikely]] {
    status_text_.clear();
    (void)status_text_.append(StringView(firmware_set_status_name(firmware)));
    (void)status_text_.append(StringView(": "));
    (void)status_text_.append(StringView(engines_->firmware().failed_name()));
    release();
    status_ = status_text_.c_str();
    return false;
  }
  // 7.0 step 2: the video BIOS (discrete parts); 1.4: the Polaris and VegaM constants come from its GFX info.
  bios_ = UniquePointer<AmdPolarisBios>::make(*services.allocator, *services.allocator, *access_, *services.time, services.pci, pci.address);
  if (!bios_) [[unlikely]] return fail("out of memory");
  if (!info.apu) {
    const BiosStatus fetched = bios_->fetch();
    if (fetched != BiosStatus::Done) [[unlikely]] return fail(bios_status_name(fetched));
  }
  BiosGfxCounts counts;
  const bool have_counts = bios_->gfx_counts(&counts) == BiosStatus::Done;
  if (!gfx_config(info, have_counts ? &counts : nullptr, &gfx_)) [[unlikely]] return fail("no GFX info in the video BIOS");
  // The command register as the firmware left it, before the reset of 7.0 step 3 changes it: stop() puts these bits back.
  saved_command_ = services.pci->read32(pci.address, kPciCommand) & 0xFFFFu;
  command_saved_ = true;
  if (options_.interrupts) attach_interrupt();
  if (!bring_up(false)) [[unlikely]] {
    const char* failed = status_;
    release();
    status_ = failed;
    return false;
  }
  start_display(false);
  start_graphics();
  publish(true);
  status_ = "running";
  started_ = true;
  return true;
}

void AmdPolarisDevice::start_graphics() {
#if defined(AMD_POLARIS_GRAPHICS_DEVICE)
  if (!options_.graphics || !engines_ || !engines_->running() || engines_->gart() == nullptr) return;
  allocators::IAllocator& allocator = *context_.services.allocator;
  graphics_queue_ = UniquePointer<AmdPolarisDeviceQueue>::make(allocator, allocator, *engines_);
  if (!graphics_queue_) [[unlikely]] return;
  GdChip chip;
  chip.info = &chip_info(facts_.identity.chip);
  chip.gfx = gfx_;
  chip.raster = engines_->constants().raster.first();
  chip.row_size_kib = engines_->constants().row_size_kib;   // (the 2D surfaces of multisampling)
  graphics_ = UniquePointer<AmdPolarisGraphicsDevice>::make(allocator, allocator, chip, *graphics_queue_);
  // Without it the instance still drives the display and the probe; graphics_device() stays null.
  if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
    graphics_ = UniquePointer<AmdPolarisGraphicsDevice>();
    graphics_queue_ = UniquePointer<AmdPolarisDeviceQueue>();
  }
#endif
}

bool AmdPolarisDevice::read_facts() {
  AmdPolarisAccess& r = *access_;
  // A device that fell off the bus (or is in reset) reads all ones; GRBM_STATUS and CONFIG_MEMSIZE never do on a live chip (5).
  const uint32_t grbm = r.read(reg::kGrbmStatus);
  const uint32_t memsize = r.read(reg::kConfigMemsize);
  if (grbm == 0xFFFFFFFFu || !config_memsize_valid(memsize)) [[unlikely]] return false;
  const ChipInfo& info = r.info();
  facts_.rev_id = info.apu ? silicon_revision_apu(r.smc_read(kApuRevisionSmcAddress)) : silicon_revision_discrete(r.read(reg::kPcieEfuse4));
  facts_.external_revision = external_revision(info.chip, facts_.rev_id);
  facts_.variants = variants(facts_.identity, facts_.external_revision);
  facts_.vram_bytes = amd_polaris::vram_bytes(memsize);
  facts_.vram_type = vram_type(info, info.apu ? 0 : r.read(vram_type_register(info.chip)));
  facts_.vram_width_bits = vram_width_bits(r.read(reg::kMcArbRamcfg), r.read(reg::kMcSharedChmap));
  facts_.fb = fb_range(r.read(reg::kMcVmFbLocation));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- 7.0, 15.6

bool AmdPolarisDevice::whole_device_reset() {
  AmdPolarisAccess& access = *access_;
  // 15.6: BACO needs the PowerPlay table's BACO cap, whose place in the Tonga table the documents do not give (status file): the
  // configuration reset is used, which every discrete GFX8 part supports.
  const ResetMethod method = reset_method(access.info().chip, baco_supported(access, 0));
  if (method == ResetMethod::None) return true;   // APUs: no whole-device reset
  if (method == ResetMethod::Baco) return baco_reset(access) == BacoStatus::Done;
  PciConfig config(*context_.services.pci, context_.pci_device.address);
  return pci_config_reset(access, config);
}

bool AmdPolarisDevice::reset_and_post(bool resume) {
  AmdPolarisAccess& access = *access_;
  if (access.info().apu) return true;   // the system firmware posts an APU and keeps its SMU
  bool force = false;
  if (!resume) {
    facts_.reset_reason = needs_reset_on_init(access, facts_.identity);
    if (facts_.reset_reason != ResetReason::None) {
      if (!whole_device_reset()) [[unlikely]] {
        status_ = "reset on init failed";
        return false;
      }
      force = true;   // 15.6 step 5: re-post after the reset
    }
  }
  bool posted = false;
  const BiosStatus post = bios_->post(force, &posted);
  if (post != BiosStatus::Done) [[unlikely]] {
    status_ = bios_status_name(post);
    return false;
  }
  facts_.posted_by_driver = facts_.posted_by_driver || posted;
  // 16.1: the two regulator writes of the Polaris 10 boards that need them, after every post.
  if (polaris10_regulator_quirk(facts_.identity)) {
    const BiosStatus i2c = bios_->polaris10_regulator_writes();
    if (i2c != BiosStatus::Done) [[unlikely]] {
      status_ = bios_status_name(i2c);
      return false;
    }
  }
  return true;
}

void AmdPolarisDevice::set_bus_master(bool on) {
  const IPciBus* pci = context_.services.pci;
  if (!pci) return;
  const PciAddress address = context_.pci_device.address;
  const uint32_t command = pci->read32(address, kPciCommand);
  if (on) {
    if (!command_saved_) {
      saved_command_ = command & 0xFFFFu;
      command_saved_ = true;
    }
    // 4: the device must be bus master before the IH ring or any ring is enabled.
    pci->write32(address, kPciCommand, (command & 0xFFFFu) | kPciCommandMemory | kPciCommandBusMaster);
    return;
  }
  if (!command_saved_) return;
  const uint32_t mine = kPciCommandMemory | kPciCommandBusMaster;
  pci->write32(address, kPciCommand, ((command & 0xFFFFu) & ~mine) | (saved_command_ & mine));
  command_saved_ = false;
}

bool AmdPolarisDevice::bring_up(bool resume) {
  AmdPolarisAccess& access = *access_;
  const ChipInfo& info = access.info();
  if (!reset_and_post(resume)) [[unlikely]] return false;
  // 7.1: the system clock-gating table, ASPM (15.5), the doorbell aperture.
  common_init(access);
  if (options_.aspm && aspm_supported(info.chip)) {
    AspmInputs inputs;
    inputs.l1_pm_substates_control = context_.services.pci->read32(context_.pci_device.address, kPciL1PmSubstatesControl);
    inputs.link_capabilities = context_.services.pci->read32(context_.pci_device.address, kPciLinkCapabilities);
    inputs.variants = facts_.variants;
    (void)program_aspm(access, inputs);   // true on every chip aspm_supported() names
  }
  set_bus_master(true);
  if (resume) {
    if (!engines_->resume()) [[unlikely]] {
      status_ = engine_stage_name(engines_->stage());
      return false;
    }
    return true;
  }
  EngineConfig config = options_.engine;
  config.vram = vram_;
  config.fb = facts_.fb;
  config.gfx = gfx_;
  config.identity = facts_.identity;
  config.rev_id = facts_.rev_id;
  config.variants = facts_.variants;
  config.msi = line_attached_;
  const uint64_t kernel = kernel_vram_bytes(info);
  if (!kernel_vram_offset(vram_->length(), kernel, bios_->ready() ? &bios_->plan() : nullptr, &config.kernel_vram_offset)) [[unlikely]] {
    status_ = "no VRAM for the GART table";
    return false;
  }
  kernel_vram_offset_ = config.kernel_vram_offset;
  if (!engines_->start(config)) [[unlikely]] {
    status_ = engine_stage_name(engines_->stage());
    return false;
  }
  return true;
}

void AmdPolarisDevice::stop() {
  if (!access_ && !started_) return;
  release();
  status_ = "stopped";
}

bool AmdPolarisDevice::suspend() {
  if (!started_ || !engines_) return true;   // the probe keeps nothing in the device
  // 15.7: every block's shutdown (7.6) with the MQDs and the GART table kept; then the common block.
  publish(false);
  if (screen_) screen_->suspend();
  if (display_) display_->stop();   // 15.7: the display off before the engines it scans out through
  display_status_ = DisplayEngineStatus::NotStarted;
  engines_->suspend();
  common_fini(*access_);
  status_ = "suspended";
  return true;
}

bool AmdPolarisDevice::resume() {
  if (!access_) [[unlikely]] return false;
  // The GPU may have lost power: it must answer again before anything else.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  if (!engines_) {
    status_ = "identified";
    return true;
  }
  // 15.7: the whole of section 7 again, BIOS posting included where the card lost its post.
  if (!bring_up(true)) [[unlikely]] return false;
  start_display(true);
  publish(true);
  status_ = "running";
  return true;
}

int32_t AmdPolarisDevice::temperature_millicelsius() {
  if (!access_ || access_->info().apu) [[unlikely]] return -1;
  return smu7_temperature_millicelsius(access_->smc_read(amd_fw::smu7::kCgMultThermalStatus));
}

// ------------------------------------------------------------------------------------------------------------------- display (12)

void AmdPolarisDevice::start_display(bool resume) {
  const ChipInfo& info = access_->info();
  if (!chip_has_display(info.display)) {
    display_status_ = DisplayEngineStatus::NoDisplay;
    return;
  }
  if (!resume) {
    allocators::IAllocator& allocator = *context_.services.allocator;
    display_vbios_ = UniquePointer<AmdPolarisDisplayVbios>::make(allocator, *bios_, *access_);
    if (display_vbios_) {
      display_ = UniquePointer<AmdPolarisDisplayEngine>::make(allocator, allocator, info, facts_.external_revision, facts_.identity.device,
                                                              *bar_, *context_.services.time, *bios_, *display_vbios_);
    }
    if (!display_) [[unlikely]] {
      display_vbios_ = UniquePointer<AmdPolarisDisplayVbios>();
      display_status_ = DisplayEngineStatus::OutOfMemory;
      return;
    }
    engines_->set_display_listener(&AmdPolarisDevice::on_display_interrupt, this);
  }
  if (!display_) [[unlikely]] return;   // creation failed at the first start: the GPU stays headless
  // Not fatal: compute, copies and rendering do not need the display (the status says why it is off).
  display_status_ = display_->start(engines_->virtual_function());
  // The screen, once handed out through display(), lives until stop(): the GPU pool keeps the pointer. After a resume whose display or
  // monitor did not come back it stays dark (drawing goes to its shadow copy).
  if (display_status_ != DisplayEngineStatus::Done) [[unlikely]] return;
  if (resume) {
    if (screen_) (void)screen_->resume();
    return;
  }
  start_screen();
}

void AmdPolarisDevice::start_screen() {
  // The scan-out area: VRAM from offset 0 (where the firmware frame buffer was) up to the unit's own block and the BIOS's reservations.
  ScreenMemory memory;
  memory.vram_offset = 0;
  memory.bytes = scanout_area_bytes(kernel_vram_offset_, bios_ && bios_->ready() ? &bios_->plan() : nullptr);
  memory.mc_address = facts_.fb.base;
  memory.bus_address = vram_bus_base_;
  memory.vram_bytes = facts_.vram_bytes;
  memory.has_pci = true;
  memory.pci = context_.pci_device.address;
  if (memory.bytes == 0 || vram_ == nullptr) [[unlikely]] return;
  allocators::IAllocator& allocator = *context_.services.allocator;
  screen_ = UniquePointer<AmdPolarisScreen>::make(allocator, allocator, *display_, *vram_, memory, name_.c_str());
  if (!screen_) [[unlikely]] return;
  // No connected monitor (or none that lights): headless; the probe stands in for the display.
  if (!screen_->initialize()) screen_ = UniquePointer<AmdPolarisScreen>();
}

void AmdPolarisDevice::on_display_interrupt(void* context, const DisplayInterrupt& interrupt) {
  AmdPolarisDevice* device = static_cast<AmdPolarisDevice*>(context);
  bool connected = false;
  if (device->display_ && (interrupt.kind == DisplayInterruptKind::Hotplug || interrupt.kind == DisplayInterruptKind::HpdRx)) {
    (void)device->display_->handle_interrupt(interrupt, &connected);   // NotStarted / BadArgument: a pin the display does not use
  }
  if (device->display_listener_) device->display_listener_(device->display_listener_context_, interrupt, connected);
}

// ------------------------------------------------------------------------------------------------------------------- interrupts (4, 14)

bool AmdPolarisDevice::on_interrupt(void* context) {
  AmdPolarisDevice* device = static_cast<AmdPolarisDevice*>(context);
  // The message is this device's alone (MSI); the IH ring says whether there is work. The read pointer is moved by the thread half.
  AmdPolarisEngines* engines = __atomic_load_n(&device->engines_published_, __ATOMIC_ACQUIRE);
  if (!engines || !engines->interrupt_pending()) return false;
  device->work_.signal();
  return true;
}

void AmdPolarisDevice::on_work(void* context) { (void)static_cast<AmdPolarisDevice*>(context)->poll(); }

uint32_t AmdPolarisDevice::poll() {
  AmdPolarisEngines* engines = __atomic_load_n(&engines_published_, __ATOMIC_ACQUIRE);
  return engines ? engines->process_interrupts() : 0;
}

void AmdPolarisDevice::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci || line_attached_) return;   // the polling path
  const uint64_t destination = options_.msi_destination.has_value() ? options_.msi_destination.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) return;
  const Optional<driver::IInterruptLines::MessageLine> line = lines->allocate_message_line();
  if (!line.has_value() || line.value().vector > 0xFFFF) return;   // no message lines here (AArch64, RISC-V): poll
  msi_.emplace(*context_.services.pci);
  if (!msi_.value().enable(context_.pci_device.address, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(line.value().vector))) {
    msi_.reset();   // no MSI capability: poll (INTx is not routed for units)
    return;
  }
  if (!lines->attach(line.value().number, false, true, &AmdPolarisDevice::on_interrupt, this, "amd-polaris")) {
    msi_.reset();
    return;
  }
  line_ = line.value().number;
  line_attached_ = true;
}

void AmdPolarisDevice::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &AmdPolarisDevice::on_interrupt, this);
  line_attached_ = false;
  msi_.reset();
}

}  // namespace hardware::amd_polaris
