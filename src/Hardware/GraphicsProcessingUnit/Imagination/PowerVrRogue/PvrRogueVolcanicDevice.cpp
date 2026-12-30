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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicRegisters.hpp"

namespace hardware::pvr_rogue {

namespace {
// Section 9: the default page size is the CPU page size (4 KiB on every port, code 0); the GENERAL_NON4K heap keeps its default of 16 KiB (code 1).
constexpr uint32_t kDefaultPageCode = 0, kNon4kPageCode = 1;
constexpr uint32_t kHwrRestartFlags = static_cast<uint32_t>(vfwif::RGXFWIF_HWR_FW_FAULT | vfwif::RGXFWIF_HWR_RESTART_REQUESTED);
}  // namespace

MulticoreError read_volcanic_multicore(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info, MulticoreInfo* out) {
  MulticoreInfo result;
  result.core[0] = MulticoreCore{0, true, true, true, true, true};
  if (!info.has(VFeature::GpuMulticoreSupport)) {
    *out = result;
    return MulticoreError::None;
  }
  result.read = true;
  const uint32_t count = static_cast<uint32_t>(vreg::kMulticoreDomain_GpuCount.take(registers.read32(vreg::kMulticoreDomain)));
  if (count == 0 || count > kMaxMulticoreCores) [[unlikely]] {
    *out = result;   // (one core reported)
    return MulticoreError::TooManyCores;
  }
  const uint32_t multicore = registers.read32(vreg::kMulticore);
  const uint32_t primary = static_cast<uint32_t>(vreg::kMulticore_Id.take(multicore));
  const uint32_t ids = static_cast<uint32_t>(vreg::kMulticore_PrimaryCoreId.take(multicore));
  result.cores = count;
  for (uint32_t i = 0; i < count; ++i) {
    const bool member = ((ids >> (3 * i)) & 7) == primary;
    result.core[i] = MulticoreCore{static_cast<uint8_t>(i), member && i == primary, member, member, member, member};
  }
  *out = result;
  return MulticoreError::None;
}

uint32_t volcanic_slc_size_kib(driver::IRegisterSpace& registers, const PvrRogueVolcanicInfo& info) {
  if (info.has(VFeature::SlcSizeAdjustment)) return static_cast<uint32_t>(vreg::kSlcStatus2_SlcSizeInKb.take(registers.read64(vreg::kSlcStatus2)));
  return info.value(VValue::SlcSizeInKilobytes);
}

PvrRogueVolcanicDeviceStatistics PvrRogueVolcanicDevice::statistics() const {
  PvrRogueVolcanicDeviceStatistics out = stats_;
  out.restart_requests = __atomic_load_n(&restart_requests_, __ATOMIC_RELAXED);
  out.context_resets = __atomic_load_n(&context_resets_, __ATOMIC_RELAXED);
  out.page_faults = __atomic_load_n(&page_faults_, __ATOMIC_RELAXED);
  out.fwccb_other = __atomic_load_n(&fwccb_other_, __ATOMIC_RELAXED);
  out.safety_events = __atomic_load_n(&safety_events_, __ATOMIC_RELAXED);
  return out;
}

// --- Interrupts and the deferred work (section 14).

bool PvrRogueVolcanicDevice::interrupt_routine(void* context) {
  PvrRogueVolcanicDevice* device = static_cast<PvrRogueVolcanicDevice*>(context);
  const VolcanicInterruptSample sample = device->runtime_->on_interrupt(__atomic_load_n(&device->powered_, __ATOMIC_ACQUIRE));
  if (!sample.ours) return false;   // not this device's (the line may be shared)
  if (sample.deferred) device->work_.signal();
  return true;
}

void PvrRogueVolcanicDevice::work_routine(void* context) {
  PvrRogueVolcanicDevice* device = static_cast<PvrRogueVolcanicDevice*>(context);
  if (__atomic_exchange_n(&device->work_running_, true, __ATOMIC_ACQ_REL)) {
    device->work_.signal();   // (running already, on another thread: one more run afterwards)
    return;
  }
  if (__atomic_load_n(&device->fw_ready_, __ATOMIC_ACQUIRE)) {
    // RGXSafetyEventHandler first (its reason is reported, the firmware recovers by itself), then the firmware CCB.
    if (device->runtime_->pending_safety_events() != 0 && device->runtime_->handle_safety_events() != VolcanicResetReason::None) {
      __atomic_add_fetch(&device->safety_events_, 1u, __ATOMIC_RELAXED);
    }
    (void)device->runtime_->drain_fwccb(*device);
  }
  __atomic_store_n(&device->work_running_, false, __ATOMIC_RELEASE);
}

void PvrRogueVolcanicDevice::on_fwccb(const VolcanicCommand& command) {
  const VolcanicFwccbEvent event = decode_volcanic_fwccb(command);
  switch (event.kind) {
    case VolcanicFwccbKind::RequestGpuRestart:
      __atomic_add_fetch(&restart_requests_, 1u, __ATOMIC_RELAXED);
      __atomic_store_n(&restart_requested_, true, __ATOMIC_RELEASE);   // done by poll(), which holds mutex_
      break;
    case VolcanicFwccbKind::ContextResetNotification: __atomic_add_fetch(&context_resets_, 1u, __ATOMIC_RELAXED); break;
    case VolcanicFwccbKind::ContextFwPfNotification: __atomic_add_fetch(&page_faults_, 1u, __ATOMIC_RELAXED); break;
    default: __atomic_add_fetch(&fwccb_other_, 1u, __ATOMIC_RELAXED); break;
  }
}

void PvrRogueVolcanicDevice::service_interrupts() {
  // Polled: the fast routine runs here (only while the core is powered: an unclocked register bank may not answer).
  if (!__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE) && __atomic_load_n(&powered_, __ATOMIC_ACQUIRE) && runtime_) {
    if (runtime_->on_interrupt(true).deferred) work_.signal();
  }
  if (!__atomic_load_n(&work_running_, __ATOMIC_ACQUIRE)) (void)work_.pump();
}

void PvrRogueVolcanicDevice::poll_hook(void* context) { static_cast<PvrRogueVolcanicDevice*>(context)->service_interrupts(); }

void PvrRogueVolcanicDevice::housekeeping_main(void* context) {
  PvrRogueVolcanicDevice* device = static_cast<PvrRogueVolcanicDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

void PvrRogueVolcanicDevice::attach_line() {
  if (__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE) || !config_.has_interrupt || !config_.interrupts) return;
  const bool attached = config_.interrupts->attach(config_.interrupt, config_.level, config_.active_high, &interrupt_routine, this, "pvr-volcanic");
  __atomic_store_n(&irq_attached_, attached, __ATOMIC_RELEASE);
  __atomic_store_n(&line_works_, attached, __ATOMIC_RELEASE);
}

void PvrRogueVolcanicDevice::detach_line() {
  if (!__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE)) return;
  config_.interrupts->detach(config_.interrupt, &interrupt_routine, this);   // (returns once no core is inside the routine)
  __atomic_store_n(&irq_attached_, false, __ATOMIC_RELEASE);
}

// --- Bring-up (section 7).

DeviceError PvrRogueVolcanicDevice::boot_firmware() {
  // The flag the firmware sets once it runs: cleared first, so that the 5 s wait sees this boot (the objects keep their contents across a power cycle).
  objects_.sysinit().write(vfwif::Sysinit::bFirmwareStarted, 0);
  (void)heap_.take_flush_flags();   // (a firmware that has not started holds nothing in its MMU caches)
  VolcanicStartConfig start;
  start.info = &info_;
  start.catalogue_physical = heap_.catalogue_physical();
  start.code_gpu_address = image_.code_gpu_address();
  start.default_page_code = kDefaultPageCode;
  start.non4k_page_code = kNon4kPageCode;
  start.meta_slave_boot = config_.meta_slave_boot;
  volcanic_error_ = start_volcanic(*config_.registers, *config_.time, start);
  if (volcanic_error_ != VolcanicError::None) [[unlikely]] return DeviceError::StartFailed;
  // Checklist step 7 (the boot stage stays in the runtime for the report).
  const FwStatus booted = runtime_->wait_for_boot();
  boot_stage_ = runtime_->boot_stage();   // (kept for the report after the runtime is gone)
  if (booted != FwStatus::Ok) [[unlikely]] {
    stop_core();   // a firmware that does not boot is stopped again
    return DeviceError::BootTimeout;
  }
  // Probe step 4: what the firmware wrote into OSINIT.sRGXCompChecks.
  compat_ = runtime_->check_compatibility(config_.build, bvnc_);
  if (compat_ != VolcanicCompat::Ok) [[unlikely]] {
    stop_core();
    return DeviceError::Incompatible;
  }
  __atomic_store_n(&fw_ready_, true, __ATOMIC_RELEASE);
  return DeviceError::None;
}

void PvrRogueVolcanicDevice::stop_core() {
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  const VolcanicError error = stop_volcanic(*config_.registers, *config_.time, info_);
  if (error != VolcanicError::None) [[unlikely]] {
    volcanic_error_ = error;
    // The stop left the core as it was: every unit in reset (the platform may not be able to cut the power).
    config_.registers->write64(vreg::kSoftReset, vreg::kSoftReset_MaskAll);
    (void)config_.registers->read64(vreg::kSoftReset);
  }
}

void PvrRogueVolcanicDevice::arm_watchdog() {
  watchdog_armed_ = true;
  next_watchdog_us_ = config_.time->now_us() + kWatchdogPeriodUs;
  last_executed_ = runtime_->kccb_commands_executed();
  stall_count_ = 0;
}

DeviceError PvrRogueVolcanicDevice::read_firmware_file() {
  // Section 8, "File name": the DDK's names in its order (a native, unsigned build).
  VolcanicFirmwareNames names;
  if (!volcanic_firmware_names(bvnc_, false, false, names)) [[unlikely]] return DeviceError::BadConfig;
  firmware_name_ = names.names[0];
  if (!config_.firmware) return DeviceError::NoFirmware;   // (ordinary: no file system on this image yet)
  file_bytes_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!file_bytes_) [[unlikely]] return DeviceError::OutOfMemory;
  StringView views[3];
  for (uint32_t i = 0; i < names.count; ++i) views[i] = names.names[i].view();
  uint32_t used = 0;
  // (read() also fails when the copy cannot be allocated: that reads as a missing file, as on every other unit)
  if (!config_.firmware->read_first(ArrayView<const StringView>(views, names.count), *file_bytes_, &used)) return DeviceError::NoFirmware;
  firmware_name_ = names.names[used];
  return DeviceError::None;
}

DeviceError PvrRogueVolcanicDevice::setup_firmware() {
  // Checklist steps 1 and 2: CORE_ID, the DDK tables, the register window.
  volcanic_error_ = identify_volcanic(*config_.registers, info_);
  bvnc_ = read_volcanic_bvnc(*config_.registers);
  if (volcanic_error_ == VolcanicError::WindowTooSmall) [[unlikely]] return DeviceError::BadConfig;
  if (volcanic_error_ != VolcanicError::None) [[unlikely]] return DeviceError::UnsupportedCore;
  // Step 3: the file, checked against the driver's build and the full BVNC.
  const DeviceError read = read_firmware_file();
  if (read != DeviceError::None) return read;
  PvrRogueVolcanicFirmwareFile file;
  firmware_error_ = file.open(file_bytes_->view(), bvnc_, info_.processor(), config_.build);
  if (firmware_error_ != VolcanicFirmwareError::None) [[unlikely]] return DeviceError::BadFirmware;
  header_ = file.header();
  firmware_warnings_ = file.warnings();
  // The `core` clock rate goes to the firmware (32-bit fields).
  const uint64_t rate = config_.core_clock_hz != 0 ? config_.core_clock_hz : config_.power->core_clock_rate();
  if (rate == 0) [[unlikely]] return DeviceError::NoClockRate;
  if (rate > UINT32_MAX) [[unlikely]] return DeviceError::BadConfig;
  core_clock_hz_ = static_cast<uint32_t>(rate);
  // Step 4: the heap (40-bit physical bus on every Volcanic core, section 1), the image in its sub-heaps.
  memory_error_ = heap_.initialize(info_.processor(), 40, true, info_.has(VFeature::MhParity));
  if (memory_error_ != FwMemoryError::None) [[unlikely]] return DeviceError::OutOfMemory;
  const VolcanicImageStatus image = image_.create(heap_, file, info_);
  if (!image.ok()) [[unlikely]] {
    firmware_error_ = image.firmware;
    memory_error_ = image.memory;
    return image.memory != FwMemoryError::None ? DeviceError::OutOfMemory : DeviceError::BadFirmware;
  }
  // Step 5: the init structures and CCBs.
  VolcanicFwInitInputs inputs;
  inputs.info = &info_;
  inputs.core_clock_hz = core_clock_hz_;
  inputs.soc_clock_hz = config_.soc_clock_hz;
  inputs.active_pm_latency_ms = config_.active_pm_latency_ms;
  inputs.available_spu_mask = config_.available_spu_mask;
  inputs.log_type = config_.log_type;
  init_error_ = objects_.create(heap_, inputs);
  if (init_error_ == VolcanicInitError::SpuMask) [[unlikely]] return DeviceError::BadConfig;
  if (init_error_ != VolcanicInitError::None) [[unlikely]] return DeviceError::OutOfMemory;
  runtime_ = UniquePointer<PvrRogueVolcanicFwRuntime>::make(allocator_, *config_.registers, *config_.time, objects_);
  if (!runtime_) [[unlikely]] return DeviceError::OutOfMemory;
  runtime_->set_poll_hook(PollHook{&poll_hook, this});
  file_bytes_ = UniquePointer<ByteBuffer>();   // (the image keeps its own copies for a hard reset)
  return DeviceError::None;
}

void PvrRogueVolcanicDevice::teardown() {
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  detach_line();
  __atomic_store_n(&line_works_, false, __ATOMIC_RELEASE);
  work_.stop();
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  watchdog_armed_ = false;
  runtime_ = UniquePointer<PvrRogueVolcanicFwRuntime>();
  objects_.destroy();
  image_.destroy();
  heap_.shutdown();
  file_bytes_ = UniquePointer<ByteBuffer>();
  if (config_.power) config_.power->power_off();
}

DeviceError PvrRogueVolcanicDevice::fail_start(DeviceError error) {
  teardown();
  return error;
}

DeviceError PvrRogueVolcanicDevice::start(const PvrRogueVolcanicDeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return DeviceError::None;
  if (!config.registers || !config.time || !config.power || config.registers->length() < kMinRegisterBytes) [[unlikely]] return DeviceError::BadConfig;
  config_ = config;
  volcanic_error_ = VolcanicError::None;
  firmware_error_ = VolcanicFirmwareError::None;
  memory_error_ = FwMemoryError::None;
  init_error_ = VolcanicInitError::None;
  compat_ = VolcanicCompat::Ok;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&lost_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&restart_requested_, false, __ATOMIC_RELEASE);
  suspended_ = false;
  users_ = 0;
  stats_ = PvrRogueVolcanicDeviceStatistics();
  restart_requests_ = context_resets_ = page_faults_ = fwccb_other_ = safety_events_ = 0;
  // The resources and power (the register window is the caller's).
  power_error_ = config_.power->configure();
  if (power_error_ == PowerError::None) power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] return fail_start(DeviceError::NoPower);
  const DeviceError setup = setup_firmware();
  if (setup != DeviceError::None) [[unlikely]] return fail_start(setup);
  // Probe step 3: RGXStart and the boot wait.
  (void)work_.start("pvr-volcanic", &work_routine, this);   // (false: pumped from the waits and poll())
  const DeviceError boot = boot_firmware();
  if (boot != DeviceError::None) [[unlikely]] return fail_start(boot);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  // Section 3: the domain's cores and the SLC size (informational: a failure leaves one core reported).
  multicore_error_ = read_volcanic_multicore(*config_.registers, info_, &multicore_);
  slc_kib_ = volcanic_slc_size_kib(*config_.registers, info_);
  // Probe step 5: a pending interrupt acknowledged (its events sampled for the deferred work), then the line.
  if (runtime_->on_interrupt(true).deferred) work_.signal();
  attach_line();
  // The runtime-PM reference dropped (autosuspend after 50 ms); the watchdog is armed only when the firmware comes up from power-off or a reset.
  idle_since_us_ = config_.time->now_us();
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "pvr-volcanic");
  return DeviceError::None;
}

void PvrRogueVolcanicDevice::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_load_n(&started_, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  if (powered_ && !lost_ && power_off_locked() != DeviceError::None) [[unlikely]] {
    // The firmware did not go idle: stopped without it (it is being taken away whatever it does).
    detach_line();
    stop_core();
    __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  }
  teardown();
}

// --- Power (section 15).

DeviceError PvrRogueVolcanicDevice::force_idle() {
  const uint64_t start = config_.time->now_us();
  for (;;) {
    const FwStatus status = runtime_->request_forced_idle(VolcanicForceIdle::ForceIdle);
    if (status == FwStatus::TimedOut) [[unlikely]] {
      // The DDK tells the firmware that the host stopped waiting (without waiting for that either).
      (void)runtime_->send(volcanic_force_idle_command(VolcanicForceIdle::HostTimeout), nullptr);
      return DeviceError::PowerTimeout;
    }
    if (status != FwStatus::Ok) [[unlikely]] return DeviceError::PowerTimeout;
    if (runtime_->pow_state() == VolcanicPowState::ForcedIdle) return DeviceError::None;
    ++stats_.power_refusals;   // busy: asked again until the timeout
    if (config_.time->now_us() - start >= kCommandTimeoutUs) [[unlikely]] return DeviceError::PowerRefused;
    config_.time->delay_us(kPowerSyncPollUs);
  }
}

void PvrRogueVolcanicDevice::cancel_forced_idle() { (void)runtime_->request_forced_idle(VolcanicForceIdle::CancelForcedIdle); }

DeviceError PvrRogueVolcanicDevice::power_off_locked() {
  if (!powered_) return DeviceError::None;
  watchdog_armed_ = false;
  const DeviceError idle = force_idle();
  if (idle != DeviceError::None) [[unlikely]] {
    if (idle == DeviceError::PowerRefused) cancel_forced_idle();
    arm_watchdog();
    return idle;
  }
  const FwStatus off = runtime_->request_power_off(true);
  if (off != FwStatus::Ok || runtime_->pow_state() != VolcanicPowState::Off) [[unlikely]] {
    if (off == FwStatus::Ok) ++stats_.power_refusals;
    cancel_forced_idle();   // the core stays powered: let the firmware go on
    arm_watchdog();
    return off == FwStatus::Ok ? DeviceError::PowerRefused : DeviceError::PowerTimeout;
  }
  // RGXStop step 1 marks the GPU unpowered before the handler could look at it again.
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  detach_line();
  stop_core();
  config_.power->power_off();
  return DeviceError::None;
}

DeviceError PvrRogueVolcanicDevice::power_on_locked() {
  if (powered_) return DeviceError::None;
  power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] return DeviceError::NoPower;
  const DeviceError boot = boot_firmware();
  if (boot != DeviceError::None) [[unlikely]] {
    config_.power->power_off();
    return boot;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  if (runtime_->on_interrupt(true).deferred) work_.signal();
  attach_line();
  arm_watchdog();
  idle_since_us_ = config_.time->now_us();
  return DeviceError::None;
}

DeviceError PvrRogueVolcanicDevice::acquire() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (suspended_) [[unlikely]] return DeviceError::Suspended;
  const DeviceError error = power_on_locked();
  if (error != DeviceError::None) [[unlikely]] return error;
  if (!watchdog_armed_) arm_watchdog();   // (powered since the probe, which does not arm it: the first user does)
  ++users_;
  return DeviceError::None;
}

void PvrRogueVolcanicDevice::release() {
  kernel::ScopedMutex guard(mutex_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ == 0) idle_since_us_ = config_.time->now_us();
}

bool PvrRogueVolcanicDevice::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return true;
  if (lost_) {
    suspended_ = true;
    return true;
  }
  if (power_off_locked() != DeviceError::None) [[unlikely]] return false;
  suspended_ = true;
  return true;
}

DeviceError PvrRogueVolcanicDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return DeviceError::NotStarted;
  suspended_ = false;
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (users_ == 0) {
    idle_since_us_ = config_.time->now_us();
    return DeviceError::None;   // powered again by the next acquire()
  }
  return power_on_locked();
}

void PvrRogueVolcanicDevice::autosuspend_locked() {
  if (!powered_ || users_ != 0) return;
  if (config_.time->now_us() - idle_since_us_ < kAutosuspendUs) return;
  if (runtime_->pow_state() != VolcanicPowState::Idle || !runtime_->kccb_empty()) return;   // the firmware is not idle yet
  if (power_off_locked() == DeviceError::None) {
    ++stats_.autosuspends;
    return;
  }
  idle_since_us_ = config_.time->now_us();   // refused: tried again after another delay
}

PvrRogueVolcanicFwRuntime::SpuChange PvrRogueVolcanicDevice::change_spu_mask(uint32_t mask) {
  using SpuChange = PvrRogueVolcanicFwRuntime::SpuChange;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) [[unlikely]] return SpuChange::Failed;
  if (!powered_) {
    // Step 3: the firmware is OFF; the state is read at its next start.
    const SpuChange stored = runtime_->change_spu_mask(mask, config_.available_spu_mask);
    if (stored == SpuChange::Stored) ++stats_.spu_changes;
    return stored;
  }
  // Running: the change is made while the firmware is FORCED_IDLE (the mask is checked first, so that a bad one does not idle the core).
  const uint32_t available = config_.available_spu_mask & objects_.all_spu_mask();
  if (mask == 0 || (mask & ~available) != 0) [[unlikely]] return SpuChange::BadMask;
  watchdog_armed_ = false;
  const DeviceError idle = force_idle();
  if (idle != DeviceError::None) [[unlikely]] {
    if (idle == DeviceError::PowerRefused) cancel_forced_idle();
    arm_watchdog();
    return SpuChange::NotIdle;
  }
  const SpuChange change = runtime_->change_spu_mask(mask, config_.available_spu_mask);
  cancel_forced_idle();
  arm_watchdog();
  if (change == SpuChange::Done) ++stats_.spu_changes;
  return change;
}

// --- Watchdog and recovery (section 15 of the main document, "firmware-driven as on Rogue").

void PvrRogueVolcanicDevice::watchdog_locked() {
  if (!watchdog_armed_ || !powered_ || config_.time->now_us() < next_watchdog_us_) return;
  next_watchdog_us_ = config_.time->now_us() + kWatchdogPeriodUs;
  const uint32_t executed = runtime_->kccb_commands_executed();
  if (executed != last_executed_) {
    last_executed_ = executed;
    stall_count_ = 0;
    return;
  }
  if (!runtime_->kccb_empty()) {
    ++stats_.stalls;
    if (++stall_count_ >= kWatchdogStallLimit) {
      stall_count_ = 0;
      (void)hard_reset_locked();
    }
    return;
  }
  // Nothing waiting: wake and check the firmware (the DDK's rule).
  if (runtime_->send(volcanic_health_check_command(), nullptr) == FwStatus::Ok) ++stats_.health_checks;
}

void PvrRogueVolcanicDevice::declare_lost() {
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  watchdog_armed_ = false;
  detach_line();
  runtime_->stopped();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
}

DeviceError PvrRogueVolcanicDevice::hard_reset_locked() {
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (!powered_) return DeviceError::None;   // powered off: the next power-on starts the firmware afresh
  ++stats_.hard_resets;
  watchdog_armed_ = false;
  // 1, 2: the line off, the firmware stopped without POW (it is taken to be unresponsive).
  detach_line();
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  volcanic_error_ = stop_volcanic(*config_.registers, *config_.time, info_);
  if (volcanic_error_ != VolcanicError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  // 3: not initialised, power off.
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
  // 4, 5: the objects zeroed and initialised again (trace buffers kept), the image copied in again.
  objects_.reinitialize();
  image_.restore();
  // 6, 7: power on, start, boot wait, watchdog.
  power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  if (boot_firmware() != DeviceError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  arm_watchdog();
  // 9: the line again (a pending interrupt of the old firmware acknowledged first).
  (void)runtime_->on_interrupt(true);
  attach_line();
  return DeviceError::None;
}

DeviceError PvrRogueVolcanicDevice::soft_reset_locked() {
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (!powered_) return DeviceError::None;   // nothing runs that could be restarted: the next power-on starts it afresh
  ++stats_.soft_resets;
  // 1: the line off (the request may come from the deferred work, which detach does not wait for), watchdog off, POW forced idle and off.
  detach_line();
  watchdog_armed_ = false;
  if (force_idle() != DeviceError::None) [[unlikely]] return hard_reset_locked();
  if (runtime_->request_power_off(true) != FwStatus::Ok || runtime_->pow_state() != VolcanicPowState::Off) [[unlikely]] return hard_reset_locked();
  // 2: the firmware stopped.
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  volcanic_error_ = stop_volcanic(*config_.registers, *config_.time, info_);
  if (volcanic_error_ != VolcanicError::None) [[unlikely]] return hard_reset_locked();
  // 3: the recovery flags cleared.
  const vfwif::Member flags_member = objects_.layout().sysdata_hwr_state_flags;
  const uint32_t flags = objects_.sysdata().read32(flags_member.offset);
  objects_.sysdata().write32(flags_member.offset, flags & ~kHwrRestartFlags);
  // 4, 5: start again (RGXStart acknowledges nothing: a pending interrupt is acknowledged after the boot).
  if (boot_firmware() != DeviceError::None) [[unlikely]] return hard_reset_locked();
  arm_watchdog();
  (void)runtime_->on_interrupt(true);
  attach_line();
  return DeviceError::None;
}

DeviceError PvrRogueVolcanicDevice::soft_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  return soft_reset_locked();
}

DeviceError PvrRogueVolcanicDevice::hard_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  return hard_reset_locked();
}

FwStatus PvrRogueVolcanicDevice::flush_mmu(uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  return flush_mmu_locked(flags);
}

FwStatus PvrRogueVolcanicDevice::flush_mmu_locked(uint32_t flags) {
  if (!started_) [[unlikely]] return FwStatus::NotCreated;
  if (lost_) [[unlikely]] return FwStatus::NotRunning;
  const FwStatus first = runtime_->flush_mmu(flags);
  if (first == FwStatus::Ok) return first;
  ++stats_.mmu_flush_failures;
  if (hard_reset_locked() != DeviceError::None) [[unlikely]] return first;
  const FwStatus second = runtime_->flush_mmu(flags);
  if (second != FwStatus::Ok) [[unlikely]] {
    ++stats_.mmu_flush_failures;
    declare_lost();
  }
  return second;
}

void PvrRogueVolcanicDevice::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  service_interrupts();
  if (lost_) return;
  if (__atomic_exchange_n(&restart_requested_, false, __ATOMIC_ACQ_REL)) (void)soft_reset_locked();
  watchdog_locked();
  autosuspend_locked();
}

// --- The probe.

const char* volcanic_core_model_name(const Bvnc& bvnc) {
  // Volcanic section 1: the two cores Mesa names (matched by B.N.C, as the DDK looks cores up).
  if (bvnc.n == 408 && bvnc.c == 101) {
    if (bvnc.b == 30) return "AXM-8-256";
    if (bvnc.b == 35) return "BXM-8-256";
  }
  return nullptr;
}

const char* PvrRogueVolcanicGpuProbe::status() const {
  if (!device_.started()) return "not started";
  return device_.lost() ? "device lost" : "identified";
}

bool PvrRogueVolcanicGpuProbe::start() {
  if (!device_.started() || device_.lost()) [[unlikely]] return false;
  const Bvnc id = device_.bvnc();
  const char* model = volcanic_core_model_name(id);
  name_.clear();
  bool ok = name_.assign("PowerVR ");
  ok = ok && name_.append(model ? model : "Volcanic");
  ok = ok && name_.append(" (") && name_.append_uint(id.b) && name_.append(".") && name_.append_uint(id.v) && name_.append(".") &&
       name_.append_uint(id.n) && name_.append(".") && name_.append_uint(id.c) && name_.append(")");
  if (!ok) [[unlikely]] name_.clear();   // (64 characters hold the longest: 5-digit fields)
  return true;
}

}  // namespace hardware::pvr_rogue
