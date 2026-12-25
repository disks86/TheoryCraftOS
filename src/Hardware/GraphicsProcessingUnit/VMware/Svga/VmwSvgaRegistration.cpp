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

// register_vmw_svga() (DriverArchitecture.md 3.14) and the instance it creates.
//
// start() is 7.1 step 1 and then VmwSvgaDevice::start(): the BARs of the personality (VmwSvgaPciBars), decoding and bus mastering switched on, the
// register window (SVGA II: the I/O ports, lent by the services in a host test, else VmwSvgaPortSpace, which exists only on x86; SVGA3: the MMIO BAR
// through driver_register_space), the FIFO and VRAM windows mapped when the device has said how large they are, MSI-X or MSI programmed where the
// kernel delivers message interrupts. A failing step leaves the function as it was found: the device core undoes its own steps, the message
// capability is switched off and the command register restored, and status() names the step.
//
// Offered upward: display() (VmwSvgaDisplay: FramebufferGpu and IMonitorSource) and probe() (VRAM size, the display units as outputs, which the host
// UI can add and remove: refresh_outputs() reads SVGA_REG_NUM_DISPLAYS again). suspend()/resume() are VmwSvgaDevice's (Svga.md 15); resume switches
// decoding and bus mastering on again first, in case the PCI state was not kept.
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaPci.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaPortSpace.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"

namespace hardware::vmw_svga {

namespace {

constexpr driver::PciMatch kPci[] = {
    {kPciVendor, kPciDeviceSvga2, 0xFFFF, 0xFF, 0xFF},
    {kPciVendor, kPciDeviceSvga3, 0xFFFF, 0xFF, 0xFF},
};
constexpr char kName[] = "vmware-svga";
// GUEST_DRIVER_VERSION1 (7.1 step 19): the operating system's version, major << 24 | minor << 16 | patch.
constexpr uint32_t kOsVersion = 1u << 24;

class VmwSvgaInstance;

class VmwSvgaProbe final : public IGpuProbe {
 public:
  explicit VmwSvgaProbe(VmwSvgaInstance& instance) : instance_(instance) {}
  const char* name() const override;
  const char* status() const override;
  bool start() override;
  bool resume() override;
  uint64_t vram_bytes() const override;
  int32_t temperature_millicelsius() override { return -1; }   // a virtual device has no sensor (Svga.md 15)
  uint32_t connected_outputs() const override;
  bool reads_outputs() const override { return true; }
  bool refresh_outputs() override;

 private:
  VmwSvgaInstance& instance_;
};

class VmwSvgaInstance final : public driver::IDriverInstance {
 public:
  explicit VmwSvgaInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~VmwSvgaInstance() { stop(); }

  const char* name() const override { return kName; }
  const char* status() const override { return status_; }

  bool start() override {
    if (device_.has_value()) return true;
    const driver::DriverServices& services = context_.services;
    if (!context_.is_pci() || services.pci == nullptr) [[unlikely]] {
      status_ = "not a PCI function";
      return false;
    }
    const PciBarStatus decoded = bars_.decode(*services.pci, context_.pci_device);
    if (decoded != PciBarStatus::Ok) [[unlikely]] {
      status_ = pci_bar_status_name(decoded);
      return false;
    }
    driver::IRegisterSpace* registers = open_registers();
    if (registers == nullptr) [[unlikely]] {
      status_ = bars_.personality == Personality::Svga2 ? "register ports not reachable" : "register BAR not mapped";
      return false;
    }
    command_.emplace(*services.pci, context_.pci_device.address);
    command_.value().enable(bars_.personality);
    windows_ = VmwSvgaPciWindows(services.registers, bars_.fifo, bars_.vram);
    VmwSvgaDeviceConfig config;
    config.personality = bars_.personality;
    config.registers = registers;
    config.windows = &windows_;
    config.allocator = services.allocator;
    config.time = services.time;
    config.os_version = kOsVersion;
    // The host's log, when this is a VMware guest (13.2). Under another hypervisor emulating the device (QEMU) there is none.
    backdoor_ = VmwSvgaHostBackdoor(VmwSvgaHostBackdoor::detect());
    config.backdoor = backdoor_.method() != BackdoorMethod::None ? &backdoor_ : nullptr;
    if (services.registers != nullptr && services.interrupts != nullptr) {
#if defined(__x86_64__)
      const uint64_t destination = kernel::core_hardware_id(0);
#else
      const uint64_t destination = ~uint64_t{0};
#endif
      messages_.emplace(*services.pci, *services.registers, context_.pci_device.address, destination);
      config.lines = services.interrupts;
      config.messages = &messages_.value();
    }
    device_.emplace(config);
    if (!device_.value().start()) [[unlikely]] {
      status_ = device_step_name(device_.value().failed_step());
      device_.reset();
      messages_.reset();
      command_.value().restore();
      command_.reset();
      return false;
    }
    status_ = "running";
    return true;
  }

  void stop() override {
    if (!device_.has_value()) return;
    device_.value().stop();
    device_.reset();
    messages_.reset();
    if (command_.has_value()) command_.value().restore();   // bus mastering off once the device reads nothing any more
    command_.reset();
    status_ = "stopped";
  }

  bool suspend() override {
    if (!device_.has_value()) [[unlikely]] return false;
    const bool ok = device_.value().suspend();
    if (device_.value().state() == VmwSvgaDevice::State::Running) {   // refused: still running
      status_ = device_step_name(device_.value().failed_step());
      return false;
    }
    status_ = ok ? "suspended" : "suspended (a take-down step timed out)";
    return ok;
  }

  bool resume() override {
    if (!device_.has_value()) [[unlikely]] return false;
    if (command_.has_value()) command_.value().enable(bars_.personality);
    if (!device_.value().resume()) [[unlikely]] {
      status_ = device_step_name(device_.value().failed_step());
      return false;
    }
    status_ = "running";
    return true;
  }

  IGraphicsProcessingUnit* display() override { return device_.has_value() ? device_.value().display() : nullptr; }
  IGpuProbe* probe() override { return device_.has_value() ? &probe_ : nullptr; }
#if defined(VMW_SVGA_GRAPHICS_DEVICE)
  // The 3D engine (DriverArchitecture.md 4.3): null without a pre-DX 3D context to render with. (Not on AArch64: VmwSvgaGraphicsDevice.hpp.)
  graphics::IGraphicsDevice* graphics_device() override { return device_.has_value() ? device_.value().graphics_device() : nullptr; }
#endif

  VmwSvgaDevice* device() { return device_.has_value() ? &device_.value() : nullptr; }
  Personality personality() const { return bars_.personality; }

 private:
  driver::IRegisterSpace* open_registers() {
    const driver::DriverServices& services = context_.services;
    if (bars_.personality == Personality::Svga3)
      return driver::driver_register_space(services, bars_.registers, kSvga3RegisterBytes, mmio_storage_);
    // The I/O ports: lent by a host test's services, else the CPU's own ports.
    if (services.register_spaces != nullptr) {
      if (driver::IRegisterSpace* lent = services.register_spaces->open(bars_.registers, kPortSpaceBytes)) return lent;
    }
    if (!ports_.open(static_cast<uint32_t>(bars_.registers), static_cast<uint32_t>(kPortSpaceBytes))) [[unlikely]] return nullptr;
    return &ports_;
  }

  driver::DriverBindContext context_;
  VmwSvgaPciBars bars_;
  driver::MmioRegisterSpace mmio_storage_;
  VmwSvgaPortSpace ports_;
  VmwSvgaPciWindows windows_;
  Optional<VmwSvgaPciCommand> command_;
  Optional<VmwSvgaPciMessages> messages_;
  VmwSvgaHostBackdoor backdoor_;
  Optional<VmwSvgaDevice> device_;
  VmwSvgaProbe probe_;
  const char* status_ = "not started";
};

const char* VmwSvgaProbe::name() const { return instance_.personality() == Personality::Svga3 ? "VMware SVGA3" : "VMware SVGA II"; }

const char* VmwSvgaProbe::status() const {
  VmwSvgaDevice* device = instance_.device();
  return device != nullptr && device->state() != VmwSvgaDevice::State::Stopped ? "identified" : "not started";
}

bool VmwSvgaProbe::start() {
  VmwSvgaDevice* device = instance_.device();
  return device != nullptr && device->state() == VmwSvgaDevice::State::Running;
}

bool VmwSvgaProbe::resume() { return start(); }

uint64_t VmwSvgaProbe::vram_bytes() const {
  VmwSvgaDevice* device = instance_.device();
  return device != nullptr ? device->info().vram_bytes : 0;
}

uint32_t VmwSvgaProbe::connected_outputs() const {
  VmwSvgaDevice* device = instance_.device();
  VmwSvgaDisplay* display = device != nullptr ? device->display() : nullptr;
  if (display == nullptr) return 0;
  const uint32_t n = display->num_displays();
  return n == 0 ? 1u : n;   // (a device that reads 0 still shows unit 0)
}

bool VmwSvgaProbe::refresh_outputs() {
  VmwSvgaDevice* device = instance_.device();
  VmwSvgaDisplay* display = device != nullptr ? device->display() : nullptr;
  return display != nullptr && device->state() == VmwSvgaDevice::State::Running && display->refresh_connectors();
}

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!services.allocator || !services.time || !services.pci || (!services.registers && !services.register_spaces)) [[unlikely]] return nullptr;
  if (!context.is_pci()) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<VmwSvgaInstance>(*services.allocator, context);
}

}  // namespace

VmwSvgaDevice* vmw_svga_device(driver::IDriverInstance& instance) {
  const char* name = instance.name();
  if (name == nullptr) return nullptr;
  for (uint32_t i = 0; i < sizeof(kName); ++i)   // the terminating 0 included; stops at the first difference
    if (name[i] != kName[i]) return nullptr;
  // Safe: only VmwSvgaInstance answers this name (no other unit uses it).
  VmwSvgaDevice* device = static_cast<VmwSvgaInstance&>(instance).device();
  return device != nullptr && device->state() != VmwSvgaDevice::State::Stopped ? device : nullptr;
}

void register_vmw_svga(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = kName;
  description.kind = driver::DriverKind::Gpu;
  description.pci = kPci;
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::vmw_svga
