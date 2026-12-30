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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanic.hpp"

namespace hardware::pvr_rogue {

using namespace fwif;

const char* device_error_name(DeviceError error) {
  switch (error) {
    case DeviceError::None: return "none";
    case DeviceError::BadConfig: return "bad configuration";
    case DeviceError::NoPower: return "no power";
    case DeviceError::UnsupportedCore: return "unsupported core";
    case DeviceError::NoFirmware: return "no firmware";
    case DeviceError::BadFirmware: return "bad firmware";
    case DeviceError::NoClockRate: return "core clock rate unknown";
    case DeviceError::OutOfMemory: return "out of memory";
    case DeviceError::StartFailed: return "firmware start failed";
    case DeviceError::BootTimeout: return "firmware did not boot";
    case DeviceError::PowerRefused: return "firmware refused the power request";
    case DeviceError::PowerTimeout: return "firmware did not answer the power request";
    case DeviceError::StopFailed: return "firmware stop failed";
    case DeviceError::Lost: return "device lost";
    case DeviceError::NotStarted: return "not started";
    case DeviceError::Suspended: return "suspended";
    case DeviceError::VolcanicCore: return "Volcanic core";
    case DeviceError::Incompatible: return "firmware incompatible with the driver or the core";
  }
  return "unknown";
}

PvrRogueDeviceStatistics PvrRogueDevice::statistics() const {
  PvrRogueDeviceStatistics out = stats_;
  out.restart_requests = __atomic_load_n(&restart_requests_, __ATOMIC_RELAXED);
  out.context_resets = __atomic_load_n(&context_resets_, __ATOMIC_RELAXED);
  out.fwccb_other = __atomic_load_n(&fwccb_other_, __ATOMIC_RELAXED);
  out.free_list_failures = __atomic_load_n(&free_list_failures_, __ATOMIC_RELAXED);
  out.zs_failures += __atomic_load_n(&zs_queue_failures_, __ATOMIC_RELAXED);
  return out;
}

// --- Interrupts and the deferred work.

bool PvrRogueDevice::interrupt_routine(void* context) {
  PvrRogueDevice* device = static_cast<PvrRogueDevice*>(context);
  if (!device->runtime_->on_interrupt()) return false;   // not this device's (the line may be shared)
  device->work_.signal();
  return true;
}

void PvrRogueDevice::work_routine(void* context) {
  PvrRogueDevice* device = static_cast<PvrRogueDevice*>(context);
  if (__atomic_exchange_n(&device->work_running_, true, __ATOMIC_ACQ_REL)) {
    device->work_.signal();   // (running already, on another thread: one more run afterwards)
    return;
  }
  (void)device->runtime_->take_firmware_interrupts();
  if (__atomic_load_n(&device->fw_ready_, __ATOMIC_ACQUIRE)) {
    (void)device->runtime_->drain_fwccb(*device);
    device->retire_jobs();   // the firmware interrupt is also the completion interrupt
  }
  __atomic_store_n(&device->work_running_, false, __ATOMIC_RELEASE);
}

void PvrRogueDevice::on_fwccb(const FwCommand& command) {
  switch (command.type()) {
    case fwccb::kRequestGpuRestart:
      __atomic_add_fetch(&restart_requests_, 1u, __ATOMIC_RELAXED);
      __atomic_store_n(&restart_requested_, true, __ATOMIC_RELEASE);   // done by poll(), which holds mutex_
      break;
    case fwccb::kContextResetNotification: __atomic_add_fetch(&context_resets_, 1u, __ATOMIC_RELAXED); break;
    case fwccb::kFreelistGrow:
      if (!free_lists_.on_grow(command, *this)) [[unlikely]] __atomic_add_fetch(&free_list_failures_, 1u, __ATOMIC_RELAXED);
      break;
    case fwccb::kFreelistsReconstruction:
      if (!free_lists_.on_reconstruct(command, *this)) [[unlikely]] __atomic_add_fetch(&free_list_failures_, 1u, __ATOMIC_RELAXED);
      break;
    case fwccb::kZsBufferBacking:
    case fwccb::kZsBufferUnbacking:
      // Recorded only: backing maps pages and flushes the MMU, which needs mutex_; poll() answers it.
      if (!zs_buffers_.on_fwccb(command)) [[unlikely]] __atomic_add_fetch(&zs_queue_failures_, 1u, __ATOMIC_RELAXED);
      break;
    default: __atomic_add_fetch(&fwccb_other_, 1u, __ATOMIC_RELAXED); break;
  }
}

FwStatus PvrRogueDevice::send_kccb(const FwCommand& command) {
  // From the deferred work (the FWCCB lock held, not mutex_): the reply is queued without waiting for it.
  return runtime_ ? runtime_->send(command, nullptr) : FwStatus::NotCreated;
}

void PvrRogueDevice::retire_jobs() {
  if (gpu_objects_.retire_jobs() != 0 && gpu_objects_.jobs_in_flight() == 0) {
    __atomic_store_n(&jobs_idle_since_us_, config_.time->now_us(), __ATOMIC_RELEASE);
  }
}

void PvrRogueDevice::service_interrupts() {
  // Polled: the fast routine runs here (only while the core is powered: an unclocked register bank may not answer).
  if (!__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE) && __atomic_load_n(&powered_, __ATOMIC_ACQUIRE) && runtime_ && runtime_->on_interrupt()) work_.signal();
  if (!__atomic_load_n(&work_running_, __ATOMIC_ACQUIRE)) (void)work_.pump();
}

void PvrRogueDevice::poll_hook(void* context) { static_cast<PvrRogueDevice*>(context)->service_interrupts(); }

void PvrRogueDevice::housekeeping_main(void* context) {
  PvrRogueDevice* device = static_cast<PvrRogueDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

void PvrRogueDevice::attach_line() {
  if (__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE) || !config_.has_interrupt || !config_.interrupts) return;
  const bool attached = config_.interrupts->attach(config_.interrupt, config_.level, config_.active_high, &interrupt_routine, this, "pvr-rogue");
  __atomic_store_n(&irq_attached_, attached, __ATOMIC_RELEASE);
}

void PvrRogueDevice::detach_line() {
  if (!__atomic_load_n(&irq_attached_, __ATOMIC_ACQUIRE)) return;
  config_.interrupts->detach(config_.interrupt, &interrupt_routine, this);   // (returns once no core is inside the routine)
  __atomic_store_n(&irq_attached_, false, __ATOMIC_RELEASE);
}

// --- Bring-up.

DeviceError PvrRogueDevice::boot_firmware() {
  // The flag the firmware sets once it runs: cleared first, so that the 5 s wait sees this boot (the objects keep their contents across a power cycle).
  objects_.sysinit().write(RogueFwifSysinit::firmware_started, 0);
  (void)heap_.take_flush_flags();   // (a firmware that has not started holds nothing in its MMU caches)
  StartConfig start;
  start.info = &info_;
  start.vendor_additions = config_.vendor_additions;
  image_.start_config(heap_, start);
  start_stop_error_ = start_firmware(*config_.registers, *config_.time, start);
  if (start_stop_error_ != StartStopError::None) [[unlikely]] return DeviceError::StartFailed;
  if (runtime_->wait_for_boot() != FwStatus::Ok) [[unlikely]] {
    stop_core();   // section 15: a firmware that does not boot is stopped again
    return DeviceError::BootTimeout;
  }
  __atomic_store_n(&fw_ready_, true, __ATOMIC_RELEASE);
  return DeviceError::None;
}

void PvrRogueDevice::stop_core() {
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  const StartStopError error = stop_firmware(*config_.registers, *config_.time, info_, processor_, config_.vendor_additions);
  if (error != StartStopError::None) [[unlikely]] {
    start_stop_error_ = error;
    config_.registers->write64(reg::kSoftReset, soft_reset_full_mask(info_));   // (the stop left the core as it was: hold it in reset)
    (void)config_.registers->read64(reg::kSoftReset);
  }
}

void PvrRogueDevice::arm_watchdog() {
  watchdog_armed_ = true;
  next_watchdog_us_ = config_.time->now_us() + kWatchdogPeriodUs;
  last_executed_ = runtime_->kccb_commands_executed();
  stall_count_ = 0;
}

DeviceError PvrRogueDevice::setup_firmware() {
  // Probe steps 3 and 4: the GPU ID, the supported list, the firmware file.
  bvnc_ = read_bvnc(*config_.registers);
  // A Volcanic core keeps CORE_ID's offset and packing (Volcanic section 1): its B.N.C in the Volcanic tables hands it to PvrRogueVolcanicDevice.
  PvrRogueVolcanicInfo volcanic;
  if (PvrRogueVolcanicInfo::lookup(bvnc_, volcanic)) return DeviceError::VolcanicCore;
  if (!core_supported(bvnc_) && !config_.experimental) [[unlikely]] return DeviceError::UnsupportedCore;
  if (!firmware_file_name(bvnc_, firmware_name_)) [[unlikely]] return DeviceError::BadConfig;
  if (!config_.firmware) return DeviceError::NoFirmware;   // (ordinary: no file system on this image yet)
  file_bytes_ = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  if (!file_bytes_) [[unlikely]] return DeviceError::OutOfMemory;
  // (read() also fails when the copy cannot be allocated: that reads as a missing file, as on every other unit)
  if (!config_.firmware->read(firmware_name_.view(), *file_bytes_)) return DeviceError::NoFirmware;   // (ordinary: not installed)
  PvrRogueFirmwareFile file;
  firmware_error_ = file.open(file_bytes_->view(), bvnc_);
  if (firmware_error_ != FirmwareError::None) [[unlikely]] return DeviceError::BadFirmware;
  // Step 5: the processor from the device information (open() refused a file that names none).
  info_ = file.device_info();
  header_ = file.header();
  processor_ = file.processor();
  // The `core` clock rate goes to the firmware (initial_core_clock_speed, core_clock_speed: 32-bit fields).
  const uint64_t rate = config_.core_clock_hz != 0 ? config_.core_clock_hz : config_.power->core_clock_rate();
  if (rate == 0) [[unlikely]] return DeviceError::NoClockRate;
  if (rate > UINT32_MAX) [[unlikely]] return DeviceError::BadConfig;
  core_clock_hz_ = static_cast<uint32_t>(rate);
  // Steps 7 to 9: the heap (with the DMA reach of phys_bus_width), the image objects, then the init structures.
  memory_error_ = heap_.initialize(processor_, static_cast<uint32_t>(info_.value(Feature::PhysBusWidth, 32)));
  if (memory_error_ != FwMemoryError::None) [[unlikely]] return DeviceError::OutOfMemory;
  const FwImageStatus image = image_.create(heap_, file, config_.register_physical);
  if (!image.ok()) [[unlikely]] {
    firmware_error_ = image.firmware;
    memory_error_ = image.memory;
    return image.memory != FwMemoryError::None ? DeviceError::OutOfMemory : DeviceError::BadFirmware;
  }
  FwInitInputs inputs;
  inputs.info = &info_;
  inputs.core_clock_hz = core_clock_hz_;
  inputs.coremem_data_fw_address = image_.coremem_data_fw_address();
  inputs.trace_groups = config_.trace_groups;
  memory_error_ = objects_.create(heap_, inputs);
  if (memory_error_ != FwMemoryError::None) [[unlikely]] return DeviceError::OutOfMemory;
  runtime_ = UniquePointer<PvrRogueFwRuntime>::make(allocator_, *config_.registers, *config_.time, objects_, processor_, safety_events_supported(info_));
  if (!runtime_) [[unlikely]] return DeviceError::OutOfMemory;
  runtime_->set_poll_hook(PollHook{&poll_hook, this});
  file_bytes_ = UniquePointer<ByteBuffer>();   // (the image keeps its own copies for a hard reset)
  return DeviceError::None;
}

void PvrRogueDevice::teardown() {
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  detach_line();
  work_.stop();
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  watchdog_armed_ = false;
  gpu_objects_.clear();   // (before the heap goes: their firmware objects live in it)
  free_lists_.clear();
  zs_buffers_.clear();
  reg_config_.clear();
  reg_config_.set_enabled(false);
  runtime_ = UniquePointer<PvrRogueFwRuntime>();
  objects_.destroy();
  image_.destroy();
  heap_.shutdown();
  file_bytes_ = UniquePointer<ByteBuffer>();
  if (config_.power) config_.power->power_off();
}

DeviceError PvrRogueDevice::fail_start(DeviceError error) {
  teardown();
  return error;
}

DeviceError PvrRogueDevice::start(const PvrRogueDeviceConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) return DeviceError::None;
  if (!config.registers || !config.time || !config.power || config.registers->length() < kMinRegisterBytes) [[unlikely]] return DeviceError::BadConfig;
  config_ = config;
  firmware_error_ = FirmwareError::None;
  memory_error_ = FwMemoryError::None;
  start_stop_error_ = StartStopError::None;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&lost_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&restart_requested_, false, __ATOMIC_RELEASE);
  suspended_ = false;
  users_ = 0;
  stats_ = PvrRogueDeviceStatistics();
  // Probe steps 1 and 2: the resources and power (the register window is the caller's).
  power_error_ = config_.power->configure();
  if (power_error_ == PowerError::None) power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] return fail_start(DeviceError::NoPower);
  const DeviceError setup = setup_firmware();
  if (setup != DeviceError::None) [[unlikely]] return fail_start(setup);
  // Step 10: start the firmware and wait for it.
  (void)work_.start("pvr-rogue", &work_routine, this);   // (false: pumped from the waits and poll())
  const DeviceError boot = boot_firmware();
  if (boot != DeviceError::None) [[unlikely]] return fail_start(boot);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  add_time_correlation_locked();
  // FirmwareServices section 6: the cores of a multicore system (informational: a failure leaves one core reported).
  multicore_error_ = read_multicore(*config_.registers, info_, &multicore_);
  if (multicore_error_ != MulticoreError::None) [[unlikely]] {
    multicore_ = MulticoreInfo{};
    multicore_.core[0] = MulticoreCore{0, true, true, true, true, true};
  }
  // Step 11: pending firmware and safety interrupts cleared, then the line.
  runtime_->clear_pending_interrupts();
  attach_line();
  // Step 12: the runtime-PM reference dropped (autosuspend after 50 ms); the watchdog is armed only when the firmware comes up from power-off or a reset.
  idle_since_us_ = config_.time->now_us();
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "pvr-rogue");
  return DeviceError::None;
}

void PvrRogueDevice::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_load_n(&started_, __ATOMIC_ACQUIRE)) return;
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  if (powered_ && !lost_) {
    if (power_off_locked() != DeviceError::None) [[unlikely]] {
      // The firmware did not go idle: stopped without it (it is being taken away whatever it does).
      detach_line();
      stop_core();
      __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
    }
  }
  teardown();
}

// --- Power (section 15).

FwStatus PvrRogueDevice::power_request(const FwCommand& command) {
  objects_.power_sync().write32(0, 0);
  uint32_t slot = 0;
  const FwStatus sent = runtime_->send(command, &slot);
  if (sent != FwStatus::Ok) [[unlikely]] return sent;
  const uint64_t start = config_.time->now_us();
  for (;;) {
    service_interrupts();
    if (objects_.power_sync().read32(0) != 0) return FwStatus::Ok;
    if (config_.time->now_us() - start >= kCommandTimeoutUs) [[unlikely]] break;
    config_.time->delay_us(kPowerSyncPollUs);
  }
  return objects_.power_sync().read32(0) != 0 ? FwStatus::Ok : FwStatus::TimedOut;
}

DeviceError PvrRogueDevice::force_idle() {
  const uint64_t start = config_.time->now_us();
  for (;;) {
    const FwStatus status = power_request(make_force_idle_command(ForceIdleType::ForceIdle));
    if (status == FwStatus::TimedOut) [[unlikely]] {
      // The DDK tells the firmware that the host stopped waiting (without waiting for that either).
      (void)runtime_->send(make_force_idle_command(ForceIdleType::HostTimeout), nullptr);
      return DeviceError::PowerTimeout;
    }
    if (status != FwStatus::Ok) [[unlikely]] return DeviceError::PowerTimeout;
    if (runtime_->pow_state() == PowState::ForcedIdle) return DeviceError::None;
    ++stats_.power_refusals;   // busy: asked again until the timeout
    if (config_.time->now_us() - start >= kCommandTimeoutUs) [[unlikely]] return DeviceError::PowerRefused;
    config_.time->delay_us(kPowerSyncPollUs);
  }
}

void PvrRogueDevice::cancel_forced_idle() { (void)power_request(make_force_idle_command(ForceIdleType::CancelForcedIdle)); }

DeviceError PvrRogueDevice::power_off_locked() {
  if (!powered_) return DeviceError::None;
  watchdog_armed_ = false;
  const DeviceError idle = force_idle();
  if (idle != DeviceError::None) [[unlikely]] {
    if (idle == DeviceError::PowerRefused) cancel_forced_idle();
    arm_watchdog();
    return idle;
  }
  const FwStatus off = power_request(make_power_off_command(true));
  if (off != FwStatus::Ok || runtime_->pow_state() != PowState::Off) [[unlikely]] {
    if (off == FwStatus::Ok) ++stats_.power_refusals;
    cancel_forced_idle();   // the core stays powered: let the firmware go on
    arm_watchdog();
    return off == FwStatus::Ok ? DeviceError::PowerRefused : DeviceError::PowerTimeout;
  }
  detach_line();
  stop_core();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
  return DeviceError::None;
}

DeviceError PvrRogueDevice::power_on_locked() {
  if (powered_) return DeviceError::None;
  power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] return DeviceError::NoPower;
  attach_line();
  const DeviceError boot = boot_firmware();
  if (boot != DeviceError::None) [[unlikely]] {
    detach_line();
    config_.power->power_off();
    return boot;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  arm_watchdog();
  add_time_correlation_locked();
  idle_since_us_ = config_.time->now_us();
  return DeviceError::None;
}

DeviceError PvrRogueDevice::acquire() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (suspended_) [[unlikely]] return DeviceError::Suspended;
  const DeviceError error = power_on_locked();
  if (error != DeviceError::None) [[unlikely]] return error;
  ++users_;
  return DeviceError::None;
}

void PvrRogueDevice::release() {
  kernel::ScopedMutex guard(mutex_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ == 0) idle_since_us_ = config_.time->now_us();
}

bool PvrRogueDevice::suspend() {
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

DeviceError PvrRogueDevice::resume() {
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

void PvrRogueDevice::autosuspend_locked() {
  if (!powered_ || users_ != 0 || gpu_objects_.jobs_in_flight() != 0) return;
  const uint64_t jobs_idle = __atomic_load_n(&jobs_idle_since_us_, __ATOMIC_ACQUIRE);
  const uint64_t since = jobs_idle > idle_since_us_ ? jobs_idle : idle_since_us_;
  if (config_.time->now_us() - since < kAutosuspendUs) return;
  if (runtime_->pow_state() != PowState::Idle || !runtime_->kccb_empty()) return;   // the firmware is not idle yet
  if (power_off_locked() == DeviceError::None) {
    ++stats_.autosuspends;
    return;
  }
  idle_since_us_ = config_.time->now_us();   // refused: tried again after another delay
}

// --- Watchdog and recovery (section 15).

void PvrRogueDevice::watchdog_locked() {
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
  // Nothing waiting: wake and check the firmware (the DDK's rule, whatever the queues are doing).
  if (runtime_->send(make_health_check_command(), nullptr) == FwStatus::Ok) ++stats_.health_checks;
}

void PvrRogueDevice::declare_lost() {
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
  gpu_objects_.abandon();   // every fence failed: nobody waits for a job that will not run
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  watchdog_armed_ = false;
  detach_line();
  runtime_->stopped();
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
}

DeviceError PvrRogueDevice::hard_reset_locked() {
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (!powered_) return DeviceError::None;   // powered off: the next power-on starts the firmware afresh
  ++stats_.hard_resets;
  watchdog_armed_ = false;
  // 1, 2: the line off, the firmware stopped without POW (it is taken to be unresponsive).
  detach_line();
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  start_stop_error_ = stop_firmware(*config_.registers, *config_.time, info_, processor_, config_.vendor_additions);
  if (start_stop_error_ != StartStopError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  gpu_objects_.begin_reset();   // the jobs that finished before the core stopped count as done; no completion is read until step 8
  // 3: not initialised, power off.
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
  // 4, 5: the objects zeroed and initialised again (trace buffers kept), the image copied in again.
  objects_.reinitialize();
  image_.restore();
  free_lists_.write_objects();
  zs_buffers_.write_objects();    // partial-render buffers (their state as the host has it; the reset firmware's requests are dropped)
  gpu_objects_.write_objects();   // contexts (CCCBs empty again, timelines at the last issued number) and HWRT data sets
  // 6, 7: power on, the firmware interrupt cleared, start, boot wait, watchdog.
  power_error_ = config_.power->power_on();
  if (power_error_ != PowerError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  firmware_irq_clear(*config_.registers, processor_);
  if (boot_firmware() != DeviceError::None) [[unlikely]] {
    declare_lost();
    return DeviceError::Lost;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ons;
  arm_watchdog();
  add_time_correlation_locked();
  replay_reg_config_locked();     // the lists were zeroed with the other objects
  // 8: the queues restarted: contexts with jobs pending faulted, their fences failed.
  gpu_objects_.end_reset();
  // 9: the line again.
  attach_line();
  return DeviceError::None;
}

DeviceError PvrRogueDevice::soft_reset_locked() {
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (!powered_) return DeviceError::None;   // nothing runs that could be restarted: the next power-on starts it afresh
  ++stats_.soft_resets;
  // 1: the line off (the request may come from the deferred work, which detach does not wait for), watchdog off, POW forced idle and off.
  detach_line();
  watchdog_armed_ = false;
  if (force_idle() != DeviceError::None) [[unlikely]] return hard_reset_locked();
  if (power_request(make_power_off_command(true)) != FwStatus::Ok || runtime_->pow_state() != PowState::Off) [[unlikely]] return hard_reset_locked();
  // 2: the firmware stopped.
  __atomic_store_n(&fw_ready_, false, __ATOMIC_RELEASE);
  runtime_->stopped();
  start_stop_error_ = stop_firmware(*config_.registers, *config_.time, info_, processor_, config_.vendor_additions);
  if (start_stop_error_ != StartStopError::None) [[unlikely]] return hard_reset_locked();
  // 3, 4: the recovery flags and the firmware interrupt cleared.
  const uint32_t flags = objects_.sysdata().read32(RogueFwifSysdata::hwr_state_flags.offset);
  objects_.sysdata().write32(RogueFwifSysdata::hwr_state_flags.offset, flags & ~(kHwrStateFwFault | kHwrStateRestartRequested));
  firmware_irq_clear(*config_.registers, processor_);
  // 5: start again.
  if (boot_firmware() != DeviceError::None) [[unlikely]] return hard_reset_locked();
  arm_watchdog();
  add_time_correlation_locked();
  attach_line();
  return DeviceError::None;
}

DeviceError PvrRogueDevice::soft_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  return soft_reset_locked();
}

DeviceError PvrRogueDevice::hard_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  return hard_reset_locked();
}

FwStatus PvrRogueDevice::flush_mmu(uint32_t flags) {
  kernel::ScopedMutex guard(mutex_);
  return flush_mmu_locked(flags);
}

FwStatus PvrRogueDevice::flush_mmu_locked(uint32_t flags) {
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

void PvrRogueDevice::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  service_interrupts();
  if (lost_) return;
  if (__atomic_exchange_n(&restart_requested_, false, __ATOMIC_ACQ_REL)) (void)soft_reset_locked();
  answer_zs_requests_locked();
  watchdog_locked();
  if (powered_ && config_.time->now_us() >= next_time_corr_us_) add_time_correlation_locked();
  if (__atomic_load_n(&fw_ready_, __ATOMIC_ACQUIRE)) retire_jobs();   // (a completion whose interrupt was missed)
  collect_locked();
  autosuspend_locked();
}

void PvrRogueDevice::collect_locked() {
  if (lost_ || suspended_ || gpu_objects_.pending_cleanups() == 0) return;
  // CLEANUP needs the firmware: an unpowered core is powered for it (it autosuspends again afterwards), but only when an object is ready to go.
  if (!powered_) {
    if (gpu_objects_.collectable(free_lists_, zs_buffers_) == 0) return;
    if (power_on_locked() != DeviceError::None) [[unlikely]] return;
    idle_since_us_ = config_.time->now_us();
  }
  (void)gpu_objects_.collect(*runtime_, *this, free_lists_, zs_buffers_, locked_flusher_);
}

// --- Objects and jobs.

GpuStatus PvrRogueDevice::create_context(ContextArgs args, SharedPointer<PvrRogueContext>* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  args.id = gpu_objects_.allocate_context_id();
  SharedPointer<PvrRogueContext> context = SharedPointer<PvrRogueContext>::make(allocator_);
  if (!context) [[unlikely]] return GpuStatus::NoMemory;
  const GpuStatus status = context->create(heap_, info_, args);
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  if (!gpu_objects_.add_context(context)) [[unlikely]] {
    context->release();
    return GpuStatus::NoMemory;
  }
  *out = context;
  return GpuStatus::Ok;
}

GpuStatus PvrRogueDevice::create_free_list(PvrRogueVmContext& vm, FreeListArgs args, SharedPointer<PvrRogueFreeList>* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  args.id = free_lists_.allocate_id();
  SharedPointer<PvrRogueFreeList> list = SharedPointer<PvrRogueFreeList>::make(allocator_, allocator_);
  if (!list) [[unlikely]] return GpuStatus::NoMemory;
  const GpuStatus status = list->create(heap_, vm, args);
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  if (!free_lists_.add(list)) [[unlikely]] {
    list->release();
    return GpuStatus::NoMemory;
  }
  if (!gpu_objects_.add_free_list(list)) [[unlikely]] {
    free_lists_.remove(list.get());
    list->release();
    return GpuStatus::NoMemory;
  }
  *out = list;
  return GpuStatus::Ok;
}

GpuStatus PvrRogueDevice::create_hwrt(const HwrtArgs& args, SharedPointer<PvrRogueHwrtSet>* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  SharedPointer<PvrRogueHwrtSet> set = SharedPointer<PvrRogueHwrtSet>::make(allocator_);
  if (!set) [[unlikely]] return GpuStatus::NoMemory;
  const GpuStatus status = set->create(heap_, info_, args);
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  if (!gpu_objects_.add_hwrt(set)) [[unlikely]] {
    set->release();
    return GpuStatus::NoMemory;
  }
  *out = set;
  return GpuStatus::Ok;
}

GpuStatus PvrRogueDevice::submit(ArrayView<const JobDesc> jobs, ArrayView<SubmittedJob> out, uint32_t* submitted) {
  *submitted = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  if (suspended_) [[unlikely]] return GpuStatus::Busy;
  if (jobs.empty() || jobs.size() > UINT32_MAX / 2) [[unlikely]] return GpuStatus::Invalid;
  // The job IDs (ext_job_ref / int_job_ref) are the device's.
  List<JobDesc> copies(allocator_);
  if (!copies.reserve(jobs.size())) [[unlikely]] return GpuStatus::NoMemory;
  uint64_t references = 0;
  for (const JobDesc& job : jobs) {
    (void)copies.push_back(job);
    copies[copies.count() - 1].job_id = next_job_id_;
    next_job_id_ = next_job_id_ == UINT32_MAX ? 1 : next_job_id_ + 1;
    references += job.dependencies.size();
  }
  if (references > UINT32_MAX || !gpu_objects_.reserve_jobs(static_cast<uint32_t>(jobs.size()), static_cast<uint32_t>(references))) [[unlikely]] {
    return GpuStatus::NoMemory;
  }
  const DeviceError power = power_on_locked();
  if (power != DeviceError::None) [[unlikely]] return lost_ ? GpuStatus::Lost : GpuStatus::Busy;
  const GpuStatus status = submit_jobs(allocator_, *runtime_, info_, copies.view(), out, submitted);
  for (uint32_t i = 0; i < *submitted; ++i) gpu_objects_.track(copies[i], out[i]);
  stats_.jobs_submitted += *submitted;
  idle_since_us_ = config_.time->now_us();
  retire_jobs();   // (a job may have finished before it was tracked)
  return status;
}

// --- Firmware services (PowerVrRogue.FirmwareServices.md).

GpuStatus PvrRogueDevice::create_zs_buffer(const SharedPointer<PvrRogueVmContext>& vm, ZsBufferArgs args, SharedPointer<PvrRogueZsBuffer>* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  args.id = zs_buffers_.allocate_id();
  SharedPointer<PvrRogueZsBuffer> buffer = SharedPointer<PvrRogueZsBuffer>::make(allocator_, allocator_);
  if (!buffer) [[unlikely]] return GpuStatus::NoMemory;
  const GpuStatus status = buffer->create(heap_, vm, args);
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  if (!zs_buffers_.add(buffer)) [[unlikely]] {
    buffer->release(nullptr);
    return GpuStatus::NoMemory;
  }
  if (!gpu_objects_.add_zs_buffer(buffer)) [[unlikely]] {
    zs_buffers_.remove(buffer.get());
    buffer->release(nullptr);
    return GpuStatus::NoMemory;
  }
  *out = buffer;
  return GpuStatus::Ok;
}

void PvrRogueDevice::answer_zs_requests_locked() {
  if (lost_ || !powered_ || !__atomic_load_n(&fw_ready_, __ATOMIC_ACQUIRE)) return;
  ZsBufferRequest requests[8];
  for (;;) {
    const uint32_t n = zs_buffers_.take_requests(ArrayView<ZsBufferRequest>(requests));
    for (uint32_t i = 0; i < n; ++i) {
      FwCommand reply;
      if (!zs_buffers_.answer(requests[i], info_, locked_flusher_, &reply)) [[unlikely]] {
        ++stats_.zs_failures;   // no buffer of that ID: there is no object to name in a reply
        continue;
      }
      ++stats_.zs_requests;
      const uint32_t done_offset = FwCommand::kPayload + fwif::RogueFwifZsbufferBackingData::done.offset;
      if (reply.get8(done_offset) == 0) [[unlikely]] ++stats_.zs_failures;   // the reply tells the firmware (done = 0)
      if (lost_ || runtime_->send(reply, nullptr) != FwStatus::Ok) [[unlikely]] ++stats_.zs_failures;
    }
    if (n < sizeof(requests) / sizeof(requests[0])) return;
  }
}

void PvrRogueDevice::add_time_correlation_locked() {
  next_time_corr_us_ = config_.time->now_us() + kTimeCorrPeriodUs;
  if (!powered_ || lost_) return;
  TimeCorrelation entry;
  entry.cr_timestamp = read_gpu_timer(*config_.registers);
  // The one clock this driver has (ITimeSource, microseconds) stands for both host clocks.
  entry.os_timestamp_ns = config_.time->now_us() * 1000;
  entry.os_mono_timestamp_ns = entry.os_timestamp_ns;
  entry.core_clock_hz = core_clock_hz_;
  if (add_time_correlation(objects_.gpu_util(), entry)) ++stats_.time_correlations;
}

GpuStatus PvrRogueDevice::send_service_locked(const FwCommand& command) {
  if (!started_) [[unlikely]] return GpuStatus::Invalid;
  if (lost_) [[unlikely]] return GpuStatus::Lost;
  if (suspended_) [[unlikely]] return GpuStatus::Busy;
  const DeviceError power = power_on_locked();
  if (power != DeviceError::None) [[unlikely]] return lost_ ? GpuStatus::Lost : GpuStatus::Busy;
  idle_since_us_ = config_.time->now_us();
  uint32_t word = 0;
  switch (runtime_->send_and_wait(command, kCommandTimeoutUs, &word)) {
    case FwStatus::Ok: break;
    case FwStatus::Busy: return GpuStatus::Busy;
    case FwStatus::TimedOut: return GpuStatus::TimedOut;
    case FwStatus::NotRunning: return GpuStatus::Lost;
    case FwStatus::BadSlot:
    case FwStatus::NotCreated: return GpuStatus::Invalid;
  }
  if ((word & kccb::kRtnPollFailure) != 0) [[unlikely]] return GpuStatus::Faulted;
  return GpuStatus::Ok;
}

GpuStatus PvrRogueDevice::flush_slc_context(PvrRogueContext& context, QueueKind queue, bool invalidate) {
  kernel::ScopedMutex guard(mutex_);
  const PvrRogueQueue* target = context.ready() ? context.queue_for(queue) : nullptr;
  if (!target) [[unlikely]] return GpuStatus::Invalid;
  return send_service_locked(make_slc_flush_context(target->common_context_fw_address(), invalidate));
}

GpuStatus PvrRogueDevice::flush_slc_range(uint64_t address, uint64_t size, bool invalidate) {
  if (size == 0 || address > UINT64_MAX - size) [[unlikely]] return GpuStatus::Invalid;
  kernel::ScopedMutex guard(mutex_);
  return send_service_locked(make_slc_flush_range(address, size, invalidate));
}

namespace {
GpuStatus reg_config_status(RegConfigError error) {
  switch (error) {
    case RegConfigError::None: return GpuStatus::Ok;
    case RegConfigError::Enabled: return GpuStatus::Busy;
    case RegConfigError::Full:
    case RegConfigError::NoMemory: return GpuStatus::NoMemory;
    case RegConfigError::OutOfOrder:
    case RegConfigError::BadType: return GpuStatus::Invalid;
  }
  return GpuStatus::Invalid;
}
}  // namespace

GpuStatus PvrRogueDevice::reg_config_add(RegConfigType type, const RegConfigRecord& record) {
  kernel::ScopedMutex guard(mutex_);
  reg_config_error_ = reg_config_.check_add(type);
  if (reg_config_error_ != RegConfigError::None) [[unlikely]] return reg_config_status(reg_config_error_);
  // The host's copy first (so that a failed allocation sends nothing), taken back if the firmware does not take the record.
  reg_config_error_ = reg_config_.add(type, record);
  if (reg_config_error_ != RegConfigError::None) [[unlikely]] return reg_config_status(reg_config_error_);
  const GpuStatus sent = send_service_locked(make_reg_config_command(RegConfigCommand::Add, type, record));
  if (sent != GpuStatus::Ok) [[unlikely]] {
    // Unknown whether the firmware appended it: the lists are cleared on both sides so that they agree again.
    reg_config_.clear();
    (void)send_service_locked(make_reg_config_command(RegConfigCommand::Clear));
  }
  return sent;
}

GpuStatus PvrRogueDevice::reg_config_clear() {
  kernel::ScopedMutex guard(mutex_);
  reg_config_error_ = RegConfigError::None;
  const GpuStatus sent = send_service_locked(make_reg_config_command(RegConfigCommand::Clear));
  if (sent == GpuStatus::Ok) reg_config_.clear();
  return sent;
}

GpuStatus PvrRogueDevice::reg_config_enable(bool enable) {
  kernel::ScopedMutex guard(mutex_);
  reg_config_error_ = RegConfigError::None;
  const GpuStatus sent = send_service_locked(make_reg_config_command(enable ? RegConfigCommand::Enable : RegConfigCommand::Disable));
  if (sent == GpuStatus::Ok) reg_config_.set_enabled(enable);
  return sent;
}

void PvrRogueDevice::replay_reg_config_locked() {
  if (reg_config_.count() == 0 && !reg_config_.enabled()) return;
  ++stats_.reg_config_replays;
  bool ok = true;
  for (const PvrRogueRegConfigLists::Entry& entry : reg_config_.entries()) {
    ok = ok && runtime_->send_and_wait(make_reg_config_command(RegConfigCommand::Add, entry.type, entry.record), kCommandTimeoutUs) == FwStatus::Ok;
  }
  if (ok && reg_config_.enabled()) ok = runtime_->send_and_wait(make_reg_config_command(RegConfigCommand::Enable), kCommandTimeoutUs) == FwStatus::Ok;
  if (!ok) [[unlikely]] ++stats_.reg_config_failures;
}

DeviceError PvrRogueDevice::set_core_clock(uint64_t hertz) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceError::NotStarted;
  if (lost_) [[unlikely]] return DeviceError::Lost;
  if (hertz == 0 || hertz > UINT32_MAX) [[unlikely]] return DeviceError::BadConfig;
  const bool was_powered = powered_;
  // 1: a powered core is forced idle first (its watchdog paused meanwhile).
  if (was_powered) {
    watchdog_armed_ = false;
    const DeviceError idle = force_idle();
    if (idle != DeviceError::None) [[unlikely]] {
      if (idle == DeviceError::PowerRefused) cancel_forced_idle();
      arm_watchdog();
      return idle;
    }
    // 2: the current period ends with an entry at the old clock.
    add_time_correlation_locked();
  }
  // 3: the SoC clock.
  power_error_ = config_.power->set_core_clock_rate(hertz);
  if (power_error_ != PowerError::None) [[unlikely]] {
    if (was_powered) {
      cancel_forced_idle();
      arm_watchdog();
    }
    return DeviceError::NoPower;
  }
  // 4: runtime_cfg.core_clock_speed (and the value a hard reset writes again).
  core_clock_hz_ = static_cast<uint32_t>(hertz);
  objects_.set_core_clock(core_clock_hz_);
  ++stats_.clock_changes;
  if (!was_powered) return DeviceError::None;   // the next boot reads it from runtime_cfg and takes a new entry
  // 5: a new entry at the new clock, then CORECLKSPEEDCHANGE with the power-sync handshake.
  add_time_correlation_locked();
  const FwStatus told = power_request(make_core_clock_change_command(core_clock_hz_));
  // 6: forced idle cancelled.
  cancel_forced_idle();
  arm_watchdog();
  if (told != FwStatus::Ok) [[unlikely]] return DeviceError::PowerTimeout;
  return DeviceError::None;
}

}  // namespace hardware::pvr_rogue
