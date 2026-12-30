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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenMc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_evergreen {

namespace {

constexpr uint32_t kDeviceCount = sizeof(tables::kDevices) / sizeof(tables::kDevices[0]);

struct PciMatches {
  driver::PciMatch entries[kDeviceCount];
};

constexpr PciMatches make_matches() {
  PciMatches out{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    out.entries[i].vendor = kAmdVendorId;
    out.entries[i].device = tables::kDevices[i].device;
    out.entries[i].device_mask = 0xFFFF;
    out.entries[i].class_code = kPciClassDisplay;   // VGA (0x00) and "other display" (0x80) controllers alike
    out.entries[i].subclass = 0xFF;
  }
  return out;
}

constexpr PciMatches kMatches = make_matches();

// The single place a mapped device range becomes a CPU byte view: the mapper returned a mapping of `region.length()` bytes at
// `region.address()` that stays valid until the device is released (the instance keeps it no longer), and bytes need no alignment.
ByteView mapped_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(region.address())), region.length());
}

#if defined(__x86_64__)
uint16_t le16(ConstByteView image, uint64_t at) { return static_cast<uint16_t>(image[at] | (image[at + 1] << 8)); }
uint32_t le32(ConstByteView image, uint64_t at) {
  return uint32_t{image[at]} | (uint32_t{image[at + 1]} << 8) | (uint32_t{image[at + 2]} << 16) | (uint32_t{image[at + 3]} << 24);
}
#endif

}  // namespace

// -------------------------------------------------------------------------------------------------------------------------------
// AmdEvergreenPlatform

AmdEvergreenPlatform::AmdEvergreenPlatform(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access,
                                           AmdEvergreenPciFunction& pci, IRegisterMapper* mapper, PciBarInfo vram_bar)
    : allocator_(allocator), access_(access), pci_(pci), mapper_(mapper), vram_bar_(vram_bar), image_(allocator), atom_host_(access) {}

bool AmdEvergreenPlatform::copy_region(uint64_t physical, uint64_t bytes, ByteBuffer& out) {
  MmioRegion region;
  if (!mapper_ || bytes == 0 || !mapper_->map_registers(physical, bytes, &region)) [[unlikely]] return false;
  out.clear();
  // Byte reads: a ROM decoder may not take wider accesses, and the image is copied once.
  return out.append_filled(bytes, [&](ByteView into) {
    for (uint64_t i = 0; i < into.size(); ++i) into[i] = region.read8(i);
    return true;
  });
}

bool AmdEvergreenPlatform::expansion_rom(ByteBuffer& out) {
  uint64_t base = 0, bytes = 0;
  if (!pci_.rom_bar(&base, &bytes)) [[unlikely]] return false;
  bytes = bytes < kRomReadBytes ? bytes : kRomReadBytes;
  pci_.set_rom_enabled(true);
  const bool ok = copy_region(base, bytes, out);
  pci_.set_rom_enabled(false);
  return ok;
}

bool AmdEvergreenPlatform::read_aperture(ByteView out) {
  if (vram_bar_.base == 0 || out.size() > vram_bar_.bytes) [[unlikely]] return false;
  MmioRegion region;
  if (!mapper_ || !mapper_->map_registers(vram_bar_.base, out.size(), &region)) [[unlikely]] return false;
  for (uint64_t i = 0; i < out.size(); ++i) out[i] = region.read8(i);
  return true;
}

bool AmdEvergreenPlatform::has_atom_bios() {
  if (!looked_) {
    looked_ = true;
    bios_ = amd_radeon::AmdRadeonBios::find(access_, *this, image_);
#if defined(__x86_64__)
    if (bios_.check == amd_radeon::BiosCheck::Ok && bios_.info.kind == amd_radeon::BiosKind::Atom) {
      atom_ = UniquePointer<AtomBios>::make(allocator_, atom_host_, ConstByteView(image_.view()), allocator_);
      if (atom_ && !atom_->valid()) [[unlikely]] atom_.reset();
      if (atom_) runner_ = UniquePointer<amd_radeon::AmdRadeonAtomRunner>::make(allocator_, *atom_);
      if (runner_) engine_pll_ = UniquePointer<AmdEvergreenAtomEnginePll>::make(allocator_, *runner_);
    }
#else
    // The ATOM interpreter (AtomBios.cpp) is linked into the x86-64 image only: without it the card cannot be posted or its clocks
    // read, so no BIOS is reported and the bring-up stops at its first step (status file, integration request R1).
#endif
  }
  return static_cast<bool>(atom_);
}

bool AmdEvergreenPlatform::asic_init() {
  ++asic_inits_;
#if defined(__x86_64__)
  if (!atom_) [[unlikely]] return false;
  return atom_->asic_init() == AtomBios::Status::Ok;
#else
  return false;
#endif
}

ClockInfo AmdEvergreenPlatform::clock_info() {
  ClockInfo info;
#if defined(__x86_64__)
  uint16_t size = 0, start = 0;
  uint8_t frev = 0, crev = 0;
  if (!atom_ || !atom_->data_table_header(kAtomFirmwareInfoTable, &size, &frev, &crev, &start)) [[unlikely]] return info;
  const ConstByteView image = image_.view();
  if (size < kFirmwareInfoDefaultMclk + 4 || start > image.size() || image.size() - start < size) [[unlikely]] return info;
  info.default_sclk_10khz = le32(image, start + kFirmwareInfoDefaultSclk);
  info.default_mclk_10khz = le32(image, start + kFirmwareInfoDefaultMclk);
  // The reference clock field exists from the table's later revisions on (a shorter table has none: reported as 0, unknown).
  if (size >= kFirmwareInfoReferenceClock + 2) info.reference_10khz = le16(image, start + kFirmwareInfoReferenceClock);
#endif
  return info;
}

// -------------------------------------------------------------------------------------------------------------------------------
// AmdEvergreenInstance

AmdEvergreenInstance::AmdEvergreenInstance(const driver::DriverBindContext& context, const AmdEvergreenChip& chip)
    : context_(context), chip_(chip) {
  (void)name_.assign("AMD ");
  (void)name_.append(StringView(chip_.name()));
}

AmdEvergreenInstance::~AmdEvergreenInstance() { stop(); }

const char* AmdEvergreenInstance::status() const {
  if (device_ && (started_ || device_->failed_step() != StartStep::None)) return device_->status();
  return status_;
}

bool AmdEvergreenInstance::fail(const char* status) {
  status_ = status;
  release();
  return false;
}

void AmdEvergreenInstance::release() {
#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
  drop_graphics();   // its buffers are unbound while the GART is still there (and it lets go of the screen)
#endif
  display_.stop();   // the CRTCs off while the registers are still mapped
  shader_backend_.reset();
  device_.reset();   // stopped: the line is detached, bus mastering off
#if defined(__x86_64__)
  msi_.reset();      // MSI off, the legacy pin back
#endif
  platform_.reset();
  access_.reset();
  mmio_ = nullptr;
  pci_.reset();
  if (dma_claimed_) {
    release_device_dma(context_.pci_device.address);
    dma_claimed_ = false;
  }
}

bool AmdEvergreenInstance::setup_message_interrupt(AmdEvergreenDeviceSetup& setup) {
#if defined(__x86_64__)
  // x86 MSI: address 0xFEE00000 | destination APIC id << 12 (xAPIC: 8 bits), data = the vector. PciMsi.cpp is in the x86-64 image.
  constexpr uint64_t kMsiAddressBase = 0xFEE00000u, kMsiMaxDestination = 0xFF;
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) [[unlikely]] return false;
  if (!message_.has_value()) {
    message_ = lines->allocate_message_line();
    if (!message_.has_value()) return false;   // no message lines on this platform: the device polls
  }
  if (message_.value().vector > 0xFFFF) [[unlikely]] return false;
  msi_ = UniquePointer<PciMsi>::make(*context_.services.allocator, *context_.services.pci);
  if (!msi_) [[unlikely]] return false;
  if (!msi_->enable(context_.pci_device.address, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(message_.value().vector))) {
    msi_.reset();   // the function has no MSI capability (or would not take it): polling
    return false;
  }
  setup.interrupts = lines;
  setup.interrupt_line = message_.value().number;
  setup.interrupt_line_valid = true;
  setup.msi = true;   // IH_CNTL.RPTR_REARM (R600R700.md 14.1)
  return true;
#else
  // AArch64 has no message lines (no ITS driver) and RISC-V no external interrupt controller (DriverArchitecture.md 3.11): the device
  // polls; a PCI function's legacy line is not in the bind context (integration request R2).
  (void)setup;
  return false;
#endif
}

bool AmdEvergreenInstance::start() {
  if (started_) return true;
  const driver::DriverServices& services = context_.services;
  allocators::IAllocator& allocator = *services.allocator;
  pci_ = UniquePointer<AmdEvergreenPciFunction>::make(allocator, *services.pci, context_.pci_device.address);
  if (!pci_) [[unlikely]] return fail("out of memory");
  // 18 step 2: the BARs, decoding on.
  PciBarInfo vram, registers;
  if (!pci_->find_bars(&vram, &registers) || registers.bytes < kRegisterApertureBytes) [[unlikely]] return fail("pci: BAR0 or BAR2 missing");
  if (!pci_->enable_memory()) [[unlikely]] return fail("pci: memory decoding refused");
  mmio_ = driver::driver_register_space(services, registers.base, kRegisterApertureBytes, mmio_storage_);
  if (!mmio_) [[unlikely]] return fail("registers could not be mapped");
  access_ = UniquePointer<amd_radeon::AmdRadeonRegisterAccess>::make(allocator, *mmio_, chip_.radeon(), *services.time);
  if (!access_) [[unlikely]] return fail("out of memory");
  platform_ = UniquePointer<AmdEvergreenPlatform>::make(allocator, allocator, *access_, *pci_, services.registers, vram);
  if (!platform_) [[unlikely]] return fail("out of memory");

  // The driver's VRAM objects (GART table, VRAM scratch page, VM tables) live in a window at the end of the CPU-visible VRAM, away
  // from the firmware's framebuffer at its start. A card that is not posted yet reports no size: the BAR0 length is used then.
  AmdEvergreenHardware probe_hw{*mmio_, *access_, *services.time, chip_};
  const uint64_t real = read_vram_info(probe_hw).vram_bytes;
  const uint64_t usable = real != 0 && real < vram.bytes ? real : vram.bytes;
  const uint64_t window = AmdEvergreenDevice::kVramWindowBytes;
  if (usable < 2 * window) [[unlikely]] return fail("CPU-visible VRAM too small");
  const uint64_t offset = (usable - window) & ~uint64_t{amd_radeon::kGpuPageBytes - 1};
  MmioRegion window_region;
  if (!services.registers || !services.registers->map_registers(vram.base + offset, window, &window_region)) [[unlikely]] {
    return fail("VRAM window could not be mapped");
  }

  AmdEvergreenDeviceSetup setup;
  setup.mmio = mmio_;
  setup.time = services.time;
  setup.allocator = &allocator;
  setup.firmware = services.firmware;
  setup.platform = platform_.get();
  setup.pci = pci_.get();
  setup.pcie = pci_.get();
  // The interrupt: an MSI where the platform hands out message lines; otherwise none, and the device runs from polling (fence waits
  // process the rings).
  setup.interrupts = nullptr;
  setup.interrupt_line_valid = false;
  setup.msi = false;
  (void)setup_message_interrupt(setup);
  // 3.10: the device reaches only memory meant for devices from here on (before bus mastering and its first address).
  claim_device_dma(context_.pci_device.address);
  dma_claimed_ = true;
  setup.vram_window = mapped_bytes(window_region);
  setup.vram_window_offset = offset;
  setup.visible_vram_bytes = vram.bytes;
  setup.link = pci_->link_facts();
  device_ = UniquePointer<AmdEvergreenDevice>::make(allocator, chip_, setup);
  if (!device_) [[unlikely]] return fail("out of memory");
  if (!device_->start()) [[unlikely]] {
    status_ = device_->status();
    release();
    return false;
  }
  // The compiler is not needed for the device to run: without memory for it, shader_backend() stays null.
  shader_backend_ = UniquePointer<AmdEvergreenShaderBackend>::make(allocator, allocator, chip_);
  start_display(vram, offset);   // never fatal: the device runs without a display
  started_ = true;
  status_ = "running";
  return true;
}

void AmdEvergreenInstance::start_display(const PciBarInfo& vram, uint64_t window_offset) {
  const driver::DriverServices& services = context_.services;
  amd_radeon::IAmdRadeonAtomRunner* runner = platform_->atom_runner();
  if (runner == nullptr || !services.registers) {
    display_status_ = DisplayStatus::NoRunner;
    return;
  }
  const uint64_t bytes = window_offset < kScreenAreaBytes ? window_offset : kScreenAreaBytes;
  MmioRegion area;
  if (!services.registers->map_registers(vram.base, bytes, &area)) [[unlikely]] {
    display_status_ = DisplayStatus::NoMemory;
    return;
  }
  (void)services.registers->combine_writes(vram.base, bytes);   // only speed depends on it
  AmdEvergreenDisplayInputs in;
  in.device = device_.get();
  in.runner = runner;
  in.bios = platform_->bios_image();
  in.atom = platform_->atom_bios();
  in.atom_host = platform_->atom_host();
  in.board.device = context_.pci_device.device_id;
  // PCI 3.0 6.2.4: the subsystem vendor and device ids (config offset 0x2C), for the connector quirks of AtomBios.md 12.15.
  const uint32_t subsystem = services.pci ? services.pci->read32(context_.pci_device.address, 0x2C) : 0;
  in.board.subsystem_vendor = static_cast<uint16_t>(subsystem & 0xFFFF);
  in.board.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  in.memory.cpu = mapped_bytes(area);
  in.memory.mc_address = device_->layout().address.vram_start;
  in.memory.bus_address = vram.base;
  in.memory.vram_bytes = device_->vram_bytes();
  in.name = name_.c_str();
  display_status_ = display_.start(in);
}

void AmdEvergreenInstance::stop() {
#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
  drop_graphics();
#endif
  display_.stop();
  if (device_) device_->stop();
  started_ = false;
  release();
}

bool AmdEvergreenInstance::suspend() {
  if (!started_) return true;
  display_.suspend();   // 15.8: the display off before the engines stop
  return device_->suspend();
}

bool AmdEvergreenInstance::resume() {
  if (!started_) return true;
  if (device_->resume()) {
    (void)display_.resume();   // a monitor that left meanwhile is not an error of the device
    return true;
  }
  status_ = device_->status();
  started_ = false;
  release();
  return false;
}

#if defined(AMD_EVERGREEN_GRAPHICS_DEVICE)
void AmdEvergreenInstance::drop_graphics() {
  graphics_.reset();     // gives its blocks back to the backend
  gd_backend_.reset();   // unbinds what is left
  graphics_failed_ = false;
}

graphics::IGraphicsDevice* AmdEvergreenInstance::graphics_device() {
  if (!started_ || !device_ || !device_->running() || device_->suspended()) return nullptr;
  if (!graphics_ && !graphics_failed_) {
    allocators::IAllocator& allocator = device_->allocator();
    gd_backend_ = UniquePointer<AmdEvergreenGraphicsBackend>::make(allocator, *device_);
    if (gd_backend_) gd_backend_->set_display(display_.screen());   // present() copies to the screen (null: no display, refused)
    if (gd_backend_ && gd_backend_->initialize()) graphics_ = UniquePointer<AmdEvergreenGraphicsDevice>::make(allocator, allocator, *gd_backend_);
    if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
      graphics_.reset();
      gd_backend_.reset();
      graphics_failed_ = true;
      return nullptr;
    }
  }
  return graphics_.get();
}
#endif

int32_t AmdEvergreenInstance::temperature_millicelsius() {
  if (!started_) return -1;
  int32_t value = 0;
  return device_->temperature(&value) ? value : -1;
}

UniquePointer<driver::IDriverInstance> create_amd_evergreen(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.is_pci() || !services.allocator || !services.time || !services.pci || !services.firmware) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  AmdEvergreenChip chip;
  if (context.pci_device.vendor_id != kAmdVendorId || !AmdEvergreenChip::identify(context.pci_device.device_id, &chip)) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdEvergreenInstance>(*services.allocator, context, chip);
}

void register_amd_evergreen(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "amd-evergreen";
  description.kind = driver::DriverKind::Gpu;
  description.pci = ArrayView<const driver::PciMatch>(kMatches.entries, kDeviceCount);
  description.create = &create_amd_evergreen;
  description.priority = 1;   // over the generic AMD probe
  (void)registry.add(description);
}

}  // namespace hardware::amd_evergreen
