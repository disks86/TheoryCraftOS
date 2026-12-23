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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::mali_valhall_jm {

namespace {

constexpr const char* kStartErrorNames[] = {
    "ok", "bad setup", "reset timed out", "not a Valhall JM GPU", "register window too small for G78AE", "unsupported VA size",
    "no workaround blob: valhall-1691526.wa", "bad workaround blob", "power on failed", "out of memory", "already started",
};

constexpr uint32_t kAllCounters = 0xFFFFFFFFu;

}  // namespace

const char* start_error_name(StartError error) {
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kStartErrorNames) / sizeof(kStartErrorNames[0]) ? kStartErrorNames[index] : "unknown";
}

MaliValhallJmDevice::MaliValhallJmDevice(allocators::IAllocator& allocator) : allocator_(allocator) {}

// --- Start and stop

StartError MaliValhallJmDevice::start(const DeviceSetup& setup) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return StartError::AlreadyStarted;
  if (!setup.registers || !setup.time || setup.window_bytes < kMinWindowBytes) [[unlikely]] return StartError::BadSetup;
  const StartError error = bring_up(setup);
  if (error != StartError::None) [[unlikely]] {
    tear_down();
    return error;
  }
  __atomic_store_n(&lost_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&last_busy_us_, time_->now_us(), __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  // 7.1 step 6: the autosuspend runs from here (null without a scheduler: poll() and wait() then do its work).
  if (setup.start_housekeeping) housekeeping_ = kernel::spawn(&housekeeping_main, this, "mali-jm");
  return StartError::None;
}

StartError MaliValhallJmDevice::bring_up(const DeviceSetup& setup) {
  registers_ = setup.registers;
  time_ = setup.time;
  interrupts_ = setup.interrupts;
  for (bool& attached : attached_) attached = false;
  gpu_ = UniquePointer<MaliValhallJmGpuControl>::make(allocator_, *registers_, *time_);
  if (!gpu_) [[unlikely]] return StartError::OutOfMemory;

  // 7.2 steps 1 to 3: reset, identification registers, model and errata.
  first_reset_ = gpu_->soft_reset();
  if (first_reset_ == ResetResult::Timeout) [[unlikely]] return StartError::ResetTimeout;
  raw_ = RawFeatures();
  gpu_->read_features(raw_);
  const Optional<Identity> who = identify(raw_.gpu_id, technology_from(raw_.thread_features));
  if (!who.has_value()) [[unlikely]] return StartError::NotValhallJm;
  identity_ = *who;
  properties_ = derive_properties(raw_);
  if (identity_.model->product == Product::G78Ae && setup.window_bytes < kG78AeWindowBytes) [[unlikely]] return StartError::WindowTooSmall;
  if (properties_.va_bits < 33 || properties_.va_bits > 48) [[unlikely]] return StartError::TooFewVaBits;
  gpu_->set_identity(identity_, raw_);

  // 7.2 step 5 and 7.4 step 1: what the configuration registers get after every reset.
  config_ = GpuConfig();
  config_.coherency = select_coherency(setup.options.dma_coherent, setup.options.system_coherency, raw_.coherency_features);
  if (setup.options.idvs_group_size.has_value()) config_.idvs_group_size = *setup.options.idvs_group_size;
  config_.jm_config = setup.options.quirks_gpu;
  config_.shader_config = setup.options.quirks_sc;
  config_.tiler_config = setup.options.quirks_tiler;
  config_.l2_mmu_config = setup.options.quirks_mmu;
  config_.manual_stack_power = setup.manual_stack_power;

  // Section 9: the page-table format (Mali LPAE; AArch64 where the SoC needs it), the VA and PA widths of MMU_FEATURES (7.2 step 4).
  mmu_settings_ = MmuSettings();
  mmu_settings_.kind = setup.force_aarch64_page_tables ? PageTableKind::Aarch64 : PageTableKind::MaliLpae;
  mmu_settings_.coherent = config_.coherency.coherent();
  mmu_settings_.va_bits = properties_.va_bits;
  mmu_settings_.pa_bits = properties_.pa_bits;
  mmu_settings_.as_present = raw_.as_present;
  mmu_ = UniquePointer<MaliValhallJmMmu>::make(allocator_, *registers_, *time_, mmu_settings_);
  if (!mmu_) [[unlikely]] return StartError::OutOfMemory;

  // Section 8: the TTRX_3485 parts need Arm's blob (kbase refuses to probe them without it).
  if (identity_.has(Erratum::Ttrx3485)) {
    if (!setup.firmware) [[unlikely]] return StartError::NoWorkaround;
    ByteBuffer image(allocator_);
    if (!setup.firmware->read(kWorkaroundFirmwareName, image)) [[unlikely]] return StartError::NoWorkaround;
    dummy_ = UniquePointer<MaliValhallJmDummyJob>::make(allocator_, allocator_, *registers_, *time_, *mmu_);
    if (!dummy_) [[unlikely]] return StartError::OutOfMemory;
    workaround_error_ = dummy_->load(image.view(), raw_.js_present);
    if (workaround_error_ == BlobError::OutOfMemory) [[unlikely]] return StartError::OutOfMemory;
    if (workaround_error_ != BlobError::None) [[unlikely]] return StartError::BadWorkaround;
    dummy_->set_shader_present(raw_.shader_present);
    gpu_->set_shader_power(dummy_.get());
  }

  // The job manager and its deferred part; the MMU's deferred part.
  JobManagerSettings jobs;
  jobs.js_present = raw_.js_present;
  for (uint32_t n = 0; n < kMaxJobSlots; ++n) jobs.js_features[n] = raw_.js_features[n];
  jobs.shader_present = core_group_mask(raw_.l2_present, raw_.shader_present);
  jobs.flush_reduction = identity_.has(Feature::FlushReduction);
  jobs.reset_after_bus_fault = identity_.has(Erratum::Ttrx3076);
  jobs.long_compute_rule = identity_.has(Erratum::Issue9435);
  jobs_ = UniquePointer<MaliValhallJmJobManager>::make(allocator_, *registers_, *time_, *mmu_, jobs, *this);
  if (!jobs_) [[unlikely]] return StartError::OutOfMemory;
  (void)job_work_.start("mali-jm-job", &MaliValhallJmJobManager::work_routine, jobs_.get());   // false: pumped from poll()
  (void)mmu_work_.start("mali-jm-mmu", &MaliValhallJmDevice::mmu_work_routine, this);
  jobs_->set_work(&job_work_);
  mmu_->set_work(&mmu_work_);

  // 7.2 step 6: the `gpu` line, then 7.4 with the MMU ready for the workaround's context, then the `mmu` and `job` lines (7.1 step 5).
  gpu_->set_powered(true);
  if (interrupts_ && setup.lines.has_value()) {
    lines_ = *setup.lines;
    attached_[kGpuLine] = interrupts_->attach(lines_.gpu.number, lines_.gpu.level, lines_.gpu.active_high, &MaliValhallJmGpuControl::interrupt_routine,
                                              gpu_.get(), "mali-gpu");
  }
  {
    kernel::ScopedMutex power(power_mutex_);
    gpu_->configure(config_);
    mmu_->set_powered(true);
    mmu_->reset();
    power_result_ = gpu_->power_on();
  }
  if (power_result_ != PowerResult::Ok) [[unlikely]] return StartError::PowerOnFailed;
  jobs_->set_powered(true);
  jobs_->reset_interrupts();
  if (interrupts_ && setup.lines.has_value()) {
    attached_[kMmuLine] = interrupts_->attach(lines_.mmu.number, lines_.mmu.level, lines_.mmu.active_high, &MaliValhallJmMmu::interrupt_routine,
                                              mmu_.get(), "mali-mmu");
    attached_[kJobLine] = interrupts_->attach(lines_.job.number, lines_.job.level, lines_.job.active_high,
                                              &MaliValhallJmJobManager::interrupt_routine, jobs_.get(), "mali-job");
  }
  jobs_->set_interrupts_attached(attached_[kJobLine]);
  return StartError::None;
}

void MaliValhallJmDevice::detach_lines() {
  if (!interrupts_) return;
  if (attached_[kJobLine]) interrupts_->detach(lines_.job.number, &MaliValhallJmJobManager::interrupt_routine, jobs_.get());
  if (attached_[kMmuLine]) interrupts_->detach(lines_.mmu.number, &MaliValhallJmMmu::interrupt_routine, mmu_.get());
  if (attached_[kGpuLine]) interrupts_->detach(lines_.gpu.number, &MaliValhallJmGpuControl::interrupt_routine, gpu_.get());
  for (bool& attached : attached_) attached = false;
  if (jobs_) jobs_->set_interrupts_attached(false);
}

void MaliValhallJmDevice::tear_down() {
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  if (jobs_) jobs_->shutdown();   // every chain failed; the slots stopped
  detach_lines();
  job_work_.stop();
  mmu_work_.stop();
  counters_release_locked();
  if (gpu_ && registers_) {
    kernel::ScopedMutex power(power_mutex_);
    if (mmu_) mmu_->quiesce();
    registers_->write32(reg::kJobIrqMask, 0);
    registers_->write32(reg::kGpuIrqMask, 0);
    gpu_->set_powered(false);
    // (Also after a failed start: whatever came on goes off. An unidentified GPU was never powered.)
    if (!__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) (void)gpu_->power_off();
  }
  jobs_ = UniquePointer<MaliValhallJmJobManager>();
  dummy_ = UniquePointer<MaliValhallJmDummyJob>();
  mmu_ = UniquePointer<MaliValhallJmMmu>();
  gpu_ = UniquePointer<MaliValhallJmGpuControl>();
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
}

void MaliValhallJmDevice::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  tear_down();
}

void MaliValhallJmDevice::housekeeping_main(void* context) {
  MaliValhallJmDevice* device = static_cast<MaliValhallJmDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

// --- 7.6

bool MaliValhallJmDevice::reset_and_power_locked() {
  // 1. Soft reset with the hard-reset fallback (7.3).
  if (gpu_->soft_reset() == ResetResult::Timeout) [[unlikely]] return false;
  // The reset ended protected mode, if the GPU was in it (15.7).
  if (jobs_) jobs_->gpu_was_reset();
  gpu_->configure(config_);
  // 3. MMU reset, before the power-on of step 2 here: with the TTRX_3485 workaround the power-on runs the blob's chain in its own context, which must
  // be given an address space afresh (the reset disabled every AS while the old assignments would still be believed).
  mmu_->set_powered(true);
  mmu_->reset();
  // 2. Power on (7.4).
  if (gpu_->power_on() != PowerResult::Ok) [[unlikely]] return false;
  // The cycle counter (stopped by the reset) for the chains and the counter session that hold it.
  gpu_->restart_cycle_counter();
  // 5. The performance counters of an active session (15.5 step 5).
  if (__atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE)) counters_program_locked();
  __atomic_fetch_add(&full_resets_, 1u, __ATOMIC_ACQ_REL);
  return true;
}

bool MaliValhallJmDevice::full_reset() {
  kernel::ScopedMutex power(power_mutex_);
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) return true;   // the resume performs this very reset
  if (!reset_and_power_locked()) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return false;
  }
  // 4. The job interrupts (the job manager's own registers; it holds its mutex and asked for this).
  jobs_->reset_interrupts();
  return true;
}

// --- Protected mode (15.7)

bool MaliValhallJmDevice::enter_protected_mode() {
  kernel::ScopedMutex power(power_mutex_);
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE) || __atomic_load_n(&lost_, __ATOMIC_ACQUIRE)) [[unlikely]] return false;
  // Step 2: the counters must be off in protected mode (the session stays; the exit's reset programs them again).
  const bool counting = __atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE);
  if (counting) registers_->write32(reg::kPrfcntConfig, kPrfcntModeOff);
  const ProtectedResult result = gpu_->enter_protected_mode();
  __atomic_store_n(&protected_result_, static_cast<uint8_t>(result), __ATOMIC_RELEASE);
  if (result == ProtectedResult::Ok) return true;
  if (result == ProtectedResult::Unsupported) {
    // Nothing was changed but the counters.
    if (counting) counters_program_locked();
    return false;
  }
  // Part of the sequence ran (power, coherency, perhaps the command): back to normal operation through the reset of 7.6.
  if (!reset_and_power_locked()) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return false;
  }
  jobs_->reset_interrupts();
  return false;
}

bool MaliValhallJmDevice::exit_protected_mode() {
  kernel::ScopedMutex power(power_mutex_);
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) return true;   // the resume resets the GPU, which ends protected mode
  // Step 1: the protected chains have finished (the job manager calls with every slot empty); the L2 goes off with the rest of the GPU. A timeout
  // here does not matter: the reset follows.
  (void)gpu_->power_off();
  // Steps 2 and 3: the reset (the only way out), the configuration and coherency, power on, the MMU, the counters.
  if (!reset_and_power_locked()) [[unlikely]] {
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return false;
  }
  if (gpu_->protected_mode_active()) [[unlikely]] __atomic_fetch_add(&protected_exit_warnings_, 1u, __ATOMIC_ACQ_REL);
  jobs_->reset_interrupts();
  return true;
}

// --- Work

SubmitError MaliValhallJmDevice::submit(const ChainSubmission& chain, uint64_t* fence) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || device_lost()) [[unlikely]] return SubmitError::DeviceLost;
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE) && !runtime_resume_locked()) [[unlikely]] return SubmitError::DeviceLost;
  __atomic_store_n(&last_busy_us_, time_->now_us(), __ATOMIC_RELEASE);
  return jobs_->submit(chain, fence);
}

driver::FenceStatus MaliValhallJmDevice::wait(uint32_t slot, uint64_t fence, uint64_t timeout_us) {
  if (!started()) [[unlikely]] return driver::FenceStatus::Failed;
  const uint64_t start = time_->now_us();
  for (;;) {
    // One look (the job manager's own wait with no time left polls once), then the rest of the device.
    const driver::FenceStatus status = jobs_->wait(slot, fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    poll();
    if (time_->now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    // (Also with a thread and a line, where the look above already slept on the timeline: the time source must move for the job timeouts of 10.4 to
    // be seen, and a completion wakes the next look at once.)
    time_->delay_us(kWaitPollUs);
  }
}

void MaliValhallJmDevice::poll() {
  if (!started()) return;
  if (!__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) {
    if (!attached_[kGpuLine]) (void)gpu_->handle_interrupt();
    if (!attached_[kMmuLine]) (void)mmu_->handle_interrupt();
  }
  (void)mmu_work_.pump();
  jobs_->poll();
  // The autosuspend (7.1 step 6): 50 ms without work. Skipped while someone else holds the device (a submission, a counter dump).
  const uint64_t now = time_->now_us();
  if (!jobs_->idle()) {
    __atomic_store_n(&last_busy_us_, now, __ATOMIC_RELEASE);
    return;
  }
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE) || __atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE)) return;
  if (now - __atomic_load_n(&last_busy_us_, __ATOMIC_ACQUIRE) < kAutosuspendUs) return;
  if (!mutex_.try_lock()) return;
  if (started_ && !stopping_) (void)runtime_suspend_locked();
  mutex_.unlock();
}

// --- Runtime power management (15.2)

bool MaliValhallJmDevice::runtime_suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  return runtime_suspend_locked();
}

bool MaliValhallJmDevice::runtime_suspend_locked() {
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) return true;
  // A counter session keeps the GPU up: its counters live in the GPU and a power-down would lose them.
  if (__atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE) || device_lost()) return false;
  if (!jobs_->idle()) return false;   // refuse while a chain is queued or running
  // Mask the job, MMU and GPU interrupts. Nothing can be queued meanwhile (submissions take mutex_); idle() again waits for a deferred part that is
  // running to finish, so that none writes its mask after this.
  jobs_->set_powered(false);
  (void)jobs_->idle();
  registers_->write32(reg::kJobIrqMask, 0);
  mmu_->quiesce();
  gpu_->set_powered(false);
  registers_->write32(reg::kGpuIrqMask, 0);
  {
    kernel::ScopedMutex power(power_mutex_);
    __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
    power_result_ = gpu_->power_off();   // (a timeout is only noted: the resume resets the GPU, 7.5)
  }
  __atomic_fetch_add(&suspends_, 1u, __ATOMIC_ACQ_REL);
  return true;
}

bool MaliValhallJmDevice::runtime_resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  return runtime_resume_locked();
}

bool MaliValhallJmDevice::runtime_resume_locked() {
  if (!__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) return !device_lost();
  bool ok;
  {
    kernel::ScopedMutex power(power_mutex_);
    gpu_->set_powered(true);
    ok = reset_and_power_locked();
    if (ok) __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  }
  if (!ok) [[unlikely]] {
    gpu_->set_powered(false);
    mmu_->quiesce();
    __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
    return false;
  }
  jobs_->set_powered(true);
  jobs_->reset_interrupts();
  jobs_->kick();
  __atomic_store_n(&last_busy_us_, time_->now_us(), __ATOMIC_RELEASE);
  return true;
}

// --- Performance counters (15.5)

uint64_t MaliValhallJmDevice::sample_bytes() const {
  return uint64_t{properties_.l2_slices + properties_.core_id_range + 2} * kCounterBlockBytes;
}

void MaliValhallJmDevice::counters_program_locked() {
  // Step 2 (after the AS and the cycle counter): every counter of every block, then the mode, the address space and the counter set.
  if (counter_vm_) {
    const Optional<uint32_t> as = mmu_->address_space_of(*counter_vm_);
    if (!as.has_value()) {
      // After a reset the MMU forgot every assignment: the session's context gets an AS afresh (all are free right after the reset).
      const Optional<uint32_t> fresh = mmu_->acquire(*counter_vm_);
      if (fresh.has_value()) counter_as_ = *fresh;
    }
  }
  registers_->write32(reg::kPrfcntJmEn, kAllCounters);
  registers_->write32(reg::kPrfcntShaderEn, kAllCounters);
  registers_->write32(reg::kPrfcntMmuL2En, kAllCounters);
  registers_->write32(reg::kPrfcntTilerEn, kAllCounters);
  registers_->write32(reg::kPrfcntConfig, (counter_as_ << kPrfcntAsShift) | (counter_set_ << kPrfcntSetShift) | kPrfcntModeManual);
}

CounterStart MaliValhallJmDevice::counters_start(uint32_t counter_set) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || device_lost()) [[unlikely]] return CounterStart::Suspended;
  if (counters_active_) [[unlikely]] return CounterStart::Busy;
  if (counter_set > 3) [[unlikely]] return CounterStart::BadSet;
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE) && !runtime_resume_locked()) [[unlikely]] return CounterStart::Suspended;
  // Step 1: the dump buffer, mapped in the session's own context.
  counter_vm_ = UniquePointer<MaliValhallJmVm>::make(allocator_, allocator_, *mmu_);
  if (!counter_vm_ || !counter_vm_->initialize()) [[unlikely]] {
    counter_vm_ = UniquePointer<MaliValhallJmVm>();
    return CounterStart::OutOfMemory;
  }
  if (!counter_buffer_.allocate(allocator_, sample_bytes(), 4096) ||
      counter_vm_->map(counter_buffer_.bus(), counter_buffer_.size(), kMapRead | kMapWrite, &counter_va_) != MapError::None) [[unlikely]] {
    counter_buffer_.release();
    counter_vm_ = UniquePointer<MaliValhallJmVm>();
    return CounterStart::OutOfMemory;
  }
  // Step 2: an AS for the context, kept for the session; the cycle counter; the enables and the configuration.
  {
    kernel::ScopedMutex power(power_mutex_);
    const Optional<uint32_t> as = mmu_->acquire(*counter_vm_);
    if (!as.has_value()) [[unlikely]] {
      counter_vm_ = UniquePointer<MaliValhallJmVm>();
      counter_buffer_.release();
      return CounterStart::NoAddressSpace;
    }
    counter_as_ = *as;
    counter_set_ = counter_set;
    gpu_->cycle_counter_get();
    counters_program_locked();
    __atomic_store_n(&counters_active_, true, __ATOMIC_RELEASE);
  }
  return CounterStart::Ok;
}

CounterDump MaliValhallJmDevice::counters_dump(ByteView out) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !counters_active_) [[unlikely]] return CounterDump::NoSession;
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) [[unlikely]] return CounterDump::Suspended;
  const uint64_t bytes = sample_bytes();
  if (out.size() < bytes) [[unlikely]] return CounterDump::ShortBuffer;
  const uint32_t resets_before = full_resets();
  const uint32_t protected_before = jobs_->protected_entries();
  if (jobs_->protected_mode()) [[unlikely]] return CounterDump::ProtectedMode;
  // Step 3: the sample, then a clean unless the GPU is fully coherent (ACE).
  const bool sampled = gpu_->sample_counters(counter_va_, config_.coherency.protocol != kCoherencyAce, !attached_[kGpuLine], kCounterDumpTimeoutUs);
  if (jobs_->protected_entries() != protected_before) [[unlikely]] return CounterDump::ProtectedMode;   // the counters were switched off meanwhile
  if (full_resets() != resets_before) [[unlikely]] return CounterDump::Interrupted;   // step 5
  if (!sampled) [[unlikely]] return CounterDump::Timeout;
  counter_buffer_.invalidate();
  out.first(bytes).copy_from(ConstByteView(counter_buffer_.view()).first(bytes));
  return CounterDump::Ok;
}

void MaliValhallJmDevice::counters_release_locked() {
  if (!__atomic_load_n(&counters_active_, __ATOMIC_ACQUIRE)) return;
  {
    // Step 4: mode off, every enable 0, the cycle counter and the AS given back.
    kernel::ScopedMutex power(power_mutex_);
    registers_->write32(reg::kPrfcntConfig, kPrfcntModeOff);
    registers_->write32(reg::kPrfcntJmEn, 0);
    registers_->write32(reg::kPrfcntShaderEn, 0);
    registers_->write32(reg::kPrfcntMmuL2En, 0);
    registers_->write32(reg::kPrfcntTilerEn, 0);
    gpu_->cycle_counter_put();
    if (mmu_->address_space_of(*counter_vm_).has_value()) mmu_->release(counter_as_);
    __atomic_store_n(&counters_active_, false, __ATOMIC_RELEASE);
  }
  counter_vm_ = UniquePointer<MaliValhallJmVm>();   // (takes the context off its AS and frees its tables)
  counter_buffer_.release();
}

void MaliValhallJmDevice::counters_stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  counters_release_locked();
}

}  // namespace hardware::mali_valhall_jm
