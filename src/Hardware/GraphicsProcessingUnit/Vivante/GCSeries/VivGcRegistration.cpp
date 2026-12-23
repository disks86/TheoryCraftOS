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

// The Vivante GC unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md; GCSeries.md section 4).
//
// Every GC core of a SoC is a devicetree node of its own ("vivante,gc": one register window, one level interrupt, the clocks reg, bus,
// core and shader, an optional reset line and power domain), and each node gets an instance that runs one VivGcGpu: cores share nothing
// in this driver (one ring, MMU context and event set per core), so no node needs another one to start.
//
// What an instance offers upward: probe(), the IGpuProbe of the core (its identity; it has no memory of its own and no temperature
// sensor), and on a core with a 3D pipe shader_backend(), the TGSI compiler for the core's identity (VivGcShaderBackend.hpp), and
// graphics_device(), the core's IGraphicsDevice (VivGcGraphicsDevice.hpp) - except on AArch64, where the interface header cannot be built
// with the kernel's flags yet (status file, integration request R4).
//
// A watchdog thread calls VivGcGpu::poll() every kWatchdogUs, so that the hang check (500 ms) and the runtime autosuspend (200 ms) run
// although no caller waits; where no thread can be started they run from the device's own calls (submit, wait, poll), as before.
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcShaderBackend.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::viv_gc {

namespace {

constexpr StringView kCompatible[] = {"vivante,gc"};
// Every MMIO register this unit reads or writes lies below 0x800 (the highest is FE_AUTO_FLUSH at 0x670); the devicetree example maps 0x4000.
constexpr uint64_t kMinWindowBytes = 0x800;
static_assert(reg::kFeAutoFlush + 4 <= kMinWindowBytes);
constexpr uint64_t kWatchdogUs = 100'000;

// The running cores by pipe number (section 17): a slot is taken with a compare-exchange when a core starts and cleared before it stops.
VivGcGpu* g_cores[kMaxPipes] = {};

[[nodiscard]] bool claim_pipe(VivGcGpu* gpu, uint32_t* pipe) {
  for (uint32_t i = 0; i < kMaxPipes; ++i) {
    VivGcGpu* nobody = nullptr;
    if (__atomic_compare_exchange_n(&g_cores[i], &nobody, gpu, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      *pipe = i;
      return true;
    }
  }
  return false;
}

void append_hex(FixedString<160>& text, uint32_t value, uint32_t digits) {
  static constexpr char kDigits[] = "0123456789abcdef";
  for (int shift = static_cast<int>(digits) * 4 - 4; shift >= 0; shift -= 4) (void)text.push_back(kDigits[(value >> shift) & 0xF]);
}

// The core as a GPU that is identified and watched (section 1): its name and that it answers. GC cores use the system's memory (no VRAM)
// and have no temperature sensor of their own (section 15: thermal limits come from the SoC's sensors as a cooling device).
class VivGcProbe final : public IGpuProbe {
 public:
  explicit VivGcProbe(VivGcGpu& gpu) : gpu_(gpu) {}
  void set_name(const char* name) { name_ = name; }
  const char* name() const override { return name_; }
  const char* status() const override { return gpu_.started() ? "identified" : gpu_.status(); }
  bool start() override { return gpu_.started(); }
  bool resume() override { return gpu_.started(); }
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  VivGcGpu& gpu_;
  const char* name_ = "Vivante GC";
};

class VivGcDriver final : public driver::IDriverInstance {
 public:
  explicit VivGcDriver(const driver::DriverBindContext& context)
      : services_(context.services), device_(*context.platform_device), probe_(gpu_), watch_stop_(false) {
    (void)name_.assign("Vivante GC ");
    (void)name_.append(device_.name.c_str());
    (void)status_.assign("not started");
  }
  ~VivGcDriver() { stop(); }

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }

  bool start() override {
    if (started_) return true;
    if (!claim_pipe(&gpu_, &pipe_)) [[unlikely]] {
      (void)status_.assign("not started: four GC cores run already (pipes 0..3)");
      return false;
    }
    const driver::PlatformRange* range = device_.range_count != 0 ? &device_.ranges[0] : nullptr;
    if (!range || range->bytes < kMinWindowBytes) [[unlikely]] return fail("no register window of at least 0x800 bytes");
    driver::IRegisterSpace* registers = driver::driver_register_space(services_, range->base, range->bytes, storage_);
    if (!registers) [[unlikely]] return fail("register window could not be mapped");
    power_ = UniquePointer<VivGcPower>::make(*services_.allocator, services_.resources, device_, *services_.time);
    if (!power_) [[unlikely]] return fail("out of memory");

    VivGcGpuConfig config;
    config.allocator = services_.allocator;
    config.time = services_.time;
    config.registers = registers;
    config.power = power_.get();
    config.interrupts = services_.interrupts;
    config.has_interrupt = device_.interrupt_count != 0;
    if (config.has_interrupt) {
      config.interrupt = device_.interrupts[0].number;
      config.interrupt_level = device_.interrupts[0].level;
      config.interrupt_active_high = device_.interrupts[0].active_high;
    }
    config.name = "vivante-gc";
    const StartStatus started = gpu_.start(config);
    if (started != StartStatus::Done) [[unlikely]] {
      status_.clear();
      (void)status_.append(start_status_name(started));
      if (started == StartStatus::PowerFailed && power_->failed_step()) {
        (void)status_.append(" (");
        (void)status_.append(power_->failed_step());
        (void)status_.append(")");
      }
      power_ = UniquePointer<VivGcPower>();
      release_pipe();
      return false;
    }
    // The shader compiler for this core's identity; a core without a 3D pipe (2D or VG only) has none. Without memory for it the core
    // still runs (2D, jobs), it only offers no compiler.
    const VivGc3dCaps caps = gc3d_caps(gpu_.identity());
    if (caps.has(MesaFeature::Pipe3d)) backend_ = UniquePointer<VivGcShaderBackend>::make(*services_.allocator, *services_.allocator, caps);
#if defined(VIV_GC_GRAPHICS_DEVICE)
    // The 3D device over the compiler; a core where it cannot be made (no memory, no 3D pipe) still offers the rest.
    if (backend_ && backend_->ready()) {
      graphics_ = UniquePointer<VivGcGraphicsDevice>::make(*services_.allocator, *services_.allocator, gpu_, *backend_);
      if (graphics_ && !graphics_->initialize()) [[unlikely]] graphics_ = UniquePointer<VivGcGraphicsDevice>();
    }
#endif
    started_ = true;
    watch_stop_.reset();
    watchdog_ = kernel::spawn(&watchdog_main, this, "vivante-gc-watch");
    describe();
    return true;
  }

  void stop() override {
    if (watchdog_) {
      watch_stop_.set();
      (void)kernel::join(watchdog_, 0);
      watchdog_ = nullptr;
    }
    if (!started_) return;
    started_ = false;
#if defined(VIV_GC_GRAPHICS_DEVICE)
    graphics_ = UniquePointer<VivGcGraphicsDevice>();   // (its memory is unmapped from the core, which is still running)
#endif
    backend_ = UniquePointer<VivGcShaderBackend>();
    release_pipe();
    gpu_.stop();
    power_ = UniquePointer<VivGcPower>();
    (void)status_.assign("stopped");
  }

  bool suspend() override {
    if (!started_) return true;
    const bool quiet = gpu_.suspend();
    (void)status_.assign(quiet ? "suspended" : "running: busy, not suspended");
    return quiet;
  }
  bool resume() override {
    if (!started_) return true;
    if (!gpu_.resume()) [[unlikely]] {
      (void)status_.assign(gpu_.status());
      return false;
    }
    describe();
    return true;
  }

  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
  gpu::IShaderBackend* shader_backend() override { return started_ && backend_ && backend_->ready() ? backend_.get() : nullptr; }
#if defined(VIV_GC_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

 private:
  bool fail(const char* why) {
    (void)status_.assign(why);
    power_ = UniquePointer<VivGcPower>();
    release_pipe();
    return false;
  }
  void release_pipe() { __atomic_store_n(&g_cores[pipe_], static_cast<VivGcGpu*>(nullptr), __ATOMIC_RELEASE); }

  // "running: GC2000 r5108, MMUv1, interrupts" and what was left as the firmware set it.
  void describe() {
    const VivGcIdentity& id = gpu_.identity();
    probe_name_.clear();
    (void)probe_name_.append("Vivante ");
    (void)probe_name_.append(model_name(id.model));
    (void)probe_name_.append(" r");
    append_hex(probe_name_, id.revision, 4);
    probe_.set_name(probe_name_.c_str());
    status_.clear();
    (void)status_.append("running: ");
    (void)status_.append(model_name(id.model));
    (void)status_.append(" r");
    append_hex(status_, id.revision, 4);
    (void)status_.append(id.mmu == MmuVersion::V1 ? ", MMUv1" : id.security == SecurityMode::KernelSecure ? ", MMUv2 secure" : ", MMUv2");
    (void)status_.append(gpu_.interrupt_driven() ? ", interrupts" : ", polled");
    (void)status_.append(", pipe ");
    (void)status_.append_uint(pipe_);
    if (power_ && power_->status_note()) {
      (void)status_.append(", ");
      (void)status_.append(power_->status_note());
    }
    if (!watchdog_) (void)status_.append(", checked by its callers");   // no thread: the hang check runs in submit/wait/poll only
  }

  static void watchdog_main(void* context) {
    VivGcDriver* self = static_cast<VivGcDriver*>(context);
    while (!self->watch_stop_.wait(kWatchdogUs)) self->gpu_.poll();
  }

  driver::DriverServices services_;
  const driver::PlatformDevice& device_;
  driver::MmioRegisterSpace storage_;
  UniquePointer<VivGcPower> power_;   // (declared before the core, which uses it until it has stopped)
  VivGcGpu gpu_;
  VivGcProbe probe_;
  UniquePointer<VivGcShaderBackend> backend_;
#if defined(VIV_GC_GRAPHICS_DEVICE)
  UniquePointer<VivGcGraphicsDevice> graphics_;   // (declared after the compiler it uses)
#endif
  kernel::Event watch_stop_;
  kernel::Thread* watchdog_ = nullptr;
  FixedString<64> name_;
  FixedString<160> status_;
  FixedString<160> probe_name_;
  uint32_t pipe_ = 0;
  bool started_ = false;
};

UniquePointer<driver::IDriverInstance> create(const driver::DriverBindContext& context) {
  const driver::DriverServices& services = context.services;
  if (!context.platform_device || !services.allocator || !services.time) [[unlikely]] return UniquePointer<driver::IDriverInstance>();
  return UniquePointer<driver::IDriverInstance>::make_as<VivGcDriver>(*services.allocator, context);
}

}  // namespace

VivGcGpu* viv_gc_core(uint32_t pipe) { return pipe < kMaxPipes ? __atomic_load_n(&g_cores[pipe], __ATOMIC_ACQUIRE) : nullptr; }

void register_viv_gc(driver::DriverRegistry& registry) {
  driver::DriverDescription description;
  description.name = "vivante-gc";
  description.kind = driver::DriverKind::Gpu;
  description.compatible = ArrayView<const StringView>(kCompatible, 1);
  description.create = &create;
  (void)registry.add(description);
}

}  // namespace hardware::viv_gc
