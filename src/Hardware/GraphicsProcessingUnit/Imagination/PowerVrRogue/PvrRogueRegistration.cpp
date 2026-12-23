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

// The PowerVR Rogue unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md; docs/Hardware/Imagination/PowerVrRogue.md sections 1
// and 4): the three compatibles the Linux driver matches ("thead,th1520-gpu", "img,img-rogue", "img,img-axe"; every SoC node also lists one of them
// after its SoC and core-model strings), the factory and the instance, which maps register window 0, takes interrupt 0, switches the clocks, reset and
// power domains through the platform's resource control, and starts the device. It offers the device's IGpuProbe (identification) once started.
//
// The `core` clock's rate comes from the resource control; where the platform lends none, from the `clock-frequency` property of the clock's provider
// node (a fixed clock). A rate neither gives fails the start: the firmware must be told it.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueQuery.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::pvr_rogue {

namespace {

constexpr StringView kCompatible[] = {"thead,th1520-gpu", "img,img-rogue", "img,img-axe"};

const char* processor_name(FirmwareProcessor processor) {
  switch (processor) {
    case FirmwareProcessor::Meta: return "META";
    case FirmwareProcessor::Mips: return "MIPS";
    case FirmwareProcessor::RiscV: return "RISC-V";
    case FirmwareProcessor::None: break;
  }
  return "no";
}

// The rate of the `core` clock's provider, when it is a fixed clock with a `clock-frequency` property (one or two big-endian cells).
uint64_t fixed_core_clock(const driver::IPlatformBus* bus, const driver::PlatformDevice& device) {
  const driver::PlatformReference* clock = device.reference(driver::PlatformReferenceKind::Clock, "core");
  const driver::PlatformDevice* provider = bus && clock ? bus->by_phandle(clock->provider) : nullptr;
  ConstByteView value;
  if (!provider || !bus->property(*provider, "clock-frequency", &value)) return 0;
  ByteReader reader(value);
  if (value.size() == 4) return reader.be32();
  if (value.size() == 8) {
    const uint64_t high = reader.be32();
    return high << 32 | reader.be32();
  }
  return 0;
}

class PvrRogueDriver final : public driver::IDriverInstance {
 public:
  explicit PvrRogueDriver(const driver::DriverBindContext& context)
      : services_(context.services), node_(*context.platform_device), power_(context.services.resources, *context.platform_device, *context.services.time),
        device_(*context.services.allocator), probe_(device_) {}
  ~PvrRogueDriver() { stop(); }

  const char* name() const override { return "PowerVR Rogue GPU"; }
  const char* status() const override { return started_ && device_.lost() ? "device lost" : status_.c_str(); }
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }

  bool start() override {
    if (started_) return true;
    // Register window 0 (the bank holds every register of section 5).
    const driver::PlatformRange* range = node_.range_count != 0 ? &node_.ranges[0] : nullptr;
    if (!range || range->bytes < kMinRegisterBytes) [[unlikely]] return fail("no register window of 64 KiB or more");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range->base, range->bytes, register_storage_);
    if (!registers) [[unlikely]] return fail("registers could not be mapped");
    PvrRogueDeviceConfig config;
    config.registers = registers;
    config.register_physical = range->base;
    config.time = services_.time;
    config.power = &power_;
    config.firmware = services_.firmware;
    config.interrupts = services_.interrupts;
    config.has_interrupt = node_.interrupt_count != 0;
    if (config.has_interrupt) {
      config.interrupt = node_.interrupts[0].number;
      config.level = node_.interrupts[0].level;
      config.active_high = node_.interrupts[0].active_high;
    }
    if (!services_.resources) config.core_clock_hz = fixed_core_clock(services_.platform, node_);
    const DeviceError error = device_.start(config);
    if (error != DeviceError::None) [[unlikely]] return describe_failure(error);
    started_ = true;
    (void)probe_.start();   // (the name, ready before the pool's own first contact)
    describe_running("running");
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
    device_.stop();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    if (quiet) (void)status_.assign("suspended");
    else (void)status_.assign("running: the firmware did not go idle for suspend");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    const DeviceError error = device_.resume();
    if (error != DeviceError::None) [[unlikely]] {
      status_.clear();
      (void)status_.append("resume failed: ");
      (void)status_.append(device_error_name(error));
      return false;
    }
    describe_running("running: resumed");
    return true;
  }

  PvrRogueDevice& device() { return device_; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  void append_bvnc() {
    const Bvnc& id = device_.bvnc();
    (void)status_.append_uint(id.b);
    (void)status_.append(".");
    (void)status_.append_uint(id.v);
    (void)status_.append(".");
    (void)status_.append_uint(id.n);
    (void)status_.append(".");
    (void)status_.append_uint(id.c);
  }

  void describe_running(const char* state) {
    status_.clear();
    (void)status_.append(state);
    (void)status_.append(": BVNC ");
    append_bvnc();
    (void)status_.append(", ");
    (void)status_.append(processor_name(device_.processor()));
    (void)status_.append(" firmware ");
    (void)status_.append_uint(device_.firmware_header().version_major);
    (void)status_.append(".");
    (void)status_.append_uint(device_.firmware_header().version_minor);
    (void)status_.append(device_.interrupt_driven() ? ", interrupts" : ", polled");
    if (power_.assumed_on()) (void)status_.append(", power left to the firmware");
  }

  bool describe_failure(DeviceError error) {
    status_.clear();
    switch (error) {
      case DeviceError::NoPower:
        (void)status_.append("no power: ");
        (void)status_.append(power_error_name(device_.power_error()));
        if (device_.power_error() == PowerError::ResourceFailed) {
          (void)status_.append(" (");
          (void)status_.append(power_.step());
          (void)status_.append(": ");
          (void)status_.append(driver::resource_status_name(power_.resource_status()));
          (void)status_.append(")");
        }
        break;
      case DeviceError::UnsupportedCore:
        (void)status_.append("unsupported core: BVNC ");
        append_bvnc();
        break;
      case DeviceError::NoFirmware:
        (void)status_.append("no firmware: ");
        (void)status_.append(device_.firmware_name().view());
        break;
      case DeviceError::BadFirmware:
        (void)status_.append("bad firmware: ");
        (void)status_.append(device_.firmware_name().view());
        (void)status_.append(": ");
        (void)status_.append(firmware_error_name(device_.firmware_error()));
        break;
      case DeviceError::OutOfMemory:
        (void)status_.append("out of memory: ");
        (void)status_.append(fw_memory_error_name(device_.memory_error()));
        break;
      case DeviceError::StartFailed:
        (void)status_.append("firmware start failed: ");
        (void)status_.append(start_stop_error_name(device_.start_stop_error()));
        break;
      default: (void)status_.append(device_error_name(error)); break;
    }
    return false;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace register_storage_;
  PvrRoguePower power_;        // (declared before the device, which uses it until it has stopped)
  PvrRogueDevice device_;
  PvrRogueGpuProbe probe_;
  FixedString<160> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<PvrRogueDriver>(*services.allocator, context);
}

}  // namespace

void register_pvr_rogue(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "pvr-rogue";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, 3);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::pvr_rogue
