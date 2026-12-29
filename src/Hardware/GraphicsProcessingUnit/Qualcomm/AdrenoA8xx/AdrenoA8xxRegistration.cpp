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

// The A8xx unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md; docs/Hardware/Qualcomm/AdrenoA8xx.md sections 1 and 4).
//
// The GPU node carries `qcom,adreno-<chip id>` and the generic `qcom,adreno`, which the other Adreno units register too: the factory identifies the
// chip (section 1) and declines anything that is not an A8xx in the catalog, so the registry offers the node to the next unit. start() collects the
// resources of section 4 (the GMU node through `qcom,gmu`), maps the GPU, GMU and CX_MEM windows, asks the SoC provider for the services
// DriverServices does not carry (AdrenoA8xxRegistration.hpp) and starts the device. Every failure leaves nothing mapped, attached or on, and the
// status names its cause.
//
// Upper interfaces (DriverArchitecture.md section 4): probe() (identification for the GPU pool: the chip, that it runs; no memory of its own,
// no temperature in this block) and shader_backend() (the Ir3 compiler for the chip, by its slice-adjusted chip id) while the device runs. A
// chip the Ir3 table does not list (A845, A850: status file) runs without a shader backend. graphics_device() (AdrenoA8xxGraphicsDevice on ring 0
// in an address space of its own) in host builds only: the AArch64 kernel is built without floating-point registers, which the interface header
// needs (status file, integration request R3).
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegistration.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxGraphicsDevice.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a8xx {

namespace {

constexpr StringView kCompatible[] = {"qcom,adreno-44050001", "qcom,adreno-44070001", "qcom,adreno-44050a01", "qcom,adreno-44010000",
                                      "qcom,adreno-44060000", "qcom,adreno-44041400", "qcom,adreno-44051401", "qcom,adreno"};

// The SoC provider (a plain pointer with atomic loads and stores: constant-initialized, no guard needed).
IAdrenoA8xxSoc* g_soc = nullptr;

IAdrenoA8xxSoc* soc_provider() { return __atomic_load_n(&g_soc, __ATOMIC_ACQUIRE); }

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

class AdrenoA8xxDriver final : public driver::IDriverInstance {
 public:
  AdrenoA8xxDriver(const driver::DriverBindContext& context, const Identity& identity)
      : services_(context.services), node_(context.platform_device), identity_(identity), probe_(*this) {}
  ~AdrenoA8xxDriver() { stop(); }

  const char* name() const override { return "Qualcomm Adreno A8xx"; }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    const ChipInfo& chip = *identity_.chip;
    if (!services_.platform) [[unlikely]] return fail("no platform bus to find the GMU node (qcom,gmu)");
    // Section 4.
    const driver::PlatformDevice* gmu_node = find_gmu_node(*services_.platform, *node_);
    const ResourceStatus collected = collect_resources(chip, *node_, gmu_node, &resources_);
    if (collected != ResourceStatus::Ok) [[unlikely]] {
      status_.clear();
      (void)status_.append(resource_status_name(collected));
      if (resources_.missing) {
        (void)status_.append(": ");
        (void)status_.append(resources_.missing);
      }
      return false;
    }
    if (!services_.resources) [[unlikely]] return fail("no clock and power control for the GMU's clocks and power domains");
    if (!services_.firmware) [[unlikely]] return fail("no firmware source for the SQE and GMU images");
    driver::IRegisterSpace* gpu = driver::driver_register_space(services_, resources_.gpu.base, resources_.gpu.bytes, gpu_storage_);
    driver::IRegisterSpace* gmu = driver::driver_register_space(services_, resources_.gmu.base, resources_.gmu.bytes, gmu_storage_);
    driver::IRegisterSpace* cx_mem = driver::driver_register_space(services_, resources_.cx_mem.base, resources_.cx_mem.bytes, cx_storage_);
    if (!gpu || !gmu || !cx_mem) [[unlikely]] return fail("a register window (GPU, GMU or CX_MEM) could not be mapped");
    if (resources_.cx_mem.base < resources_.gpu.base) [[unlikely]] return fail("cx_mem lies below the GPU block (section 4 puts it above)");
    // The optional cx_dbgc region (the state capture's CX debug bus): a node without it, or one below the GPU block, captures without it.
    driver::IRegisterSpace* cx_dbgc = nullptr;
    if (resources_.cx_dbgc.bytes != 0 && resources_.cx_dbgc.base >= resources_.gpu.base) {
      cx_dbgc = driver::driver_register_space(services_, resources_.cx_dbgc.base, resources_.cx_dbgc.bytes, dbgc_storage_);
    }
    // The services of the SoC.
    IAdrenoA8xxSoc* soc = soc_provider();
    if (!soc) [[unlikely]] {
      return fail("no SoC services (GMU memory, GPU context bank, cmd-db, OPP tables): the SoC support unit has not installed them");
    }
    SocBinding binding;
    if (!soc->bind(*node_, resources_, &binding)) [[unlikely]] return fail("the SoC has no services for this GPU");
    bound_ = soc;
    binding.soc.resources = services_.resources;
    binding.soc.gmu_node = resources_.gmu_node;
    binding.soc.gpu_node = node_;
    DeviceConfig config;
    config.chip = &chip;
    config.chip_id = identity_.chip_id;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.interrupts = services_.interrupts;
    config.firmware = services_.firmware;
    config.gpu = gpu;
    config.gmu = gmu;
    config.gmu_offset = resources_.gmu_offset;
    config.cx_mem = cx_mem;
    config.cx_mem_offset = resources_.cx_mem.base - resources_.gpu.base;
    config.cx_dbgc = cx_dbgc;
    if (cx_dbgc) config.cx_dbgc_offset = resources_.cx_dbgc.base - resources_.gpu.base;
    config.smmu_bank = binding.smmu_bank;
    config.lines.has_gpu = config.lines.has_hfi = config.lines.has_gmu = true;
    config.lines.gpu = resources_.gpu_irq;
    config.lines.hfi = resources_.hfi_irq;
    config.lines.gmu = resources_.gmu_irq;
    config.lines.has_smmu = false;   // the context fault line is the SMMU unit's; the device polls the bank
    config.soc = binding.soc;
    config.ubwc = binding.ubwc;
    config.zap = binding.zap;
    config.ias = binding.ias;
    config.coherent_walk = binding.coherent_walk;
    config.preempt = binding.preempt;
    const DeviceStep step = device_.start(config);
    if (step != DeviceStep::None) [[unlikely]] {
      release_soc();
      status_.clear();
      (void)status_.append("start failed: ");
      (void)status_.append(device_step_name(step));
      if (step == DeviceStep::Firmware) {
        (void)status_.append(": ");
        (void)status_.append(firmware_status_name(device_.firmware_status()));
      } else if (step == DeviceStep::Gmu) {
        (void)status_.append(": ");
        (void)status_.append(gmu_prepare_status_name(device_.gmu_prepare().status));
      } else if (step == DeviceStep::Resume) {
        (void)status_.append(": ");
        (void)status_.append(adreno_gmu::resume_step_name(device_.gmu_resume().gmu.failed));
      } else if (step == DeviceStep::HwInit || step == DeviceStep::ZapRetry) {
        (void)status_.append(": ");
        (void)status_.append(cp_start_step_name(device_.cp_start().failed));
      }
      return false;
    }
    started_ = true;
    // The shader compiler for this chip (by the chip id with the slice count, as the Ir3 table lists it).
    backend_ = make_a8xx_shader_backend(*services_.allocator, device_.chip_id());
#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)
    start_graphics();
    running_status(!backend_ ? "running (no shader backend for this chip)" : graphics_ ? "running, 3D device" : "running, no 3D device");
#else
    running_status(backend_ ? "running" : "running (no shader backend for this chip)");
#endif
    return true;
  }

  IGpuProbe* probe() override { return &probe_; }
  gpu::IShaderBackend* shader_backend() override { return started_ ? backend_.get() : nullptr; }
#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  void stop() override {
    if (!started_) return;
    started_ = false;
#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)
    // The 3D device's memory and address space go before the device that maps them.
    graphics_ = UniquePointer<AdrenoA8xxGraphicsDevice>();
    queue_ = UniquePointer<AdrenoA8xxDeviceQueue>();
#endif
    backend_ = UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>();
    device_.stop();
    release_soc();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool drained = device_.suspend();
    (void)status_.assign(drained ? "suspended" : "suspended: the rings did not drain (their submissions failed)");
    return drained;
  }
  bool resume() override {
    if (!started_) return true;
    if (!device_.resume()) [[unlikely]] {
      status_.clear();
      (void)status_.append("lost: the resume failed at ");
      (void)status_.append(device_step_name(device_.failed_step()));
      return false;
    }
    running_status("running: resumed");
    return true;
  }

  AdrenoA8xxDevice* device() { return &device_; }

 private:
  // Identification for the GPU pool: the chip, and that it runs.
  class Probe final : public IGpuProbe {
   public:
    explicit Probe(AdrenoA8xxDriver& owner) : owner_(owner) {}
    const char* name() const override { return owner_.identity_.chip->name; }
    const char* status() const override { return owner_.started_ ? "identified" : owner_.status(); }
    // The pool's first contact: the device runs (start() brought it up), or this is not a GPU the probe can watch.
    bool start() override { return owner_.started_ && owner_.device_.state() == DeviceState::Running; }
    bool resume() override { return owner_.started_ && owner_.device_.state() == DeviceState::Running; }
    uint64_t vram_bytes() const override { return 0; }           // no memory of its own: the GPU uses system memory (UMA)
    int32_t temperature_millicelsius() override { return -1; }   // the SoC's TSENS sensors, not this block (status file)

   private:
    AdrenoA8xxDriver& owner_;
  };

  bool fail(const char* why) {
    (void)status_.assign(why);
    return false;
  }
  void release_soc() {
    if (bound_) bound_->unbind(*node_);
    bound_ = nullptr;
  }
#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)
  // The 3D device: its queue (an address space of its own on the device's context bank) and the device over it. A chip without a Mesa device
  // entry or an Ir3 entry (A845, A850), or memory running out, leaves the GPU running without one.
  void start_graphics() {
    if (!backend_) return;
    queue_ = UniquePointer<AdrenoA8xxDeviceQueue>::make(*services_.allocator, *services_.allocator, device_);
    if (!queue_ || !queue_->initialize()) [[unlikely]] {
      queue_ = UniquePointer<AdrenoA8xxDeviceQueue>();
      return;
    }
    graphics_ = UniquePointer<AdrenoA8xxGraphicsDevice>::make(*services_.allocator, *services_.allocator, device_.chip_id(), device_.gmem_bytes(),
                                                              *queue_);
    if (!graphics_ || !graphics_->initialize()) [[unlikely]] {
      graphics_ = UniquePointer<AdrenoA8xxGraphicsDevice>();
      queue_ = UniquePointer<AdrenoA8xxDeviceQueue>();
    }
  }
#endif
  void running_status(const char* what) {
    status_.clear();
    (void)status_.append(what);
    (void)status_.append(": ");
    (void)status_.append(identity_.chip->name);
    (void)status_.append(" chip ");
    append_hex(status_, device_.chip_id());
    (void)status_.append(device_.line_attached(0) ? ", interrupts" : ", polled");
  }

  driver::DriverServices services_;
  const driver::PlatformDevice* node_;
  Identity identity_;
  Resources resources_;
  driver::MmioRegisterSpace gpu_storage_, gmu_storage_, cx_storage_, dbgc_storage_;
  IAdrenoA8xxSoc* bound_ = nullptr;
  AdrenoA8xxDevice device_;
  Probe probe_;
  UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend_;
#if defined(ADRENO_A8XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA8xxDeviceQueue> queue_;
  UniquePointer<AdrenoA8xxGraphicsDevice> graphics_;
#endif
  FixedString<160> status_{"not started"};
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  if (!context.platform_device || !context.services.allocator || !context.services.time) [[unlikely]] {
    return UniquePointer<driver::IDriverInstance>();
  }
  const driver::PlatformDevice& node = *context.platform_device;
  StringView compatibles[driver::PlatformDevice::kMaxCompatibles];
  uint32_t count = 0;
  for (uint32_t i = 0; i < node.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) compatibles[count++] = node.compatible[i].view();
  Identity identity;
  if (identify(ArrayView<const StringView>(compatibles, count), &identity) != IdentifyStatus::Ok) {
    return UniquePointer<driver::IDriverInstance>();   // not an A8xx in the catalog: another unit's
  }
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA8xxDriver>(*context.services.allocator, context, identity);
}

}  // namespace

UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> make_a8xx_shader_backend(allocators::IAllocator& allocator, uint32_t chip_id) {
  const Optional<adreno_ir3::ChipInfo> isa = adreno_ir3::identify_chip(chip_id);
  if (!isa.has_value() || isa.value().generation != adreno_ir3::Generation::A8xx) [[unlikely]] {
    return UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>();
  }
  return UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend>::make(allocator, allocator, isa.value());
}

void set_adreno_a8xx_soc(IAdrenoA8xxSoc* soc) { __atomic_store_n(&g_soc, soc, __ATOMIC_RELEASE); }

AdrenoA8xxDevice* adreno_a8xx_device(driver::IDriverInstance& instance) { return static_cast<AdrenoA8xxDriver&>(instance).device(); }

void register_adreno_a8xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a8xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a8xx
