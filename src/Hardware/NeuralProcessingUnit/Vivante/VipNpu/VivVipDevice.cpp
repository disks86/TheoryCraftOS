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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipFlopReset.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::viv_vip {

namespace {

// Counts a run as in progress for as long as it lives.
class ActiveRun {
 public:
  explicit ActiveRun(uint32_t& counter) : counter_(counter) { __atomic_fetch_add(&counter_, 1u, __ATOMIC_SEQ_CST); }
  ~ActiveRun() { __atomic_fetch_sub(&counter_, 1u, __ATOMIC_SEQ_CST); }
  ActiveRun(const ActiveRun&) = delete;
  ActiveRun& operator=(const ActiveRun&) = delete;

 private:
  uint32_t& counter_;
};

constexpr uint64_t round_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

JobStatus from_map(viv_gc::MapStatus status) {
  switch (status) {
    case viv_gc::MapStatus::Done: return JobStatus::Done;
    case viv_gc::MapStatus::OutOfMemory: return JobStatus::OutOfMemory;
    case viv_gc::MapStatus::NotReady: return JobStatus::NotStarted;
    default: return JobStatus::NoAddressSpace;
  }
}

}  // namespace

const char* device_start_name(DeviceStart status) {
  switch (status) {
    case DeviceStart::Done: return "started";
    case DeviceStart::BadConfig: return "bad configuration";
    case DeviceStart::PowerFailed: return "power-up failed";
    case DeviceStart::NoCore: return "no core answered";
    case DeviceStart::NotInDatabase: return "not in the NPU database";
    case DeviceStart::NotAnNpu: return "not an NPU (no NN cores)";
    case DeviceStart::NnV6: return "NN v6 not supported";
    case DeviceStart::GpuFailed: return "GC core did not start";
    case DeviceStart::NoAddressSpace: return "no address space";
    case DeviceStart::OutOfMemory: return "out of memory";
  }
  return "?";
}

const char* job_status_name(JobStatus status) {
  switch (status) {
    case JobStatus::Done: return "done";
    case JobStatus::NotStarted: return "not started";
    case JobStatus::Suspended: return "suspended";
    case JobStatus::BadBuffer: return "bad buffer";
    case JobStatus::NotCompiled: return "not compiled";
    case JobStatus::OutOfMemory: return "out of memory";
    case JobStatus::NoAddressSpace: return "no address space";
    case JobStatus::SubmitFailed: return "submit failed";
    case JobStatus::MmuFault: return "MMU fault";
    case JobStatus::AxiError: return "AXI bus error";
    case JobStatus::Hang: return "hang";
    case JobStatus::Failed: return "failed";
    case JobStatus::TimedOut: return "timed out";
  }
  return "?";
}

DeviceStart VivVipDevice::identify(const VivVipDeviceConfig& config) {
  // 7.1 steps 1 to 3: the identity registers need the clocks; nothing else is touched, and the core is powered down again whatever the
  // answer, so that a core this unit does not take is left as it was found (the GC unit gets it next).
  viv_gc::VivGcPower* power = config.gpu.power;
  if (power && power->power_up() != driver::ResourceStatus::Ok) [[unlikely]] return DeviceStart::PowerFailed;
  viv_gc::VivGcIdentity identity;
  const viv_gc::IdentifyStatus identified = viv_gc::identify(*config.gpu.registers, identity);
  if (power) power->power_down();
  if (identified != viv_gc::IdentifyStatus::Ok) [[unlikely]] return DeviceStart::NoCore;
  switch (describe_chip(identity.model, identity.revision, identity.product_id, identity.eco_id, identity.customer_id, &chip_)) {
    case ChipStatus::Npu: return DeviceStart::Done;
    case ChipStatus::NoCore: return DeviceStart::NoCore;
    case ChipStatus::NotInDatabase: return DeviceStart::NotInDatabase;
    case ChipStatus::NotAnNpu: return DeviceStart::NotAnNpu;
    case ChipStatus::NnV6: return DeviceStart::NnV6;
  }
  return DeviceStart::NotInDatabase;
}

DeviceStart VivVipDevice::start(const VivVipDeviceConfig& config) {
  if (started()) return DeviceStart::Done;
  if (!config.gpu.allocator || !config.gpu.time || !config.gpu.registers) [[unlikely]] return DeviceStart::BadConfig;
  chip_ = VivVipChip();
  if (const DeviceStart identified = identify(config); identified != DeviceStart::Done) [[unlikely]] {
    status_ = device_start_name(identified);
    return identified;
  }
  time_ = config.gpu.time;
  registers_ = config.gpu.registers;
  options_ = JobOptions();
  options_.form = config.form;
  options_.nn_config = config.mesa_nn_config ? 0x10u : chip_.nn_config;
  options_.shifted_instruction_address = chip_.shifted_instruction_address;

  gpu_status_ = gpu_.start(config.gpu);
  if (gpu_status_ != viv_gc::StartStatus::Done) [[unlikely]] {
    status_ = device_start_name(DeviceStart::GpuFailed);
    return gpu_status_ == viv_gc::StartStatus::OutOfMemory ? DeviceStart::OutOfMemory : DeviceStart::GpuFailed;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    owners_.clear();
    owners_.shrink_to_fit();   // (a stopped device holds no memory)
    // MMUv2: buffers go from the end of the SRAM window (9.1) to the top of the range; MMUv1 cores map above 2 GiB through the table.
    const uint64_t first = round_up(uint64_t{kSramWindowBase} + chip_.vip_sram_bytes, kBufferAlignment);
    if (gpu_.identity().mmu == viv_gc::MmuVersion::V2 &&
        (first >= viv_gc::VivGcAddressSpace::kTop || !addresses_.reset(first, viv_gc::VivGcAddressSpace::kTop - first))) [[unlikely]] {
      gpu_.stop();
      status_ = device_start_name(DeviceStart::NoAddressSpace);
      return DeviceStart::NoAddressSpace;
    }
  }
  __atomic_store_n(&session_, session_ + 1, __ATOMIC_RELEASE);
  stopping_ = false;
  suspended_ = false;
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);

  __atomic_store_n(&flop_enabled_, false, __ATOMIC_RELEASE);
  if (config.vendor_flop_reset && chip_.vendor_nn_tp_flop_reset) {
    bool made = false;
    {
      kernel::ScopedMutex guard(flop_mutex_);
      made = create_buffer(kFlopResetLayout.total, &flop_buffer_, &flop_buffer_) == JobStatus::Done &&
             fill_flop_reset_buffer(flop_buffer_.view(), flop_buffer_.gpu_address, chip_.nn_descriptor_bytes);
      if (made) {
        __atomic_store_n(&flop_enabled_, true, __ATOMIC_RELEASE);
        // 16.3 item 3: at the end of the initialisation, before the first job. A failure is counted, not fatal (Linux runs without it).
        (void)flop_reset_locked();
      }
    }
    if (!made) [[unlikely]] {
      stop();
      status_ = device_start_name(DeviceStart::OutOfMemory);
      return DeviceStart::OutOfMemory;
    }
  }
  status_ = "running";
  return DeviceStart::Done;
}

void VivVipDevice::stop() {
  if (!started()) return;
  stopping_ = true;
  __atomic_store_n(&started_, false, __ATOMIC_SEQ_CST);
  // Runs that got in before the flag finish (each is bounded by its own wait).
  while (__atomic_load_n(&active_runs_, __ATOMIC_SEQ_CST) != 0) kernel::sleep_us(100);
  {
    kernel::ScopedMutex guard(flop_mutex_);
    __atomic_store_n(&flop_enabled_, false, __ATOMIC_RELEASE);
    flop_buffer_.memory.release();   // (its mapping goes with the address space)
    flop_buffer_ = VivVipBuffer();
  }
  gpu_.stop();   // (fails what is still on the ring; the address space and every mapping go with it)
  {
    kernel::ScopedMutex guard(mutex_);
    owners_.clear();
    owners_.shrink_to_fit();   // (a stopped device holds no memory)
  }
  __atomic_store_n(&session_, session_ + 1, __ATOMIC_RELEASE);   // buffers of the session that ended are stale
  status_ = "stopped";
}

JobStatus VivVipDevice::create_buffer(uint64_t bytes, const void* owner, VivVipBuffer* out) {
  if (!out) [[unlikely]] return JobStatus::BadBuffer;
  destroy_buffer(*out);
  if (!started()) [[unlikely]] return JobStatus::NotStarted;
  if (bytes == 0 || bytes > viv_gc::VivGcAddressSpace::kTop) [[unlikely]] return JobStatus::BadBuffer;
  driver::DmaBuffer memory;
  if (!memory.allocate(allocator_, bytes, kBufferAlignment)) [[unlikely]] return JobStatus::OutOfMemory;
  const uint64_t mapped = memory.size();
  kernel::ScopedMutex guard(mutex_);
  uint32_t address = 0;
  if (gpu_.identity().mmu == viv_gc::MmuVersion::V2) {
    const Optional<uint64_t> range = addresses_.allocate(mapped, kBufferAlignment);
    if (!range) [[unlikely]] return JobStatus::NoAddressSpace;
    address = static_cast<uint32_t>(*range);
    if (const viv_gc::MapStatus mapped_status = gpu_.map_buffer_at(address, memory.bus(), mapped); mapped_status != viv_gc::MapStatus::Done) [[unlikely]] {
      (void)addresses_.release(address);
      return from_map(mapped_status);
    }
  } else if (const viv_gc::MapStatus mapped_status = gpu_.map_buffer(memory.bus(), mapped, true, &address); mapped_status != viv_gc::MapStatus::Done) [[unlikely]] {
    return from_map(mapped_status);
  }
  if (!owners_.push_back(Owner{address, mapped, owner})) [[unlikely]] {
    (void)gpu_.unmap_buffer(address, mapped);
    if (gpu_.identity().mmu == viv_gc::MmuVersion::V2) (void)addresses_.release(address);
    return JobStatus::OutOfMemory;
  }
  out->memory = util::move(memory);
  out->gpu_address = address;
  out->mapped_bytes = mapped;
  out->session = session();
  out->last_fence = 0;
  out->owner = owner;
  return JobStatus::Done;
}

void VivVipDevice::destroy_buffer(VivVipBuffer& buffer) {
  if (!buffer.memory.valid()) return;
  const bool current = started() && buffer.session == session() && buffer.mapped_bytes != 0;
  if (current) {
    // A run that timed out may still have the job on the ring: its memory is the core's until the fence resolves (the GC core's hang
    // check ends it within its limit).
    if (buffer.last_fence != 0) (void)gpu_.wait(buffer.last_fence, kRunLimitUs);
    kernel::ScopedMutex guard(mutex_);
    (void)gpu_.unmap_buffer(buffer.gpu_address, buffer.mapped_bytes);
    if (gpu_.identity().mmu == viv_gc::MmuVersion::V2) (void)addresses_.release(buffer.gpu_address);
    for (uint64_t i = 0; i < owners_.count(); ++i) {
      if (owners_[i].gpu_address == buffer.gpu_address) {
        (void)owners_.remove_at(i);
        break;
      }
    }
  }
  buffer.memory.release();
  buffer.gpu_address = 0;
  buffer.mapped_bytes = 0;
  buffer.session = 0;
  buffer.last_fence = 0;
  buffer.owner = nullptr;
}

const void* VivVipDevice::owner_of(uint32_t gpu_address) const {
  kernel::ScopedMutex guard(mutex_);
  for (const Owner& o : owners_)
    if (gpu_address >= o.gpu_address && gpu_address - o.gpu_address < o.bytes) return o.owner;
  return nullptr;
}

uint64_t VivVipDevice::initialisations() const {
  const viv_gc::VivGcStatistics s = gpu_.statistics();
  return s.recoveries + s.runtime_resumes;
}

bool VivVipDevice::wait_idle(uint32_t mask, uint32_t want, uint64_t deadline_us) {
  for (;;) {
    // A core that is powered down has nothing running (the GC core gates the clocks only when every unit is idle); its registers must
    // not be read then.
    if (!gpu_.powered()) return true;
    if ((registers_->read32(viv_gc::reg::kHiIdleState) & mask) == want) return true;
    if (time_->now_us() >= deadline_us) [[unlikely]] return false;
    time_->delay_us(kIdlePollUs);
  }
}

JobStatus VivVipDevice::submit_and_wait(ArrayView<const uint32_t> stream, uint64_t timeout_us, uint32_t idle_mask, uint32_t idle_value,
                                        VivVipJobReport& report) {
  report = VivVipJobReport();
  const Counters before = counters(gpu_.statistics());
  const uint64_t started_us = time_->now_us();
  const uint64_t limit = timeout_us < kRunLimitUs ? timeout_us : kRunLimitUs;
  const uint64_t deadline = started_us + limit;
  viv_gc::VivGcJob job;
  job.stream = stream;
  job.pipe = viv_gc::Pipe::ThreeD;   // NPU work runs on the 3D pipe (17.3)
  uint64_t fence = 0;
  report.submit = gpu_.submit(job, &fence);
  if (report.submit != viv_gc::SubmitStatus::Done) [[unlikely]] {
    report.status = report.submit == viv_gc::SubmitStatus::Suspended ? JobStatus::Suspended
                    : report.submit == viv_gc::SubmitStatus::Stopped ? JobStatus::NotStarted
                                                                     : JobStatus::SubmitFailed;
    return report.status;
  }
  report.fence = fence;
  count(&VivVipDeviceStatistics::runs);
  const uint64_t now = time_->now_us();
  const driver::FenceStatus waited = gpu_.wait(fence, deadline > now ? deadline - now : 0);
  const Counters after = counters(gpu_.statistics());
  if (waited == driver::FenceStatus::TimedOut) [[unlikely]] {
    count(&VivVipDeviceStatistics::timeouts);
    return report.status = JobStatus::TimedOut;
  }
  if (waited == driver::FenceStatus::Failed) [[unlikely]] {
    if (after.mmu_faults > before.mmu_faults) {
      report.fault = gpu_.last_mmu_fault();
      for (uint32_t unit = 0; unit < 4; ++unit) {
        if (report.fault.codes[unit] == 0) continue;
        report.fault_owner = owner_of(report.fault.addresses[unit]);
        break;
      }
      count(&VivVipDeviceStatistics::mmu_faults);
      return report.status = JobStatus::MmuFault;
    }
    if (after.hangs > before.hangs) {
      count(&VivVipDeviceStatistics::hangs);
      return report.status = JobStatus::Hang;
    }
    count(&VivVipDeviceStatistics::failures);
    return report.status = JobStatus::Failed;
  }
  // The event came after the flush; the engines may still be writing (3): wait for their idle bits.
  if (!wait_idle(idle_mask, idle_value, deadline)) [[unlikely]] {
    count(&VivVipDeviceStatistics::timeouts);
    return report.status = JobStatus::TimedOut;
  }
  count(&VivVipDeviceStatistics::busy_us, time_->now_us() - started_us);
  if (counters(gpu_.statistics()).axi_errors > before.axi_errors) [[unlikely]] {
    report.axi = gpu_.last_axi_error();
    count(&VivVipDeviceStatistics::axi_errors);
    return report.status = JobStatus::AxiError;
  }
  return report.status = JobStatus::Done;
}

JobStatus VivVipDevice::run(VivVipOperation& operation, VivVipBuffer& buffer, uint64_t timeout_us, VivVipJobReport* report) {
  VivVipJobReport local;
  VivVipJobReport& r = report ? *report : local;
  r = VivVipJobReport();
  ActiveRun active(active_runs_);
  if (!started()) [[unlikely]] return r.status = JobStatus::NotStarted;
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) [[unlikely]] return r.status = JobStatus::Suspended;
  if (!buffer.valid() || buffer.session != session() || !operation.compiled() || buffer.view().size() < operation.layout().total) [[unlikely]]
    return r.status = operation.compiled() ? JobStatus::BadBuffer : JobStatus::NotCompiled;
  flop_reset_if_due();
  uint32_t words[kOperationStreamWords];
  viv_gc::VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
  r.compile = operation.emit(buffer.view(), buffer.gpu_address, options_, writer);
  if (r.compile != CompileError::None) [[unlikely]] return r.status = JobStatus::NotCompiled;
  buffer.memory.clean();
  const JobStatus status = submit_and_wait(writer.written(), timeout_us, kIdleNn | kIdleTp, kIdleNn | kIdleTp, r);
  if (r.fence != 0) buffer.last_fence = r.fence;
  if (status == JobStatus::Done) {
    buffer.memory.invalidate();
    count(&VivVipDeviceStatistics::runs_done);
  }
  return status;
}

JobStatus VivVipDevice::run_stream(ArrayView<const uint32_t> stream, uint64_t timeout_us, VivVipJobReport* report) {
  VivVipJobReport local;
  VivVipJobReport& r = report ? *report : local;
  r = VivVipJobReport();
  ActiveRun active(active_runs_);
  if (!started()) [[unlikely]] return r.status = JobStatus::NotStarted;
  if (__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) [[unlikely]] return r.status = JobStatus::Suspended;
  flop_reset_if_due();
  const JobStatus status = submit_and_wait(stream, timeout_us, kIdleNn | kIdleTp, kIdleNn | kIdleTp, r);
  if (status == JobStatus::Done) count(&VivVipDeviceStatistics::runs_done);
  return status;
}

void VivVipDevice::flop_reset_if_due() {
  if (!__atomic_load_n(&flop_enabled_, __ATOMIC_ACQUIRE)) return;
  // Due after an initialisation the GC core did by itself (recovery, runtime resume), or when the next submission will power it up.
  if (!gpu_.runtime_suspended() && initialisations() == __atomic_load_n(&flop_done_at_, __ATOMIC_ACQUIRE)) return;
  kernel::ScopedMutex guard(flop_mutex_);
  if (!flop_enabled_ || (!gpu_.runtime_suspended() && initialisations() == flop_done_at_)) return;
  (void)flop_reset_locked();
}

bool VivVipDevice::flop_reset() {
  if (!started()) [[unlikely]] return false;
  ActiveRun active(active_runs_);
  kernel::ScopedMutex guard(flop_mutex_);
  if (!flop_enabled_) [[unlikely]] return false;
  return flop_reset_locked();
}

bool VivVipDevice::flop_reset_locked() {
  ByteView buffer = flop_buffer_.view();
  clear_flop_reset_outputs(buffer);
  flop_buffer_.memory.clean();
  // 16.3 item 2: each job, then HI_IDLE_STATE = 0x7FFFFFFF (bit 14 ignored on some chips).
  const uint32_t idle = flop_reset_idle_mask(chip_);
  bool ok = true;
  VivVipJobReport report;
  for (uint32_t job = 0; job < 2 && ok; ++job) {
    uint32_t words[kFlopResetStreamWords];
    viv_gc::VivGcCommandWriter writer{ArrayView<uint32_t>(words)};
    if (job == 0) append_flop_reset_nn(writer, flop_buffer_.gpu_address);
    else append_flop_reset_tp(writer, flop_buffer_.gpu_address);
    ok = writer.ok() && submit_and_wait(writer.written(), kRunLimitUs, idle, idle, report) == JobStatus::Done;
    if (report.fence != 0) flop_buffer_.last_fence = report.fence;
  }
  __atomic_store_n(&flop_done_at_, initialisations(), __ATOMIC_RELEASE);
  if (!ok) [[unlikely]] {
    count(&VivVipDeviceStatistics::flop_reset_failures);
    return false;
  }
  flop_buffer_.memory.invalidate();
  count(&VivVipDeviceStatistics::flop_resets);
  // galcore compares the outputs with its golden data only in its debug build; here a difference is counted for the status.
  if (!flop_reset_outputs_match(buffer)) count(&VivVipDeviceStatistics::flop_reset_mismatches);
  return true;
}

bool VivVipDevice::suspend() {
  if (!started()) return true;
  // 15.2: refused while work is queued; the GC core refuses too while it has jobs in flight or a unit other than FE and MC is busy.
  if (__atomic_load_n(&active_runs_, __ATOMIC_SEQ_CST) != 0) return false;
  if (!gpu_.suspend()) return false;
  __atomic_store_n(&suspended_, true, __ATOMIC_RELEASE);
  status_ = "suspended";
  return true;
}

bool VivVipDevice::resume() {
  if (!started()) return true;
  if (!__atomic_load_n(&suspended_, __ATOMIC_ACQUIRE)) return true;
  if (!gpu_.resume()) [[unlikely]] {
    status_ = gpu_.status();
    return false;
  }
  __atomic_store_n(&suspended_, false, __ATOMIC_RELEASE);
  status_ = "running";
  // The resume initialised the hardware: the flop reset follows at once (16.3 item 3).
  if (__atomic_load_n(&flop_enabled_, __ATOMIC_ACQUIRE)) (void)flop_reset();
  return true;
}

VivVipDeviceStatistics VivVipDevice::statistics() const {
  VivVipDeviceStatistics s;
  const VivVipDeviceStatistics& c = statistics_;
  s.runs = __atomic_load_n(&c.runs, __ATOMIC_RELAXED);
  s.runs_done = __atomic_load_n(&c.runs_done, __ATOMIC_RELAXED);
  s.mmu_faults = __atomic_load_n(&c.mmu_faults, __ATOMIC_RELAXED);
  s.axi_errors = __atomic_load_n(&c.axi_errors, __ATOMIC_RELAXED);
  s.hangs = __atomic_load_n(&c.hangs, __ATOMIC_RELAXED);
  s.timeouts = __atomic_load_n(&c.timeouts, __ATOMIC_RELAXED);
  s.failures = __atomic_load_n(&c.failures, __ATOMIC_RELAXED);
  s.flop_resets = __atomic_load_n(&c.flop_resets, __ATOMIC_RELAXED);
  s.flop_reset_failures = __atomic_load_n(&c.flop_reset_failures, __ATOMIC_RELAXED);
  s.flop_reset_mismatches = __atomic_load_n(&c.flop_reset_mismatches, __ATOMIC_RELAXED);
  s.busy_us = __atomic_load_n(&c.busy_us, __ATOMIC_RELAXED);
  return s;
}

}  // namespace hardware::viv_vip
