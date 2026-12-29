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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"

namespace hardware::adreno_a8xx {

const char* device_step_name(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "running";
    case DeviceStep::Input: return "incomplete description";
    case DeviceStep::OutOfMemory: return "out of memory";
    case DeviceStep::AddressSpace: return "no GPU address space";
    case DeviceStep::SmmuBank: return "the SMMU context bank did not take the kernel table";
    case DeviceStep::Firmware: return "firmware";
    case DeviceStep::Buffers: return "GPU buffers could not be allocated";
    case DeviceStep::Microcode: return "SQE/AQE microcode could not be copied";
    case DeviceStep::PowerUpList: return "power-up list could not be allocated";
    case DeviceStep::Gmu: return "GMU memory or tables";
    case DeviceStep::Ubwc: return "UBWC values out of range";
    case DeviceStep::Resume: return "the GMU did not start";
    case DeviceStep::ZapRetry: return "the secure world is not ready (zap shader)";
    case DeviceStep::HwInit: return "hw_init failed";
    case DeviceStep::Submitter: return "the submitter refused the rings";
    case DeviceStep::Lost: return "lost: recovery did not bring the GPU back";
  }
  return "?";
}

namespace {
enum LineIndex : uint32_t { kLineGpu = 0, kLineHfi = 1, kLineGmu = 2, kLineSmmu = 3 };
}  // namespace

// ------------------------------------------------------------------------------------------------------------------------------ fast routines

bool AdrenoA8xxDevice::on_gpu_line(void* context) {
  AdrenoA8xxDevice& device = *static_cast<AdrenoA8xxDevice*>(context);
  if (!device.powered()) return false;   // nothing answers while the GPU is off
  if (!device.interrupts_->on_interrupt()) return false;
  device.work_.signal();
  return true;
}

bool AdrenoA8xxDevice::on_hfi_line(void* context) {
  AdrenoA8xxDevice& device = *static_cast<AdrenoA8xxDevice*>(context);
  if (!device.gmu_->on_hfi_line()) return false;
  device.work_.signal();
  return true;
}

bool AdrenoA8xxDevice::on_gmu_line(void* context) {
  AdrenoA8xxDevice& device = *static_cast<AdrenoA8xxDevice*>(context);
  if (!device.gmu_->on_gmu_line()) return false;
  device.work_.signal();
  return true;
}

bool AdrenoA8xxDevice::on_smmu_line(void* context) {
  AdrenoA8xxDevice& device = *static_cast<AdrenoA8xxDevice*>(context);
  if (!device.fault_->fault_pending()) return false;
  device.work_.signal();
  return true;
}

void AdrenoA8xxDevice::on_work(void* context) { static_cast<AdrenoA8xxDevice*>(context)->service(); }

// ------------------------------------------------------------------------------------------------------------------------------ start

DeviceStep AdrenoA8xxDevice::probe() {
  allocators::IAllocator& allocator = *config_.allocator;
  driver::ITimeSource& time = *config_.time;
  const ChipInfo& chip = *config_.chip;

  // Section 7 "Probe" step 3: the firmware files.
  files_ = UniquePointer<FirmwareFiles>::make(allocator, allocator);
  if (!files_) [[unlikely]] return DeviceStep::OutOfMemory;
  firmware_status_ = read_firmware_files(config_.firmware, chip, files_.get());
  if (firmware_status_ != FirmwareStatus::Ok) [[unlikely]] return DeviceStep::Firmware;

  // Section 9: the kernel (TTBR1) address space on the GPU's context bank.
  space_ = UniquePointer<adreno_cs::AdrenoCsAddressSpace>::make(allocator, allocator, adreno_cs::SpaceKind::Kernel, config_.ias, config_.coherent_walk);
  if (!space_) [[unlikely]] return DeviceStep::OutOfMemory;
  if (!space_->initialize()) [[unlikely]] return DeviceStep::AddressSpace;
  bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>::make(allocator, *config_.smmu_bank, time);
  if (!bank_) [[unlikely]] return DeviceStep::OutOfMemory;
  space_->set_tlb(bank_.get());
  if (bank_->attach_kernel(*space_, config_.ias, config_.coherent_walk) != adreno_cs::BankStatus::Ok) [[unlikely]] return DeviceStep::SmmuBank;
  memory_ = UniquePointer<AdrenoA8xxGpuMemory>::make(allocator, allocator, *space_);
  if (!memory_) [[unlikely]] return DeviceStep::OutOfMemory;

  // Step 4: rings, shadows, preemption records (sizes from the SQE table, section 10), SMMU info, postamble; step 3: the microcode copies.
  const RecordSizes sizes = record_sizes(chip, files_->sqe.view());
  buffers_ = UniquePointer<AdrenoA8xxBuffers>::make(allocator);
  power_up_list_ = UniquePointer<adreno_gmu::AdrenoGmuPowerUpList>::make(allocator);
  if (!buffers_ || !power_up_list_) [[unlikely]] return DeviceStep::OutOfMemory;
  BufferConfig buffer_config;
  buffer_config.rings = config_.rings;
  buffer_config.record_bytes = sizes.record_bytes;
  buffer_config.aqe_record_bytes = files_->has_aqe ? sizes.aqe_bytes : 0;
  aqe_record_bytes_ = buffer_config.aqe_record_bytes;
  if (buffers_->allocate(*memory_, buffer_config) != BufferStatus::Ok) [[unlikely]] return DeviceStep::Buffers;
  const ConstByteView aqe = files_->has_aqe ? files_->aqe.view() : ConstByteView();
  if (buffers_->load_microcode(*memory_, files_->sqe.view(), aqe) != BufferStatus::Ok) [[unlikely]] return DeviceStep::Microcode;
  if (power_up_list_->allocate(*memory_) != adreno_gmu::AdrenoGmuPowerUpList::Status::Ok) [[unlikely]] return DeviceStep::PowerUpList;

  // Step 1: the register windows (RSCC inside the GPU block on A8xx), the aperture, the GMU.
  map_ = UniquePointer<adreno_gmu::AdrenoGmuRegisterMap>::make(allocator);
  if (!map_) [[unlikely]] return DeviceStep::OutOfMemory;
  adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces;
  spaces.gpu = config_.gpu;
  spaces.gmu = config_.gmu;
  spaces.gmu_offset = config_.gmu_offset;
  spaces.cx_misc = config_.cx_mem;
  if (map_->bind(*gmu_chip(chip), adreno_gmu::PowerControl::Gmu, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) [[unlikely]] {
    return DeviceStep::Input;
  }
  aperture_ = UniquePointer<AdrenoA8xxAperture>::make(allocator, *config_.gpu);
  if (!aperture_) [[unlikely]] return DeviceStep::OutOfMemory;
  gmu_ = UniquePointer<AdrenoA8xxGmu>::make(allocator, chip, *map_, *aperture_, time);
  if (!gmu_) [[unlikely]] return DeviceStep::OutOfMemory;
  gmu_prepare_ = gmu_->prepare(config_.soc, files_->gmu.view());
  if (!gmu_prepare_.ok()) [[unlikely]] return DeviceStep::Gmu;

  // Section 7 "UBWC configuration".
  values_ = HwInitRegisters{};
  if (ubwc_registers(config_.ubwc, &values_.ubwc) != UbwcStatus::Ok) [[unlikely]] return DeviceStep::Ubwc;

  cp_ = UniquePointer<AdrenoA8xxCp>::make(allocator, *aperture_, *map_, gmu_->oob(), time, allocator);
  if (!cp_) [[unlikely]] return DeviceStep::OutOfMemory;
  submitter_ = UniquePointer<AdrenoA8xxSubmitter>::make(allocator, *cp_, *aperture_, *map_, time, allocator, config_.rings);
  interrupts_ = UniquePointer<AdrenoA8xxInterrupts>::make(allocator, *aperture_, *map_);
  fault_ = UniquePointer<AdrenoA8xxFaultHandler>::make(allocator, *bank_, *config_.smmu_bank, *aperture_);
  if (!submitter_ || !interrupts_ || !fault_) [[unlikely]] return DeviceStep::OutOfMemory;
  // Section 15 "GPU state capture": the crash dumper's buffer.
  snapshot_ = UniquePointer<AdrenoA8xxSnapshot>::make(allocator, allocator);
  if (!snapshot_) [[unlikely]] return DeviceStep::OutOfMemory;
  if (!snapshot_->prepare(*memory_)) [[unlikely]] return DeviceStep::Buffers;
  return DeviceStep::None;
}

DeviceStep AdrenoA8xxDevice::power_up_locked() {
  const ChipInfo& chip = *config_.chip;
  // Section 7 "GMU resume".
  gmu_resume_ = gmu_->resume();
  if (!gmu_resume_.ok()) [[unlikely]] return DeviceStep::Resume;
  set_powered(true);
  slice_mask_ = gmu_resume_.slice_mask;
  chip_id_ = chip_id_with_slices(chip, config_.chip_id, slice_mask_);
  ray_tracing_ = gmu_resume_.ray_tracing;

  // Section 8 "Zap shader": once per boot (the object remembers a load or a definite absence).
  CpStartInput input;
  input.chip = &chip;
  input.values = values_;
  input.buffers = buffers_.get();
  input.power_up_list = power_up_list_.get();
  input.zap = zap_.load(config_.soc.secure, config_.zap, firmware_names(chip).zap);
  input.global_ttbr0 = space_->ttbr();
  input.hwcg = true;
  input.sysprof = false;
  // hw_init steps 1-31.
  cp_start_ = cp_->start(input);
  if (!cp_start_.ok()) [[unlikely]] {
    set_powered(false);
    (void)gmu_->suspend(false, true, false);
    return cp_start_.failed == CpStartStep::ZapRetry ? DeviceStep::ZapRetry : DeviceStep::HwInit;
  }
  gpu_initialized_ = true;
  if (!submitter_->start(*buffers_, config_.preempt, false)) [[unlikely]] {
    set_powered(false);
    (void)gmu_->suspend(true, false, false);
    gpu_initialized_ = false;
    return DeviceStep::Submitter;
  }
  const uint64_t now = config_.time->now_us();
  for (uint32_t ring = 0; ring < kMaxRings; ++ring) {
    progress_fence_[ring] = ring < config_.rings ? buffers_->memptrs(ring).fence() : 0;
    progress_at_us_[ring] = now;
  }
  return DeviceStep::None;
}

void AdrenoA8xxDevice::power_down_locked(bool gpu_hung, bool gmu_hung) {
  submitter_->stop();
  set_powered(false);
  (void)gmu_->suspend(gpu_initialized_, gpu_hung, gmu_hung);
  gpu_initialized_ = false;
}

void AdrenoA8xxDevice::attach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  attached_ = 0;
  if (!lines) return;
  const DeviceLines& l = config_.lines;
  if (l.has_gpu && lines->attach(l.gpu, true, true, &on_gpu_line, this, "adreno-a8xx")) attached_ |= 1u << kLineGpu;
  if (l.has_hfi && lines->attach(l.hfi, true, true, &on_hfi_line, this, "adreno-a8xx-hfi")) attached_ |= 1u << kLineHfi;
  if (l.has_gmu && lines->attach(l.gmu, true, true, &on_gmu_line, this, "adreno-a8xx-gmu")) attached_ |= 1u << kLineGmu;
  if (l.has_smmu && lines->attach(l.smmu, true, true, &on_smmu_line, this, "adreno-a8xx-smmu")) attached_ |= 1u << kLineSmmu;
}

void AdrenoA8xxDevice::detach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  if (!lines) return;
  const DeviceLines& l = config_.lines;
  if (attached_ & (1u << kLineGpu)) lines->detach(l.gpu, &on_gpu_line, this);
  if (attached_ & (1u << kLineHfi)) lines->detach(l.hfi, &on_hfi_line, this);
  if (attached_ & (1u << kLineGmu)) lines->detach(l.gmu, &on_gmu_line, this);
  if (attached_ & (1u << kLineSmmu)) lines->detach(l.smmu, &on_smmu_line, this);
  attached_ = 0;
}

void AdrenoA8xxDevice::release_all() {
  if (snapshot_ && memory_) snapshot_->release(*memory_);
  snapshot_.reset();
  fault_.reset();
  interrupts_.reset();
  submitter_.reset();
  cp_.reset();
  if (gmu_) gmu_->release();
  gmu_.reset();
  aperture_.reset();
  map_.reset();
  if (memory_) {
    if (power_up_list_) power_up_list_->release(*memory_);
    if (buffers_) buffers_->release(*memory_);
  }
  power_up_list_.reset();
  buffers_.reset();
  memory_.reset();
  if (space_) space_->set_tlb(nullptr);
  bank_.reset();
  space_.reset();
  files_.reset();
}

DeviceStep AdrenoA8xxDevice::start(const DeviceConfig& config) {
  if (state() != DeviceState::Off) [[unlikely]] return DeviceStep::Input;
  const bool complete = config.chip && config.allocator && config.time && config.gpu && config.gmu && config.cx_mem && config.smmu_bank &&
                        config.rings >= 1 && config.rings <= kMaxRings;
  if (!complete) [[unlikely]] {
    failed_ = DeviceStep::Input;
    return failed_;
  }
  config_ = config;
  chip_id_ = config.chip_id;
  DeviceStep step = probe();
  if (step == DeviceStep::None) {
    (void)work_.start("adreno-a8xx", &on_work, this);   // false: the thread half runs from poll()
    attach_lines();
    kernel::ScopedMutex guard(lock_);
    step = power_up_locked();
  }
  if (step != DeviceStep::None) [[unlikely]] {
    detach_lines();
    work_.stop();
    release_all();
    failed_ = step;
    return step;
  }
  failed_ = DeviceStep::None;
  set_state(DeviceState::Running);
  return DeviceStep::None;
}

void AdrenoA8xxDevice::stop() {
  if (!gmu_ && !files_) return;   // never started (or already stopped)
  set_state(DeviceState::Off);
  // No routine may run (or signal the work) once the objects go: the lines first, then the thread (not under the lock its routine takes).
  detach_lines();
  work_.stop();
  kernel::ScopedMutex guard(lock_);
  if (submitter_) {
    submitter_->stop();
    (void)submitter_->abandon();   // every waiter is released with a failed fence
  }
  if (powered()) power_down_locked(false, false);
  release_all();
}

// ------------------------------------------------------------------------------------------------------------------------------ submission

SubmitResult AdrenoA8xxDevice::submit(const SubmitRequest& request) {
  SubmitResult result;
  if (state() != DeviceState::Running || !submitter_) [[unlikely]] {
    result.status = SubmitStatus::NotRunning;
    return result;
  }
  {
    kernel::ScopedMutex guard(fault_lock_);
    fault_->on_submit(config_.time->now_us());
  }
  result = submitter_->submit(request);
  if (result.status == SubmitStatus::NotRunning && state() == DeviceState::Running) {
    // A recovery is in progress in the thread half (it holds the device lock while the GPU comes back): wait for it, then try once more.
    { kernel::ScopedMutex wait_for_recovery(lock_); }
    if (state() == DeviceState::Running) result = submitter_->submit(request);
  }
  // A ring with no room for a second or a doorbell lost in both windows: the CP is stuck. The thread half recovers.
  if (result.status == SubmitStatus::Ring || result.status == SubmitStatus::Lost) [[unlikely]] {
    __atomic_store_n(&recovery_requested_, true, __ATOMIC_RELEASE);
    work_.signal();
  }
  return result;
}

driver::FenceTimeline* AdrenoA8xxDevice::timeline(uint32_t ring) {
  if (!submitter_ || ring >= config_.rings) [[unlikely]] return nullptr;
  return &submitter_->timeline(ring);
}

driver::FenceStatus AdrenoA8xxDevice::wait(uint32_t ring, uint64_t fence, uint64_t timeout_us) {
  driver::FenceTimeline* line = timeline(ring);
  if (!line || fence == 0) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded()) poll();
    if (line->finished(fence)) return line->wait(fence, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    if (threaded()) {
      // The work thread retires; this thread sleeps in slices and polls the lines that are not attached and the watchdogs between them.
      const uint64_t slice = timeout_us - waited < kWaitSliceUs ? timeout_us - waited : kWaitSliceUs;
      (void)line->wait(fence, slice);
      waited += slice;
      poll();
    } else {
      config_.time->delay_us(kPollIntervalUs);
      waited += kPollIntervalUs;
    }
  }
}

void AdrenoA8xxDevice::poll() {
  if (!gmu_ || !interrupts_) return;
  // The lines that are not attached: their fast routines, as the interrupt would run them.
  if ((attached_ & (1u << kLineGpu)) == 0) (void)on_gpu_line(this);
  if ((attached_ & (1u << kLineHfi)) == 0) (void)on_hfi_line(this);
  if ((attached_ & (1u << kLineGmu)) == 0) (void)on_gmu_line(this);
  if ((attached_ & (1u << kLineSmmu)) == 0) (void)on_smmu_line(this);
  // The watchdogs run in the thread half whatever happened.
  work_.signal();
  if (!threaded()) (void)work_.pump();
}

adreno_gmu::DcvsStatus AdrenoA8xxDevice::set_frequency(uint64_t hz) {
  kernel::ScopedMutex guard(lock_);
  if (!gmu_) [[unlikely]] return adreno_gmu::DcvsStatus::NotReady;
  return gmu_->set_frequency(hz);
}

uint32_t AdrenoA8xxDevice::gmem_bytes() const { return config_.chip && slice_mask_ ? adreno_a8xx::gmem_bytes(*config_.chip, slice_mask_) : 0; }

uint64_t AdrenoA8xxDevice::smmu_faults() const { return fault_ ? fault_->fault_count() : 0; }

// ------------------------------------------------------------------------------------------------------------------------------ thread half

void AdrenoA8xxDevice::service() {
  kernel::ScopedMutex guard(lock_);
  service_locked();
}

void AdrenoA8xxDevice::service_locked() {
  if (!powered() || !gmu_) return;
  const adreno_gmu::ChipInfo& gmu_chip_info = *gmu_chip(*config_.chip);
  // The GMU lines: a watchdog bite or a CM3 fault means the GMU hung (AdrenoGmu section 14): forced off and recovery.
  if (gmu_->take_faults() != 0) [[unlikely]] {
    __atomic_add_fetch(&gmu_faults_, 1, __ATOMIC_RELAXED);
    recover_locked(true);
    return;
  }
  // Section 14 inside the GMU's guard (the keep-alive vote and the AHB fence open while the RBBM state is read).
  if (interrupts_->pending()) {
    adreno_gmu::GpuInterruptGuard gpu_guard =
        adreno_gmu::begin_gpu_interrupt(*map_, gmu_chip_info, adreno_gmu::PowerControl::Gmu, *config_.time);
    if (!gpu_guard.serviced) [[unlikely]] {
      // The fence never opened: on A8xx a GMU fault (KGSL).
      adreno_gmu::end_gpu_interrupt(*map_, gpu_guard, gpu_guard.gmu_fault);
      if (gpu_guard.gmu_fault) {
        __atomic_add_fetch(&gmu_faults_, 1, __ATOMIC_RELAXED);
        recover_locked(true);
        return;
      }
    } else {
      const InterruptReport report = interrupts_->service();
      last_interrupt_ = report;
      adreno_gmu::end_gpu_interrupt(*map_, gpu_guard, report.recovery);
      if (report.recovery) [[unlikely]] {
        recover_locked(false);
        return;
      }
      if (report.retire) (void)submitter_->retire();
      if (report.preemption_done && submitter_->preemption_done() == PreemptResult::Fault) [[unlikely]] {
        recover_locked(false);
        return;
      }
    }
  }
  // Section 9: an SMMU fault. A transaction the stall policy holds for a dump stays stalled while the state is captured (over AHB: section 15
  // forbids the crash dumper then), then it is terminated; a GPU that then stops making progress is caught by the hang detection.
  bool dump = false;
  {
    kernel::ScopedMutex fault_guard(fault_lock_);
    if (fault_->fault_pending()) {
      FaultReport fault;
      dump = fault_->handle(gx_is_on(*map_, *config_.chip), config_.time->now_us(), &fault) && fault.dump_wanted;
    }
  }
  if (dump) {
    capture_locked(true);
    kernel::ScopedMutex fault_guard(fault_lock_);
    fault_->dump_taken();
  }
  housekeeping_locked();
}

void AdrenoA8xxDevice::housekeeping_locked() {
  if (__atomic_exchange_n(&recovery_requested_, false, __ATOMIC_ACQ_REL)) [[unlikely]] {
    recover_locked(false);
    return;
  }
  // Section 10: the preemption watchdog (10 s).
  if (submitter_->check_watchdog()) [[unlikely]] {
    recover_locked(false);
    return;
  }
  // Section 15: the submission timeout on the ring the CP is running.
  const uint32_t ring = submitter_->current_ring();
  if (ring >= config_.rings) [[unlikely]] return;
  const uint64_t now = config_.time->now_us();
  if (submitter_->inflight(ring) == 0) {
    progress_at_us_[ring] = now;
    return;
  }
  adreno_cs::Memptrs& memptrs = buffers_->memptrs(ring);
  memptrs.invalidate();
  const uint32_t fence = memptrs.fence();
  if (fence != progress_fence_[ring]) {
    progress_fence_[ring] = fence;
    progress_at_us_[ring] = now;
    return;
  }
  if (now - progress_at_us_[ring] >= kSubmitTimeoutUs) [[unlikely]] recover_locked(false);
}

// ------------------------------------------------------------------------------------------------------------------------------ recovery

void AdrenoA8xxDevice::recover_locked(bool gmu_hung) {
  __atomic_add_fetch(&recoveries_, 1, __ATOMIC_RELAXED);
  submitter_->stop();
  // Step 1: halt the SQE while GX answers (through the aperture's global view).
  const bool gx_on = !gmu_hung && gx_is_on(*map_, *config_.chip);
  if (gx_on) cp_->halt_sqe();
  // Step 2: the state capture under the GPU vote (not with a hung GMU: the vote cannot be granted). A transaction the SMMU still holds, or a
  // fault still pending, keeps the crash dumper out.
  if (!gmu_hung) {
    bool stalled;
    {
      kernel::ScopedMutex fault_guard(fault_lock_);
      stalled = fault_->transaction_held() || fault_->fault_pending();
    }
    capture_locked(stalled);
  }
  // AdrenoCommandStream 15.4 (KGSL's order): nothing stalled may hold up the halts of step 3.
  {
    kernel::ScopedMutex fault_guard(fault_lock_);
    fault_->before_reset();
  }
  // Step 3: stop the GMU, collapse CX (wait up to 1 s). A collapse that failed is counted; the restart is tried all the same.
  set_powered(false);
  last_recovery_ = gmu_->recover(gmu_hung);
  if (last_recovery_.cx_off != driver::ResourceStatus::Ok && last_recovery_.cx_off != driver::ResourceStatus::Unsupported) [[unlikely]] {
    ++cx_collapse_failures_;
  }
  gpu_initialized_ = false;
  // Step 4: the guilty work is dropped, and with it everything else in flight (the CP state is gone): every fence fails.
  (void)submitter_->abandon();
  (void)interrupts_->service();   // whatever the fast routine collected before the reset is stale now
  const DeviceStep step = power_up_locked();
  if (step != DeviceStep::None) [[unlikely]] {
    failed_ = DeviceStep::Lost;
    set_state(DeviceState::Lost);
    return;
  }
  kernel::ScopedMutex fault_guard(fault_lock_);
  fault_->rearm();
}

// ------------------------------------------------------------------------------------------------------------------------------ state capture

void AdrenoA8xxDevice::capture_locked(bool smmu_stalled) {
  if (config_.snapshot_parts == 0 || !snapshot_ || !powered()) return;
  SnapshotDevice device;
  device.chip = config_.chip;
  device.chip_id = chip_id_;
  device.aperture = aperture_.get();
  device.map = map_.get();
  device.time = config_.time;
  device.oob = &gmu_->oob();
  device.windows.cx_mem = config_.cx_mem;
  device.windows.cx_mem_offset = config_.cx_mem_offset;
  device.windows.cx_dbgc = config_.cx_dbgc;
  device.windows.cx_dbgc_offset = config_.cx_dbgc_offset;
  SnapshotRequest request;
  request.parts = config_.snapshot_parts;
  request.smmu_stalled = smmu_stalled;
  request.max_dwords = config_.snapshot_max_dwords;
  // The current ring's preemption record (KGSL copies its first 128 KiB and 16 KiB of the AQE record).
  const uint32_t ring = submitter_ ? submitter_->current_ring() : 0;
  if (buffers_ && ring < config_.rings && buffers_->preemption()) {
    request.ring = ring;
    request.record = buffers_->record(ring);
    request.record_address = buffers_->record_address(ring);
    request.aqe_bytes = aqe_record_bytes_;
  }
  last_snapshot_ = snapshot_->capture(device, request);
}

SnapshotReport AdrenoA8xxDevice::capture_state() {
  kernel::ScopedMutex guard(lock_);
  if (state() != DeviceState::Running || !powered()) [[unlikely]] {
    SnapshotReport refused;
    refused.status = SnapshotStatus::GxOff;
    return refused;
  }
  bool stalled;
  {
    kernel::ScopedMutex fault_guard(fault_lock_);
    stalled = fault_->transaction_held();
  }
  const uint32_t parts = config_.snapshot_parts;
  if (parts == 0) config_.snapshot_parts = kSnapshotAll;   // an explicit request captures even when the automatic captures are off
  capture_locked(stalled);
  config_.snapshot_parts = parts;
  return last_snapshot_;
}

// ------------------------------------------------------------------------------------------------------------------------------ suspend

bool AdrenoA8xxDevice::suspend() {
  kernel::ScopedMutex guard(lock_);
  if (state() == DeviceState::Suspended) return true;
  if (state() != DeviceState::Running) [[unlikely]] return false;
  set_state(DeviceState::Suspended);   // submit() refuses from here on
  // Let the rings drain: the CP finishes what it has, the thread half (run here, under the lock) retires it.
  const uint64_t start = config_.time->now_us();
  bool drained = false;
  for (;;) {
    if ((attached_ & (1u << kLineGpu)) == 0) (void)on_gpu_line(this);
    service_locked();
    if (!powered()) break;   // a recovery inside failed: the device is off
    uint32_t inflight = 0;
    for (uint32_t ring = 0; ring < config_.rings; ++ring) inflight += submitter_->inflight(ring);
    if (inflight == 0) {
      drained = true;
      break;
    }
    if (config_.time->now_us() - start >= kSuspendDrainUs) [[unlikely]] break;
    config_.time->delay_us(kPollIntervalUs);
  }
  if (state() == DeviceState::Lost) [[unlikely]] return false;
  set_state(DeviceState::Suspended);
  if (!drained) (void)submitter_->abandon();
  if (powered()) power_down_locked(!drained, false);
  return drained;
}

bool AdrenoA8xxDevice::resume() {
  kernel::ScopedMutex guard(lock_);
  if (state() == DeviceState::Running) return true;
  if (state() != DeviceState::Suspended) [[unlikely]] return false;
  const DeviceStep step = power_up_locked();
  if (step != DeviceStep::None) [[unlikely]] {
    failed_ = step;
    set_state(DeviceState::Lost);
    return false;
  }
  {
    kernel::ScopedMutex fault_guard(fault_lock_);
    fault_->rearm();
  }
  set_state(DeviceState::Running);
  return true;
}

}  // namespace hardware::adreno_a8xx
