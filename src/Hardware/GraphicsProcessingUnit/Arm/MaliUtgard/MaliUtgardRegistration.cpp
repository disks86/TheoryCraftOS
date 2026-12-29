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

// The Mali Utgard unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14). One instance per GPU node: the node's first register
// range is the GPU region (4.1), its compatible picks the layout (1.2), its interrupts, clocks, resets, supply and power domain are named as in 4.2
// and 4.3, and its `operating-points` give the core clock's points (15.2). The instance runs a MaliUtgardDevice; status() says what came up.
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPpCompiler.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::mali_utgard {

namespace {

class MaliUtgardInstance final : public driver::IDriverInstance {
 public:
  explicit MaliUtgardInstance(const driver::DriverBindContext& context)
      : services_(context.services), node_(*context.platform_device), backend_(*context.services.allocator) {
    (void)status_.assign("not started");
  }
  ~MaliUtgardInstance() { stop(); }

  const char* name() const override { return "Arm Mali Utgard GPU"; }
  const char* status() const override { return status_.c_str(); }
  // The fragment-shader compiler (F4), for the family's graphics device; the vertex stage comes with the GP compiler (F3).
  gpu::IShaderBackend* shader_backend() override { return started_ ? &backend_ : nullptr; }
#if defined(MALI_UTGARD_GRAPHICS_DEVICE)
  // The 3D device over the jobs of sections 10 and 11; not offered in the AArch64 image (status file: integration request R5).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] return false;
#if defined(MALI_UTGARD_GRAPHICS_DEVICE)
    // The 3D device; a GPU where it cannot be made (no memory) still runs jobs for other users.
    graphics_ = UniquePointer<MaliUtgardGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<MaliUtgardGraphicsDevice>();
#endif
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(MALI_UTGARD_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<MaliUtgardGraphicsDevice>();   // (its memory goes while the GPU still runs)
#endif
    device_.stop();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = device_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: jobs did not end for suspend");
    return quiet;
  }

  bool resume() override {
    if (!started_) return true;
    if (!device_.resume()) [[unlikely]] {
      status_.clear();
      (void)status_.append("lost at resume: ");
      (void)status_.append(device_.failed_step());
      return false;
    }
    describe_running();
    return true;
  }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  [[nodiscard]] bool bring_up() {
    const Optional<Model> model = model_for_compatible(node_);
    if (!model) [[unlikely]] return fail("no Mali Utgard compatible");
    // 4.1: one region holds every unit (the binding has one `reg` entry).
    const driver::PlatformRange* range = node_.range_count != 0 ? &node_.ranges[0] : nullptr;
    if (!range || range->bytes == 0) [[unlikely]] return fail("no register region");
    driver::IRegisterSpace* region = driver::driver_register_space(services_, range->base, range->bytes, region_storage_);
    if (!region) [[unlikely]] return fail("the register region could not be mapped");
    // 15.2: the operating points, where the node lists them in the form the platform bus can read (`operating-points`, pairs of cells).
    points_ = OppTable{};
    points_note_ = nullptr;
    if (services_.platform) {
      ConstByteView bytes;
      if (services_.platform->property(node_, "operating-points", &bytes)) {
        const OppParse parsed = parse_operating_points(bytes, &points_);
        if (parsed != OppParse::Ok) [[unlikely]] points_note_ = opp_parse_name(parsed);
      } else if (services_.platform->property(node_, "operating-points-v2", &bytes)) {
        // The table is a node of its own whose entries are child nodes the platform bus does not describe (status file, R3).
        points_note_ = "operating-points-v2 not readable";
      }
    }
    MaliUtgardDevice::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.region = region;
    config.device = &node_;
    config.resources = services_.resources;
    config.interrupts = services_.interrupts;
    config.model = *model;
    config.operating_points = &points_;
    const MaliUtgardDevice::StartError error = device_.start(config);
    if (error != MaliUtgardDevice::StartError::None) [[unlikely]] {
      status_.clear();
      (void)status_.append(error == MaliUtgardDevice::StartError::Unsupported ? "not supported: " : "did not start: ");
      (void)status_.append(device_.failed_step());
      if (error == MaliUtgardDevice::StartError::Resources) {
        (void)status_.append(" (");
        (void)status_.append(driver::resource_status_name(device_.resource_status()));
        (void)status_.append(")");
      }
      return false;
    }
    describe_running();
    return true;
  }

  // "running: Mali-450 MP4 r1p0, interrupts, core clock 200-600 MHz".
  void describe_running() {
    const Topology& topology = device_.topology();
    const Version version = decode_version(device_.pp_version());
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(model_name(topology.model));
    (void)status_.append(" MP");
    (void)status_.append_uint(topology.pp_count);
    (void)status_.append(" r");
    (void)status_.append_uint(version.major);
    (void)status_.append("p");
    (void)status_.append_uint(version.minor);
    const bool gp_lines = device_.interrupt_driven(Pipe::Gp), pp_lines = device_.interrupt_driven(Pipe::Pp);
    (void)status_.append(gp_lines && pp_lines ? ", interrupts" : !gp_lines && !pp_lines ? ", polled" : ", partly polled");
    if (device_.frequency_scaling()) {
      const OppTable& table = points_;
      (void)status_.append(", core clock ");
      (void)status_.append_uint(table.points[0].hertz / 1'000'000);
      (void)status_.append("-");
      (void)status_.append_uint(table.points[table.count - 1].hertz / 1'000'000);
      (void)status_.append(" MHz");
    } else {
      (void)status_.append(", core clock as the firmware set it");
      if (points_note_) {
        (void)status_.append(" (");
        (void)status_.append(points_note_);
        (void)status_.append(")");
      }
    }
    if (device_.resources().assumed() != 0) (void)status_.append(", some resources left to the firmware");
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  MaliUtgardShaderBackend backend_;
  driver::MmioRegisterSpace region_storage_;
  OppTable points_;
  const char* points_note_ = nullptr;
  MaliUtgardDevice device_;
#if defined(MALI_UTGARD_GRAPHICS_DEVICE)
  UniquePointer<MaliUtgardGraphicsDevice> graphics_;   // (declared after the device it uses)
#endif
  FixedString<160> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<MaliUtgardInstance>(*services.allocator, context);
}

}  // namespace

void register_mali_utgard(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "mali-utgard";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = compatibles();
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::mali_utgard
