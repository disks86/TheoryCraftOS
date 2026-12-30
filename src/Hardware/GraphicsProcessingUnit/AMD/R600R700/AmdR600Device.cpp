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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Device.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_r600 {

namespace {

constexpr uint64_t kIdleRecheckUs = 50'000;

}  // namespace

AmdR600ProbeFacts read_probe_facts(const IPciBus& pci, const PciDeviceInfo& device) {
  AmdR600ProbeFacts facts;
  facts.device_id = device.device_id;
  const uint32_t subsystem = pci.read32(device.address, kPciSubsystemOffset);
  facts.subsystem_vendor = static_cast<uint16_t>(subsystem);
  facts.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  facts.agp_capability = pci.find_capability(device.address, kPciCapabilityAgp) != 0;
  facts.pcie_capability = pci.find_capability(device.address, kPciCapabilityPciExpress) != 0;
  return facts;
}

uint64_t pci_memory_bar_bytes(const IPciBus& pci, PciAddress address, uint8_t index) {
  if (index > 5) [[unlikely]] return 0;
  const uint16_t offset = static_cast<uint16_t>(0x10 + 4 * index);
  const uint32_t low = pci.read32(address, offset);
  if ((low & 1) != 0) return 0;   // an I/O BAR
  const bool is64 = ((low >> 1) & 3) == 2;
  if (is64 && index == 5) [[unlikely]] return 0;
  const uint32_t command = pci.read32(address, kPciCommand) & 0xFFFFu;
  // Decoding off while the BAR holds the probe value, so that no access lands at the probe address (the status half: zeros, RW1C).
  pci.write32(address, kPciCommand, command & ~0x3u);
  pci.write32(address, offset, 0xFFFFFFFFu);
  uint64_t mask = pci.read32(address, offset) & ~uint64_t{0xF};
  pci.write32(address, offset, low);
  if (is64) {
    const uint16_t high_offset = static_cast<uint16_t>(offset + 4);
    const uint32_t high = pci.read32(address, high_offset);
    pci.write32(address, high_offset, 0xFFFFFFFFu);
    mask |= uint64_t{pci.read32(address, high_offset)} << 32;
    pci.write32(address, high_offset, high);
  } else {
    mask |= 0xFFFFFFFF00000000ull;
  }
  pci.write32(address, kPciCommand, command);
  // No writable address bit (a BAR that is not there) or every bit writable (a function that does not answer): no size.
  if ((mask & 0xFFFFFFF0u) == 0 || mask == ~uint64_t{0xF}) [[unlikely]] return 0;
  return ~mask + 1;
}

AmdR600Device::AmdR600Device(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign(StringView("AMD R600/R700"));
}

bool AmdR600Device::fail(const char* status) {
  stop_gpu();
  mmio_ = UniquePointer<AmdR600Mmio>();
  registers_ = nullptr;
  started_ = false;
  status_ = status;
  return false;
}

bool AmdR600Device::start() {
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail("missing services");
  const PciDeviceInfo& pci = context_.pci_device;
  if (pci.vendor_id != kAmdVendorId) [[unlikely]] return fail("not an AMD device");
  // 1.2, 1.3: the chip from the device id, the bus from the capabilities.
  if (!AmdR600Chip::identify(read_probe_facts(*services.pci, pci), &chip_)) [[unlikely]] return fail("not an R600/R700 device");
  // 4: BAR 2 holds the registers; the first 64 KiB are always there, the rest goes through MM_INDEX/MM_DATA (AmdR600Mmio).
  const uint64_t base = services.pci->memory_bar(pci.address, AmdR600Chip::kRegisterBar);
  if (base == 0) [[unlikely]] return fail("no register BAR");
  registers_ = driver::driver_register_space(services, base, AmdR600Chip::kMinRegisterAperture, register_storage_);
  if (!registers_) [[unlikely]] return fail("cannot map the registers");
  mmio_ = UniquePointer<AmdR600Mmio>::make(*services.allocator, *registers_, chip_, *services.time);
  if (!mmio_) [[unlikely]] return fail("out of memory");
  if (!read_facts()) [[unlikely]] return fail("not answering");
  name_.clear();
  if (!name_.append(StringView("AMD ")) || !name_.append(StringView(chip_.product())) || !name_.append(StringView(" (")) ||
      !name_.append(StringView(chip_.family_name())) || !name_.append(StringView(")"))) [[unlikely]] {
    (void)name_.assign(StringView(chip_.family_name()));
  }
  status_ = "identified";
  started_ = true;
  start_gpu();
  return true;
}

void AmdR600Device::start_gpu() {
  const driver::DriverServices& services = context_.services;
  const PciDeviceInfo& pci = context_.pci_device;
  stop_gpu();
  // 1. BAR 0: its length, then the CPU-visible VRAM mapped (write-combined when the platform can; uncached works too).
  const uint64_t bar0 = services.pci->memory_bar(pci.address, AmdR600Chip::kFramebufferBar);
  if (!services.registers || bar0 == 0 || memory_.vram_bytes == 0) [[unlikely]] {
    display_status_ = AmdR600DisplayStatus::BadInputs;
    status_ = "identified; no display: no frame buffer mapping";
    return;
  }
  const uint64_t bytes = visible_vram(pci_memory_bar_bytes(*services.pci, pci.address, AmdR600Chip::kFramebufferBar), memory_.vram_bytes);
  if (bytes == 0) [[unlikely]] {
    display_status_ = AmdR600DisplayStatus::BadInputs;
    status_ = "identified; no display: BAR 0 has no size";
    return;
  }
  (void)services.registers->combine_writes(bar0, bytes);
  if (!services.registers->map_registers(bar0, bytes, &surface_window_) || surface_window_.length() < bytes) [[unlikely]] {
    surface_window_ = MmioRegion();
    display_status_ = AmdR600DisplayStatus::BadInputs;
    status_ = "identified; no display: frame buffer not mapped";
    return;
  }
  visible_bytes_ = bytes;
  memory_.visible_bytes = bytes;
  vram_space_ = driver::MmioRegisterSpace(surface_window_);
  // The MC address of VRAM offset 0 as the firmware set MC_VM_FB_LOCATION up (9.1: bits 15:0 are the start in 16 MiB units).
  firmware_mc_ = uint64_t{mmio_->read(generation_registers(chip_.generation()).mc_fb_location) & 0xFFFF} << 24;
  // 2. The video BIOS and the interpreter (and the post). The boot VGA device answers legacy VGA I/O (command bit 0) as a display
  // controller; only it has its BIOS in the 0xC0000 shadow.
  const uint32_t command = services.pci->read32(pci.address, 0x04);
  const uint32_t class_code = services.pci->read32(pci.address, 0x08) >> 16;
  const bool boot_vga = (command & 1) != 0 && class_code == 0x0300;
  AmdR600BiosSources sources(*services.pci, pci.address, services.registers, ConstByteView(mapped_bytes(surface_window_).first(bytes)), boot_vga);
  const AmdR600ProbeFacts facts = read_probe_facts(*services.pci, pci);
  AmdR600DisplayInputs in;
  in.mmio = mmio_.get();
  in.allocator = services.allocator;
  in.time = services.time;
  in.pci = services.pci;
  in.address = pci.address;
  in.ids = AmdR600BoardIds{facts.device_id, facts.subsystem_vendor, facts.subsystem_device};
  in.sources = &sources;
  in.name = name_.c_str();
  display_status_ = display_.open(in);
  // 3. The running GPU over the same interpreter (none when the BIOS could not be opened: a posted card still runs).
  hardware::claim_device_dma(pci.address);
  dma_claimed_ = true;
  AmdR600RuntimeInputs run;
  run.mmio = mmio_.get();
  run.allocator = services.allocator;
  run.time = services.time;
  run.vram = &vram_space_;
  run.visible_bytes = bytes;
  run.firmware = services.firmware;
  run.interpreter = display_.opened() ? display_.interpreter() : nullptr;
  run.image = display_.opened() ? &display_.image() : nullptr;
  run.pci = services.pci;
  run.address = pci.address;
  run.events = &display_events_;
  run.msi = setup_interrupts();
  if (runtime_.start(run) == AmdR600RuntimeStatus::Ok) {
    // 4. The thread half, then the routine (an interrupt that came during the start-up was polled by its waits).
    (void)work_.start("amd-r600", &AmdR600Device::on_work, this);   // false: no thread, the waits poll
    if (run.msi && services.interrupts && message_.has_value()) {
      line_attached_ = services.interrupts->attach(message_.value().number, false, true, &AmdR600Device::on_interrupt, this, "amd-r600");
    }
  } else {
    stop_interrupts();
  }
  attach_graphics_device();
  // 5. The screen.
  if (display_status_ == AmdR600DisplayStatus::Ok) light_display();
  if (display_status_ == AmdR600DisplayStatus::Ok) {
    status_ = runtime_.running() ? (runtime_.asic()->accelerated() ? "running" : "display running; no acceleration")
                                 : "display running; the start-up sequence failed";
  } else {
    status_ = runtime_.running() ? "running; no display" : "identified; no display";
  }
}

void AmdR600Device::light_display() {
  const PciDeviceInfo& pci = context_.pci_device;
  const AmdR600ProbeFacts facts = read_probe_facts(*context_.services.pci, pci);
  AmdR600DisplayInputs in;
  in.mmio = mmio_.get();
  in.allocator = context_.services.allocator;
  in.time = context_.services.time;
  in.pci = context_.services.pci;
  in.address = pci.address;
  in.ids = AmdR600BoardIds{facts.device_id, facts.subsystem_vendor, facts.subsystem_device};
  in.name = name_.c_str();
  // The scan-out surface lives below the sequence driver's reservation (9.2), at the start of BAR 0.
  const uint64_t surface = kDefaultReservedVram < visible_bytes_ ? kDefaultReservedVram : visible_bytes_;
  in.memory.cpu = mapped_bytes(surface_window_).first(surface);
  in.memory.mc_address = runtime_.running() ? runtime_.asic()->address_map().layout.vram_start : firmware_mc_;
  in.memory.bus_address = context_.services.pci->memory_bar(pci.address, AmdR600Chip::kFramebufferBar);
  in.memory.vram_bytes = memory_.vram_bytes;
  in.audio = runtime_.running() ? runtime_.audio() : nullptr;
  detach_hotplug();
  display_status_ = display_.light(in);
  runtime_.set_crtc_objects(display_status_ == AmdR600DisplayStatus::Ok ? display_.kms() : nullptr);
  attach_hotplug();
}

void AmdR600Device::DisplayEvents::set(AmdR600Kms* kms) {
  kernel::ScopedMutex guard(lock_);
  kms_ = kms;
}

void AmdR600Device::DisplayEvents::hotplug(uint32_t pins) {
  kernel::ScopedMutex guard(lock_);
  if (kms_ != nullptr) (void)kms_->hotplug(pins);
}

void AmdR600Device::attach_hotplug() {
  AmdR600Kms* kms = display_status_ == AmdR600DisplayStatus::Ok ? display_.kms() : nullptr;
  if (kms == nullptr || !runtime_.running() || runtime_.asic() == nullptr) return;
  kms->enable_hotplug(runtime_.asic()->irq_counts());
  display_events_.set(kms);
}

void AmdR600Device::detach_hotplug() {
  display_events_.set(nullptr);
  if (AmdR600Kms* kms = display_.kms(); kms != nullptr) kms->disable_hotplug();
}

bool AmdR600Device::setup_interrupts() {
#if defined(__x86_64__)
  // x86 MSI (3.11): address 0xFEE00000 | destination APIC id << 12 (xAPIC: 8 bits), data = the vector.
  constexpr uint64_t kMsiAddressBase = 0xFEE00000u, kMsiMaxDestination = 0xFF;
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) [[unlikely]] return false;
  if (!message_.has_value()) {
    message_ = lines->allocate_message_line();
    if (!message_.has_value()) return false;   // no message lines left: the device polls
  }
  if (message_.value().vector > 0xFFFF) [[unlikely]] return false;
  msi_ = UniquePointer<PciMsi>::make(*context_.services.allocator, *context_.services.pci);
  if (!msi_) [[unlikely]] return false;
  if (!msi_->enable(context_.pci_device.address, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(message_.value().vector))) {
    msi_ = UniquePointer<PciMsi>();   // no MSI capability: the device polls
    return false;
  }
  return true;
#else
  // AArch64 has no message lines and RISC-V no external interrupt controller (DriverArchitecture.md 3.11); a PCI function's legacy line
  // is not in the bind context: the device polls (its waits run the thread half).
  return false;
#endif
}

void AmdR600Device::stop_interrupts() {
  if (line_attached_ && message_.has_value()) {
    context_.services.interrupts->detach(message_.value().number, &AmdR600Device::on_interrupt, this);
  }
  line_attached_ = false;
#if defined(__x86_64__)
  msi_ = UniquePointer<PciMsi>();   // MSI off, the legacy pin back
#endif
}

bool AmdR600Device::on_interrupt(void* context) {
  AmdR600Device* self = static_cast<AmdR600Device*>(context);
  if (!self->runtime_.handle_interrupt()) return false;   // the IH ring was empty: not this device's
  self->work_.signal();
  return true;
}

void AmdR600Device::on_work(void* context) { static_cast<AmdR600Device*>(context)->poll(); }

void AmdR600Device::poll() {
  // While the UVD clocks are up the idle check has to look again later (13.1: they go off after a second without work); the thread
  // comes back every 50 ms for that. Without a thread the next wait or interrupt does it.
  if (runtime_.poll() && work_.threaded()) {
    context_.services.time->delay_us(kIdleRecheckUs);
    work_.signal();
  }
}

graphics::IGraphicsDevice* AmdR600Device::graphics_device() {
#if defined(AMD_R600_GRAPHICS_DEVICE)
  AmdR600Asic* asic = runtime_.asic();
  if (!started_ || !runtime_.running() || !asic || asic->suspended() || !asic->accelerated()) return nullptr;
  if (graphics_) {
    if (!graphics_backend_->attached() && !graphics_backend_->attach(*asic)) [[unlikely]] return nullptr;
    return graphics_.get();
  }
  allocators::IAllocator* allocator = context_.services.allocator;
  if (!allocator) [[unlikely]] return nullptr;
  graphics_backend_ = UniquePointer<AmdR600GraphicsBackend>::make(*allocator, *allocator, chip_, *asic, &display_);
  if (!graphics_backend_) [[unlikely]] return nullptr;
  graphics_ = UniquePointer<AmdR600GraphicsDevice>::make(*allocator, *allocator, *graphics_backend_);
  if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
    drop_graphics_device();
    return nullptr;
  }
  return graphics_.get();
#else
  return nullptr;
#endif
}

void AmdR600Device::attach_graphics_device() {
#if defined(AMD_R600_GRAPHICS_DEVICE)
  // A rebuild (resume through start_gpu): the device the clients hold takes its memory into the new sequence driver's GART.
  AmdR600Asic* asic = runtime_.asic();
  if (graphics_backend_ && !graphics_backend_->attached() && runtime_.running() && asic && asic->accelerated()) {
    (void)graphics_backend_->attach(*asic);   // (false: submits answer "not running" until graphics_device() manages it)
  }
#endif
}

void AmdR600Device::drop_graphics_device() {
#if defined(AMD_R600_GRAPHICS_DEVICE)
  graphics_ = UniquePointer<AmdR600GraphicsDevice>();
  graphics_backend_ = UniquePointer<AmdR600GraphicsBackend>();
#endif
}

void AmdR600Device::stop_gpu() {
  // The 3D device's GART ranges first (it is kept for a rebuild: its memory is system memory), the screen (it scans out of VRAM), then
  // the routine and the thread, the engines, the BIOS, and the mapping.
#if defined(AMD_R600_GRAPHICS_DEVICE)
  if (graphics_backend_) graphics_backend_->detach();
#endif
  runtime_.set_crtc_objects(nullptr);
  detach_hotplug();
  display_.stop_screen();
  stop_interrupts();
  work_.stop();
  runtime_.stop();
  display_.stop();
  if (dma_claimed_) {
    hardware::release_device_dma(context_.pci_device.address);
    dma_claimed_ = false;
  }
  vram_space_ = driver::MmioRegisterSpace();
  surface_window_ = MmioRegion();
  visible_bytes_ = 0;
}

bool AmdR600Device::suspend() {
  if (!started_) return true;
  // 7.2: the display off, then the suspend order of the generation (the interpreter stays for the post at resume).
  runtime_.set_crtc_objects(nullptr);
  detach_hotplug();
  display_.stop_screen();
  if (runtime_.running()) (void)runtime_.suspend();   // a failed step leaves the chip to the resume path's post
  status_ = "suspended";
  return true;
}

bool AmdR600Device::read_facts() {
  // A card that fell off the bus (or never woke) reads all-ones; GRBM_STATUS never does on a live chip (bits 31:30 are not both set
  // with every reserved bit).
  if (mmio_->read(r6::kGrbmStatus) == 0xFFFFFFFFu) [[unlikely]] return false;
  // 9.1. BAR 0's length is not needed for the probe (the visible part is for the CPU mapping): 0.
  AmdR600MemoryConfig memory;
  if (read_memory_config(*mmio_, 0, &memory) != AmdR600MemoryStatus::Ok) [[unlikely]] return false;
  memory_ = memory;
  return true;
}

int32_t AmdR600Device::temperature_millicelsius() {
  int32_t millicelsius = -1;
  if (!started_ || !mmio_) [[unlikely]] return -1;
  if (!read_temperature(*mmio_, &millicelsius)) return -1;   // R600 itself has no read-out (15.6)
  return millicelsius;
}

bool AmdR600Device::resume() {
  if (!started_ || !mmio_) [[unlikely]] return false;
  // Nothing was kept in the device; read the facts again (the GPU may have lost its power) and check that it answers.
  if (!read_facts()) [[unlikely]] {
    status_ = "not answering";
    return false;
  }
  if (runtime_.running()) {
    // 7.2: ATOM asic_init, the golden registers, the start-up sequence; then the screen again.
    const AmdR600AsicStatus resumed = runtime_.resume();
    if (resumed == AmdR600AsicStatus::Ok) {
      if (display_.opened()) light_display();
      status_ = display_status_ == AmdR600DisplayStatus::Ok ? "running" : "running; no display";
      return true;
    }
    // The sequence did not come back: everything is built again from the start (a card that lost its post is posted by the BIOS).
  }
  status_ = "identified";
  start_gpu();
  return true;
}

void AmdR600Device::stop() {
  // The GPU goes first (it uses the registers), then the register window; the 3D device goes with the instance.
  stop_gpu();
  drop_graphics_device();
  mmio_ = UniquePointer<AmdR600Mmio>();
  registers_ = nullptr;
  started_ = false;
  status_ = "stopped";
}

}  // namespace hardware::amd_r600
