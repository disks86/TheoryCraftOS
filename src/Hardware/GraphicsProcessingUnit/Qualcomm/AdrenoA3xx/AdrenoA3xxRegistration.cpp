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

// The AdrenoA3xx unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md). The GPU nodes carry a specific compatible
// ("qcom,adreno-320.2") followed by a generic one ("qcom,adreno"); the description lists the generic ones, and the factory reads the chip ID (1.2) and
// declines a node that is not an A3xx, so the A2xx/A4xx units sharing the generic compatibles get it instead.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxOcmem.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegistration.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a3xx {

namespace {

constexpr StringView kCompatible[] = {"qcom,adreno", "qcom,adreno-3xx", "amd,imageon", "qcom,kgsl-3d0"};
// The register window must reach the VBIF halt registers (0x3081).
constexpr uint64_t kMinWindowBytes = uint64_t{reg::kVbifXinHaltCtrl1 + 1} * 4;

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

// probe(): the chip's identity; GMEM is the only memory of its own and there is no temperature sensor (15.2).
class AdrenoA3xxProbe final : public IGpuProbe {
 public:
  explicit AdrenoA3xxProbe(const ChipInfo& chip) {
    (void)name_.append("Qualcomm Adreno ");
    (void)name_.append(chip.name + 1);   // "A320" -> "320"
  }
  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return "identified"; }
  bool start() override { return true; }
  bool resume() override { return true; }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  FixedString<32> name_;
};

class AdrenoA3xxDriver final : public driver::IDriverInstance {
 public:
  AdrenoA3xxDriver(const driver::DriverBindContext& context, const ChipConfig& chip)
      : services_(context.services), device_(*context.platform_device), chip_(chip), firmware_(*context.services.allocator), probe_(*chip.info) {
    (void)name_.append("Qualcomm Adreno ");
    (void)name_.append(chip.info->name + 1);
    (void)status_.assign("not started");
  }
  ~AdrenoA3xxDriver() { stop(); }

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] return false;
    started_ = true;
    return true;
  }
  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<AdrenoA3xxGraphicsDevice>();   // (its memory is released while the GPU still runs)
#endif
    gpu_.stop();
    ocmem_ = UniquePointer<AdrenoA3xxOcmem>();   // (frees the GPU's range)
    power_ = UniquePointer<AdrenoA3xxPower>();
    firmware_.release();
    (void)status_.assign("stopped");
  }
  bool suspend() override {
    if (!started_) return true;
    const bool ok = gpu_.suspend();
    (void)status_.assign(ok ? "suspended" : "running: work did not finish or the GPU did not idle for suspend");
    return ok;
  }
  bool resume() override {
    if (!started_) return true;
    gpu_.resume();
    (void)status_.assign("running: resumed");
    return true;
  }
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)
  // The 3D device on the GMEM renderer (11); not offered in the AArch64 image (status file, R5).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  AdrenoA3xxGpu& gpu() { return gpu_; }
  // GMEM is usable: inside the GPU, or allocated from OCMEM.
  bool gmem_available() const { return !chip_.info->gmem_in_ocmem || (ocmem_ && ocmem_->allocated()); }

 private:
  bool fail(const char* why, const char* detail = nullptr) {
    (void)status_.assign(why);
    if (detail) (void)status_.append(detail);
    ocmem_ = UniquePointer<AdrenoA3xxOcmem>();
    power_ = UniquePointer<AdrenoA3xxPower>();
    firmware_.release();
    return false;
  }

  [[nodiscard]] bool bring_up() {
    const char* missing = "";
    PowerPlan plan;
    const PlanError planned = plan_power(device_, chip_, &plan, &missing);
    if (planned == PlanError::MissingClock) [[unlikely]] return fail("bad node: no clock ", missing);
    if (planned == PlanError::NoIommu) [[unlikely]] return fail("bad node: no iommus reference (9.1)");
    // 4: the window by name, else the first.
    const driver::PlatformRange* range = device_.range("kgsl_3d0_reg_memory");
    if (!range && device_.range_count > 0) range = &device_.ranges[0];
    if (!range || range->bytes < kMinWindowBytes) [[unlikely]] return fail("bad node: register window missing or too small");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range->base, range->bytes, window_);
    if (!registers) [[unlikely]] return fail("registers could not be mapped");

    OperatingPoints points;
    bool points_from_clock = false;
    if (!read_points(&points, &points_from_clock)) [[unlikely]] return fail("bad node: no usable operating points");

    const FirmwareStatus loaded = firmware_.load(services_.firmware, *chip_.info);
    if (loaded != FirmwareStatus::Ok) [[unlikely]] {
      (void)status_.assign(loaded == FirmwareStatus::BadImage ? "bad firmware: qcom/" : "no firmware: qcom/");
      (void)status_.append(firmware_.failed_name());
      firmware_.release();
      return false;
    }

    power_ = UniquePointer<AdrenoA3xxPower>::make(*services_.allocator, services_.resources, device_, plan);
    if (!power_) [[unlikely]] return fail("out of memory");
    // 7 step 2, 9.5: GMEM from OCMEM. Without it the GPU still runs command streams; rendering is then bypass only (GMEM_SIZE 0).
    ocmem_error_ = nullptr;
    if (chip_.info->gmem_in_ocmem) set_up_ocmem();

    GpuConfig config;
    config.registers = registers;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    const driver::PlatformInterrupt* line = device_.interrupt("kgsl_3d0_irq");
    if (!line && device_.interrupt_count > 0) line = &device_.interrupts[0];
    config.has_interrupt = line != nullptr;
    if (line) {
      config.interrupt = line->number;
      config.level = line->level;
      config.active_high = line->active_high;
    }
    config.power = power_.get();
    config.chip = chip_;
    config.firmware = &firmware_;
    config.points = points;
    if (ocmem_ && ocmem_->allocated()) config.gmem_ocmem_offset = ocmem_->gpu_offset();
    const AdrenoA3xxGpu::StartError error = gpu_.start(config);
    if (error != AdrenoA3xxGpu::StartError::None) [[unlikely]] {
      switch (error) {
        case AdrenoA3xxGpu::StartError::Power:
          (void)status_.assign("no power: ");
          (void)status_.append(power_step_name(power_->failed_step()));
          (void)status_.append(" ");
          (void)status_.append(driver::resource_status_name(power_->failed_status()));
          break;
        case AdrenoA3xxGpu::StartError::Init:
          (void)status_.assign("bring-up: ");
          (void)status_.append(init_error_name(gpu_.init_error()));
          break;
        case AdrenoA3xxGpu::StartError::OutOfMemory: (void)status_.assign("out of memory"); break;
        default: (void)status_.assign("bad configuration"); break;
      }
      ocmem_ = UniquePointer<AdrenoA3xxOcmem>();
      power_ = UniquePointer<AdrenoA3xxPower>();
      firmware_.release();
      return false;
    }
#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)
    // The 3D device: GMEM rendering with the chip's GMEM, or bypass only when an A330 / A305B got none from OCMEM. A GPU where it cannot be made
    // (no memory, an internal program that does not compile) still runs command streams.
    graphics_ = UniquePointer<AdrenoA3xxGraphicsDevice>::make(*services_.allocator, *services_.allocator, gpu_, chip_,
                                                                gmem_available() ? chip_.info->gmem_bytes : 0u);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<AdrenoA3xxGraphicsDevice>();
#endif
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(chip_.info->name);
    (void)status_.append(" chip ");
    append_hex(status_, chip_.chip_id);
    (void)status_.append(", pm4 ");
    append_hex(status_, firmware_.pm4_version());
    (void)status_.append(gpu_.interrupt_driven() ? ", interrupts" : ", polled");
    if (points_from_clock) (void)status_.append(", operating-points-v2 not read: core clock rate used");
    if (power_->firmware_power()) (void)status_.append(", power left to the firmware");
#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)
    if (!graphics_) (void)status_.append(", no 3D device (out of memory)");
#endif
    if (chip_.info->gmem_in_ocmem && ocmem_error_) {
      (void)status_.append(", no GMEM: ");
      (void)status_.append(ocmem_error_);
    }
    return true;
  }

  // The OCMEM controller of the GPU node's `sram` reference: the node itself when it is a controller, else (the reference names the controller's
  // GMEM child, which the bus does not list: it has no compatible) the controller found by its compatible.
  const driver::PlatformDevice* ocmem_controller() const {
    ConstByteView sram;
    if (!services_.platform || !services_.platform->property(device_, "sram", &sram) || sram.size() < 4) return nullptr;
    const uint32_t phandle = uint32_t{sram[0]} << 24 | uint32_t{sram[1]} << 16 | uint32_t{sram[2]} << 8 | sram[3];
    const driver::PlatformDevice* node = services_.platform->by_phandle(phandle);
    if (node && ocmem_region_count(*node) != 0) return node;
    static constexpr StringView kControllers[] = {ocmem::kMsm8974, ocmem::kMsm8226};
    for (const StringView compatible : kControllers) {
      const driver::PlatformDevice* controller = services_.platform->find_compatible(compatible);
      if (controller && controller->enabled) return controller;
    }
    return nullptr;
  }

  // 9.5: maps the controller's `ctrl` window and allocates the chip's GMEM size from offset 0. Sets ocmem_error_ when it cannot.
  void set_up_ocmem() {
    const driver::PlatformDevice* controller = ocmem_controller();
    if (!controller) [[unlikely]] {
      ocmem_error_ = "no OCMEM node (sram)";
      return;
    }
    const driver::PlatformRange* ctrl = controller->range("ctrl");
    const driver::PlatformRange* mem = controller->range("mem");
    if (!ctrl || !mem || ctrl->bytes < ocmem::kCtrlBytes) [[unlikely]] {
      ocmem_error_ = "OCMEM node without ctrl/mem windows";
      return;
    }
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, ctrl->base, ctrl->bytes, ocmem_window_);
    if (!registers) [[unlikely]] {
      ocmem_error_ = "OCMEM registers could not be mapped";
      return;
    }
    ocmem_ = UniquePointer<AdrenoA3xxOcmem>::make(*services_.allocator, *registers, services_.resources, *controller, mem->bytes);
    if (!ocmem_) [[unlikely]] {
      ocmem_error_ = "out of memory";
      return;
    }
    const AdrenoA3xxOcmem::Error error = ocmem_->allocate_gpu(chip_.info->gmem_bytes);
    if (error != AdrenoA3xxOcmem::Error::None) [[unlikely]] {
      ocmem_error_ = ocmem_error_name(error);
      ocmem_ = UniquePointer<AdrenoA3xxOcmem>();
    }
  }

  // 4: `operating-points` (v1); with only a v2 table, the core clock's current rate (R2); none: the A320 default.
  [[nodiscard]] bool read_points(OperatingPoints* points, bool* from_clock) {
    ConstByteView property;
    const bool has_v1 = services_.platform && services_.platform->property(device_, "operating-points", &property);
    if (has_v1) return parse_operating_points_v1(property, points) == OppStatus::Ok;
    *points = OperatingPoints();
    ConstByteView v2;
    if (services_.platform && services_.platform->property(device_, "operating-points-v2", &v2) && services_.resources) {
      const uint64_t rate = services_.resources->clock_rate(device_, "core");
      const uint64_t rate_alt = rate ? rate : services_.resources->clock_rate(device_, "core_clk");
      if (rate_alt != 0) {
        points->points[0].hertz = rate_alt;
        points->count = 1;
        points->from_clock = true;
        *from_clock = true;
        return true;
      }
    }
    if (chip_.a320()) {
      points->points[0].hertz = kA320DefaultHz;
      points->count = 1;
      return true;
    }
    return false;
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  ChipConfig chip_;
  driver::MmioRegisterSpace window_;
  AdrenoA3xxFirmware firmware_;
  driver::MmioRegisterSpace ocmem_window_;
  UniquePointer<AdrenoA3xxPower> power_;   // (before the GPU, which uses it until it has stopped)
  UniquePointer<AdrenoA3xxOcmem> ocmem_;   // GMEM on A330 / A305B; null when not set up
  const char* ocmem_error_ = nullptr;
  AdrenoA3xxGpu gpu_;
#if defined(ADRENO_A3XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA3xxGraphicsDevice> graphics_;   // (declared after the GPU it uses)
#endif
  AdrenoA3xxProbe probe_;
  FixedString<32> name_;
  FixedString<160> status_;
  bool started_ = false;
};

}  // namespace

ChipConfig chip_of_node(const driver::DriverServices& services, const driver::PlatformDevice& device) {
  ConstByteView chipid;
  if (services.platform && !services.platform->property(device, "qcom,chipid", &chipid)) chipid = ConstByteView();
  const Optional<uint32_t> id = chip_id_of(device, chipid);
  return id.has_value() ? chip_config(id.value()) : ChipConfig();
}

UniquePointer<driver::IDriverInstance> create_adreno_a3xx(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  const ChipConfig chip = chip_of_node(services, *context.platform_device);
  if (!chip.valid()) return UniquePointer<driver::IDriverInstance>();   // another Adreno generation, or a chip ID of no known A3xx
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA3xxDriver>(*services.allocator, context, chip);
}

void register_adreno_a3xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a3xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create_adreno_a3xx;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a3xx
