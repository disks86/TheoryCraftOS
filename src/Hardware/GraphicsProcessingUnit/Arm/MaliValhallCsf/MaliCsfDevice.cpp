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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::mali_csf {

namespace {

// The ASN hash MediaTek MT8196 needs (16).
constexpr uint32_t kMt8196AsnHash[3] = {0xB, 0xE, 0x0};
constexpr uint32_t kGpuIrqFault = 1u << 0, kGpuIrqProtectedFault = 1u << 1;

void le_write(uint8_t* p, uint64_t value, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) p[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint64_t le_read(const uint8_t* p, uint32_t bytes) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < bytes; ++i) value |= uint64_t{p[i]} << (8 * i);
  return value;
}

// popcount(mask) cores within `present` (17 GROUP_CREATE).
constexpr bool core_mask_ok(uint64_t mask, uint64_t present, uint32_t wanted) {
  return (mask & ~present) == 0 && static_cast<uint32_t>(__builtin_popcountll(mask)) >= wanted;
}

}  // namespace

const char* device_state_name(DeviceState state) {
  switch (state) {
    case DeviceState::Off: return "off";
    case DeviceState::Active: return "active";
    case DeviceState::Suspended: return "suspended";
    case DeviceState::Unusable: return "unusable";
  }
  return "unknown";
}

const char* start_step_name(StartStep step) {
  switch (step) {
    case StartStep::None: return "none";
    case StartStep::Config: return "configuration";
    case StartStep::Resources: return "power domains and supplies";
    case StartStep::Clocks: return "clocks";
    case StartStep::GpuId: return "GPU_ID";
    case StartStep::Unsupported: return "unsupported architecture";
    case StartStep::GpuInfo: return "feature registers";
    case StartStep::Coherency: return "coherency (dma-coherent without ACE-Lite)";
    case StartStep::OutOfMemory: return "out of memory";
    case StartStep::SoftReset: return "soft reset";
    case StartStep::L2: return "L2 power";
    case StartStep::McuVm: return "MCU address space";
    case StartStep::NoFirmware: return "no firmware";
    case StartStep::Firmware: return "firmware image";
    case StartStep::Boot: return "MCU boot";
    case StartStep::Scheduler: return "scheduler";
  }
  return "unknown";
}

// --- Start and stop.

Status MaliCsfDevice::fail_start(StartStep step, Status status) {
  failed_step_ = step;
  failed_status_ = status;
  teardown();
  return status;
}

Status MaliCsfDevice::start(const MaliCsfDeviceConfig& config) {
  kernel::ScopedMutex guard(power_mutex_);
  if (state() != DeviceState::Off) [[unlikely]] return Status::Busy;
  failed_step_ = StartStep::None;
  failed_status_ = Status::Ok;
  firmware_error_ = FirmwareError::None;
  firmware_name_.clear();
  if (!config.allocator || !config.gpu || !config.time || !config.device) [[unlikely]] {
    failed_step_ = StartStep::Config;
    failed_status_ = Status::InvalidArgument;
    return Status::InvalidArgument;
  }
  config_ = config;
  reset_pending_ = reset_on_resume_ = false;
  idle_ = true;
  counters_ = DeviceCounters{};
  const Status s = bring_up();
  if (s != Status::Ok) [[unlikely]] return s;
  __atomic_store_n(&idle_since_, config_.time->now_us(), __ATOMIC_RELEASE);
  set_state(DeviceState::Active);
  if (config_.service_thread) {
    __atomic_store_n(&service_stop_, false, __ATOMIC_RELEASE);
    service_thread_ = kernel::spawn(&service_main, this, "mali-csf-service");   // (null: the owner calls service())
  }
  return Status::Ok;
}

Status MaliCsfDevice::bring_up() {
  allocators::IAllocator& allocator = *config_.allocator;
  driver::IRegisterSpace& gpu = *config_.gpu;
  driver::ITimeSource& time = *config_.time;
  // The dummy LATEST_FLUSH page of 15.2 step 1: its first word reads 1 (a flush ID that always forces the full flush).
  if (!dummy_flush_page_.allocate(allocator, kPageBytes, kPageBytes)) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  le_write(dummy_flush_page_.view().data(), 1, 4);
  dummy_flush_page_.clean();
  // 7.1 steps 1, 2.
  resources_ = UniquePointer<MaliCsfResources>::make(allocator, config_.resources, *config_.device, config_.platform);
  if (!resources_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  Status s = resources_->attach();
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::Resources, s);
  s = resources_->clocks_on();
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::Clocks, s);
  // Steps 3, 4.
  s = read_gpu_id(gpu, &id_);
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::GpuId, s);
  if (power_family(id_) == PowerFamily::Unsupported) [[unlikely]] return fail_start(StartStep::Unsupported, Status::Unsupported);
  s = read_gpu_info(gpu, id_, config_.platform.shader_present_cell ? config_.platform.shader_present : 0, &info_);
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::GpuInfo, s);
  // Step 7.
  L2Config l2;
  if (!choose_coherency(config_.platform.dma_coherent, info_.coherency_features, &l2.coherency)) [[unlikely]]
    return fail_start(StartStep::Coherency, Status::Unsupported);
  coherent_ = l2.coherency == kCoherencyAceLite;
  if (config_.platform.asn_hash_required()) {
    l2.asn_hash = true;
    for (uint32_t i = 0; i < 3; ++i) l2.asn_hash_values[i] = kMt8196AsnHash[i];
  }
  control_ = UniquePointer<MaliCsfGpuControl>::make(allocator, gpu, time, id_);
  if (power_family(id_) == PowerFamily::PwrControl) pwr_ = UniquePointer<MaliCsfPwr>::make(allocator, gpu, time, info_.ray_traversal());
  if (!control_ || (power_family(id_) == PowerFamily::PwrControl && !pwr_)) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  power_ = UniquePointer<MaliCsfPowerOps>::make(allocator, id_, *control_, pwr_.get(), l2);
  mmu_ = UniquePointer<MaliCsfMmu>::make(allocator, gpu, time, *control_, info_.as_present, coherent_);
  if (!power_ || !mmu_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  mmu_->set_gpu2019_3901(erratum_gpu2019_3901(id_));
  // The soft reset panthor leaves out (7.1, end): a bootloader may have left the GPU running.
  s = power_->soft_reset();
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::SoftReset, s);
  // Steps 5, 6, 8; step 9 (the L2).
  power_->enable_interrupts();
  mmu_->enable_interrupts();
  s = power_->l2_power_on();
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::L2, s);
  l2_on_ = true;
  // Step 9: the MCU VM, the firmware, AS0 and the boot.
  mcu_vm_ = UniquePointer<MaliCsfVm>::make(allocator, allocator, coherent_);
  if (!mcu_vm_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  s = mcu_vm_->initialize_mcu(info_.va_bits());
  if (s != Status::Ok) [[unlikely]] return fail_start(StartStep::McuVm, s);
  if (!mali_csf::firmware_name(id_, &firmware_name_)) [[unlikely]] return fail_start(StartStep::Unsupported, Status::Unsupported);
  {
    ByteBuffer file(allocator);
    if (!config_.firmware || !config_.firmware->read(firmware_name_.view(), file)) [[unlikely]]
      return fail_start(StartStep::NoFirmware, Status::NotFound);
    firmware_ = UniquePointer<MaliCsfFirmwareLoader>::make(allocator, allocator);
    if (!firmware_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
    s = firmware_->load(file.view(), *mcu_vm_, &firmware_error_);
    if (s != Status::Ok) [[unlikely]] return fail_start(s == Status::OutOfMemory ? StartStep::OutOfMemory : StartStep::Firmware, s);
  }
  McuConfig mcu_config;
  mcu_config.core_en_mask = info_.shader_present;
  mcu_config.system_timer_hz = config_.system_timer_hz;
  mcu_config.core_clock_hz = config_.core_clock_hz;
  mcu_config.doorbells = config_.platform.doorbells;
  mcu_ = UniquePointer<MaliCsfMcu>::make(allocator, gpu, time, *mmu_, *mcu_vm_, *firmware_, allocator, mcu_config);
  if (!mcu_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  mcu_->set_interface_window(config_.interface_window);
  s = mcu_->boot();
  if (s != Status::Ok) [[unlikely]] return fail_start(s == Status::OutOfMemory ? StartStep::OutOfMemory : StartStep::Boot, s);
  // Step 10.
  if (!encoding_.resolve(id_.arch_major)) [[unlikely]] return fail_start(StartStep::Scheduler, Status::Unsupported);
  as_pool_ = UniquePointer<MaliCsfAsPool>::make(allocator, *mmu_);
  slots_ = UniquePointer<MaliCsfCsgSlots>::make(allocator, mcu_->window(), mcu_->layout(), gpu, config_.platform.doorbells, time);
  if (!as_pool_ || !slots_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  scheduler_ = UniquePointer<MaliCsfScheduler>::make(allocator, allocator, *slots_, mcu_->layout(), encoding_, static_cast<IMaliCsfSchedulerHost&>(*this), time,
                                                    mmu_->user_as_count());
  counters_unit_ = UniquePointer<MaliCsfCounters>::make(allocator, mcu_->window(), mcu_->layout(), gpu, config_.platform.doorbells, time, allocator, *mcu_vm_);
  dvfs_ = UniquePointer<MaliCsfDvfs>::make(allocator, config_.resources, *config_.device, time);
  if (!scheduler_ || !counters_unit_ || !dvfs_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  // 14: the lines.
  MaliCsfIrqHandlers handlers;
  handlers.gpu = &on_gpu;
  handlers.pwr = pwr_ ? &on_pwr : nullptr;
  handlers.mmu = &on_mmu;
  handlers.job = &on_job;
  handlers.mmu_mask = &mmu_mask;
  handlers.context = this;
  handlers.gpu_mask = kGpuIrqEnabled;
  handlers.pwr_mask = kPwrIrqEnabled;
  interrupts_ = UniquePointer<MaliCsfInterrupts>::make(allocator, gpu, handlers);
  if (!interrupts_) [[unlikely]] return fail_start(StartStep::OutOfMemory, Status::OutOfMemory);
  MaliCsfIrqNumbers numbers;
  numbers.job = config_.platform.job.number;
  numbers.mmu = config_.platform.mmu.number;
  numbers.gpu = config_.platform.gpu.number;
  interrupts_->start(config_.interrupts, numbers);
  return Status::Ok;
}

void MaliCsfDevice::stop_service_thread() {
  if (!service_thread_) return;
  __atomic_store_n(&service_stop_, true, __ATOMIC_RELEASE);
  (void)kernel::join(service_thread_, 0);
  service_thread_ = nullptr;
}

void MaliCsfDevice::teardown() {
  if (interrupts_) interrupts_->stop();
  // The registers can be touched only while the clocks run (not after a suspend or a failure that switched them off).
  const bool live = control_ && resources_ && resources_->clocks_running();
  // Groups first (the scheduler's, holding MCU and user VM memory), then the VMs.
  for (uint32_t i = 0; i < kMaxGroups; ++i) {
    if (!groups_[i]) continue;
    if (scheduler_) (void)scheduler_->destroy_group(i + 1);
    const bool stale = free_group(*groups_[i]);
    retire_group(static_cast<UniquePointer<GroupMemory>&&>(groups_[i]), stale);
  }
  for (UniquePointer<UserVm>& v : vms_) {
    if (!v) continue;
    if (as_pool_) (void)as_pool_->remove(v->vm);
    if (live && mmu_ && v->vm.active_as() >= 0) (void)mmu_->disable(static_cast<uint32_t>(v->vm.active_as()));
    v = UniquePointer<UserVm>();
  }
  if (counters_unit_) counters_unit_->release();
  if (live) {
    // 7.6: the MCU halted and stopped, the ASes off, the L2 off (or a soft reset when the halt failed).
    if (mcu_ && mcu_->booted()) {
      kernel::ScopedMutex glb(glb_mutex_);
      (void)mcu_->halt_and_power_off(*power_, PowerStep{&suspend_mmu_step, this});
      l2_on_ = false;
    } else if (mcu_) {
      (void)mcu_->stop();
    }
    if (mmu_) {
      mmu_->mask_interrupts();
      for (uint32_t as = 0; as < MaliCsfMmu::kMaxAs; ++as)
        if (mmu_->active_vm(as)) (void)mmu_->disable(as);
    }
    if (power_) {
      if (l2_on_) (void)power_->l2_power_off();
      power_->mask_interrupts();
    }
  } else if (mmu_) {
    mmu_->forget_all();   // (nothing to write: the AS registers went with the power)
  }
  l2_on_ = false;
  release_stale_groups();   // (the GPU is off, or every AS is disabled)
  if (mcu_) (void)mcu_->shutdown();
  if (firmware_ && mcu_vm_) (void)firmware_->unload(*mcu_vm_);
  interrupts_ = UniquePointer<MaliCsfInterrupts>();
  dvfs_ = UniquePointer<MaliCsfDvfs>();
  counters_unit_ = UniquePointer<MaliCsfCounters>();
  scheduler_ = UniquePointer<MaliCsfScheduler>();
  slots_ = UniquePointer<MaliCsfCsgSlots>();
  as_pool_ = UniquePointer<MaliCsfAsPool>();
  mcu_ = UniquePointer<MaliCsfMcu>();
  firmware_ = UniquePointer<MaliCsfFirmwareLoader>();
  mcu_vm_ = UniquePointer<MaliCsfVm>();
  mmu_ = UniquePointer<MaliCsfMmu>();
  power_ = UniquePointer<MaliCsfPowerOps>();
  pwr_ = UniquePointer<MaliCsfPwr>();
  control_ = UniquePointer<MaliCsfGpuControl>();
  if (resources_) {
    resources_->clocks_off();
    resources_->detach();
  }
  resources_ = UniquePointer<MaliCsfResources>();
  set_state(DeviceState::Off);
  notify_user_mmio();   // (no page to map any more)
  dummy_flush_page_.release();
}

void MaliCsfDevice::stop() {
  stop_service_thread();   // (before the lock: the thread may be waiting for it)
  kernel::ScopedMutex guard(power_mutex_);
  if (state() == DeviceState::Off && !resources_) return;
  // A suspended device is woken for the orderly halt of 7.6; one that cannot be is torn down as it is.
  if (state() == DeviceState::Suspended) (void)resume_locked();
  teardown();
}

// --- Runtime power (15.2).

Status MaliCsfDevice::suspend_mmu_step(void* context) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  // 15.2 step 4: the MMU interrupt masked, every active AS disabled (AS0 too: the restart enables it again).
  if (self.interrupts_) self.interrupts_->line(MaliCsfInterrupts::kMmu).suspend();
  self.mmu_->mask_interrupts();
  Status result = Status::Ok;
  for (uint32_t as = 0; as < MaliCsfMmu::kMaxAs; ++as) {
    if (!self.mmu_->active_vm(as)) continue;
    const Status s = self.mmu_->disable(as);
    if (result == Status::Ok) result = s;
  }
  // Step 5: the GPU interrupt masked before the L2 goes off (the power sequences poll RAWSTAT).
  if (self.interrupts_) self.interrupts_->line(MaliCsfInterrupts::kGpu).suspend();
  return result;
}

Status MaliCsfDevice::suspend_locked() {
  Status result = Status::Ok;
  auto keep = [&result](Status s) {
    if (result == Status::Ok) result = s;
  };
  // 15.2 step 1: the user LATEST_FLUSH mappings go; a fault waits for this lock and then gets the dummy page.
  notify_user_mmio();
  // Step 2.
  keep(scheduler_->suspend_all());
  // Step 3: the JOB line first (see the unit decisions), then the halt, the stop, the MMU (step 4), the GPU (step 5).
  interrupts_->line(MaliCsfInterrupts::kJob).suspend();
  {
    kernel::ScopedMutex glb(glb_mutex_);
    keep(mcu_->halt_and_power_off(*power_, PowerStep{&suspend_mmu_step, this}));
  }
  l2_on_ = false;
  // Step 6 (v14), step 7.
  if (pwr_) interrupts_->line(MaliCsfInterrupts::kPwr).suspend();
  power_->mask_interrupts();
  resources_->clocks_off();
  dvfs_->suspend();
  if (result != Status::Ok) [[unlikely]] {
    reset_on_resume_ = true;   // ("left suspended, a full reset scheduled for the resume")
    count(&DeviceCounters::suspend_failures);
  }
  count(&DeviceCounters::runtime_suspends);
  set_state(DeviceState::Suspended);
  return result;
}

void MaliCsfDevice::power_down_after_failure() {
  // (what is on is put off again: the device is unusable or stays suspended)
  interrupts_->line(MaliCsfInterrupts::kJob).suspend();
  interrupts_->line(MaliCsfInterrupts::kMmu).suspend();
  interrupts_->line(MaliCsfInterrupts::kGpu).suspend();
  if (pwr_) interrupts_->line(MaliCsfInterrupts::kPwr).suspend();
  mmu_->mask_interrupts();
  for (uint32_t as = 0; as < MaliCsfMmu::kMaxAs; ++as)
    if (mmu_->active_vm(as)) (void)mmu_->disable(as);
  if (l2_on_) (void)power_->l2_power_off();
  l2_on_ = false;
  power_->mask_interrupts();
  resources_->clocks_off();
}

void MaliCsfDevice::make_unusable() {
  // 15.4: no more resets; the groups end (their jobs fail, their sync objects are released).
  power_down_after_failure();
  scheduler_->abandon_all();
  dvfs_->suspend();
  __atomic_store_n(&reset_pending_, false, __ATOMIC_RELEASE);
  set_state(DeviceState::Unusable);
  notify_user_mmio();
}

Status MaliCsfDevice::resume_locked() {
  // 15.2 resume step 1.
  Status s = resources_->clocks_on();
  if (s != Status::Ok) [[unlikely]] return s;   // (still suspended: nothing else was touched)
  dvfs_->resume();
  // Steps 2, 3: the PWR and GPU lines (CLEAR, then MASK), the L2. A failed suspend or a deferred reset gets the soft reset of 15.4 step 4 first.
  if (pwr_) interrupts_->line(MaliCsfInterrupts::kPwr).resume();
  interrupts_->line(MaliCsfInterrupts::kGpu).resume();
  const bool slow = reset_on_resume_ || __atomic_load_n(&reset_pending_, __ATOMIC_ACQUIRE);
  if (slow) s = power_->soft_reset();
  if (s == Status::Ok) s = power_->l2_power_on();
  if (s != Status::Ok) [[unlikely]] {
    count(&DeviceCounters::failed_resets);
    make_unusable();
    return s;
  }
  l2_on_ = true;
  // Step 4.
  mmu_->forget_all();
  as_pool_->forget_all();
  mmu_->clear_reset_request();
  mmu_->enable_interrupts();
  interrupts_->line(MaliCsfInterrupts::kMmu).resume();
  // Step 5.
  bool fast = false;
  {
    kernel::ScopedMutex glb(glb_mutex_);
    s = mcu_->restart(!slow, &fast);
  }
  if (s != Status::Ok) [[unlikely]] {
    count(&DeviceCounters::failed_resets);
    make_unusable();
    return s;
  }
  if (!fast) slots_->reset_all();
  interrupts_->line(MaliCsfInterrupts::kJob).resume();
  count(fast ? &DeviceCounters::fast_resumes : &DeviceCounters::slow_resumes);
  count(&DeviceCounters::resumes);
  reset_on_resume_ = false;
  __atomic_store_n(&reset_pending_, false, __ATOMIC_RELEASE);
  set_state(DeviceState::Active);
  __atomic_store_n(&idle_since_, config_.time->now_us(), __ATOMIC_RELEASE);
  // Step 6, then step 7: the dummy mappings go, the next access faults the real page in again.
  scheduler_->resume_all();
  notify_user_mmio();
  return Status::Ok;
}

Status MaliCsfDevice::suspend() {
  kernel::ScopedMutex guard(power_mutex_);
  if (state() == DeviceState::Suspended) return Status::Ok;
  if (state() != DeviceState::Active) [[unlikely]] return Status::Busy;
  return suspend_locked();
}

Status MaliCsfDevice::resume() {
  kernel::ScopedMutex guard(power_mutex_);
  if (state() == DeviceState::Active) return Status::Ok;
  if (state() != DeviceState::Suspended) [[unlikely]] return state() == DeviceState::Unusable ? Status::Lost : Status::InvalidArgument;
  return resume_locked();
}

Status MaliCsfDevice::wake() {
  kernel::ScopedMutex guard(power_mutex_);
  __atomic_store_n(&idle_since_, config_.time ? config_.time->now_us() : 0, __ATOMIC_RELEASE);
  switch (state()) {
    case DeviceState::Active: return Status::Ok;
    case DeviceState::Suspended: return resume_locked();
    case DeviceState::Unusable: return Status::Lost;
    case DeviceState::Off: break;
  }
  return Status::InvalidArgument;
}

// --- Full reset (15.4).

Status MaliCsfDevice::reset_locked() {
  count(&DeviceCounters::resets);
  // Step 1.
  (void)scheduler_->suspend_all();
  // Step 2: no halt on a hang; the restart is always slow.
  interrupts_->line(MaliCsfInterrupts::kJob).suspend();
  {
    kernel::ScopedMutex glb(glb_mutex_);
    mcu_->stop_watchdog();
    (void)mcu_->stop();   // (a stop that times out is counted by the MCU; the soft reset follows anyway)
  }
  // Step 3.
  interrupts_->line(MaliCsfInterrupts::kMmu).suspend();
  mmu_->mask_interrupts();
  // Step 4.
  Status s = power_->soft_reset();
  l2_on_ = false;
  if (s == Status::Ok) release_stale_groups();   // (the soft reset emptied the TLBs that might still have reached them)
  if (s == Status::Ok) s = power_->l2_power_on();
  if (s != Status::Ok) [[unlikely]] {
    count(&DeviceCounters::failed_resets);
    make_unusable();
    return s;
  }
  l2_on_ = true;
  // Step 5.
  mmu_->forget_all();
  as_pool_->forget_all();
  mmu_->clear_reset_request();
  mmu_->enable_interrupts();
  interrupts_->line(MaliCsfInterrupts::kMmu).resume();
  // Step 6.
  bool fast = false;
  {
    kernel::ScopedMutex glb(glb_mutex_);
    s = mcu_->restart(false, &fast);
  }
  if (s != Status::Ok) [[unlikely]] {
    count(&DeviceCounters::failed_resets);
    make_unusable();
    return s;
  }
  slots_->reset_all();
  interrupts_->line(MaliCsfInterrupts::kJob).resume();
  __atomic_store_n(&reset_pending_, false, __ATOMIC_RELEASE);
  // Step 7.
  scheduler_->resume_all();
  return Status::Ok;
}

void MaliCsfDevice::request_reset() {
  __atomic_store_n(&reset_pending_, true, __ATOMIC_RELEASE);
}

// --- Service.

void MaliCsfDevice::service() {
  if (state() == DeviceState::Off) return;
  // The polled lines and the interrupt work without a thread (14). (No device lock: the work takes glb_mutex_ and the scheduler's.)
  if (interrupts_ && state() == DeviceState::Active) interrupts_->poll();
  kernel::ScopedMutex guard(power_mutex_);
  DeviceState now_state = state();
  if (now_state == DeviceState::Suspended && reset_pending()) {
    // 15.4: deferred to the resume, which boots slowly.
    if (!reset_on_resume_) count(&DeviceCounters::deferred_resets);
    reset_on_resume_ = true;
    __atomic_store_n(&reset_pending_, false, __ATOMIC_RELEASE);
  }
  if (now_state != DeviceState::Active) return;
  // 15.3: the watchdog, an MMU command that did not finish.
  if (mmu_->reset_requested()) request_reset();
  if (mcu_->watchdog_due() && !reset_pending()) {
    Status s;
    {
      kernel::ScopedMutex glb(glb_mutex_);
      s = mcu_->ping();
    }
    count(&DeviceCounters::watchdog_pings);
    if (s != Status::Ok) [[unlikely]] {
      count(&DeviceCounters::watchdog_timeouts);
      request_reset();
    }
  }
  if (reset_pending()) {
    (void)reset_locked();
    if (state() != DeviceState::Active) return;
  }
  scheduler_->poll();
  if (reset_pending()) {
    (void)reset_locked();
    if (state() != DeviceState::Active) return;
  }
  (void)dvfs_->poll();   // (Unsupported until the OPP table can be read: R2)
  // 15.2: the idle suspend.
  const uint64_t now = config_.time->now_us();
  if (__atomic_load_n(&autosuspend_, __ATOMIC_ACQUIRE) && idle() && now - __atomic_load_n(&idle_since_, __ATOMIC_ACQUIRE) >= kAutosuspendUs) (void)suspend_locked();
}

uint64_t MaliCsfDevice::next_service_us() {
  kernel::ScopedMutex guard(power_mutex_);
  if (state() != DeviceState::Active) return 0;
  const uint64_t now = config_.time->now_us();
  if (reset_pending()) return now;
  uint64_t next = scheduler_->next_deadline_us();
  auto take = [&next](uint64_t at) {
    if (at != 0 && (next == 0 || at < next)) next = at;
  };
  take(mcu_->watchdog_deadline_us());
  if (__atomic_load_n(&autosuspend_, __ATOMIC_ACQUIRE) && idle()) take(__atomic_load_n(&idle_since_, __ATOMIC_ACQUIRE) + kAutosuspendUs);
  return next;
}

void MaliCsfDevice::service_main(void* context) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  while (!__atomic_load_n(&self.service_stop_, __ATOMIC_ACQUIRE)) {
    self.service();
    const uint64_t now = self.config_.time->now_us();
    const uint64_t next = self.next_service_us();
    uint64_t sleep = kServiceIdleUs;
    if (next != 0) sleep = next <= now ? 0 : next - now;
    kernel::sleep_us(sleep < kServiceIdleUs ? sleep : kServiceIdleUs);
  }
}

// --- Interrupt handlers (14).

void MaliCsfDevice::on_gpu(void* context, uint32_t bits) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  self.control_->note_interrupt_bits(bits);   // (completions a sequence waits for)
  if (bits & kGpuIrqFault) {
    const GpuFault fault = self.control_->read_fault();
    kernel::ScopedMutex guard(self.counters_mutex_);
    self.last_gpu_fault_ = fault;
    ++self.counters_.gpu_faults;
  }
  if (bits & kGpuIrqProtectedFault) self.count(&DeviceCounters::protected_faults);
}

void MaliCsfDevice::on_pwr(void* context, uint32_t bits) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  self.pwr_->note_interrupt_bits(bits);
  if (bits & kPwrIrqCommandErrors) self.count(&DeviceCounters::pwr_command_errors);
}

uint32_t MaliCsfDevice::mmu_mask(void* context) { return static_cast<MaliCsfDevice*>(context)->mmu_->interrupt_mask(); }

void MaliCsfDevice::on_mmu(void* context, uint32_t bits) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  MmuFault faults[MaliCsfMmu::kMaxAs];
  const uint32_t n = self.mmu_->handle_faults(bits, ArrayView<MmuFault>(faults, MaliCsfMmu::kMaxAs));
  if (n == 0) return;
  {
    kernel::ScopedMutex guard(self.counters_mutex_);
    self.last_mmu_fault_ = faults[0];
    self.counters_.mmu_faults += n;
  }
  // A fault on AS0 is the firmware's (16): the MMU asked for a reset. A user VM's ends its groups at the next tick (9.5).
  if (self.mmu_->reset_requested()) self.request_reset();
  else self.scheduler_->tick();
}

void MaliCsfDevice::on_job(void* context, uint32_t bits) {
  MaliCsfDevice& self = *static_cast<MaliCsfDevice*>(context);
  kernel::ScopedMutex glb(self.glb_mutex_);
  if (bits & kJobIrqGlobal) {
    self.mcu_->note_global_interrupt();
    McuFatal fatal;
    if (self.mcu_->check_fatal(&fatal)) [[unlikely]] {
      {
        kernel::ScopedMutex guard(self.counters_mutex_);
        self.last_fatal_ = fatal;
        ++self.counters_.firmware_fatals;
      }
      self.request_reset();   // (8.6: a full reset)
    }
    (void)self.counters_unit_->handle_events();
  }
  self.scheduler_->handle_job_irq(bits);
}

// --- Scheduler host.

MaliCsfDevice::UserVm* MaliCsfDevice::user_vm(uint32_t id) const {
  if (id == 0 || id > kMaxVms) [[unlikely]] return nullptr;
  return vms_[id - 1].get();
}

MaliCsfVm* MaliCsfDevice::vm(uint32_t id) const {
  UserVm* v = user_vm(id);
  return v ? &v->vm : nullptr;
}

Status MaliCsfDevice::acquire_as(uint32_t vm, uint32_t* as) {
  UserVm* v = user_vm(vm);
  if (!v) [[unlikely]] return Status::InvalidArgument;
  return as_pool_->acquire(v->vm, as);
}

void MaliCsfDevice::release_as(uint32_t vm) {
  if (UserVm* v = user_vm(vm)) as_pool_->release(v->vm);
}

bool MaliCsfDevice::vm_faulty(uint32_t vm) { return vm_unusable(vm); }

bool MaliCsfDevice::vm_unusable(uint32_t id) const {
  UserVm* v = user_vm(id);
  return v && (v->vm.unhandled_fault() || __atomic_load_n(&v->unusable, __ATOMIC_ACQUIRE));
}

Status MaliCsfDevice::mark_vm_unusable(uint32_t id) {
  UserVm* v = user_vm(id);
  if (!v) [[unlikely]] return Status::NotFound;
  __atomic_store_n(&v->unusable, true, __ATOMIC_RELEASE);
  return Status::Ok;
}

Status MaliCsfDevice::flush_caches() { return control_->flush_caches(kFlushClean, kFlushClean, kFlushNone); }

bool MaliCsfDevice::read_sync_seqno(uint32_t vm, uint64_t va, bool wide, uint64_t* seqno) {
  UserVm* v = user_vm(vm);
  const uint32_t bytes = wide ? 8 : 4;
  if (!v || (va & (bytes - 1)) != 0) [[unlikely]] return false;
  // (aligned to its size, the object lies in one page: one translation covers it)
  const Optional<uint64_t> physical = v->vm.translate(va);
  if (!physical) [[unlikely]] return false;
  const ByteView memory(driver::dma_pointer(*physical), bytes);
  driver::dma_invalidate(memory);
  *seqno = le_read(memory.data(), bytes);
  return true;
}

Status MaliCsfDevice::tiler_oom(MaliCsfCsgSlots& slots, uint32_t vm, uint32_t slot, uint32_t cs) {
  UserVm* v = user_vm(vm);
  if (!v) [[unlikely]] return Status::NotFound;
  kernel::ScopedMutex guard(v->heap_mutex);
  uint64_t chunk = 0;
  return handle_tiler_oom(slots, v->heaps, slot, cs, &chunk);
}

void MaliCsfDevice::report_idle(bool idle) {
  const bool was = __atomic_exchange_n(&idle_, idle, __ATOMIC_ACQ_REL);
  if (idle && !was) __atomic_store_n(&idle_since_, config_.time->now_us(), __ATOMIC_RELEASE);
}

// --- VMs, heaps, groups (17).

Status MaliCsfDevice::create_vm(uint64_t user_va, uint32_t* id) {
  *id = 0;
  if (state() == DeviceState::Off) [[unlikely]] return Status::InvalidArgument;
  if (state() == DeviceState::Unusable) [[unlikely]] return Status::Lost;
  kernel::ScopedMutex guard(objects_mutex_);
  uint32_t index = kMaxVms;
  for (uint32_t i = 0; i < kMaxVms; ++i) {
    if (!vms_[i]) {
      index = i;
      break;
    }
  }
  if (index == kMaxVms) [[unlikely]] return Status::Busy;
  UniquePointer<UserVm> v = UniquePointer<UserVm>::make(*config_.allocator, *config_.allocator, coherent_, info_.l2_line_bytes());
  if (!v) [[unlikely]] return Status::OutOfMemory;
  const Status s = v->vm.initialize_user(info_.va_bits(), user_va, 0);
  if (s != Status::Ok) [[unlikely]] return s;
  vms_[index] = static_cast<UniquePointer<UserVm>&&>(v);
  *id = index + 1;
  return Status::Ok;
}

Status MaliCsfDevice::destroy_vm(uint32_t id) {
  kernel::ScopedMutex guard(objects_mutex_);
  UserVm* v = user_vm(id);
  if (!v) [[unlikely]] return Status::NotFound;
  if (v->groups != 0) [[unlikely]] return Status::Busy;
  const Status s = as_pool_->remove(v->vm);
  if (s == Status::InvalidArgument) [[unlikely]] return Status::Busy;   // (a group of it is still resident)
  if (s != Status::Ok) [[unlikely]] return s;
  if (v->vm.active_as() >= 0) [[unlikely]] return Status::Busy;
  vms_[id - 1] = UniquePointer<UserVm>();
  return Status::Ok;
}

Status MaliCsfDevice::create_heap(uint32_t vm, const HeapCreate& request, HeapInfo* out) {
  UserVm* v = user_vm(vm);
  if (!v) [[unlikely]] return Status::NotFound;
  kernel::ScopedMutex guard(v->heap_mutex);
  if (!v->heaps.ready()) {
    const Status s = v->heaps.initialize();
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return v->heaps.create(request, out);
}

Status MaliCsfDevice::destroy_heap(uint32_t vm, uint32_t heap) {
  UserVm* v = user_vm(vm);
  if (!v) [[unlikely]] return Status::NotFound;
  kernel::ScopedMutex guard(v->heap_mutex);
  return v->heaps.destroy(heap);
}

bool MaliCsfDevice::free_group(GroupMemory& memory) {
  UserVm* v = user_vm(memory.vm);
  bool stale = false;
  auto unmap = [&stale](MaliCsfVm& vm, uint64_t* va, uint64_t bytes) {
    if (*va == 0) return;
    stale |= vm.unmap(*va, bytes) == Status::MmuStuck;
    *va = 0;
  };
  for (uint32_t j = 0; j < memory.queue_count; ++j) {
    QueueMemory* q = memory.queues[j].get();
    if (!q) continue;
    unmap(*mcu_vm_, &q->pointers_va, q->pointers.size());
    if (v) unmap(v->vm, &q->ring_va, q->ring.size());
  }
  if (v) unmap(v->vm, &memory.syncs_va, memory.syncs.size());
  unmap(*mcu_vm_, &memory.suspend_va, memory.suspend.size());
  if (v && v->groups) --v->groups;
  memory.vm = 0;   // (counted off its VM once)
  return stale;
}

void MaliCsfDevice::retire_group(UniquePointer<GroupMemory>&& memory, bool stale) {
  UniquePointer<GroupMemory> gone = static_cast<UniquePointer<GroupMemory>&&>(memory);
  if (!stale) return;   // (freed here)
  count(&DeviceCounters::stale_groups);
  kernel::ScopedMutex guard(stale_mutex_);
  for (UniquePointer<GroupMemory>& slot : stale_groups_) {
    if (slot) continue;
    slot = static_cast<UniquePointer<GroupMemory>&&>(gone);
    ++stale_count_;
    return;
  }
  // (unreachable: create_group keeps live + stale groups within kMaxGroups)
}

void MaliCsfDevice::release_stale_groups() {
  kernel::ScopedMutex guard(stale_mutex_);
  if (stale_buffer_count_ != 0) {
    for (driver::DmaBuffer& buffer : stale_buffers_) buffer.release();
    stale_buffer_count_ = 0;
  }
  if (stale_count_ == 0) return;
  for (UniquePointer<GroupMemory>& slot : stale_groups_) slot = UniquePointer<GroupMemory>();
  stale_count_ = 0;
}

Status MaliCsfDevice::retire_buffer(driver::DmaBuffer& buffer) {
  if (!buffer.valid()) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(stale_mutex_);
  for (driver::DmaBuffer& slot : stale_buffers_) {
    if (slot.valid()) continue;
    slot = static_cast<driver::DmaBuffer&&>(buffer);
    ++stale_buffer_count_;
    return Status::Ok;
  }
  return Status::Busy;
}

uint32_t MaliCsfDevice::live_group_count() const {
  uint32_t live = 0;
  for (const UniquePointer<GroupMemory>& g : groups_) live += g ? 1u : 0u;
  return live;
}

Status MaliCsfDevice::create_group(const DeviceGroup& group, uint32_t* handle) {
  *handle = 0;
  if (state() == DeviceState::Off) [[unlikely]] return Status::InvalidArgument;
  if (state() == DeviceState::Unusable) [[unlikely]] return Status::Lost;
  const InterfaceLayout& layout = mcu_->layout();
  const uint32_t streams = layout.groups[0].stream_num;
  if (group.queues.empty() || group.queues.size() > streams || group.queues.size() > kMaxCsSlots) [[unlikely]] return Status::InvalidArgument;
  if (static_cast<uint32_t>(group.priority) >= kGroupPriorities) [[unlikely]] return Status::InvalidArgument;
  if (!core_mask_ok(group.compute_core_mask, info_.shader_present, group.max_compute_cores) ||
      !core_mask_ok(group.fragment_core_mask, info_.shader_present, group.max_fragment_cores) ||
      !core_mask_ok(group.tiler_core_mask, info_.tiler_present, group.max_tiler_cores)) [[unlikely]]
    return Status::InvalidArgument;
  for (const DeviceQueue& q : group.queues) {
    if (q.priority > 15 || q.ring_bytes < kMinUserRingBytes || q.ring_bytes > kMaxUserRingBytes || (q.ring_bytes & (q.ring_bytes - 1)) != 0)
      [[unlikely]] return Status::InvalidArgument;
  }
  kernel::ScopedMutex guard(objects_mutex_);
  UserVm* v = user_vm(group.vm);
  if (!v) [[unlikely]] return Status::NotFound;
  {
    // Room for this group among the live and stale ones (retire_group must always find a stale slot).
    kernel::ScopedMutex stale(stale_mutex_);
    if (live_group_count() + stale_count_ >= kMaxGroups) [[unlikely]] return Status::Busy;
  }
  allocators::IAllocator& allocator = *config_.allocator;
  UniquePointer<GroupMemory> memory = UniquePointer<GroupMemory>::make(allocator);
  if (!memory) [[unlikely]] return Status::OutOfMemory;
  memory->vm = group.vm;
  ++v->groups;   // (free_group gives it back on every path from here)
  auto fail = [&](Status s) {
    const bool stale = free_group(*memory);
    retire_group(static_cast<UniquePointer<GroupMemory>&&>(memory), stale);
    return s;
  };
  // The sync objects (one line each) in the user VM.
  if (!memory->syncs.allocate(allocator, uint64_t{kSyncObjectStride} * group.queues.size(), kPageBytes)) [[unlikely]] return fail(Status::OutOfMemory);
  Status s = v->vm.map_auto(memory->syncs, kMapNoExec | kMapUncached, &memory->syncs_va);
  if (s != Status::Ok) [[unlikely]] {
    return fail(s);   // (a VA map_auto handed out is mapped: fail() unmaps it)
  }
  // The suspend buffer (10.5) in the MCU VM. (No protected-mode buffer: protected mode is an open gap, 10.11.)
  const uint32_t suspend_bytes = layout.groups[0].suspend_size;
  if (suspend_bytes) {
    if (!memory->suspend.allocate(allocator, suspend_bytes, kPageBytes)) [[unlikely]] return fail(Status::OutOfMemory);
    s = mcu_vm_->map_auto(memory->suspend, kMapNoExec, &memory->suspend_va);
    if (s != Status::Ok) [[unlikely]] {
      return fail(s);   // (a VA map_auto handed out is mapped: fail() unmaps it)
    }
  }
  SchedulerQueue queues[kMaxCsSlots];
  for (uint32_t j = 0; j < group.queues.size(); ++j) {
    UniquePointer<QueueMemory> q = UniquePointer<QueueMemory>::make(allocator);
    if (!q) [[unlikely]] return fail(Status::OutOfMemory);
    memory->queues[j] = static_cast<UniquePointer<QueueMemory>&&>(q);
    memory->queue_count = j + 1;
    QueueMemory& m = *memory->queues[j];
    // The ring in the user VM (the CS only reads it), the pointer page in the MCU VM (10.2: the firmware reads and writes it).
    if (!m.ring.allocate(allocator, group.queues[j].ring_bytes, kPageBytes) || !m.pointers.allocate(allocator, kPointerPageBytes, kPageBytes)) [[unlikely]]
      return fail(Status::OutOfMemory);
    s = v->vm.map_auto(m.ring, kMapReadOnly | kMapNoExec, &m.ring_va);
    if (s != Status::Ok) [[unlikely]] {
      return fail(s);   // (a VA map_auto handed out is mapped: fail() unmaps it)
    }
    s = mcu_vm_->map_auto(m.pointers, kMapNoExec | kMapUncached, &m.pointers_va);
    if (s != Status::Ok) [[unlikely]] {
      return fail(s);   // (a VA map_auto handed out is mapped: fail() unmaps it)
    }
    m.window = MaliCsfInterfaceWindow(m.pointers.view());
    SchedulerQueue& d = queues[j];
    d.priority = group.queues[j].priority;
    d.ring = m.ring.view();
    d.ring_va = m.ring_va;
    d.pointers = &m.window;
    d.pointers_va = m.pointers_va;
    d.sync = memory->syncs.view().subview(uint64_t{j} * kSyncObjectStride, kSyncObjectStride);
    d.sync_va = memory->syncs_va + uint64_t{j} * kSyncObjectStride;
  }
  SchedulerGroup desc;
  desc.vm = group.vm;
  desc.priority = group.priority;
  desc.allow_compute = group.compute_core_mask;
  desc.allow_fragment = group.fragment_core_mask;
  desc.allow_other = static_cast<uint32_t>(group.tiler_core_mask);
  desc.max_compute = group.max_compute_cores;
  desc.max_fragment = group.max_fragment_cores;
  desc.max_tiler = group.max_tiler_cores;
  desc.suspend_buf = memory->suspend_va;
  desc.queues = ArrayView<const SchedulerQueue>(queues, group.queues.size());
  uint32_t h = 0;
  s = scheduler_->create_group(desc, &h);
  if (s != Status::Ok) [[unlikely]] return fail(s);
  groups_[h - 1] = static_cast<UniquePointer<GroupMemory>&&>(memory);
  *handle = h;
  return Status::Ok;
}

Status MaliCsfDevice::destroy_group(uint32_t handle) {
  kernel::ScopedMutex guard(objects_mutex_);
  if (handle == 0 || handle > kMaxGroups || !groups_[handle - 1]) [[unlikely]] return Status::NotFound;
  const Status s = scheduler_->destroy_group(handle);
  if (s != Status::Ok) [[unlikely]] return s;
  const bool stale = free_group(*groups_[handle - 1]);
  retire_group(static_cast<UniquePointer<GroupMemory>&&>(groups_[handle - 1]), stale);
  return Status::Ok;
}

Status MaliCsfDevice::queue_info(uint32_t handle, uint32_t queue, DeviceQueueInfo* out) const {
  *out = DeviceQueueInfo{};
  if (handle == 0 || handle > kMaxGroups) [[unlikely]] return Status::NotFound;
  kernel::ScopedMutex guard(objects_mutex_);
  const GroupMemory* memory = groups_[handle - 1].get();
  if (!memory) [[unlikely]] return Status::NotFound;
  if (queue >= memory->queue_count) [[unlikely]] return Status::InvalidArgument;
  const QueueMemory& m = *memory->queues[queue];
  out->ring_va = m.ring_va;
  out->pointers_va = m.pointers_va;
  out->sync_va = memory->syncs_va + uint64_t{queue} * kSyncObjectStride;
  out->sync = memory->syncs.view().subview(uint64_t{queue} * kSyncObjectStride, 16);
  return Status::Ok;
}

Status MaliCsfDevice::submit(uint32_t handle, uint32_t queue, const SubmitRequest& request, SubmitResult* result) {
  *result = SubmitResult{};
  const Status woken = wake();
  if (woken != Status::Ok) [[unlikely]] return woken;
  return scheduler_->submit(handle, queue, request, result);
}

// --- The user MMIO page and the timestamps (17).

void MaliCsfDevice::notify_user_mmio() {
  if (user_mmio_listener_) user_mmio_listener_->unmap_user_mmio();
}

void MaliCsfDevice::set_user_mmio_listener(IMaliCsfUserMmioListener* listener) {
  kernel::ScopedMutex guard(power_mutex_);
  user_mmio_listener_ = listener;
}

Status MaliCsfDevice::user_mmio_page(UserMmioPage* out) {
  *out = UserMmioPage{};
  kernel::ScopedMutex guard(power_mutex_);
  switch (state()) {
    case DeviceState::Off: return Status::InvalidArgument;
    case DeviceState::Unusable: return Status::Lost;
    case DeviceState::Suspended:
      out->physical = dummy_flush_page_.bus();
      out->device_memory = false;
      return Status::Ok;
    case DeviceState::Active: break;
  }
  const uint64_t base = config_.platform.mmio_base, bytes = config_.platform.mmio_bytes;
  if (bytes < uint64_t{kLatestFlushOffset} + kPageBytes || base > UINT64_MAX - kLatestFlushOffset) [[unlikely]] return Status::Unsupported;
  out->physical = base + kLatestFlushOffset;
  out->device_memory = true;
  return Status::Ok;
}

Status MaliCsfDevice::sample_time(const TimeRequest& request, TimeSample* out) {
  *out = TimeSample{};
  const Status woken = wake();
  if (woken != Status::Ok) [[unlikely]] return woken;
  kernel::ScopedMutex guard(power_mutex_);
  if (state() != DeviceState::Active) [[unlikely]] return state() == DeviceState::Unusable ? Status::Lost : Status::Busy;
  __atomic_store_n(&idle_since_, config_.time->now_us(), __ATOMIC_RELEASE);
  // panthor's order: the offset, then the timestamp, the CPU clock (the hook), the cycle counter. Live counters are read HI, LO, HI (6).
  if (request.offset) out->offset = control_->read64(reg::gpu::kTimestampOffset);
  if (request.timestamp) out->timestamp = control_->read_counter(reg::gpu::kTimestamp);
  if (request.between) request.between(request.context);
  if (request.cycles) out->cycles = control_->read_counter(reg::gpu::kCycleCount);
  return Status::Ok;
}

// --- Reports.

const char* MaliCsfDevice::name() const { return state() == DeviceState::Off ? "Mali (CSF)" : gpu_name(id_, info_); }

void MaliCsfDevice::count(uint32_t DeviceCounters::*field) {
  kernel::ScopedMutex guard(counters_mutex_);
  ++(counters_.*field);
}

DeviceCounters MaliCsfDevice::counters() const {
  kernel::ScopedMutex guard(counters_mutex_);
  return counters_;
}

GpuFault MaliCsfDevice::last_gpu_fault() const {
  kernel::ScopedMutex guard(counters_mutex_);
  return last_gpu_fault_;
}

MmuFault MaliCsfDevice::last_mmu_fault() const {
  kernel::ScopedMutex guard(counters_mutex_);
  return last_mmu_fault_;
}

McuFatal MaliCsfDevice::last_fatal() const {
  kernel::ScopedMutex guard(counters_mutex_);
  return last_fatal_;
}

}  // namespace hardware::mali_csf
