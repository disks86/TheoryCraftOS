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

// The Mali CSF unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14; docs/Hardware/Arm/MaliValhallCsf.md 1, 4, 7.1).
//
// One devicetree node is one GPU (section 1: always a SoC platform device). The instance describes the node (MaliCsfPlatform), maps its one MMIO window
// through driver_register_space(), and starts a MaliCsfDevice on it with the platform's resources, interrupt lines and firmware source; the device runs
// its own service thread. It offers an IGpuProbe (the chip's name) and, on builds that can compile the 3D interface, the 3D device
// (MaliCsfGraphicsDevice) as graphics_device(). The interface has float members the AArch64 kernel cannot compile, so the AArch64 image offers no
// graphics_device() (status file, integration request R6).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_csf {

namespace {

using StatusText = FixedString<160>;

// IGpuProbe over the device: identification only (these GPUs have no memory of their own and the document names no temperature sensor).
class MaliCsfProbe final : public IGpuProbe {
 public:
  explicit MaliCsfProbe(MaliCsfDevice& device) : device_(device) {}
  const char* name() const override { return device_.name(); }
  const char* status() const override {
    const DeviceState state = device_.state();
    return state == DeviceState::Active || state == DeviceState::Suspended ? "identified" : device_state_name(state);
  }
  bool start() override {
    const DeviceState state = device_.state();
    return state == DeviceState::Active || state == DeviceState::Suspended;
  }
  bool resume() override { return start(); }   // (the instance's resume() brings the device back; the probe keeps no state of its own)
  uint64_t vram_bytes() const override { return 0; }   // (the GPU uses system memory)
  int32_t temperature_millicelsius() override { return -1; }

 private:
  MaliCsfDevice& device_;
};

class MaliCsfDriver final : public driver::IDriverInstance {
 public:
  explicit MaliCsfDriver(const driver::DriverBindContext& context) : services_(context.services), node_(*context.platform_device), probe_(device_) {
    (void)status_.assign("not started");
  }
  ~MaliCsfDriver() { stop(); }

  const char* name() const override { return started_ ? device_.name() : "Arm Mali (CSF)"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    PlatformDescription description;
    const PlatformError error = describe_platform(node_, services_.platform, ShaderPresentReader{}, &description);
    if (error != PlatformError::None) [[unlikely]] return fail("devicetree node refused: ", platform_error_name(error));
    driver::IRegisterSpace* window = driver::driver_register_space(services_, description.mmio_base, description.mmio_bytes, window_storage_);
    if (!window) [[unlikely]] return fail("registers could not be mapped", "");
    MaliCsfDeviceConfig config;
    config.allocator = services_.allocator;
    config.gpu = window;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    config.resources = services_.resources;
    config.firmware = services_.firmware;
    config.device = &node_;
    config.platform = description;
    config.system_timer_hz = system_counter_hz();
    config.service_thread = true;
    const Status s = device_.start(config);
    if (s != Status::Ok) [[unlikely]] {
      status_.clear();
      if (device_.failed_step() == StartStep::NoFirmware) {
        (void)status_.append("no firmware: ");
        (void)status_.append(device_.firmware_name().view());
        return false;
      }
      (void)status_.append(start_step_name(device_.failed_step()));
      (void)status_.append(": ");
      (void)status_.append(status_name(s));
      if (device_.failed_step() == StartStep::Firmware) {
        (void)status_.append(" (");
        (void)status_.append(firmware_error_name(device_.firmware_error()));
        (void)status_.append(")");
      }
      if (device_.failed_step() == StartStep::Resources || device_.failed_step() == StartStep::Clocks) {
        if (const MaliCsfResources* r = device_.resources()) {
          (void)status_.append(" (");
          (void)status_.append(r->failed_step());
          (void)status_.append(")");
        }
      }
      return false;
    }
    started_ = true;
    describe_running("running: ");
#if defined(MALI_CSF_GRAPHICS_DEVICE)
    // The 3D device (I3d, I4f). Without it the GPU still runs for the probe; graphics_device() is then null.
    graphics_ = UniquePointer<MaliCsfGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
    if (graphics_ && graphics_->initialize() != Status::Ok) [[unlikely]] graphics_ = UniquePointer<MaliCsfGraphicsDevice>();
    if (!graphics_) [[unlikely]] (void)status_.append(", no 3D device");
#endif
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(MALI_CSF_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<MaliCsfGraphicsDevice>();   // (its context leaves the GPU while the GPU still runs)
#endif
    device_.stop();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const Status s = device_.suspend();
    status_.clear();
    (void)status_.append(s == Status::Ok ? "suspended" : "suspended after a failure (a slow boot follows): ");
    if (s != Status::Ok) (void)status_.append(status_name(s));
    return s == Status::Ok;
  }

  bool resume() override {
    if (!started_) return true;
    const Status s = device_.resume();
    if (s != Status::Ok) [[unlikely]] {
      status_.clear();
      (void)status_.append(device_.state() == DeviceState::Unusable ? "unusable after resume: " : "resume failed: ");
      (void)status_.append(status_name(s));
      return false;
    }
    describe_running("running (resumed): ");
    return true;
  }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
#if defined(MALI_CSF_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

 private:
  bool fail(const char* what, const char* detail) {
    status_.clear();
    (void)status_.append(what);
    (void)status_.append(detail);
    return false;
  }

  void describe_running(const char* prefix) {
    status_.clear();
    (void)status_.append(prefix);
    (void)status_.append(device_.name());
    (void)status_.append(", ");
    (void)status_.append_uint(device_.info().shader_core_count());
    (void)status_.append(" cores, ");
    (void)status_.append(device_.firmware_name().view());
    MaliCsfInterrupts* lines = device_.interrupts();
    (void)status_.append(lines && lines->polling() ? ", polled" : ", interrupts");
    if (!device_.service_threaded()) (void)status_.append(", no service thread");
    if (const MaliCsfResources* r = device_.resources(); r && r->assumed() != 0) (void)status_.append(", resources left to the firmware");
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  driver::MmioRegisterSpace window_storage_;
  MaliCsfDevice device_;
  MaliCsfProbe probe_;
#if defined(MALI_CSF_GRAPHICS_DEVICE)
  UniquePointer<MaliCsfGraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  StatusText status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<MaliCsfDriver>(*services.allocator, context);
}

}  // namespace

void register_mali_csf(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "mali-csf";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatibles, sizeof(kCompatibles) / sizeof(kCompatibles[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::mali_csf
