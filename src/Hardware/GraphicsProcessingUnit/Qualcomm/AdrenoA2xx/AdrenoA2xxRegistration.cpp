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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegistration.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::adreno_a2xx {

namespace {

constexpr StringView kCompatible[] = {"qcom,adreno", "amd,imageon", "qcom,kgsl-3d0"};
constexpr StringView kRegisterRangeName = "kgsl_3d0_reg_memory", kInterruptName = "kgsl_3d0_irq";
// The window must reach RBBM_STATUS and the context registers up to SQ_VS_PROGRAM (0x21f7).
constexpr uint64_t kMinWindowBytes = uint64_t{reg::kSqVsProgram + 1} * 4;
constexpr uint32_t kMaxClocks = driver::PlatformDevice::kMaxReferences;

void append_hex(FixedString<160>& text, uint32_t value) {
  static constexpr char kDigits[] = "0123456789abcdef";
  (void)text.append("0x");
  for (int shift = 28; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

// probe(): the identity. A2xx has no memory of its own (GMEM is an on-chip tile buffer, reported through parameter()) and no temperature sensor (15).
class AdrenoA2xxProbe final : public IGpuProbe {
 public:
  void set(const ChipInfo& chip) {
    name_.clear();
    (void)name_.append("Qualcomm Adreno ");
    (void)name_.append(chip.name + 1);   // "A220" -> "220"
  }
  const char* name() const override { return name_.empty() ? "Qualcomm Adreno 2xx" : name_.c_str(); }
  const char* status() const override { return "identified"; }
  bool start() override { return true; }
  bool resume() override { return true; }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  FixedString<32> name_;
};

class AdrenoA2xxDriver final : public driver::IDriverInstance, public IGpuPower {
 public:
  AdrenoA2xxDriver(const driver::DriverBindContext& context, const NodeIdentity& identity)
      : services_(context.services), device_(*context.platform_device), identity_(identity), firmware_(*context.services.allocator),
        backend_(*context.services.allocator) {
    if (identity_.kind == NodeId::Known) probe_.set(identity_.chip.info());
    (void)status_.assign("not started");
  }
  ~AdrenoA2xxDriver() { stop(); }

  const char* name() const override { return probe_.name(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!bring_up()) [[unlikely]] {
      tear_down();
      return false;
    }
    started_ = true;
    return true;
  }

  void stop() override {
    if (!started_) return;
    started_ = false;
    tear_down();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_ || !gpu_) return true;
    const GpuError error = gpu_->suspend();
    if (error != GpuError::None) [[unlikely]] {
      (void)status_.assign("suspend failed: ");
      (void)status_.append(gpu_error_name(error));
      return false;
    }
    clocks_off();
    (void)status_.assign("suspended");
    return true;
  }

  bool resume() override {
    if (!started_ || !gpu_) return true;
    if (!clocks_on()) [[unlikely]] return false;
    const GpuError error = gpu_->resume();
    if (error != GpuError::None) [[unlikely]] {
      (void)status_.assign("lost on resume: ");
      (void)status_.append(gpu_error_name(error));
      return false;
    }
    (void)status_.assign("running: resumed");
    return true;
  }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
  // The TGSI to ir2 compiler (L2): it keeps no state of the GPU, so it is offered whenever the GPU runs.
  gpu::IShaderBackend* shader_backend() override { return started_ ? &backend_ : nullptr; }
#if defined(ADRENO_A2XX_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  // IGpuPower (runtime idle, 15): the GPU's clocks, from its own mutex.
  bool power_on() override { return clocks_on(); }
  void power_off() override { clocks_off(); }

 private:
  // The housekeeping thread: the hang check, completions whose interrupt was lost, and the runtime-idle power-down, every 10 ms. Without threads (early
  // boot, host tests without them) the GPU's wait() does the same work.
  static void housekeeping_main(void* context) {
    AdrenoA2xxDriver* self = static_cast<AdrenoA2xxDriver*>(context);
    while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
      self->gpu_->poll();
      kernel::sleep_us(kHousekeepingUs);
    }
  }

  static bool on_interrupt(void* context) { return static_cast<AdrenoA2xxGpu*>(context)->handle_interrupt(); }
  static void on_work(void* context) { static_cast<AdrenoA2xxGpu*>(context)->process_completions(); }

  bool fail(const char* why, const char* detail = nullptr) {
    (void)status_.assign(why);
    if (detail) {
      (void)status_.append(": ");
      (void)status_.append(detail);
    }
    return false;
  }

  // Every clock the node lists, in order; the rate on "core", else "core_clk" (4, 15). Without a resource provider the firmware's clocks are used as
  // they are. False: status_ says which, and every clock enabled here is off again.
  [[nodiscard]] bool clocks_on() {
    if (!services_.resources) return true;
    kernel::ScopedMutex guard(clock_mutex_);
    if (clocks_running_) return true;   // (runtime idle and resume both ask)
    enabled_ = 0;
    for (const driver::PlatformReference& reference : device_.reference_view()) {
      if (reference.kind != driver::PlatformReferenceKind::Clock) continue;
      const driver::ResourceStatus s = services_.resources->clock_enable(device_, reference.name.view());
      if (s != driver::ResourceStatus::Ok) [[unlikely]] {
        clocks_off_locked();
        return fail("clock", reference.name.c_str());
      }
      if (enabled_ < kMaxClocks) clock_names_[enabled_++] = &reference;
    }
    const StringView rate_clock = device_.reference(driver::PlatformReferenceKind::Clock, "core")       ? StringView("core")
                                  : device_.reference(driver::PlatformReferenceKind::Clock, "core_clk") ? StringView("core_clk")
                                                                                                        : StringView();
    if (!rate_clock.empty()) {
      const driver::ResourceStatus s = services_.resources->clock_set_rate(device_, rate_clock, kDefaultMaxFrequencyHz);
      // A fixed clock cannot be set: it runs at what the board gives it.
      if (s != driver::ResourceStatus::Ok && s != driver::ResourceStatus::Unsupported) [[unlikely]] {
        clocks_off_locked();
        return fail("clock rate", driver::resource_status_name(s));
      }
    }
    clocks_running_ = true;
    return true;
  }

  void clocks_off() {
    if (!services_.resources) return;
    kernel::ScopedMutex guard(clock_mutex_);
    clocks_off_locked();
  }

  void clocks_off_locked() {
    clocks_running_ = false;
    while (enabled_ != 0) {
      --enabled_;
      (void)services_.resources->clock_disable(device_, clock_names_[enabled_]->name.view());
    }
  }

  [[nodiscard]] bool bring_up() {
    if (!services_.allocator || !services_.time) [[unlikely]] return fail("no allocator or time source");
    const driver::PlatformRange* range = device_.range(kRegisterRangeName);
    if (!range && device_.range_count == 1) range = &device_.ranges[0];
    if (!range || range->bytes < kMinWindowBytes) [[unlikely]] return fail("no register range (kgsl_3d0_reg_memory)");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range->base, range->bytes, window_);
    if (!registers) [[unlikely]] return fail("registers could not be mapped");
    if (!clocks_on()) [[unlikely]] return false;
    // The chip: from the node, else read from the GPU (KGSL numbering; the per-SoC corrections need the machine, which a node does not tell).
    if (identity_.kind == NodeId::NoId) {
      IdRegisters id;
      id.periphid1 = registers->read32(reg::byte(reg::kRbbmPeriphid1));
      id.periphid2 = registers->read32(reg::byte(reg::kRbbmPeriphid2));
      id.patch_release = registers->read32(reg::byte(reg::kRbbmPatchRelease));
      const uint32_t chip_id = kgsl_chip_id(id, Soc::Unknown);
      const Optional<ChipIdentity> chip = identify_kgsl(chip_id);
      if (!chip) [[unlikely]] {
        (void)status_.assign("not an A2xx: chip ");
        append_hex(status_, chip_id);
        return false;
      }
      identity_.chip = *chip;
      identity_.kind = NodeId::Known;
      probe_.set(identity_.chip.info());
    }
    const FirmwareError fw = firmware_.load(services_.firmware, identity_.chip);
    if (fw != FirmwareError::None) [[unlikely]] {
      (void)status_.assign(fw == FirmwareError::MissingPm4 || fw == FirmwareError::MissingPfp ? "no firmware: qcom/" : "bad firmware: qcom/");
      (void)status_.append(firmware_.missing_name());
      if (fw == FirmwareError::NoSource) (void)status_.assign("no firmware source");
      if (fw == FirmwareError::OutOfMemory) (void)status_.assign("out of memory");
      return false;
    }
    gpu_ = UniquePointer<AdrenoA2xxGpu>::make(*services_.allocator, *registers, *services_.time, *services_.allocator);
    if (!gpu_) [[unlikely]] return fail("out of memory");
    gpu_->set_power(this);
    const GpuError error = gpu_->initialize(identity_.chip, firmware_);
    if (error != GpuError::None) [[unlikely]] return fail("init failed", gpu_error_name(error));
    // The thread half first, then the line (an interrupt that comes at once finds its work set up). Neither is required: without them the unit polls.
    (void)work_.start("adreno-a2xx", &on_work, gpu_.get());
    gpu_->set_work(&work_);
    const driver::PlatformInterrupt* line = device_.interrupt(kInterruptName);
    if (!line && device_.interrupt_count == 1) line = &device_.interrupts[0];
    attached_ = line && services_.interrupts && services_.interrupts->attach(line->number, line->level, line->active_high, &on_interrupt, gpu_.get(), "adreno-a2xx");
    if (attached_) line_ = line->number;
    gpu_->set_interrupt_attached(attached_);
    __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
    housekeeping_ = kernel::spawn(&housekeeping_main, this, "adreno-a2xx-hk");   // (none: wait() does the housekeeping)
#if defined(ADRENO_A2XX_GRAPHICS_DEVICE)
    // The 3D device on the GMEM renderer; a GPU where it cannot be made (no memory) still offers the rest.
    graphics_ = UniquePointer<AdrenoA2xxGraphicsDevice>::make(*services_.allocator, *services_.allocator, *gpu_, backend_);
    if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<AdrenoA2xxGraphicsDevice>();
#endif
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(identity_.chip.info().name);
    (void)status_.append(" chip ");
    append_hex(status_, identity_.chip.chip_id);
    (void)status_.append(firmware_.supports_protection() ? ", protected mode" : ", legacy microcode (no protected mode)");
    (void)status_.append(attached_ ? ", interrupts" : ", polled");
    return true;
  }

  // Undoes bring_up() from wherever it got to.
  void tear_down() {
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
    if (housekeeping_) {
      (void)kernel::join(housekeeping_, 0);
      housekeeping_ = nullptr;
    }
#if defined(ADRENO_A2XX_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<AdrenoA2xxGraphicsDevice>();   // (its memory is unmapped from the GPU, which is still running)
#endif
    if (attached_) services_.interrupts->detach(line_, &on_interrupt, gpu_.get());
    attached_ = false;
    work_.stop();
    if (gpu_) gpu_->shutdown();
    gpu_ = UniquePointer<AdrenoA2xxGpu>();
    firmware_.release();
    clocks_off();
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  NodeIdentity identity_;
  driver::MmioRegisterSpace window_;
  AdrenoA2xxFirmware firmware_;   // (before the GPU, which uploads from it until it has stopped)
  UniquePointer<AdrenoA2xxGpu> gpu_;
  AdrenoA2xxShaderBackend backend_;
#if defined(ADRENO_A2XX_GRAPHICS_DEVICE)
  UniquePointer<AdrenoA2xxGraphicsDevice> graphics_;   // (declared after the GPU and the compiler it uses)
#endif
  driver::DeferredWork work_;
  AdrenoA2xxProbe probe_;
  const driver::PlatformReference* clock_names_[kMaxClocks] = {};
  uint32_t enabled_ = 0;
  kernel::Mutex clock_mutex_;
  bool clocks_running_ = false;
  kernel::Thread* housekeeping_ = nullptr;
  bool stopping_ = false;
  uint32_t line_ = 0;
  bool attached_ = false;
  bool started_ = false;
  FixedString<160> status_;
};

UniquePointer<driver::IDriverInstance> create_adreno_a2xx(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  ConstByteView chipid;
  if (!services.platform || !services.platform->property(*context.platform_device, "qcom,chipid", &chipid)) chipid = ConstByteView();
  const NodeIdentity identity = identify_node(*context.platform_device, chipid);
  if (identity.kind == NodeId::OtherChip) return UniquePointer<driver::IDriverInstance>();   // the A3xx and later units take it
  return UniquePointer<driver::IDriverInstance>::make_as<AdrenoA2xxDriver>(*services.allocator, context, identity);
}

}  // namespace

NodeIdentity identify_node(const driver::PlatformDevice& device, ConstByteView chipid) {
  NodeIdentity result;
  Optional<uint32_t> id;
  for (uint32_t i = 0; i < device.compatible_count && !id; ++i) id = chip_id_from_compatible(device.compatible[i].view());
  if (!id && !chipid.empty()) id = chip_id_from_property(chipid);
  if (!id) return result;   // NoId
  const Optional<ChipIdentity> chip = identify_device_tree(*id);
  if (!chip) {
    result.kind = NodeId::OtherChip;
    return result;
  }
  result.kind = NodeId::Known;
  result.chip = *chip;
  return result;
}

void register_adreno_a2xx(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "adreno-a2xx";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, sizeof(kCompatible) / sizeof(kCompatible[0]));
  description.create = &create_adreno_a2xx;
  (void)registry.add(description);
}

}  // namespace hardware::adreno_a2xx
