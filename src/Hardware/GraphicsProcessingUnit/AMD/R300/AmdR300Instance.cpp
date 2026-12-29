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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Instance.hpp"

namespace hardware::amd_r300 {

namespace {

// The one place where the aperture's mapping becomes bytes: map_registers maps the window 1:1 and uncached for the CPU
// (RegisterMapper.hpp), the mapping is never taken back, and the view is kept only as long as the instance.
ByteView mapped_bytes(const MmioRegion& region) {
  return ByteView(reinterpret_cast<uint8_t*>(region.address()), region.length());
}

// The boot-log text for a missing microcode file (8), static as status() requires.
const char* missing_firmware_status(StringView file) {
  static constexpr const char* kTexts[][2] = {
      {"radeon/R300_cp.bin", "no firmware: radeon/R300_cp.bin"}, {"radeon/R420_cp.bin", "no firmware: radeon/R420_cp.bin"},
      {"radeon/RS690_cp.bin", "no firmware: radeon/RS690_cp.bin"}, {"radeon/RS600_cp.bin", "no firmware: radeon/RS600_cp.bin"},
      {"radeon/R520_cp.bin", "no firmware: radeon/R520_cp.bin"},
  };
  for (const auto& text : kTexts) {
    if (file.equals(StringView(text[0]))) return text[1];
  }
  return "no firmware";
}

}  // namespace

bool probe_memory_bar(const IPciBus& pci, PciAddress function, uint8_t index, PciBarSize* out) {
  *out = PciBarSize();
  if (index > 5) [[unlikely]] return false;
  const uint16_t offset = static_cast<uint16_t>(pci_cfg::kBar0 + 4u * index);
  const uint32_t low = pci.read32(function, offset);
  if ((low & 1u) != 0 || low == 0xFFFFFFFFu) return false;   // I/O, or no function
  const bool is64 = ((low >> 1) & 3u) == 2u;
  if (is64 && index == 5) [[unlikely]] return false;
  const uint32_t high = is64 ? pci.read32(function, static_cast<uint16_t>(offset + 4)) : 0;
  const uint32_t command = pci.read32(function, device_reg::kPciCommand) & 0xFFFFu;
  pci.write32(function, device_reg::kPciCommand, command & ~device_reg::kPciMemorySpace);
  pci.write32(function, offset, 0xFFFFFFFFu);
  const uint32_t mask_low = pci.read32(function, offset);
  pci.write32(function, offset, low);
  uint32_t mask_high = 0xFFFFFFFFu;
  if (is64) {
    pci.write32(function, static_cast<uint16_t>(offset + 4), 0xFFFFFFFFu);
    mask_high = pci.read32(function, static_cast<uint16_t>(offset + 4));
    pci.write32(function, static_cast<uint16_t>(offset + 4), high);
  }
  pci.write32(function, device_reg::kPciCommand, command);
  // A 32-bit BAR has no upper half (all ones above bit 31 makes the size come out of the low half alone); a BAR that kept none of
  // the address bits is not implemented (PCI 6.2.5.1: hard-wired to zero).
  const uint32_t address_low = mask_low & ~0xFu;
  if ((is64 ? (address_low | mask_high) : address_low) == 0) [[unlikely]] return false;
  const uint64_t mask = (uint64_t{mask_high} << 32) | address_low;
  out->bytes = ~mask + 1;
  out->base = ((uint64_t{high} << 32) | (low & ~0xFull));
  return out->bytes != 0;
}

BusFacts read_bus_facts(const IPciBus& pci, PciAddress function) {
  BusFacts bus;
  bus.agp_capability = pci.find_capability(function, pci_cfg::kCapabilityAgp) != 0;
  bus.pcie_capability = pci.find_capability(function, pci_cfg::kCapabilityPciExpress) != 0;
  bus.agp_requested = false;   // the agpmode option's default (-1), and there is no AGP bridge driver (status file)
  bus.multifunction = (pci.read32(function, pci_cfg::kHeaderType) & pci_cfg::kMultifunction) != 0;
  const uint32_t subsystem = pci.read32(function, pci_cfg::kSubsystem);
  bus.subsystem_vendor = static_cast<uint16_t>(subsystem);
  bus.subsystem_device = static_cast<uint16_t>(subsystem >> 16);
  return bus;
}

AmdR300Instance::AmdR300Instance(const driver::DriverBindContext& context) : context_(context) {
  (void)name_.assign(StringView("ATI R300-R500"));
}

const char* AmdR300Instance::status() const {
  if (device_ && device_->last_error() != DeviceError::NotStarted) return device_->status();
  return status_;
}

bool AmdR300Instance::fail(const char* status) {
#if defined(AMD_R300_GRAPHICS_DEVICE)
  drop_graphics();
#endif
  screen_ = UniquePointer<AmdR300DeviceScreen>();
  device_ = UniquePointer<AmdR300Device>();
  bios_sources_.reset();
  registers_ = nullptr;
  aperture_ = ByteView();
  status_ = status;
  return false;
}

bool AmdR300Instance::start() {
  if (device_ && device_->running()) return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail("missing services");
  const IPciBus& pci = *services.pci;
  const PciDeviceInfo& info = context_.pci_device;
  if (info.vendor_id != pci_cfg::kVendorAti) [[unlikely]] return fail("not an ATI device");
  // 1.2, 1.3, 4.
  if (!AmdR300Chip::identify(info.device_id, read_bus_facts(pci, info.address), &chip_)) [[unlikely]] return fail("not an R300-R500 device");
  PciBarSize registers_bar, aperture_bar;
  if (!probe_memory_bar(pci, info.address, pci_cfg::kRegisterBar, &registers_bar) || registers_bar.base == 0 ||
      registers_bar.bytes < pci_cfg::kRegisterBytes) [[unlikely]] {
    return fail("no register BAR");
  }
  if (!probe_memory_bar(pci, info.address, pci_cfg::kApertureBar, &aperture_bar) || aperture_bar.base == 0) [[unlikely]] {
    return fail("no aperture BAR");
  }
  registers_ = driver::driver_register_space(services, registers_bar.base, pci_cfg::kRegisterBytes, register_storage_);
  if (!registers_) [[unlikely]] return fail("cannot map the registers");
  // The aperture: the PCIE and RS600 GART tables and every CPU access to video memory go through it. Without a mapper (a platform
  // that only lends register windows) the view stays empty and a chip whose table lives in video memory does not start.
  MmioRegion aperture;
  if (services.registers && services.registers->map_registers(aperture_bar.base, aperture_bar.bytes, &aperture)) aperture_ = mapped_bytes(aperture);
  AmdR300BiosSources::Config sources;
  sources.pci = services.pci;
  sources.function = info.address;
  sources.vendor_id = info.vendor_id;
  sources.device_id = info.device_id;
  sources.mapper = services.registers;
  sources.aperture = ConstByteView(aperture_.data(), aperture_.size());
  bios_sources_.emplace(sources);

  DeviceEnvironment environment;
  environment.allocator = services.allocator;
  environment.mmio = registers_;
  environment.time = services.time;
  environment.pci = services.pci;
  environment.function = info.address;
  environment.bar0_base = aperture_bar.base;
  environment.bar0_bytes = aperture_bar.bytes;
  environment.aperture = aperture_;
  environment.firmware = services.firmware;
  environment.interrupts = services.interrupts;
  environment.bios_sources = &bios_sources_.value();
  device_ = UniquePointer<AmdR300Device>::make(*services.allocator, chip_, environment);
  if (!device_) [[unlikely]] return fail("out of memory");
  const DeviceError error = device_->start();
  if (error != DeviceError::None) [[unlikely]] {
    return fail(error == DeviceError::NoFirmware ? missing_firmware_status(chip_.firmware_name()) : device_error_name(error));
  }
  name_.clear();
  if (!name_.append(StringView("ATI ")) || !name_.append(StringView(chip_.name())) || !name_.append(StringView(" (")) ||
      !name_.append(StringView(group_name(chip_.group()))) || !name_.append(StringView(")"))) [[unlikely]] {
    (void)name_.assign(StringView(group_name(chip_.group())));
  }
  status_ = "running";
  // The screen (12, L6b): a board with nothing connected, or whose modes the engine refuses, stays a probe (display() is null).
  screen_ = UniquePointer<AmdR300DeviceScreen>::make(*services.allocator, *device_);
  if (screen_) (void)screen_->start();
  return true;
}

IGraphicsProcessingUnit* AmdR300Instance::display() {
  if (!device_ || !device_->running() || !screen_) return nullptr;
  if (device_->hotplug_events() != hotplug_seen_) {
    // A hot-plug interrupt since the last look: the next refresh re-detects; a dark screen is tried again now.
    hotplug_seen_ = device_->hotplug_events();
    if (screen_->screen() != nullptr) screen_->screen()->note_hotplug();
    if (!screen_->lit() && screen_->screen() != nullptr) (void)screen_->screen()->refresh_connectors();
  }
  IGraphicsProcessingUnit* shown = screen_->lit() ? screen_->screen() : nullptr;
#if defined(AMD_R300_GRAPHICS_DEVICE)
  if (gd_backend_) gd_backend_->set_display(shown);
#endif
  return shown;
}

#if defined(AMD_R300_GRAPHICS_DEVICE)
void AmdR300Instance::drop_graphics() {
  graphics_ = UniquePointer<AmdR300GraphicsDevice>();
  gd_backend_ = UniquePointer<AmdR300DeviceGdBackend>();
  graphics_failed_ = false;
}

graphics::IGraphicsDevice* AmdR300Instance::graphics_device() {
  if (!device_ || !device_->running()) return nullptr;
  if (!graphics_ && !graphics_failed_) {
    // Made once: a device whose buffers or clear programs cannot be made is not offered again until the next start.
    allocators::IAllocator& allocator = device_->allocator();
    gd_backend_ = UniquePointer<AmdR300DeviceGdBackend>::make(allocator, *device_);
    if (gd_backend_) graphics_ = UniquePointer<AmdR300GraphicsDevice>::make(allocator, allocator, *gd_backend_);
    if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
      graphics_ = UniquePointer<AmdR300GraphicsDevice>();
      gd_backend_ = UniquePointer<AmdR300DeviceGdBackend>();
      graphics_failed_ = true;
      return nullptr;
    }
  }
  if (!graphics_) return nullptr;
  (void)display();   // the screen present() shows images on
  return graphics_.get();
}
#endif

void AmdR300Instance::stop() {
#if defined(AMD_R300_GRAPHICS_DEVICE)
  drop_graphics();
#endif
  screen_ = UniquePointer<AmdR300DeviceScreen>();
  if (device_) device_->stop();
  device_ = UniquePointer<AmdR300Device>();
  bios_sources_.reset();
  registers_ = nullptr;
  status_ = "stopped";
}

bool AmdR300Instance::suspend() {
  if (!device_) return true;
  if (screen_) screen_->suspend();
  return device_->suspend();
}

bool AmdR300Instance::resume() {
  if (!device_) [[unlikely]] return false;
  if (device_->resume() != DeviceError::None) [[unlikely]] return false;
  if (screen_) (void)screen_->resume();   // a screen that does not light again leaves the card a probe
  return true;
}

UniquePointer<driver::IDriverInstance> create_amd_r300(const driver::DriverBindContext& context) {
  if (!context.is_pci() || !context.services.allocator || !context.services.time || !context.services.pci) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  if (!context.services.registers && !context.services.register_spaces) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  DeviceRecord record;
  if (context.pci_device.vendor_id != pci_cfg::kVendorAti || !find_device(context.pci_device.device_id, &record)) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AmdR300Instance>(*context.services.allocator, context);
}

}  // namespace hardware::amd_r300
