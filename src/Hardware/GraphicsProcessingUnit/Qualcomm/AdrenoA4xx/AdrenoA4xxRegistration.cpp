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

// The A4xx unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md; docs/Hardware/Qualcomm/AdrenoA4xx.md 1, 4).
//
// Mainline nodes carry a specific compatible ("qcom,adreno-430.2") and the generic "qcom,adreno"; the vendor (KGSL) nodes carry "qcom,kgsl-3d0" and a
// `qcom,chipid` property. The generic names are shared with the other Adreno units, so the factory reads the chip ID and declines (returns null) for
// anything that is not an A4xx in the catalog: the registry then offers the node to the next unit.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegistration.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a4xx {

namespace {

constexpr StringView kCompatible[] = {"qcom,adreno-405.0", "qcom,adreno-418.0", "qcom,adreno-420.0", "qcom,adreno-430.0", "qcom,adreno-430.1",
                                      "qcom,adreno-430.2", "qcom,adreno",       "qcom,kgsl-3d0"};
constexpr uint64_t kMinWindowBytes = 0x10000;   // the register map reaches dword 0x3081 (VBIF_XIN_HALT_CTRL1); A405's window is exactly 64 KiB

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

class AdrenoA4xxDriver final : public driver::IDriverInstance {
 public:
  AdrenoA4xxDriver(const driver::DriverBindContext& context, const ChipInfo& chip)
      : services_(context.services), device_(context.platform_device), chip_(chip) {}
  ~AdrenoA4xxDriver() { stop(); }

  const char* name() const override { return "Qualcomm Adreno A4xx"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    const driver::PlatformDevice& node = *device_;
    const driver::PlatformRange* window = node.range("kgsl_3d0_reg_memory");
    if (!window && node.range_count > 0) window = &node.ranges[0];
    if (!window || window->bytes < kMinWindowBytes) [[unlikely]] return fail("no register window (64 KiB or more) in the node");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, window->base, window->bytes, storage_);
    if (!registers) [[unlikely]] return fail("the register window could not be mapped");
    if (!services_.resources) [[unlikely]] return fail("no clock and power control for the GPU's clocks, supplies and power domain");
    if (!services_.firmware) [[unlikely]] return fail("no firmware source for a420_pm4.fw and a420_pfp.fw");
    AdrenoA4xxGpu::Config config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.registers = registers;
    config.resources = services_.resources;
    config.firmware = services_.firmware;
    config.interrupts = services_.interrupts;
    config.device = &node;
    config.chip = &chip_;
    const driver::PlatformInterrupt* line = node.interrupt("kgsl_3d0_irq");
    if (!line && node.interrupt_count > 0) line = &node.interrupts[0];
    config.has_interrupt = line != nullptr;
    if (line) {
      config.interrupt = line->number;
      config.level = line->level;
      config.active_high = line->active_high;
    }
    config.iommu = node.reference(driver::PlatformReferenceKind::Iommu, StringView()) != nullptr;
    build_opp_table(node, services_.platform, chip_, &config.opps);   // (B4: `operating-points`, else the section 4 points)
    // The shader-memory window of the crash dump: its own resource (A405, A420 vendor nodes), or 64 KiB at +0x20000 inside a register window that
    // reaches that far (A430, A418). Without either the dump leaves shader memory out.
    config.shader_memory = nullptr;
    const driver::PlatformRange* shader = node.range("kgsl_3d0_shader_memory");
    if (shader && shader->bytes >= kShaderMemoryBytes) {
      config.shader_memory = driver::driver_register_space(services_, shader->base, kShaderMemoryBytes, shader_storage_);
    } else if (registers->length() >= kShaderMemoryOffset + kShaderMemoryBytes && services_.allocator) {
      shader_window_ = UniquePointer<driver::RegisterWindow>::make(*services_.allocator, *registers, kShaderMemoryOffset, kShaderMemoryBytes);
      config.shader_memory = shader_window_.get();
    }
    const GpuStartError error = gpu_.start(config);
    if (error != GpuStartError::None) [[unlikely]] {
      status_.clear();
      (void)status_.append(gpu_start_error_name(error));
      if (error == GpuStartError::Power) {
        (void)status_.append(": ");
        (void)status_.append(power_step_name(gpu_.last_power_failure()));
      } else if (error == GpuStartError::Init || error == GpuStartError::Cp) {
        (void)status_.append(": ");
        (void)status_.append(init_error_name(gpu_.last_init_failure()));
      }
      return false;
    }
    started_ = true;
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(part_name(chip_.part));
    (void)status_.append(" chip ");
    append_hex(status_, chip_.chip_id);
    (void)status_.append(gpu_.interrupt_driven() ? ", interrupts" : ", polled");
#if defined(ADRENO_A4XX_GRAPHICS_DEVICE)
    // The 3D device (K2). The GPU runs without it when its programs or memory cannot be had; the status says so.
    if (services_.allocator) {
      graphics_ = UniquePointer<AdrenoA4xxGraphicsDevice>::make(*services_.allocator, *services_.allocator, gpu_);
      if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_.reset();
    }
    (void)status_.append(graphics_ ? (graphics_->tiled() ? ", 3D device (GMEM)" : ", 3D device (system memory)") : ", no 3D device");
#endif
    return true;
  }

#if defined(ADRENO_A4XX_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(ADRENO_A4XX_GRAPHICS_DEVICE)
    graphics_.reset();   // (its memory is the GPU's: it goes first)
#endif
    gpu_.stop();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = gpu_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: the ring did not drain for suspend");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    gpu_.resume();
    (void)status_.assign(gpu_.broken() ? "broken: recovery failed" : "running: resumed");
    return !gpu_.broken();
  }

  AdrenoA4xxGpu* gpu() { return started_ ? &gpu_ : nullptr; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice* device_;
  const ChipInfo& chip_;
  driver::MmioRegisterSpace storage_;
  driver::MmioRegisterSpace shader_storage_;
  UniquePointer<driver::RegisterWindow> shader_window_;
  AdrenoA4xxGpu gpu_;
#if defined(ADRENO_A4XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA4xxGraphicsDevice> graphics_;
#endif
  FixedString<160> status_{"not started"};
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.platform_device || !context.services.allocator || !context.services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  const ChipInfo* chip = chip_for_node(*context.platform_device, context.services.platform);
  if (!chip) return UniquePointer<driver::IDriverInstance>();   // not an A4xx in the catalog: another unit's
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA4xxDriver>(*context.services.allocator, context, *chip);
}

}  // namespace

const ChipInfo* chip_for_node(const driver::PlatformDevice& node, const driver::IPlatformBus* bus) {
  for (uint32_t i = 0; i < node.compatible_count; ++i) {
    const Optional<uint32_t> id = chip_id_from_compatible(node.compatible[i].view());
    if (id) return find_chip(*id);
  }
  ConstByteView property;
  if (bus && bus->property(node, kChipIdProperty, &property)) {
    const Optional<uint32_t> id = chip_id_from_property(property);
    if (id) return find_chip(*id);
  }
  return nullptr;
}

AdrenoA4xxGpu* adreno_a4xx_gpu(driver::IDriverInstance& instance) { return static_cast<AdrenoA4xxDriver&>(instance).gpu(); }

void register_adreno_a4xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a4xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a4xx
