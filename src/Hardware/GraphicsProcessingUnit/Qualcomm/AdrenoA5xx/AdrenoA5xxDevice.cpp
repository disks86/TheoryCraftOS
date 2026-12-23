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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

const char* device_status_name(DeviceStatus status) {
  switch (status) {
    case DeviceStatus::Ok: return "running";
    case DeviceStatus::BadConfig: return "missing service";
    case DeviceStatus::Firmware: return "firmware missing or malformed";
    case DeviceStatus::OutOfMemory: return "out of memory";
    case DeviceStatus::Power: return "power-on failed";
    case DeviceStatus::Resume: return "GPMU power domains did not come up";
    case DeviceStatus::Init: return "hardware init refused (highest bank bit)";
    case DeviceStatus::Cp: return "command processor did not start";
    case DeviceStatus::ZapRetry: return "secure monitor not ready";
    case DeviceStatus::Lost: return "GPU lost after a failed recovery";
    case DeviceStatus::Busy: return "work did not drain";
    case DeviceStatus::NotStarted: return "not started";
  }
  return "unknown";
}

bool AdrenoA5xxDevice::config_valid(const A5xxDeviceConfig& c) {
  return c.chip && c.gpu && c.resources && c.device && c.time && c.allocator && c.map;
}

UniquePointer<AdrenoA5xxDevice> AdrenoA5xxDevice::create(const A5xxDeviceConfig& config) {
  if (!config_valid(config)) [[unlikely]] return UniquePointer<AdrenoA5xxDevice>();
  return UniquePointer<AdrenoA5xxDevice>::make(*config.allocator, config);
}

AdrenoA5xxDevice::AdrenoA5xxDevice(const A5xxDeviceConfig& config)
    : config_(config),
      chip_(*config.chip),
      gpu_(*config.gpu),
      time_(*config.time),
      allocator_(*config.allocator),
      power_(*config.resources, *config.device),
      idle_(config.chip->autosuspend_ms),
      cp_(gpu_, allocator_, time_, chip_, rings_),
      sched_(gpu_, allocator_, time_, cp_, rings_, false),
      freq_(config.opps, config.bin_mask),
      level_(config.fast) {}

AdrenoA5xxDevice::~AdrenoA5xxDevice() { stop(); }

const char* AdrenoA5xxDevice::status_text() const {
  if (status_ == DeviceStatus::Firmware && firmware_.missing()) return "no firmware (CP or GPMU image)";
  if (status_ == DeviceStatus::Cp) return cp_status_name(cp_status_);
  return device_status_name(status_);
}

// --- power and init ---

adreno_cs::ZapResult AdrenoA5xxDevice::zap_step() { return zap_.prepare(config_.zap, chip_, config_.firmware, config_.secure, allocator_); }

DeviceStatus AdrenoA5xxDevice::hardware_init_locked() {
  // Steps 1 to 25.
  if (static_init(gpu_, chip_, config_.highest_bank_bit) != InitStatus::Ok) [[unlikely]] return DeviceStatus::Init;
  // Steps 26 to 38, the zap shader at step 37.
  CpStart p;
  p.pm4_address = firmware_.pm4_address();
  p.pfp_address = firmware_.pfp_address();
  p.gpmu = GpmuLoad{firmware_.gpmu_ib_address(), firmware_.gpmu_ib_dwords()};
  p.agc.chip_id = chip_.chip_ids[0];
  p.agc.fast_rate_mhz = static_cast<uint32_t>(config_.fast.hz / 1'000'000);
  p.agc.fast_rate_millivolts = config_.fast.microvolt / 1000;
  p.zap_step = this;
  sched_.last_fences(p.last_fence);
  cp_status_ = cp_.start(p);
  sched_.reset_after_init();
  if (cp_status_ == CpStatus::ZapRetry) return DeviceStatus::ZapRetry;
  if (cp_status_ != CpStatus::Ok) [[unlikely]] return DeviceStatus::Cp;
  hang_.restart(time_.now_us(), 0, sched_.ring_fence(0));
  return DeviceStatus::Ok;
}

DeviceStatus AdrenoA5xxDevice::power_up_locked() {
  if (!power_.power_on(config_.fast).ok()) [[unlikely]] return DeviceStatus::Power;
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  if (resume_gpu(gpu_, chip_, time_) != PowerStatus::Ok) [[unlikely]] {
    power_down_locked();
    return DeviceStatus::Resume;
  }
  const DeviceStatus s = hardware_init_locked();
  if (s != DeviceStatus::Ok) [[unlikely]] {
    power_down_locked();
    return s;
  }
  idle_.busy(time_.now_us());
  // Powered up at the fast rate (7 "Power on"); the busy counters started again from zero.
  level_ = config_.fast;
  freq_.powered_up(config_.fast.hz);
  return DeviceStatus::Ok;
}

void AdrenoA5xxDevice::power_down_locked() {
  if (!power_.on()) return;
  // The fast routine stays away from the registers from here on; wait for one that is inside.
  // Sequentially consistent on both sides (store powered_ then load in_routine_ here, increment in_routine_ then load powered_ in the routine):
  // with release/acquire the store and the following load may be reordered, and both sides could miss each other.
  __atomic_store_n(&powered_, false, __ATOMIC_SEQ_CST);
  while (__atomic_load_n(&in_routine_, __ATOMIC_SEQ_CST) != 0) time_.delay_us(1);
  (void)suspend_gpu(gpu_, chip_, time_);   // a VBIF timeout is reported by suspend_gpu; power collapse follows either way (status file)
  (void)power_.power_off();                // every step runs; a failing one leaves that resource as it was
  rings_.zero_shadows();
}

DeviceStatus AdrenoA5xxDevice::ensure_powered_locked() {
  if (power_.on()) return DeviceStatus::Ok;
  const DeviceStatus s = power_up_locked();
  if (s != DeviceStatus::Ok) [[unlikely]] status_ = s;
  return s;
}

// --- life cycle ---

void AdrenoA5xxDevice::detach_interrupt() {
  // Outside the device mutex: the deferred work's thread may be waiting for it, and detach() waits for a fast routine still running.
  if (interrupt_attached()) config_.interrupts->detach(config_.interrupt, &on_interrupt, this);
  __atomic_store_n(&irq_attached_, false, __ATOMIC_RELEASE);
  work_.stop();
}

DeviceStatus AdrenoA5xxDevice::start_locked() {
  // Probe step 6, then 5 (the ring count follows CP_WHERE_AM_I).
  switch (firmware_.load(config_.firmware, allocator_, *config_.map, chip_)) {
    case FirmwareStatus::Ok: break;
    case FirmwareStatus::OutOfMemory: [[unlikely]] return DeviceStatus::OutOfMemory;
    default: [[unlikely]] return DeviceStatus::Firmware;
  }
  if (rings_.create(allocator_, *config_.map, chip_, firmware_.where_am_i()) != RingsStatus::Ok) [[unlikely]] return DeviceStatus::OutOfMemory;
  sched_.set_where_am_i(firmware_.where_am_i());
  // New memptrs start at fence 0, but the seqnos go on from an earlier start: the fence is set to what already completed, or the rings would
  // look busy for ever (section 10 "Fences and retire").
  for (uint32_t i = 0; i < rings_.count(); ++i) {
    adreno_cs::Memptrs& m = rings_.memptrs(i);
    m.set_fence(sched_.last_completed(i));
    m.clean();
  }
  const bool attached = config_.interrupts && config_.interrupts->attach(config_.interrupt, true, true, &on_interrupt, this, "adreno-a5xx");
  __atomic_store_n(&irq_attached_, attached, __ATOMIC_RELEASE);
  (void)work_.start("adreno-a5xx", &on_work, this);   // false: pumped from poll()
  return power_up_locked();                           // powered down again on failure
}

DeviceStatus AdrenoA5xxDevice::start() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (started_) return status_;
    status_ = start_locked();
    if (status_ == DeviceStatus::Ok) {
      started_ = true;
      suspended_ = false;
      return status_;
    }
  }
  detach_interrupt();
  kernel::ScopedMutex guard(mutex_);
  (void)rings_.release(*config_.map);
  (void)firmware_.release(*config_.map);
  return status_;
}

void AdrenoA5xxDevice::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return;
    started_ = false;   // the deferred work and poll() do nothing from here on
  }
  detach_interrupt();
  kernel::ScopedMutex guard(mutex_);
  sched_.abandon_all();
  power_down_locked();
  (void)rings_.release(*config_.map);
  (void)firmware_.release(*config_.map);
  status_ = DeviceStatus::NotStarted;
  keep_powered_ = false;
}

DeviceStatus AdrenoA5xxDevice::suspend() {
  const uint64_t until = time_.now_us() + kSuspendDrainUs;
  for (;;) {
    poll();
    {
      kernel::ScopedMutex guard(mutex_);
      if (!started_) [[unlikely]] return DeviceStatus::NotStarted;
      if (!sched_.work_pending()) {
        power_down_locked();
        suspended_ = true;
        return DeviceStatus::Ok;
      }
    }
    if (time_.now_us() >= until) return DeviceStatus::Busy;
    time_.delay_us(kWaitSliceUs);
  }
}

DeviceStatus AdrenoA5xxDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceStatus::NotStarted;
  suspended_ = false;
  if (status_ == DeviceStatus::Lost) [[unlikely]] return status_;
  const DeviceStatus s = ensure_powered_locked();
  if (s == DeviceStatus::Ok) status_ = DeviceStatus::Ok;
  return s;
}

// --- submission ---

SubmitStatus AdrenoA5xxDevice::submit(const A5xxSubmission& submission, uint64_t* fence) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || status_ == DeviceStatus::Lost || suspended_ || !firmware_.loaded()) [[unlikely]] return SubmitStatus::NotRunning;
  if (ensure_powered_locked() != DeviceStatus::Ok) [[unlikely]] return SubmitStatus::NotRunning;
  if (!sched_.work_pending()) hang_.restart(time_.now_us(), sched_.current_ring(), sched_.ring_fence(sched_.current_ring()));
  const SubmitStatus s = sched_.submit(submission, fence);
  idle_.busy(time_.now_us());
  if (s == SubmitStatus::Hung || s == SubmitStatus::NotIdle) [[unlikely]] recover_locked();
  return s;
}

driver::FenceStatus AdrenoA5xxDevice::wait(uint32_t ring, uint64_t fence, uint64_t timeout_us) {
  driver::FenceTimeline& timeline = sched_.timeline(ring);
  const uint64_t start = time_.now_us();
  for (;;) {
    poll();
    const bool threaded = work_.threaded() && interrupt_attached();
    const driver::FenceStatus s = timeline.wait(fence, threaded ? kWaitSliceUs : 0);
    if (s != driver::FenceStatus::TimedOut) return s;
    const uint64_t now = time_.now_us();
    if (now - start >= timeout_us) return driver::FenceStatus::TimedOut;
    if (!threaded) time_.delay_us(kWaitSliceUs);
  }
}

// --- interrupts ---

bool AdrenoA5xxDevice::on_interrupt(void* context) {
  AdrenoA5xxDevice* self = static_cast<AdrenoA5xxDevice*>(context);
  __atomic_add_fetch(&self->in_routine_, 1u, __ATOMIC_SEQ_CST);   // (pairs with power_down_locked)
  bool ours = false;
  if (__atomic_load_n(&self->powered_, __ATOMIC_SEQ_CST)) {
    const InterruptReport r = handle_interrupt(self->gpu_, self->config_.suppress_errors);
    ours = r.status != 0;
    if (ours) {
      const uint32_t bits = (r.fence ? kPendingFence : 0u) | (r.preemption_done ? kPendingPreempt : 0u) | (r.hang ? kPendingHang : 0u);
      if (r.rbbm_errors || r.cp_error || r.uche_oob || r.voltage_droop) __atomic_add_fetch(&self->error_interrupts_, 1u, __ATOMIC_RELAXED);
      if (bits) {
        __atomic_or_fetch(&self->pending_, bits, __ATOMIC_ACQ_REL);
        self->work_.signal();
      }
    }
  }
  __atomic_sub_fetch(&self->in_routine_, 1u, __ATOMIC_ACQ_REL);
  return ours;
}

void AdrenoA5xxDevice::on_work(void* context) {
  AdrenoA5xxDevice* self = static_cast<AdrenoA5xxDevice*>(context);
  kernel::ScopedMutex guard(self->mutex_);
  self->work_locked();
}

void AdrenoA5xxDevice::work_locked() {
  const uint32_t pending = __atomic_exchange_n(&pending_, 0u, __ATOMIC_ACQ_REL);
  if (!started_ || status_ == DeviceStatus::Lost || !power_.on()) return;
  // Section 14's order: hang (recover), fence (preemption trigger, retire), preemption completion.
  if (pending & kPendingHang) [[unlikely]] {
    recover_locked();
    return;
  }
  if (pending & kPendingFence) {
    if (sched_.on_fence_interrupt() != 0) idle_.busy(time_.now_us());
  }
  if ((pending & kPendingPreempt) && !sched_.on_preemption_interrupt()) [[unlikely]] recover_locked();
}

void AdrenoA5xxDevice::poll() {
  if (!interrupt_attached()) (void)on_interrupt(this);
  (void)work_.pump();
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || status_ == DeviceStatus::Lost || !power_.on()) return;
  const uint64_t now = time_.now_us();
  if (sched_.preemption_timed_out()) [[unlikely]] {
    recover_locked();
    return;
  }
  if (freq_.scales()) scale_locked(now);
  if (sched_.work_pending()) {
    const uint32_t ring = sched_.current_ring();
    if (hang_.check(gpu_, now, ring, sched_.ring_fence(ring), sched_.last_submitted(ring)) == HangVerdict::Hung) [[unlikely]] recover_locked();
    return;
  }
  // Runtime power management: off after the chip's idle delay; the next submit powers it up with a full init. Not while SYSPROF 2 holds it.
  if (!keep_powered_ && idle_.expired(now, false)) {
    power_down_locked();
    __atomic_add_fetch(&runtime_suspends_, 1u, __ATOMIC_RELAXED);
  }
}

// --- frequency scaling (15) ---

void AdrenoA5xxDevice::scale_locked(uint64_t now) {
  const Optional<OperatingPoint> next = freq_.sample(gpu_, now);
  if (!next) return;
  if (!power_.set_level(*next).ok()) [[unlikely]] {
    // Back to the level it had (a refused vote may have left the new rate set); the governor tries again next period.
    ++frequency_failures_;
    (void)power_.set_level(level_);
    return;
  }
  level_ = *next;
  freq_.changed(next->hz);
}

// --- recovery ---

void AdrenoA5xxDevice::recover_locked() {
  __atomic_add_fetch(&recoveries_, 1u, __ATOMIC_RELAXED);
  if (power_.on()) {
    read_scratch(gpu_, scratch_);
    // The submit after the current ring's fence is blamed (signalled as failed); its fence is advanced so it counts as completed.
    (void)sched_.blame_hung(sched_.current_ring());
    soft_reset(gpu_);
    power_down_locked();
  }
  const DeviceStatus s = power_up_locked();
  (void)sched_.retire();
  if (s != DeviceStatus::Ok || sched_.resubmit() != SubmitStatus::Ok) [[unlikely]] {
    sched_.abandon_all();
    power_down_locked();
    status_ = DeviceStatus::Lost;
    return;
  }
  status_ = DeviceStatus::Ok;
}

DeviceStatus AdrenoA5xxDevice::debug_reset() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return DeviceStatus::NotStarted;
  // The microcode is read again from the files: release the buffers, load before the init of the recovery.
  const bool was_on = power_.on();
  if (was_on) {
    read_scratch(gpu_, scratch_);
    (void)sched_.blame_hung(sched_.current_ring());
    soft_reset(gpu_);
    power_down_locked();
  }
  if (!firmware_.release(*config_.map)) [[unlikely]] return status_ = DeviceStatus::Lost;
  if (firmware_.load(config_.firmware, allocator_, *config_.map, chip_) != FirmwareStatus::Ok) [[unlikely]] {
    sched_.abandon_all();
    return status_ = DeviceStatus::Firmware;
  }
  recover_locked();
  return status_;
}

// --- kernel-to-user parameters (17) ---

bool AdrenoA5xxDevice::read_always_on(uint64_t* value) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || status_ == DeviceStatus::Lost || suspended_) [[unlikely]] return false;
  if (ensure_powered_locked() != DeviceStatus::Ok) [[unlikely]] return false;
  idle_.busy(time_.now_us());
  // A 64-bit counter read as two halves: the high half again after the low one; when it moved, the low half wrapped in between and is read again.
  const uint32_t high = gpu_.read32(reg::byte(reg::kRbbmAlwaysonCounterHi));
  uint32_t low = gpu_.read32(reg::byte(reg::kRbbmAlwaysonCounterLo));
  const uint32_t high_again = gpu_.read32(reg::byte(reg::kRbbmAlwaysonCounterHi));
  if (high_again != high) low = gpu_.read32(reg::byte(reg::kRbbmAlwaysonCounterLo));
  *value = uint64_t{high_again} << 32 | low;
  return true;
}

bool AdrenoA5xxDevice::set_keep_powered(bool keep) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || status_ == DeviceStatus::Lost) [[unlikely]] return false;
  keep_powered_ = keep;
  if (!keep || suspended_) return true;
  if (ensure_powered_locked() != DeviceStatus::Ok) [[unlikely]] {
    keep_powered_ = false;
    return false;
  }
  idle_.busy(time_.now_us());
  return true;
}

}  // namespace hardware::adreno_a5xx
