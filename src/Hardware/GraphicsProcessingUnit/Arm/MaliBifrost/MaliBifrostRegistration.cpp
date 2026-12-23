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

// The Mali Bifrost unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md): one instance per device-tree node with a compatible of
// section 1. start() brings the SoC side up (MaliBifrostPlatform), maps the register window (the first range, at least 16 KiB), reads the node, and starts
// the device; the instance offers the GPU's identification as an IGpuProbe and the Bifrost shader compiler of the MaliIsa unit
// (mali_isa::MaliIsaBifrostBackend, built for the GPU_ID read at start) as shader_backend(), and the 3D device of section 11
// (MaliBifrostGraphicsDevice) as graphics_device(). The 3D interface has float members the AArch64 kernel cannot compile, so the AArch64 image offers
// no graphics_device() (status file, integration request IR4).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_bifrost {

namespace {

class MaliBifrostProbe final : public IGpuProbe {
 public:
  explicit MaliBifrostProbe(const MaliBifrostDevice& device) : device_(device) {}
  const char* name() const override { return name_.empty() ? "Arm Mali (Bifrost)" : name_.c_str(); }
  const char* status() const override { return device_.started() ? "identified" : "not started"; }
  bool start() override {
    if (!device_.started()) [[unlikely]] return false;
    name_.clear();
    const Model* model = device_.properties().id.model;
    (void)name_.append("Arm ");
    (void)name_.append(model ? model->name : "Mali");
    (void)name_.append(" MP");
    (void)name_.append_uint(device_.properties().core_count);
    (void)name_.append(" (Bifrost)");
    return true;
  }
  bool resume() override { return device_.started() && !device_.lost(); }
  uint64_t vram_bytes() const override { return 0; }   // (shared system memory: no video memory of its own)
  int32_t temperature_millicelsius() override { return -1; }   // (the GPU has no sensor of its own; the SoC's thermal zones do)

 private:
  const MaliBifrostDevice& device_;
  FixedString<48> name_;
};

class MaliBifrostDriver final : public driver::IDriverInstance {
 public:
  MaliBifrostDriver(const driver::DriverBindContext& context, const SocQuirks& quirks)
      : services_(context.services), node_(*context.platform_device), quirks_(quirks), platform_(context.services.resources, node_, quirks), probe_(device_) {
    (void)status_.assign("not started");
  }
  ~MaliBifrostDriver() { stop(); }

  const char* name() const override { return "Arm Mali Bifrost GPU"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!node_.enabled) [[unlikely]] return fail("the node is disabled");
    const PlatformError up = platform_.bring_up();
    if (up == PlatformError::PowerDomains) [[unlikely]] return fail("the power-domain list does not match the compatible");
    if (up != PlatformError::None) [[unlikely]] {
      status_.clear();
      (void)status_.append("no power: ");
      (void)status_.append(platform_.failed_step());
      (void)status_.append(" ");
      (void)status_.append(driver::resource_status_name(platform_.failed_status()));
      return false;
    }
    // Section 4: the first memory resource; all registers lie below 0x2800, at least 16 KiB is mapped.
    const driver::PlatformRange* range = node_.range_count ? &node_.ranges[0] : nullptr;
    if (!range || range->bytes < reg::kWindowBytes) [[unlikely]] {
      platform_.tear_down();
      return fail("no register window of 16 KiB");
    }
    driver::IRegisterSpace* window = driver::driver_register_space(services_, range->base, reg::kWindowBytes, window_storage_);
    if (!window) [[unlikely]] {
      platform_.tear_down();
      return fail("the register window could not be mapped");
    }
    DeviceConfig config;
    config.allocator = services_.allocator;
    config.registers = window;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    config.power = &platform_;
    read_node(services_.platform, node_, quirks_, &config);
    const DeviceStartError error = device_.start(config);
    if (error != DeviceStartError::None) [[unlikely]] {
      platform_.tear_down();
      status_.clear();
      (void)status_.append("not started: ");
      (void)status_.append(device_start_error_name(error));
      return false;
    }
    backend_ = UniquePointer<mali_isa::MaliIsaBifrostBackend>::make(*services_.allocator, *services_.allocator, device_.properties().raw.gpu_id);
    if (!backend_) [[unlikely]] {
      device_.stop();
      platform_.tear_down();
      return fail("out of memory");
    }
    (void)probe_.start();
#if defined(MALI_BIFROST_GRAPHICS_DEVICE)
    // The 3D device; a GPU where it cannot be made (no memory) still runs chains for other users.
    graphics_ = UniquePointer<MaliBifrostGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<MaliBifrostGraphicsDevice>();
#endif
    started_ = true;
    describe("running");
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(MALI_BIFROST_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<MaliBifrostGraphicsDevice>();   // (its chains end and its memory goes while the GPU still runs)
#endif
    backend_ = UniquePointer<mali_isa::MaliIsaBifrostBackend>();
    device_.stop();
    platform_.tear_down();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    describe(quiet ? "suspended" : "running: chains did not finish for suspend");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    const bool back = device_.resume();
    describe(back ? "running: resumed" : "lost: the GPU did not come back from suspend");
    return back;
  }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return started_ ? backend_.get() : nullptr; }
#if defined(MALI_BIFROST_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
  MaliBifrostGraphicsDevice* graphics() { return graphics_.get(); }
#endif

  MaliBifrostDevice& device() { return device_; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }
  void describe(const char* state) {
    status_.clear();
    (void)status_.append(state);
    (void)status_.append(": ");
    (void)status_.append(probe_.name());
    (void)status_.append(device_.interrupt_driven(0) && device_.interrupt_driven(1) ? ", interrupts" : ", polled");
    if (device_.page_format() == PageFormat::Aarch64) (void)status_.append(", AArch64 page tables");
    if (device_.coherency() != reg::kCoherencyNone) (void)status_.append(", IO-coherent");
    if (device_.coherency_warning()) (void)status_.append(", dma-coherent without a protocol");
    if (platform_.left_to_firmware()) (void)status_.append(", resources left to the firmware");
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  const SocQuirks& quirks_;
  driver::MmioRegisterSpace window_storage_;
  MaliBifrostPlatform platform_;   // (before the device, which uses it until it has stopped)
  MaliBifrostDevice device_;
  MaliBifrostProbe probe_;
  UniquePointer<mali_isa::MaliIsaBifrostBackend> backend_;
#if defined(MALI_BIFROST_GRAPHICS_DEVICE)
  UniquePointer<MaliBifrostGraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  FixedString<160> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  const SocQuirks* quirks = soc_quirks(*context.platform_device);
  if (!quirks) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<MaliBifrostDriver>(*services.allocator, context, *quirks);
}

}  // namespace

void register_mali_bifrost(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "mali-bifrost";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = compatibles();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::mali_bifrost
