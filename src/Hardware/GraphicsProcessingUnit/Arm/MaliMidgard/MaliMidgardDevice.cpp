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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

namespace {
constexpr const char* kLineNames[MaliMidgardDevice::kLines] = {"mali-job", "mali-mmu", "mali-gpu"};
const Identity kNoIdentity;
const Features kNoFeatures;
}  // namespace

MaliMidgardDevice::Parts::Parts(driver::IResourceControl* resources, const driver::PlatformDevice& device, driver::IRegisterSpace& registers,
                                driver::ITimeSource& time)
    : platform(resources, device),
      control(registers, time),
      mmu(registers, time),
      gpu(registers, time),
      jobs(registers, time, mmu, &gpu),
      counters(registers, time) {}

const Identity& MaliMidgardDevice::identity() const { return parts_ ? parts_->control.identity() : kNoIdentity; }
const Features& MaliMidgardDevice::features() const { return parts_ ? parts_->control.features() : kNoFeatures; }
MaliMidgardMmuManager* MaliMidgardDevice::mmu() { return parts_ ? &parts_->mmu : nullptr; }
MaliMidgardJobManager* MaliMidgardDevice::jobs() { return parts_ ? &parts_->jobs : nullptr; }
MaliMidgardPerfCounters* MaliMidgardDevice::counters() { return parts_ ? &parts_->counters : nullptr; }
MaliMidgardGpuInterrupt* MaliMidgardDevice::gpu_interrupt() { return parts_ ? &parts_->gpu : nullptr; }
MaliMidgardControl* MaliMidgardDevice::control() { return parts_ ? &parts_->control : nullptr; }

// --- The fast routines (interrupt context: registers and atomics only).

bool MaliMidgardDevice::enter_routine() {
  __atomic_add_fetch(&inside_, 1u, __ATOMIC_SEQ_CST);
  if (__atomic_load_n(&active_, __ATOMIC_SEQ_CST)) return true;
  leave_routine();
  return false;   // suspended or stopping: the registers may not be readable (section 4); the line is not ours now
}

void MaliMidgardDevice::set_active(bool active) {
  __atomic_store_n(&active_, active, __ATOMIC_SEQ_CST);
  if (active) return;
  // 15.3 step 2: wait until no fast routine is still inside (one that entered before the store sees the GPU powered).
  while (__atomic_load_n(&inside_, __ATOMIC_SEQ_CST) != 0) {
  }
}

bool MaliMidgardDevice::job_routine(void* context) {
  MaliMidgardDevice* device = static_cast<MaliMidgardDevice*>(context);
  if (!device->enter_routine()) return false;
  const bool ours = device->parts_->jobs.top_half();
  if (ours) device->defer();
  device->leave_routine();
  return ours;
}

bool MaliMidgardDevice::mmu_routine(void* context) {
  MaliMidgardDevice* device = static_cast<MaliMidgardDevice*>(context);
  if (!device->enter_routine()) return false;
  const bool ours = device->parts_->mmu.top_half();
  if (ours) device->defer();
  device->leave_routine();
  return ours;
}

bool MaliMidgardDevice::gpu_routine(void* context) {
  MaliMidgardDevice* device = static_cast<MaliMidgardDevice*>(context);
  if (!device->enter_routine()) return false;
  bool ours = false;
  if (__atomic_load_n(&device->wiring_mode_, __ATOMIC_ACQUIRE)) {
    // The wiring check (B9): RESET_COMPLETED arrived as an interrupt. Mask the level-triggered line and record it.
    driver::IRegisterSpace& registers = *device->config_.registers;
    if ((registers.read32(reg::kGpuIrqStatus) & reg::kGpuIrqResetCompleted) != 0) {
      registers.write32(reg::kGpuIrqMask, 0);
      __atomic_store_n(&device->wiring_fired_, true, __ATOMIC_RELEASE);
      ours = true;
    }
  } else {
    ours = device->parts_->gpu.top_half();
    if (ours) device->defer();
  }
  device->leave_routine();
  return ours;
}

// --- The thread half.

void MaliMidgardDevice::work_main(void* context) {
  MaliMidgardDevice* device = static_cast<MaliMidgardDevice*>(context);
  kernel::ScopedMutex guard(device->lock_);
  if (!device->started() || device->runtime_suspended() || device->lost()) return;
  device->service_locked();
}

void MaliMidgardDevice::service_locked() {
  Parts& p = *parts_;
  (void)p.gpu.bottom_half(&p.counters);
  (void)p.mmu.bottom_half();
  (void)p.jobs.bottom_half();
  reset_if_needed_locked();
}

void MaliMidgardDevice::reset_if_needed_locked() {
  Parts& p = *parts_;
  const uint32_t faults = p.gpu.fault_count();
  const bool gpu_fault = faults != gpu_faults_handled_;   // 14.4 step 2: the GPU interrupt stays masked until this reset
  if (p.jobs.reset_reasons() == 0 && !p.mmu.reset_pending() && !gpu_fault) return;
  gpu_faults_handled_ = faults;
  (void)full_reset_locked(0);
}

bool MaliMidgardDevice::full_reset_locked(uint32_t guilty_slots) {
  Parts& p = *parts_;
  // 15.5 steps 1 to 6.
  p.jobs.begin_reset(guilty_slots);
  p.mmu.set_powered(false);   // (no AS command while the GPU resets; the reset leaves every AS inactive)
  // Step 7.
  ControlStatus status;
  {
    kernel::ScopedMutex cycles(cycle_lock_);
    status = p.control.reinitialize(false);
  }
  __atomic_add_fetch(&resets_, 1u, __ATOMIC_ACQ_REL);
  if (status != ControlStatus::kOk) [[unlikely]] {
    control_status_ = status;
    lose_locked("lost: the GPU did not come back from a reset");
    return false;
  }
  p.mmu.forget_all();
  p.mmu.clear_reset_pending();
  p.mmu.set_powered(true);
  p.counters.mark_interrupted();
  p.gpu.rearm();
  // Step 8.
  p.jobs.end_reset();
  return true;
}

void MaliMidgardDevice::lose_locked(const char* why) {
  Parts& p = *parts_;
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
  status_ = why;
  p.jobs.set_running(false);
  p.jobs.abandon_all();
  set_active(false);
  p.gpu.set_powered(false);
  p.mmu.set_powered(false);
  (void)p.control.shutdown();
}

// --- Housekeeping.

void MaliMidgardDevice::poll_lines() {
  // A line that is not attached: its fast routine is called from here (it reads STATUS first, so a quiet block costs one read).
  if (!attached_[kJobLine]) (void)job_routine(this);
  if (!attached_[kMmuLine]) (void)mmu_routine(this);
  if (!attached_[kGpuLine]) (void)gpu_routine(this);
}

void MaliMidgardDevice::poll() {
  if (!started()) return;
  poll_lines();
  // Without the thread the work routine runs here (outside the device mutex: it takes it).
  if (!work_.threaded() && __atomic_exchange_n(&work_pending_, false, __ATOMIC_ACQ_REL)) work_main(this);
  kernel::ScopedMutex guard(lock_);
  if (!started() || lost() || system_suspended_) return;
  housekeeping_locked();
}

void MaliMidgardDevice::housekeeping_locked() {
  Parts& p = *parts_;
  if (runtime_suspended()) return;
  (void)p.jobs.tick();   // (a reset it asks for is made just below)
  reset_if_needed_locked();
  if (lost()) return;
  // The time after the tick and the reset: a chain they ended counts as activity now, not before.
  const uint64_t now = config_.time->now_us();
  scale_locked(now);
  // 15.3: suspend 50 ms after the last chain, never while one is queued or running, never under an active counter session.
  if (config_.runtime_pm && !p.counters.enabled() && p.jobs.idle()) {
    const uint64_t activity = p.jobs.last_activity_us();
    const uint64_t last = activity > awake_since_us_ ? activity : awake_since_us_;
    if (now >= last && now - last >= kAutosuspendUs) runtime_suspend_locked();
  }
}

void MaliMidgardDevice::scale_locked(uint64_t now) {
  if (!dvfs_enabled_ || now < last_sample_us_ || now - last_sample_us_ < MaliMidgardDvfs::kPeriodUs) return;
  Parts& p = *parts_;
  const uint64_t period = now - last_sample_us_;
  last_sample_us_ = now;
  const uint32_t next = dvfs_.decide(p.jobs.take_busy_us(), period);
  if (next == dvfs_.current()) return;
  const OperatingPoint& point = dvfs_.point(next);
  if (config_.resources->set_operating_point(*config_.device, point.hertz, point.microvolts) == driver::ResourceStatus::Ok) dvfs_.set_current(next);
}

void MaliMidgardDevice::runtime_suspend_locked() {
  Parts& p = *parts_;
  if (!p.jobs.idle()) return;   // step 1: refused (tried again at the next poll)
  p.jobs.set_running(false);
  set_active(false);            // step 2: the fast routines ignore their lines from here on
  p.gpu.set_powered(false);
  p.mmu.set_powered(false);
  (void)p.control.shutdown();   // JOB, MMU, GPU masks in that order; step 3: shader cores, tiler, L2 down
  p.counters.mark_interrupted();
  p.mmu.forget_all();           // no register state survives (Resume)
  p.platform.runtime_suspend(); // step 4: the power domain only
  __atomic_store_n(&runtime_suspended_, true, __ATOMIC_RELEASE);
  __atomic_add_fetch(&runtime_suspends_, 1u, __ATOMIC_ACQ_REL);
  status_ = "running: runtime suspended";
}

bool MaliMidgardDevice::wake_locked() {
  Parts& p = *parts_;
  if (p.platform.runtime_resume() != driver::ResourceStatus::Ok) [[unlikely]] {
    status_ = "running: the power domain did not come back";
    return false;   // still suspended; the next submission tries again
  }
  ControlStatus status;
  {
    kernel::ScopedMutex cycles(cycle_lock_);
    status = p.control.reinitialize(true);
  }
  if (status != ControlStatus::kOk) [[unlikely]] {
    control_status_ = status;
    __atomic_store_n(&runtime_suspended_, false, __ATOMIC_RELEASE);
    lose_locked("lost: the GPU did not come back from runtime suspend");
    return false;
  }
  p.mmu.forget_all();
  p.mmu.set_powered(true);
  p.gpu.rearm();
  p.gpu.set_powered(true);
  set_active(true);
  __atomic_store_n(&runtime_suspended_, false, __ATOMIC_RELEASE);
  awake_since_us_ = config_.time->now_us();
  p.jobs.set_running(true);
  status_ = "running";
  return true;
}

// --- Work.

JobStatus MaliMidgardDevice::submit(const ChainRequest& request, Submission* out) {
  kernel::ScopedMutex guard(lock_);
  if (!started() || lost() || system_suspended_) [[unlikely]] return JobStatus::kStopped;
  if (runtime_suspended() && !wake_locked()) [[unlikely]] return JobStatus::kStopped;
  return parts_->jobs.submit(request, out);
}

driver::FenceStatus MaliMidgardDevice::wait(const Submission& submission, uint64_t timeout_us) {
  MaliMidgardJobManager* manager = jobs();
  if (!manager) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded() || polled()) poll();
    if (manager->finished(submission)) return manager->wait(submission, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t left = timeout_us - waited;
    if (threaded()) {
      const uint64_t slice = left < kHousekeepingUs ? left : kHousekeepingUs;
      (void)manager->wait(submission, slice);
      waited += slice;
    } else {
      const uint64_t slice = left < 100 ? left : 100;
      config_.time->delay_us(slice);
      waited += slice;
    }
  }
}

bool MaliMidgardDevice::destroy_context(uint32_t context, MaliMidgardAddressSpace& space) {
  MaliMidgardJobManager* manager = jobs();
  if (!manager) return true;
  manager->kill_context(context);
  const uint64_t start = config_.time->now_us();
  while (manager->has_chains(context)) {
    if (config_.time->now_us() - start >= MaliMidgardJobManager::kWatchdogUs) [[unlikely]] return false;
    poll();
    config_.time->delay_us(100);
  }
  return parts_->mmu.unbind(space);
}

// --- Power.

bool MaliMidgardDevice::suspend() {
  if (!started()) return true;
  const uint64_t start = config_.time->now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(lock_);
      if (lost()) return true;
      if (parts_->jobs.idle()) {
        if (!runtime_suspended()) runtime_suspend_locked();
        parts_->platform.power_down();   // system sleep: every platform resource, not only the domain
        system_suspended_ = true;
        status_ = "suspended";
        return true;
      }
    }
    if (config_.time->now_us() - start >= kSuspendIdleLimitUs) [[unlikely]] return false;
    poll();
    config_.time->delay_us(100);
  }
}

bool MaliMidgardDevice::resume() {
  if (!started()) return true;
  kernel::ScopedMutex guard(lock_);
  if (lost()) return false;
  if (!system_suspended_) return true;
  Parts& p = *parts_;
  if (p.platform.power_up() != driver::ResourceStatus::Ok) [[unlikely]] {
    status_ = "lost: the platform resources did not come back";
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return false;
  }
  system_suspended_ = false;
  // The platform is fully on again; the domain is on with it: what remains of a runtime resume is the reset sequence.
  if (!wake_locked()) [[unlikely]] return false;
  if (dvfs_enabled_) {
    const OperatingPoint& point = dvfs_.point(dvfs_.current());
    (void)config_.resources->set_operating_point(*config_.device, point.hertz, point.microvolts);
  }
  return true;
}

// --- The cycle counter (shared by the MMU manager's 6367 drain and any other user).

void MaliMidgardDevice::cycle_counter_get() {
  kernel::ScopedMutex guard(cycle_lock_);
  if (parts_) parts_->control.cycle_counter_get();
}

void MaliMidgardDevice::cycle_counter_put() {
  kernel::ScopedMutex guard(cycle_lock_);
  if (parts_) parts_->control.cycle_counter_put();
}

uint64_t MaliMidgardDevice::read_cycle_count() {
  kernel::ScopedMutex guard(cycle_lock_);
  return parts_ ? parts_->control.read_cycle_count() : 0;
}

// --- Start and stop.

void MaliMidgardDevice::attach_lines() {
  static constexpr driver::InterruptRoutine kRoutines[kLines] = {&job_routine, &mmu_routine, &gpu_routine};
  for (uint32_t line = 0; line < kLines; ++line) {
    const LineSetup& setup = config_.lines[line];
    attached_[line] = config_.interrupts && setup.present &&
                      config_.interrupts->attach(setup.number, setup.level, setup.active_high, kRoutines[line], this, kLineNames[line]);
  }
}

void MaliMidgardDevice::detach_lines() {
  static constexpr driver::InterruptRoutine kRoutines[kLines] = {&job_routine, &mmu_routine, &gpu_routine};
  for (uint32_t line = 0; line < kLines; ++line) {
    if (!attached_[line]) continue;
    config_.interrupts->detach(config_.lines[line].number, kRoutines[line], this);
    attached_[line] = false;
  }
}

void MaliMidgardDevice::undo_start() {
  set_active(false);
  detach_lines();
  work_.stop();
  if (parts_) {
    (void)parts_->control.shutdown();
    parts_->platform.power_down();
  }
  parts_ = UniquePointer<Parts>();
}

MaliMidgardDevice::StartError MaliMidgardDevice::start(const Config& config) {
  if (started()) return StartError::kNone;
  if (!config.allocator || !config.time || !config.registers || !config.device || config.registers->length() < 0x4000) [[unlikely]] {
    status_ = "bad configuration: no register window, node, time source or allocator";
    return StartError::kBadConfig;
  }
  config_ = config;
  lost_ = runtime_suspended_ = system_suspended_ = stopping_ = false;
  wiring_mode_ = wiring_fired_ = false;
  wiring_ = WiringStatus::kNotReachingCpu;
  control_status_ = ControlStatus::kNotInitialized;
  parts_ = UniquePointer<Parts>::make(*config.allocator, config.resources, *config.device, *config.registers, *config.time);
  if (!parts_) [[unlikely]] {
    status_ = "out of memory";
    return StartError::kOutOfMemory;
  }
  Parts& p = *parts_;
  // Step 1: the platform resources; they must be on before the first register access (section 4).
  if (p.platform.power_up() != driver::ResourceStatus::Ok) [[unlikely]] {
    status_ = p.platform.failure_text() ? p.platform.failure_text() : "a platform resource failed";
    parts_ = UniquePointer<Parts>();
    return StartError::kPlatform;
  }
  // The lines and their thread half. The wiring check (section 7 step 3, B9) runs when the "gpu" line is attached; a line that does not
  // reach the CPU makes the whole device polled.
  attach_lines();
  if (config.threads) (void)work_.start("mali-midgard", &work_main, this);
  set_active(true);
  if (attached_[kGpuLine]) {
    __atomic_store_n(&wiring_mode_, true, __ATOMIC_RELEASE);
    wiring_ = p.control.check_interrupt_wiring(*this);
    __atomic_store_n(&wiring_mode_, false, __ATOMIC_RELEASE);
    if (wiring_ == WiringStatus::kResetTimeout) [[unlikely]] {
      status_ = "the GPU does not complete a reset";
      undo_start();
      return StartError::kWiring;
    }
    if (wiring_ == WiringStatus::kNotReachingCpu) {
      set_active(false);
      detach_lines();
      set_active(true);
    }
  }
  // Steps 3 to 10.
  control_status_ = p.control.initialize(config.control);
  if (control_status_ != ControlStatus::kOk) [[unlikely]] {
    status_ = control_status_name(control_status_);
    undo_start();
    return StartError::kControl;
  }
  const Identity& identity = p.control.identity();
  const Features& features = p.control.features();
  p.mmu.configure(identity, features.as_present, this);
  p.mmu.set_powered(true);
  p.jobs.configure(identity, features, p.control.core_mask());
  p.gpu.set_powered(true);
  // Frequency scaling: the highest operating point first (the work is not known yet).
  dvfs_.clear();
  for (const OperatingPoint& point : config.operating_points) (void)dvfs_.add(point);
  dvfs_enabled_ = false;
  if (config.resources && dvfs_.enabled()) {
    const OperatingPoint& top = dvfs_.point(dvfs_.highest());
    if (config.resources->set_operating_point(*config.device, top.hertz, top.microvolts) == driver::ResourceStatus::Ok) {
      dvfs_.set_current(dvfs_.highest());
      dvfs_enabled_ = true;
    }
  }
  awake_since_us_ = last_sample_us_ = config.time->now_us();
  gpu_faults_handled_ = p.gpu.fault_count();
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  p.jobs.set_running(true);
  if (config.threads) housekeeping_ = kernel::spawn(&housekeeping_main, this, "mali-midgard-housekeeping");
  status_ = polled() ? "running, polled" : "running";
  return StartError::kNone;
}

void MaliMidgardDevice::housekeeping_main(void* context) {
  MaliMidgardDevice* device = static_cast<MaliMidgardDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

void MaliMidgardDevice::stop() {
  if (!started()) return;
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(lock_);
    Parts& p = *parts_;
    p.jobs.set_running(false);
    p.jobs.abandon_all();
    set_active(false);
    p.gpu.set_powered(false);
    p.mmu.set_powered(false);
    __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  }
  detach_lines();
  work_.stop();
  if (!system_suspended_) {
    if (!runtime_suspended() && !lost()) (void)parts_->control.shutdown();
    parts_->platform.power_down();
  }
  parts_ = UniquePointer<Parts>();
  status_ = "stopped";
}

}  // namespace hardware::mali_midgard
