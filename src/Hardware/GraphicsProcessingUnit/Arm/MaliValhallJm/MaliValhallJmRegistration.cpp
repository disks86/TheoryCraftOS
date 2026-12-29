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

// The Mali Valhall JM unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14; docs/Hardware/Arm/MaliValhallJm.md 1, 4, 7.1,
// 15.2). One devicetree node is one GPU: the instance switches the platform's resources on in the probe order of 7.1, maps the register window,
// starts the device (MaliValhallJmDevice) with the three named lines, and offers an IGpuProbe with what it found. System suspend is the runtime
// suspend of 15.2, followed on the MediaTek variants by the clocks and the regulator going off. Once started it offers the 3D device
// (MaliValhallJmGraphicsDevice) as graphics_device(). The 3D interface has float members the AArch64 kernel cannot compile, so the AArch64 image
// offers no graphics_device() (status file, integration request R2).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_valhall_jm {

namespace {

// Section 1 (the v9 rows): the SoC compatibles and the generic fallback.
constexpr StringView kCompatible[] = {kGenericCompatible, "mediatek,mt8188-mali", "mediatek,mt8192-mali", "mediatek,mt8370-mali"};

class MaliValhallJmInstance;

// Identification as the GPU pool reads it. The GPU's memory is the system's (no VRAM) and it has no temperature sensor (15.6).
class MaliValhallJmProbe final : public IGpuProbe {
 public:
  explicit MaliValhallJmProbe(const MaliValhallJmInstance& instance) : instance_(instance) {}
  const char* name() const override;
  const char* status() const override;
  bool start() override;
  bool resume() override;
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  const MaliValhallJmInstance& instance_;
};

class MaliValhallJmInstance final : public driver::IDriverInstance {
 public:
  explicit MaliValhallJmInstance(const driver::DriverBindContext& context)
      : services_(context.services), device_node_(*context.platform_device), device_(*context.services.allocator), probe_(*this) {
    (void)name_.assign("Arm Mali Valhall JM");
    (void)status_.assign("not started");
  }
  ~MaliValhallJmInstance() { stop(); }

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
      power_ = UniquePointer<MaliValhallJmPlatformPower>();   // (switches off whatever came on)
      return false;
    }
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<MaliValhallJmGraphicsDevice>();   // (its memory leaves the GPU context while the GPU still runs)
#endif
    device_.stop();
    power_ = UniquePointer<MaliValhallJmPlatformPower>();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    if (!device_.runtime_suspend()) {
      (void)status_.assign("running: busy, not suspended");
      return false;
    }
    const driver::ResourceStatus status = power_->suspend();
    (void)status_.assign(status == driver::ResourceStatus::Ok ? "suspended" : "suspended: the clocks did not go off");
    return true;
  }

  bool resume() override {
    if (!started_) return true;
    const driver::ResourceStatus status = power_->resume();
    if (status != driver::ResourceStatus::Ok) [[unlikely]] {
      status_.clear();
      (void)status_.append("lost: ");
      (void)status_.append(platform_step_name(power_->failed_step()));
      (void)status_.append(" did not come back: ");
      (void)status_.append(driver::resource_status_name(status));
      return false;
    }
    if (!device_.runtime_resume()) [[unlikely]] {
      (void)status_.assign("lost: the GPU did not come back from its reset");
      return false;
    }
    (void)status_.assign("running: resumed");
    return true;
  }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
#if defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  bool running() const { return started_ && !device_.device_lost(); }
  const MaliValhallJmDevice& device() const { return device_; }
  const char* gpu_name() const { return gpu_name_.empty() ? name_.c_str() : gpu_name_.c_str(); }

 private:
  [[nodiscard]] bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  [[nodiscard]] bool bring_up() {
    const PlatformVariant* variant = variant_for(device_node_);
    if (!variant) [[unlikely]] return fail("not a Valhall JM node");
    const driver::PlatformRange* window = register_window(device_node_);
    if (!window) [[unlikely]] return fail("no register window of 16 KiB");
    DeviceSetup setup;
    setup.time = services_.time;
    setup.window_bytes = window->bytes;
    setup.interrupts = services_.interrupts;
    GpuLines lines;
    if (find_lines(device_node_, &lines)) setup.lines = lines;   // (without the three names every line is polled)
    setup.firmware = services_.firmware;
    setup.options = read_options(services_.platform, device_node_);
    setup.force_aarch64_page_tables = variant->force_aarch64_page_tables;

    // 7.1 steps 1 to 3.
    power_ = UniquePointer<MaliValhallJmPlatformPower>::make(*services_.allocator, services_.resources, device_node_, *variant);
    if (!power_) [[unlikely]] return fail("out of memory");
    const driver::ResourceStatus powered = power_->power_up();
    if (powered != driver::ResourceStatus::Ok) [[unlikely]] {
      status_.clear();
      (void)status_.append("no power: ");
      (void)status_.append(platform_step_name(power_->failed_step()));
      (void)status_.append(": ");
      (void)status_.append(driver::resource_status_name(powered));
      return false;
    }
    // 7.1 step 4.
    setup.registers = driver::driver_register_space(services_, window->base, window->bytes, window_storage_);
    if (!setup.registers) [[unlikely]] return fail("the registers could not be mapped");
    // 7.1 step 5.
    const StartError error = device_.start(setup);
    if (error != StartError::None) [[unlikely]] return fail(start_error_name(error));

    const Identity& identity = device_.identity();
    gpu_name_.clear();
    (void)gpu_name_.append("Arm ");
    (void)gpu_name_.append(identity.model->name);
    (void)gpu_name_.append(" r");
    (void)gpu_name_.append_uint(identity.id.version_major);
    (void)gpu_name_.append("p");
    (void)gpu_name_.append_uint(identity.id.version_minor);
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(identity.model->name);
    (void)status_.append(", ");
    (void)status_.append_uint(device_.properties().core_count);
    (void)status_.append(" cores");
    const bool all = device_.line_attached(0) && device_.line_attached(1) && device_.line_attached(2);
    const bool none = !device_.line_attached(0) && !device_.line_attached(1) && !device_.line_attached(2);
    (void)status_.append(all ? ", interrupts" : none ? ", polled" : ", some lines polled");
    if (device_.workaround_loaded()) (void)status_.append(", TTRX_3485 workaround");
    if (power_->firmware_owned() != 0) (void)status_.append(", clocks and power left to the firmware");
#if defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)
    // The 3D device (D11). Without it the GPU still runs for the probe; graphics_device() is then null.
    graphics_ = UniquePointer<MaliValhallJmGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<MaliValhallJmGraphicsDevice>();
    if (!graphics_) [[unlikely]] (void)status_.append(", no 3D device");
#endif
    return true;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_node_;
  driver::MmioRegisterSpace window_storage_;
  UniquePointer<MaliValhallJmPlatformPower> power_;   // (declared before the device: switched off after the device has stopped)
  MaliValhallJmDevice device_;
  MaliValhallJmProbe probe_;
#if defined(MALI_VALHALL_JM_GRAPHICS_DEVICE)
  UniquePointer<MaliValhallJmGraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  FixedString<48> name_;
  FixedString<48> gpu_name_;
  FixedString<128> status_;
  bool started_ = false;
};

const char* MaliValhallJmProbe::name() const { return instance_.gpu_name(); }
const char* MaliValhallJmProbe::status() const { return instance_.running() ? "identified" : instance_.status(); }
bool MaliValhallJmProbe::start() { return instance_.running(); }
bool MaliValhallJmProbe::resume() { return instance_.running(); }

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time || (!services.registers && !services.register_spaces)) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  return UniquePointer<driver::IDriverInstance>::make_as<MaliValhallJmInstance>(*services.allocator, context);
}

}  // namespace

void register_mali_valhall_jm(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "mali-valhall-jm";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::mali_valhall_jm
