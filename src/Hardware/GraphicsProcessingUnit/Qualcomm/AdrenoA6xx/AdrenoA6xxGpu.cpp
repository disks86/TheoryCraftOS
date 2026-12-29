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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_a6xx {

namespace {

using adreno_cs::Generation;

constexpr uint32_t kSlots = adreno_cs::kMaxInflightPerRing;
// The CP_WHERE_AM_I packet that submit_to_ring() may append after a stream (header and two address dwords), reserved with the stream.
constexpr uint32_t kWhereAmIDwords = 3;

// The read-pointer reader and the doorbell of the current policy, built where they are used (they hold references only).
struct CpAccess {
  adreno_cs::MmioRptrReader mmio;
  adreno_cs::ShadowRptrReader shadow;
  adreno_cs::WptrDoorbell doorbell;
  AdrenoA6xxIdle idle;
  bool use_shadow;
  CpAccess(const AdrenoA6xxGpuConfig& c, adreno_cs::Memptrs& memptrs, const adreno_cs::RptrPolicy& policy, bool gmu)
      : mmio(c.map->gpu(), reg::gpu::kCpRbRptr),
        shadow(memptrs),
        doorbell(c.map->gpu(), Generation::A6xx, *c.time, gmu ? c.gmu_space : nullptr,
                 gmu ? c.map->gmu_byte(adreno_gmu::reg::gmu::kGmuAhbFenceStatus) : 0),
        idle(*c.map, gmu),
        use_shadow(policy.source != adreno_cs::RptrSource::Mmio) {}
  adreno_cs::IRptrReader& rptr() { return use_shadow ? static_cast<adreno_cs::IRptrReader&>(shadow) : static_cast<adreno_cs::IRptrReader&>(mmio); }
};

}  // namespace

const char* gpu_status_name(GpuStatus status) {
  switch (status) {
    case GpuStatus::Ok: return "ok";
    case GpuStatus::BadConfig: return "bad configuration";
    case GpuStatus::BadArgument: return "bad argument";
    case GpuStatus::OutOfMemory: return "out of memory";
    case GpuStatus::PowerUp: return "power-up failed";
    case GpuStatus::HwInit: return "hardware init failed";
    case GpuStatus::NotRunning: return "not running";
    case GpuStatus::QueueFull: return "queue full";
    case GpuStatus::RingFull: return "ring full";
    case GpuStatus::Busy: return "busy";
    case GpuStatus::Lost: return "device lost";
  }
  return "unknown";
}

// 15.6 through run_recovery: what belongs to this driver.
class AdrenoA6xxGpu::Recovery final : public IAdrenoA6xxRecoveryHost {
 public:
  explicit Recovery(AdrenoA6xxGpu& gpu) : gpu_(gpu) {}
  void count_fault(bool found, uint64_t cookie) override {
    ++gpu_.faults_;
    blamed_found_ = found;
    blamed_ = cookie;
  }
  // Step 1: capture the state (6.4-6.6, through the crash dumper when its buffer could be had), then halt the microcode while GX is on.
  void capture() override {
    AdrenoA6xxGpu& g = gpu_;
    if (g.config_.capture_on_fault) {
      // The dumper's buffer comes from GPU memory: allocated at the first fault, not at start (most devices never fault). Without it the
      // capture reads directly (6.4).
      if (!g.dumper_.allocated()) (void)g.dumper_.allocate(*g.config_.memory);
      CaptureInput in;
      in.map = g.config_.map;
      in.chip = g.config_.chip;
      in.power = host_power(g.config_.chip, g.config_.power);
      in.time = g.config_.time;
      in.dumper = g.dumper_.allocated() ? &g.dumper_ : nullptr;
      in.cx_dbgc = g.config_.cx_dbgc;
      in.gpu_initialized = __atomic_load_n(&g.powered_, __ATOMIC_ACQUIRE);
      in.after_hang = true;
      g.last_capture_ = capture_state(in, g.snapshot_);
    }
    if (adreno_gmu::gx_is_on(*g.config_.map, *g.config_.chip.gmu, host_power(g.config_.chip, g.config_.power))) {
      (void)adreno_cs::halt_cp(g.config_.map->gpu(), Generation::A6xx);
    }
  }
  bool reinitialize() override {
    AdrenoA6xxGpu& g = gpu_;
    adreno_gmu::AdrenoGmuRegisterMap& map = *g.config_.map;
    const adreno_gmu::PowerControl power = host_power(g.config_.chip, g.config_.power);
    __atomic_store_n(&g.powered_, false, __ATOMIC_RELEASE);
    // recover() wrote the hung submit's sequence number to memptrs.fence (15.3 step 4): make it reach memory before the init reads it back.
    g.ring_memory_.memptrs().clean();
    // Step 2: GMU-wrapper and RGMU parts halt the bus (a timeout is reported and the power cycle goes on, 15.5), then pulse the software reset,
    // which the A610 skips (16). GMU parts halt the bus inside the GMU's own power-down (force_off).
    if (power == adreno_gmu::PowerControl::Wrapper || power == adreno_gmu::PowerControl::Rgmu) {
      (void)adreno_gmu::halt_bus(map, *g.config_.chip.gmu, power, *g.config_.time, true);
      if (!skips_software_reset(*g.config_.chip.entry)) {
        (void)adreno_gmu::software_reset(map, *g.config_.chip.gmu, *g.config_.time, true);
        (void)adreno_gmu::software_reset(map, *g.config_.chip.gmu, *g.config_.time, false);
      }
    }
    // Step 3. The counters go with the power: the sample sequence starts again after the reprogramming.
    g.perfcntrs_.power_lost_locked();
    g.config_.power_ops->force_off();
    // Steps 4-5.
    return g.power_up_and_init_locked() == GpuStatus::Ok;
  }
  void retired(uint64_t cookie, uint32_t seqno) override {
    const bool failed = blamed_found_ && cookie == blamed_;
    gpu_.release_slot_locked(seqno % kSlots);
    gpu_.timeline_.signal(cookie, failed);
  }
  void resubmit(uint64_t, uint32_t seqno) override {
    const uint32_t slot = seqno % kSlots;
    if (gpu_.emit_locked(slot, gpu_.cmds_[slot].view()) != GpuStatus::Ok) [[unlikely]] resubmit_failed_ = true;
  }
  bool resubmit_failed() const { return resubmit_failed_; }

 private:
  AdrenoA6xxGpu& gpu_;
  bool blamed_found_ = false;
  uint64_t blamed_ = 0;
  bool resubmit_failed_ = false;
};

AdrenoA6xxGpu::AdrenoA6xxGpu(const AdrenoA6xxGpuConfig& config)
    : config_(config),
      cmds_{List<adreno_cs::SubmitCmd>(*config.allocator), List<adreno_cs::SubmitCmd>(*config.allocator),
            List<adreno_cs::SubmitCmd>(*config.allocator), List<adreno_cs::SubmitCmd>(*config.allocator),
            List<adreno_cs::SubmitCmd>(*config.allocator), List<adreno_cs::SubmitCmd>(*config.allocator),
            List<adreno_cs::SubmitCmd>(*config.allocator), List<adreno_cs::SubmitCmd>(*config.allocator)},
      snapshot_(*config.allocator),
      perfcntrs_(*config.allocator, *this) {
  static_assert(kSlots == 8, "one command list per in-flight slot");
}

// --------------------------------------------------------------------------------------------------------------------------- life cycle

GpuStatus AdrenoA6xxGpu::power_up_and_init_locked() {
  if (!config_.power_ops->power_up()) [[unlikely]] return GpuStatus::PowerUp;
  CpAccess cp(config_, ring_memory_.memptrs(), policy_, gmu_part());
  HwInitInputs in;
  in.map = config_.map;
  in.chip = config_.chip;
  in.power = config_.power;
  in.oob = config_.oob;
  in.boot_slumber_held = config_.power_ops->boot_slumber_held();
  in.ubwc = config_.ubwc;
  in.ring = &ring_memory_.ring();
  in.memptrs = &ring_memory_.memptrs();
  in.sqe_address = config_.sqe->sqe_address();
  in.firmware_where_am_i = config_.sqe->supports_where_am_i();
  in.last_fence_issued = schedule_.last_issued(kRing);
  ring_memory_.memptrs().invalidate();
  in.last_fence_completed = ring_memory_.memptrs().fence();
  in.zap = config_.zap;
  in.secure = config_.secure;
  in.doorbell = &cp.doorbell;
  in.rptr = &cp.rptr();
  in.idle = &cp.idle;
  in.allocator = config_.allocator;
  in.time = config_.time;
  last_init_ = hw_init(in);
  if (!last_init_.ok()) [[unlikely]] {
    config_.power_ops->power_down();
    return GpuStatus::HwInit;
  }
  config_.power_ops->gpu_initialized();
  hang_check_.reset();
  next_hang_check_us_ = config_.time->now_us() + hang_check_.period_ms() * 1000ull;
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  // The selects were lost with the power: a performance-counter stream programs them again (17.6).
  emit_perf_selects_locked();
  return GpuStatus::Ok;
}

GpuStatus AdrenoA6xxGpu::start() {
  const AdrenoA6xxGpuConfig& c = config_;
  const bool complete = c.map && c.chip.entry && c.chip.gmu && c.ubwc && c.memory && c.sqe && c.sqe->loaded() && c.power_ops && c.allocator && c.time &&
                        (!gmu_part() || (c.oob && c.gmu_space));
  if (!complete) [[unlikely]] return GpuStatus::BadConfig;
  kernel::ScopedMutex guard(mutex_);
  if (started_) return lost_ ? GpuStatus::Lost : GpuStatus::Ok;
  if (!hang_check_.init(*c.allocator)) [[unlikely]] return GpuStatus::OutOfMemory;
  policy_ = rptr_policy(*c.chip.entry, c.sqe->supports_where_am_i());
  const MemoryStatus memory = ring_memory_.allocate(*c.memory, policy_);
  if (memory != MemoryStatus::Ok) [[unlikely]] return memory == MemoryStatus::OutOfMemory ? GpuStatus::OutOfMemory : GpuStatus::BadConfig;
  // Sequence numbers go on across a stop and a start: the fresh memptrs start at the last one issued (hw_init's step 4 programs both).
  ring_memory_.memptrs().set_fence(schedule_.last_issued(kRing));
  ring_memory_.memptrs().clean();
  const GpuStatus status = power_up_and_init_locked();
  if (status != GpuStatus::Ok) [[unlikely]] {
    ring_memory_.release();
    return status;
  }
  work_threaded_ = work_.start("adreno-a6xx", &AdrenoA6xxGpu::work_routine, this);
  started_ = true;
  lost_ = false;
  suspended_ = false;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return GpuStatus::Ok;
}

void AdrenoA6xxGpu::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return;
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  }
  // The deferred work may be inside service(), which takes the lock: stop it without holding it.
  work_.stop();
  kernel::ScopedMutex guard(mutex_);
  if (__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) {
    CpAccess cp(config_, ring_memory_.memptrs(), policy_, gmu_part());
    (void)adreno_cs::wait_idle(cp.rptr(), ring_memory_.ring().committed(), cp.idle, *config_.time);
    retire_locked();
    __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
    perfcntrs_.power_lost_locked();
    config_.power_ops->power_down();
  }
  fail_inflight_locked();
  ring_memory_.release();
  if (dumper_.allocated()) dumper_.release(*config_.memory);
  started_ = false;
  suspended_ = false;
}

GpuStatus AdrenoA6xxGpu::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) [[unlikely]] return lost_ ? GpuStatus::Lost : GpuStatus::NotRunning;
  if (suspended_) return GpuStatus::Ok;
  // 10.5: the ring drained and the GPU idle; what completed is retired before the state goes.
  CpAccess cp(config_, ring_memory_.memptrs(), policy_, gmu_part());
  if (adreno_cs::wait_idle(cp.rptr(), ring_memory_.ring().committed(), cp.idle, *config_.time) != adreno_cs::IdleStatus::Idle) [[unlikely]]
    return GpuStatus::Busy;
  retire_locked();
  if (schedule_.inflight(kRing) != 0) [[unlikely]] return GpuStatus::Busy;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  perfcntrs_.power_lost_locked();
  config_.power_ops->power_down();
  // 15.1, 15.2 suspend step 5. With one ring there are no preemption records to reset (10.7: suspend zeroes them only when they exist).
  ring_memory_.zero_shadow();
  ++suspends_;
  suspended_ = true;
  return GpuStatus::Ok;
}

GpuStatus AdrenoA6xxGpu::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_) [[unlikely]] return lost_ ? GpuStatus::Lost : GpuStatus::NotRunning;
  if (!suspended_) return GpuStatus::Ok;
  const GpuStatus status = power_up_and_init_locked();
  if (status != GpuStatus::Ok) [[unlikely]] return status;
  suspended_ = false;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return GpuStatus::Ok;
}

// --------------------------------------------------------------------------------------------------------------------------- submission

bool AdrenoA6xxGpu::build_stream_locked(uint32_t slot, ArrayView<const adreno_cs::SubmitCmd> cmds, List<uint32_t>& stream, bool* where_am_i) {
  const Inflight& job = inflight_[slot];
  adreno_cs::StreamWriter writer(Generation::A6xx, stream);
  adreno_cs::PageTableSwitch table;
  table.generation = Generation::A6xx;
  table.has_apriv = has_quirk(*config_.chip.entry, kQuirkHwApriv);
  table.ttbr0 = job.ttbr0;
  table.asid = job.asid;
  table.context_seqno = job.context_id;
  table.submit_seqno = job.seqno;
  table.memptrs = &ring_memory_.memptrs();
  // 10.4 steps 1, 2 and 6 are left out under SYSPROF and while a performance-counter stream is open (one process must not reset the counters
  // that the stream samples across all of them).
  table.sysprof = job.sysprof || perfcntrs_.keep_counters();
  table.form = adreno_cs::TableUpdateForm::Linux4;
  table.perfctr_sram_init_cmd = reg::gpu::kRbbmPerfctrSramInitCmd;
  table.perfctr_sram_init_status = reg::gpu::kRbbmPerfctrSramInitStatus;
  adreno_cs::SubmitParams params;
  params.generation = Generation::A6xx;
  params.has_apriv = table.has_apriv;
  params.firmware_where_am_i = config_.sqe->supports_where_am_i();
  params.ring_count = 1;
  params.memptrs = &ring_memory_.memptrs();
  params.rptr_shadow = policy_.source == adreno_cs::RptrSource::WhereAmI ? ring_memory_.rptr_shadow_address() : 0;
  params.seqno = job.seqno;
  params.same_context = schedule_.switch_context(kRing, job.context_id);
  params.pagetable = job.has_pagetable ? &table : nullptr;
  params.cmds = cmds;
  params.perfctr_cp0 = reg::gpu::kRbbmPerfctrCp;
  const adreno_cs::SubmitEmitted emitted = adreno_cs::emit_submit(writer, params);
  *where_am_i = emitted.where_am_i_on_flush;
  return writer.ok();
}

GpuStatus AdrenoA6xxGpu::emit_locked(uint32_t slot, ArrayView<const adreno_cs::SubmitCmd> cmds) {
  List<uint32_t> stream(*config_.allocator);
  bool where_am_i = false;
  if (!build_stream_locked(slot, cmds, stream, &where_am_i)) [[unlikely]] {
    // The context was recorded as the ring's last one before the stream existed: forget it so the next submit switches again.
    schedule_.forget_contexts();
    return GpuStatus::OutOfMemory;
  }
  CpAccess cp(config_, ring_memory_.memptrs(), policy_, gmu_part());
  adreno_cs::Ring& ring = ring_memory_.ring();
  const uint64_t dwords = stream.count() + (where_am_i ? kWhereAmIDwords : 0);
  if (dwords >= ring.size_dwords()) [[unlikely]] {
    schedule_.forget_contexts();
    return GpuStatus::BadArgument;
  }
  if (ring.reserve(static_cast<uint32_t>(dwords), cp.rptr(), *config_.time) != adreno_cs::RingStatus::Ok) [[unlikely]] {
    schedule_.forget_contexts();
    return GpuStatus::RingFull;
  }
  const adreno_cs::BringUpError written = adreno_cs::submit_to_ring(ring, ring_memory_.memptrs(), Generation::A6xx, policy_, *config_.allocator,
                                                                    stream.view(), cp.doorbell, cp.rptr(), *config_.time, where_am_i);
  if (written == adreno_cs::BringUpError::Doorbell) [[unlikely]] {
    // 6.2: the fenced WPTR write was lost for 2 ms. The packets are in the ring; KGSL treats this as a GMU fault: recover (which writes them again).
    recovery_requested_ = true;
    return GpuStatus::Ok;
  }
  if (written != adreno_cs::BringUpError::None) [[unlikely]] {
    schedule_.forget_contexts();
    return written == adreno_cs::BringUpError::OutOfMemory ? GpuStatus::OutOfMemory : GpuStatus::RingFull;
  }
  return GpuStatus::Ok;
}

GpuStatus AdrenoA6xxGpu::submit(const AdrenoA6xxSubmission& job, uint64_t* fence) {
  *fence = 0;
  if (job.cmds.empty() || job.context_id == 0) [[unlikely]] return GpuStatus::BadArgument;
  for (const adreno_cs::SubmitCmd& cmd : job.cmds) {
    if (cmd.dwords == 0 || cmd.dwords > adreno_cs::kMaxIbDwords || (cmd.address & 3) != 0) [[unlikely]] return GpuStatus::BadArgument;
  }
  const uint64_t deadline = config_.time->now_us() + kQueueWaitUs;
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (lost_) [[unlikely]] return GpuStatus::Lost;
      if (!running()) [[unlikely]] return GpuStatus::NotRunning;
      if (recovery_requested_) [[unlikely]] recover_locked();
      if (lost_) [[unlikely]] return GpuStatus::Lost;
      if (schedule_.inflight(kRing) < kSlots) {
        const uint32_t seqno = schedule_.last_issued(kRing) + 1;
        const uint32_t slot = seqno % kSlots;
        // The slot of the submit 8 sequence numbers back is free once the schedule has room.
        List<adreno_cs::SubmitCmd>& cmds = cmds_[slot];
        cmds.clear();
        if (!cmds.append(job.cmds)) [[unlikely]] return GpuStatus::OutOfMemory;
        Inflight& record = inflight_[slot];
        record.used = true;
        record.fence = timeline_.last_created() + 1;
        record.seqno = seqno;
        record.context_id = job.context_id;
        record.has_pagetable = job.has_pagetable;
        record.sysprof = job.sysprof;
        record.ttbr0 = job.ttbr0;
        record.asid = job.asid;
        const GpuStatus emitted = emit_locked(slot, cmds.view());
        if (emitted != GpuStatus::Ok) [[unlikely]] {
          release_slot_locked(slot);
          return emitted;
        }
        uint32_t admitted = 0;
        if (schedule_.admit(kRing, record.fence, &admitted) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok || admitted != seqno) [[unlikely]] {
          // Cannot happen under the lock (room was checked, numbers are issued here only); give the device up rather than lose a fence.
          lost_ = true;
          return GpuStatus::Lost;
        }
        *fence = timeline_.create();
        return GpuStatus::Ok;
      }
    }
    // 8 in flight: wait for the oldest to retire.
    poll();
    if (config_.time->now_us() >= deadline) [[unlikely]] return GpuStatus::QueueFull;
    config_.time->delay_us(kPollIntervalUs);
  }
}

driver::FenceStatus AdrenoA6xxGpu::wait(uint64_t fence, uint64_t timeout_us) {
  const uint64_t start = config_.time->now_us();
  for (;;) {
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    poll();
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    if (config_.time->now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    config_.time->delay_us(kPollIntervalUs);
  }
}

// --------------------------------------------------------------------------------------------------------------------------- interrupts

bool AdrenoA6xxGpu::interrupt_routine(void* context) {
  AdrenoA6xxGpu& gpu = *static_cast<AdrenoA6xxGpu*>(context);
  if (!__atomic_load_n(&gpu.powered_, __ATOMIC_ACQUIRE)) return false;
  uint32_t status = 0;
  if (!fast_interrupt(*gpu.config_.map, gpu.gmu_part(), &status)) return false;
  __atomic_fetch_or(&gpu.pending_, status, __ATOMIC_ACQ_REL);
  gpu.work_.signal();
  return true;
}

void AdrenoA6xxGpu::power_fault_routine(void* context) { static_cast<AdrenoA6xxGpu*>(context)->work_.signal(); }

void AdrenoA6xxGpu::work_routine(void* context) { static_cast<AdrenoA6xxGpu*>(context)->service(); }

void AdrenoA6xxGpu::poll() {
  if (!irq_attached_) (void)interrupt_routine(this);
  if (!work_threaded_) (void)work_.pump();
  // The software hang check runs here too, so that it happens without a timer (status file).
  if (!running()) return;
  kernel::ScopedMutex guard(mutex_);
  if (!running()) return;
  // A fault of the power side (the RGMU's firmware error) found by polling: without its interrupt lines nothing else would see it.
  if (__atomic_load_n(&powered_, __ATOMIC_ACQUIRE) && config_.power_ops->poll_fault()) [[unlikely]] {
    ++power_faults_;
    recover_locked();
    return;
  }
  if (config_.time->now_us() < next_hang_check_us_ && !recovery_requested_) return;
  if (recovery_requested_) {
    recover_locked();
    return;
  }
  hang_check_locked();
}

void AdrenoA6xxGpu::service() {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t status = __atomic_exchange_n(&pending_, 0u, __ATOMIC_ACQ_REL);
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return;
  // 15.2: an RGMU firmware error is handled as a GMU fault, by the recovery of 15.6 (which also clears whatever the GPU status held).
  if (running() && config_.power_ops->poll_fault()) [[unlikely]] {
    ++power_faults_;
    recover_locked();
    return;
  }
  if (status == 0) return;
  const bool more = __atomic_load_n(&pending_, __ATOMIC_ACQUIRE) != 0;
  last_interrupt_ = process_interrupt(*config_.map, gmu_part(), status, !more);
  if (last_interrupt_.reported != 0 || last_interrupt_.cp_error) ++error_interrupts_;
  // 14.2 step 6. CP_SW (step 7) needs preemption, which runs with more than one ring only (10.7): with one ring it never fires and is ignored.
  if (last_interrupt_.retire) retire_locked();
  // 10.3: RBBM_HANG_DETECT (not caused by an SMMU stall) starts recovery. A CP_HW_ERROR is decoded and reported only (14.2 step 5): a CP that
  // it stopped makes no progress, which the hang detector and the software hang check then catch.
  if (last_interrupt_.hang) recover_locked();
}

// --------------------------------------------------------------------------------------------------------------------------- completion

void AdrenoA6xxGpu::release_slot_locked(uint32_t slot) {
  inflight_[slot] = Inflight{};
  cmds_[slot].clear();
}

void AdrenoA6xxGpu::retire_locked() {
  adreno_cs::Memptrs& memptrs = ring_memory_.memptrs();
  memptrs.invalidate();
  (void)schedule_.retire(kRing, memptrs.fence(), [&](uint64_t cookie, uint32_t seqno) {
    release_slot_locked(seqno % kSlots);
    timeline_.signal(cookie);
  });
}

void AdrenoA6xxGpu::hang_check_locked() {
  next_hang_check_us_ = config_.time->now_us() + hang_check_.period_ms() * 1000ull;
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return;
  retire_locked();
  ring_memory_.memptrs().invalidate();
  const uint32_t completed = ring_memory_.memptrs().fence();
  const uint32_t issued = schedule_.last_issued(kRing);
  if (schedule_.inflight(kRing) == 0) {
    hang_check_.reset();
    return;
  }
  if (hang_check_.check(config_.map->gpu(), completed, issued) == AdrenoA6xxHangMonitor::Verdict::Hung) recover_locked();
}

void AdrenoA6xxGpu::fail_inflight_locked() {
  // Oldest first, so that every fence ends failed (signalling a later one first would mark the earlier ones done).
  uint64_t fences[kSlots];
  uint32_t count = 0;
  (void)schedule_.for_each_inflight(kRing, [&](uint64_t cookie, uint32_t) { fences[count++] = cookie; });
  for (uint32_t i = 0; i < count; ++i) timeline_.signal(fences[i], true);
  for (uint32_t slot = 0; slot < kSlots; ++slot) release_slot_locked(slot);
  // Take them off the schedule: everything up to the last sequence number issued counts as done there.
  (void)schedule_.retire(kRing, schedule_.last_issued(kRing), [](uint64_t, uint32_t) {});
}

void AdrenoA6xxGpu::recover_locked() {
  recovery_requested_ = false;
  ++recoveries_;
  Recovery host(*this);
  last_recovery_ = run_recovery(schedule_, ring_memory_.memptrs(), host);
  if (!last_recovery_.reinitialized || host.resubmit_failed()) [[unlikely]] {
    // The GPU did not come back (or the ring refused the re-submitted jobs): give the device up, fail every waiter, leave the power off.
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
    if (__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) {
      __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
      config_.power_ops->power_down();
    }
    fail_inflight_locked();
    lost_ = true;
  }
}

// --------------------------------------------------------------------------------------------------------------------------- counters

void AdrenoA6xxGpu::emit_perf_selects_locked() {
  List<uint32_t> stream(*config_.allocator);
  if (!perfcntrs_.emit_selects_locked(stream, ring_memory_.perfcntr_fence_address())) return;
  // Kernel packets between submits: no fence of their own. Parts that track the read pointer with CP_WHERE_AM_I get one after them, as a submit.
  const bool where_am_i = policy_.source == adreno_cs::RptrSource::WhereAmI;
  CpAccess cp(config_, ring_memory_.memptrs(), policy_, gmu_part());
  adreno_cs::Ring& ring = ring_memory_.ring();
  const uint64_t dwords = stream.count() + (where_am_i ? kWhereAmIDwords : 0);
  // A failure leaves the select fence unmatched: the stream takes no samples until the next power-up programs it again (status file).
  if (dwords >= ring.size_dwords()) [[unlikely]] return;
  if (ring.reserve(static_cast<uint32_t>(dwords), cp.rptr(), *config_.time) != adreno_cs::RingStatus::Ok) [[unlikely]] return;
  const adreno_cs::BringUpError written = adreno_cs::submit_to_ring(ring, ring_memory_.memptrs(), Generation::A6xx, policy_, *config_.allocator,
                                                                    stream.view(), cp.doorbell, cp.rptr(), *config_.time, where_am_i);
  // 6.2: a lost fenced WPTR write is a GMU fault (the recovery's power-up writes the selects again).
  if (written == adreno_cs::BringUpError::Doorbell) [[unlikely]] recovery_requested_ = true;
}

void AdrenoA6xxGpu::perf_reprogram() {
  kernel::ScopedMutex guard(mutex_);
  if (!running() || !__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return;
  emit_perf_selects_locked();
}

void AdrenoA6xxGpu::perf_sample() {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return;
  // 17.6: the timestamp is the always-on counter MSM_PARAM_TIMESTAMP reads (10.6).
  const uint64_t timestamp = adreno_gmu::read_timestamp(*config_.map, host_power(config_.chip, config_.power));
  perfcntrs_.sample_locked(config_.map->gpu(), timestamp, ring_memory_.perfcntr_fence());
}

bool AdrenoA6xxGpu::read_always_on(uint64_t* value) {
  kernel::ScopedMutex guard(mutex_);
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) [[unlikely]] return false;
  // 10.6: the GMU always-on counter (read high, low, high); parts without a GMU read CP_ALWAYS_ON_COUNTER.
  *value = adreno_gmu::read_timestamp(*config_.map, host_power(config_.chip, config_.power));
  return true;
}

}  // namespace hardware::adreno_a6xx
