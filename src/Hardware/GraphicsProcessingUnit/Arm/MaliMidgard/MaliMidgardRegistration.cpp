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

// The Mali Midgard unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14): the devicetree compatibles of section
// 1.1, and an instance that describes the node to MaliMidgardDevice (its register window, the "job", "mmu" and "gpu" lines, `dma-coherent`,
// the Meson GXM integration, the legacy "operating-points" table) and offers the GPU upward as an IGpuProbe (section 15.6: no VRAM of its
// own, no temperature sensor), its Midgard shader compiler (MaliIsaMidgardBackend) and, where the interface header compiles (not in the
// AArch64 image: status file), its 3D device (MaliMidgardGraphicsDevice).
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_midgard {

namespace {

constexpr StringView kCompatible[] = {
    "arm,mali-t604", "arm,mali-t624", "arm,mali-t628", "arm,mali-t720", "arm,mali-t760",
    "arm,mali-t820", "arm,mali-t830", "arm,mali-t860", "arm,mali-t880", "amlogic,meson-gxm-mali",
};
constexpr StringView kMesonGxm = "amlogic,meson-gxm-mali";
constexpr uint64_t kWindowBytes = 0x4000;   // section 4: every register lies below 0x4000

class MaliMidgardInstance;

// The probe the pool keeps for the node (DriverArchitecture.md 4.1): the GPU is identified and watched; 3D work goes through the device.
class MaliMidgardProbe final : public IGpuProbe {
 public:
  explicit MaliMidgardProbe(MaliMidgardInstance& instance) : instance_(instance) {}
  const char* name() const override;
  const char* status() const override;
  bool start() override;                                            // the device is up when the probe is handed out
  bool resume() override;
  uint64_t vram_bytes() const override { return 0; }               // unified memory: no VRAM of its own
  int32_t temperature_millicelsius() override { return -1; }        // 15.6: no thermal sensor in the GPU

 private:
  MaliMidgardInstance& instance_;
};

class MaliMidgardInstance final : public driver::IDriverInstance {
 public:
  explicit MaliMidgardInstance(const driver::DriverBindContext& context)
      : services_(context.services), node_(context.platform_device), probe_(*this) {}
  ~MaliMidgardInstance() { stop(); }

  // --- IDriverInstance.
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return started_ ? device_.status() : status_; }

  bool start() override {
    if (started_) return true;
    if (!node_ || !services_.allocator || !services_.time) [[unlikely]] return fail("no devicetree node, allocator or time source");
    // Section 4: one register region, the first memory resource of the node.
    if (node_->range_count == 0 || node_->ranges[0].bytes < kWindowBytes) [[unlikely]] return fail("no register window of 16 KiB");
    driver::IRegisterSpace* window = driver::driver_register_space(services_, node_->ranges[0].base, kWindowBytes, window_storage_);
    if (!window) [[unlikely]] return fail("the register window could not be mapped");
    MaliMidgardDevice::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.registers = window;
    config.device = node_;
    config.resources = services_.resources;
    config.interrupts = services_.interrupts;
    describe_lines(&config);
    config.control.meson_gxm = node_->is_compatible(kMesonGxm);
    ConstByteView property;
    config.control.dma_coherent = services_.platform && services_.platform->property(*node_, "dma-coherent", &property);
    // The legacy table is a property of the node; an operating-points-v2 table lives in child nodes the bus does not describe (an
    // integration request in the status file): without a table the clock stays where the firmware set it.
    if (services_.platform && services_.platform->property(*node_, "operating-points", &property)) {
      if (dvfs_table_.load_legacy(property)) {
        for (uint32_t i = 0; i < dvfs_table_.count(); ++i) points_[i] = dvfs_table_.point(i);
        config.operating_points = ArrayView<const OperatingPoint>(points_, dvfs_table_.count());
      }
    }
    if (device_.start(config) != MaliMidgardDevice::StartError::kNone) [[unlikely]] return fail(device_.status());
    const Identity& identity = device_.identity();
    name_.clear();
    (void)name_.append("Arm ");
    (void)name_.append(identity.product ? identity.product->marketing : "Mali");
    (void)name_.append(identity.v4() ? " (Midgard v4)" : " (Midgard v5)");
    backend_ = UniquePointer<mali_isa::MaliIsaMidgardBackend>::make(*services_.allocator, *services_.allocator, identity.product_id());
#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)
    // The 3D device; a GPU where it cannot be made (no memory) still runs chains for other users.
    graphics_ = UniquePointer<MaliMidgardGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<MaliMidgardGraphicsDevice>();
#endif
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<MaliMidgardGraphicsDevice>();   // (its chains end and its memory goes while the GPU still runs)
#endif
    backend_ = UniquePointer<mali_isa::MaliIsaMidgardBackend>();
    device_.stop();
    status_ = "stopped";
  }

  bool suspend() override { return !started_ || device_.suspend(); }
  bool resume() override { return !started_ || device_.resume(); }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return started_ ? backend_.get() : nullptr; }
#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)
  // The 3D device over the render passes of section 11; not offered in the AArch64 image (status file).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  bool running() const { return started_ && !device_.lost(); }
  MaliMidgardDevice& device() { return device_; }

 private:
  bool fail(const char* why) {
    status_ = why;
    return false;
  }

  // Section 4: three lines named "job", "mmu" and "gpu"; a node without interrupt-names lists them in that order.
  void describe_lines(MaliMidgardDevice::Config* config) const {
    static constexpr StringView kNames[MaliMidgardDevice::kLines] = {"job", "mmu", "gpu"};
    for (uint32_t line = 0; line < MaliMidgardDevice::kLines; ++line) {
      const driver::PlatformInterrupt* found = node_->interrupt(kNames[line]);
      if (!found && node_->interrupt_count == MaliMidgardDevice::kLines && node_->interrupts[line].name.empty()) found = &node_->interrupts[line];
      if (!found) continue;
      config->lines[line].present = true;
      config->lines[line].number = found->number;
      config->lines[line].level = found->level;
      config->lines[line].active_high = found->active_high;
    }
  }

  driver::DriverServices services_;
  const driver::PlatformDevice* node_;
  MaliMidgardProbe probe_;
  driver::MmioRegisterSpace window_storage_;
  MaliMidgardDevice device_;
  MaliMidgardDvfs dvfs_table_;
  OperatingPoint points_[MaliMidgardDvfs::kMaxPoints];
  UniquePointer<mali_isa::MaliIsaMidgardBackend> backend_;
#if defined(MALI_MIDGARD_GRAPHICS_DEVICE)
  UniquePointer<MaliMidgardGraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  FixedString<64> name_{"Arm Mali Midgard"};
  const char* status_ = "not started";
  bool started_ = false;
};

const char* MaliMidgardProbe::name() const { return instance_.name(); }
const char* MaliMidgardProbe::status() const { return instance_.running() ? "identified" : instance_.status(); }
bool MaliMidgardProbe::start() { return instance_.running(); }
bool MaliMidgardProbe::resume() { return instance_.running(); }

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.services.allocator || !context.services.time || !context.platform_device) [[unlikely]] return nullptr;
  return UniquePointer<driver::IDriverInstance>::make_as<MaliMidgardInstance>(*context.services.allocator, context);
}

}  // namespace

void register_mali_midgard(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "mali-midgard";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = kCompatible;
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::mali_midgard
