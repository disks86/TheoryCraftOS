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

// The VIP NPU unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14; VipNpu.md sections 1, 4 and 7.1).
//
// A VIP NPU is a Vivante GC core in the devicetree ("vivante,gc", the same binding as the GPUs: one register window, one level interrupt,
// the clocks reg, bus, core and shader, an optional reset and power domain), so this unit matches the same nodes as the GC unit at a higher
// priority. start() identifies the core first (VivVipDevice::start: powered just long enough to read the identity registers) and, for a
// core whose database entry has no NN cores (a GPU), one that is not in the NPU database or an NN v6 core, returns false with the core
// powered down again and nothing else touched: the host then offers the node to the GC unit.
//
// An NPU instance offers neural_processing_unit() (VivVipNpu over VivVipDevice). A watchdog thread calls the GC core's poll() every
// kWatchdogUs, so that the hang check and the runtime autosuspend run although no caller waits; where no thread can be started they run
// from the device's own calls. The vendor flop reset (16.3) is off: Linux runs these chips without it and no binding property selects it.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipNpu.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::viv_vip {

namespace {

constexpr StringView kCompatible[] = {"vivante,gc"};
// The GC unit registers the same pattern at priority 0.
constexpr int8_t kPriority = 1;
// Every MMIO register the GC core uses lies below 0x800 (its registration's check).
constexpr uint64_t kMinWindowBytes = 0x800;
constexpr uint64_t kWatchdogUs = 100'000;

class VivVipDriver final : public driver::IDriverInstance {
 public:
  explicit VivVipDriver(const driver::DriverBindContext& context) : services_(context.services), device_(*context.platform_device), stop_(false) {
    (void)name_.assign("Vivante VIP NPU ");
    (void)name_.append(device_.name.c_str());
    (void)status_.assign("not started");
  }
  ~VivVipDriver() { stop(); }

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    const driver::PlatformRange* range = device_.range_count != 0 ? &device_.ranges[0] : nullptr;
    if (!range || range->bytes < kMinWindowBytes) [[unlikely]] return fail("no register window of at least 0x800 bytes");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range->base, range->bytes, storage_);
    if (!registers) [[unlikely]] return fail("register window could not be mapped");
    power_ = UniquePointer<viv_gc::VivGcPower>::make(*services_.allocator, services_.resources, device_, *services_.time);
    npu_device_ = UniquePointer<VivVipDevice>::make(*services_.allocator, *services_.allocator);
    if (!power_ || !npu_device_) [[unlikely]] return fail("out of memory");

    VivVipDeviceConfig config;
    config.gpu.allocator = services_.allocator;
    config.gpu.time = services_.time;
    config.gpu.registers = registers;
    config.gpu.power = power_.get();
    config.gpu.interrupts = services_.interrupts;
    config.gpu.has_interrupt = device_.interrupt_count != 0;
    if (config.gpu.has_interrupt) {
      config.gpu.interrupt = device_.interrupts[0].number;
      config.gpu.interrupt_level = device_.interrupts[0].level;
      config.gpu.interrupt_active_high = device_.interrupts[0].active_high;
    }
    config.gpu.name = "vivante-vip";
    const DeviceStart started = npu_device_->start(config);
    if (started != DeviceStart::Done) [[unlikely]] {
      status_.clear();
      (void)status_.append(device_start_name(started));
      if (started == DeviceStart::GpuFailed) {
        (void)status_.append(": ");
        (void)status_.append(viv_gc::start_status_name(npu_device_->gpu_start_status()));
      }
      if ((started == DeviceStart::PowerFailed || started == DeviceStart::GpuFailed) && power_->failed_step()) {
        (void)status_.append(" (");
        (void)status_.append(power_->failed_step());
        (void)status_.append(")");
      }
      npu_device_ = UniquePointer<VivVipDevice>();
      power_ = UniquePointer<viv_gc::VivGcPower>();
      return false;
    }
    npu_ = UniquePointer<VivVipNpu>::make(*services_.allocator, *npu_device_, *services_.allocator);
    if (!npu_) [[unlikely]] {
      npu_device_->stop();
      npu_device_ = UniquePointer<VivVipDevice>();
      power_ = UniquePointer<viv_gc::VivGcPower>();
      return fail("out of memory");
    }
    started_ = true;
    stop_.reset();
    watchdog_ = kernel::spawn(&watchdog_main, this, "vivante-vip-watch");
    describe();
    return true;
  }

  void stop() override {
    if (watchdog_) {
      stop_.set();
      (void)kernel::join(watchdog_, 0);
      watchdog_ = nullptr;
    }
    if (!started_) return;
    started_ = false;
    npu_ = UniquePointer<VivVipNpu>();   // (drops its buffers while the core still runs)
    npu_device_->stop();
    npu_device_ = UniquePointer<VivVipDevice>();
    power_ = UniquePointer<viv_gc::VivGcPower>();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = npu_device_->suspend();
    (void)status_.assign(quiet ? "suspended" : "running: busy, not suspended");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    if (!npu_device_->resume()) [[unlikely]] {
      (void)status_.assign(npu_device_->status());
      return false;
    }
    describe();
    return true;
  }

  INeuralProcessingUnit* neural_processing_unit() override { return started_ ? npu_.get() : nullptr; }

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    npu_device_ = UniquePointer<VivVipDevice>();
    power_ = UniquePointer<viv_gc::VivGcPower>();
    return false;
  }

  // "running: C6 NN v8, 6 NN cores, 3 TP cores, MMUv2 secure, interrupts"
  void describe() {
    const VivVipChip& chip = npu_device_->chip();
    const viv_gc::VivGcGpu& gpu = npu_device_->gpu();
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(chip.entry ? chip.entry->id : "?");
    (void)status_.append(" NN v");
    (void)status_.append_uint(chip.nn_version);
    (void)status_.append(", ");
    (void)status_.append_uint(chip.nn_cores);
    (void)status_.append(" NN cores, ");
    (void)status_.append_uint(chip.tp_cores);
    (void)status_.append(" TP cores, ");
    (void)status_.append(gpu.identity().mmu == viv_gc::MmuVersion::V1 ? "MMUv1"
                         : gpu.identity().security == viv_gc::SecurityMode::KernelSecure ? "MMUv2 secure" : "MMUv2");
    (void)status_.append(gpu.interrupt_driven() ? ", interrupts" : ", polled");
    if (power_ && power_->status_note()) {
      (void)status_.append(", ");
      (void)status_.append(power_->status_note());
    }
    if (!watchdog_) (void)status_.append(", checked by its callers");
  }

  static void watchdog_main(void* context) {
    VivVipDriver* self = static_cast<VivVipDriver*>(context);
    while (!self->stop_.wait(kWatchdogUs)) self->npu_device_->gpu().poll();
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  driver::MmioRegisterSpace storage_;
  UniquePointer<viv_gc::VivGcPower> power_;   // (declared before the device, which uses it until it has stopped)
  UniquePointer<VivVipDevice> npu_device_;
  UniquePointer<VivVipNpu> npu_;
  kernel::Event stop_;
  kernel::Thread* watchdog_ = nullptr;
  FixedString<64> name_;
  FixedString<160> status_;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<VivVipDriver>(*services.allocator, context);
}

}  // namespace

void register_viv_vip(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "vivante-vip";
  description.kind = driver::DriverKind::NeuralProcessingUnit;
  description.compatible = ArrayView<const StringView>(kCompatible, 1);
  description.create = &create;
  description.priority = kPriority;
  (void)registry.add(description);
}

}  // namespace hardware::viv_vip
