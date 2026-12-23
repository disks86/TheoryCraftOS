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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::Generation;
using reg::byte;

namespace {

// 5.5, the ranges before the context registers.
constexpr DumpRange kDumpHead[] = {
    {0x0000, 0x0002}, {0x0010, 0x0012}, {0x0018, 0x0018}, {0x0020, 0x0027}, {0x0029, 0x002b}, {0x002e, 0x0033}, {0x0040, 0x0042},
    {0x0050, 0x005c}, {0x0060, 0x006c}, {0x0080, 0x0082}, {0x0084, 0x0088}, {0x0090, 0x00e5}, {0x00ea, 0x00ed}, {0x0100, 0x0100},
    {0x0110, 0x0123}, {0x01c0, 0x01c1}, {0x01c3, 0x01c5}, {0x01c7, 0x01c7}, {0x01d5, 0x01d9}, {0x01dc, 0x01dd}, {0x01ea, 0x01ea},
    {0x01ee, 0x01f1}, {0x01f5, 0x01f5}, {0x01fc, 0x01ff}, {0x0440, 0x0440}, {0x0443, 0x0443}, {0x0445, 0x0445}, {0x044d, 0x044f},
    {0x0452, 0x0452}, {0x0454, 0x046f}, {0x047c, 0x047c}, {0x047f, 0x047f}, {0x0578, 0x057f}, {0x0600, 0x0602}, {0x0605, 0x0607},
    {0x060a, 0x060e}, {0x0612, 0x0614}, {0x0c01, 0x0c02}, {0x0c06, 0x0c1d}, {0x0c3d, 0x0c3f}, {0x0c48, 0x0c4b}, {0x0c80, 0x0c80},
    {0x0c88, 0x0c8b}, {0x0ca0, 0x0cb7}, {0x0cc0, 0x0cc1}, {0x0cc6, 0x0cc7}, {0x0ce4, 0x0ce5}, {0x0e00, 0x0e05}, {0x0e0c, 0x0e0c},
    {0x0e22, 0x0e23}, {0x0e41, 0x0e45}, {0x0e64, 0x0e65}, {0x0e80, 0x0e82}, {0x0e84, 0x0e89}, {0x0ea0, 0x0ea1}, {0x0ea4, 0x0ea7},
    {0x0ec4, 0x0ecb}, {0x0ee0, 0x0ee0}, {0x0f00, 0x0f01}, {0x0f03, 0x0f09},
};
// The context ranges, read once as listed and once with 0x400 added.
constexpr DumpRange kDumpContext[] = {
    {0x2040, 0x2040}, {0x2044, 0x2044}, {0x2048, 0x204d}, {0x2068, 0x2069}, {0x206c, 0x206d}, {0x2070, 0x2070}, {0x2072, 0x2072},
    {0x2074, 0x2075}, {0x2079, 0x207a}, {0x20c0, 0x20d3}, {0x20e4, 0x20ef}, {0x2100, 0x2109}, {0x210c, 0x210c}, {0x210e, 0x210e},
    {0x2110, 0x2111}, {0x2114, 0x2115}, {0x21e4, 0x21e4}, {0x21ea, 0x21ea}, {0x21ec, 0x21ed}, {0x21f0, 0x21f0}, {0x2200, 0x2212},
    {0x2214, 0x2217}, {0x221a, 0x221a}, {0x2240, 0x227e}, {0x2280, 0x228b}, {0x22c0, 0x22c0}, {0x22c4, 0x22ce}, {0x22d0, 0x22d8},
    {0x22df, 0x22e6}, {0x22e8, 0x22e9}, {0x22ec, 0x22ec}, {0x22f0, 0x22f7}, {0x22ff, 0x22ff}, {0x2340, 0x2343},
};
constexpr DumpRange kDumpVbif[] = {{0x300c, 0x300e}, {0x301c, 0x301d}, {0x302a, 0x302a}, {0x302c, 0x302d},
                                   {0x3030, 0x3031}, {0x3034, 0x3036}, {0x303c, 0x303c}, {0x305e, 0x305f}};
constexpr uint32_t kHead = sizeof(kDumpHead) / sizeof(kDumpHead[0]);
constexpr uint32_t kContext = sizeof(kDumpContext) / sizeof(kDumpContext[0]);
constexpr uint32_t kVbif = sizeof(kDumpVbif) / sizeof(kDumpVbif[0]);
constexpr uint32_t kDumpRangeCount = kHead + 2 * kContext + kVbif;

struct DumpTable {
  DumpRange ranges[kDumpRangeCount];
};
constexpr DumpTable build_dump_table() {
  DumpTable table{};
  uint32_t at = 0;
  for (const DumpRange& r : kDumpHead) table.ranges[at++] = r;
  for (const DumpRange& r : kDumpContext) table.ranges[at++] = r;
  for (const DumpRange& r : kDumpContext) table.ranges[at++] = DumpRange{static_cast<uint16_t>(r.first + 0x400), static_cast<uint16_t>(r.last + 0x400)};
  for (const DumpRange& r : kDumpVbif) table.ranges[at++] = r;
  return table;
}
constexpr DumpTable kDumpTable = build_dump_table();
static_assert(kDumpTable.ranges[kHead + kContext].first == 0x2440 && kDumpTable.ranges[kHead + 2 * kContext - 1].last == 0x2743);

constexpr uint32_t count_dump_registers() {
  uint32_t n = 0;
  for (const DumpRange& r : kDumpTable.ranges) n += r.last - r.first + 1u;
  return n;
}

// Sorts the points slowest first (at most 16: insertion sort).
void sort_points(OperatingPoints& points) {
  for (uint32_t i = 1; i < points.count; ++i) {
    const OperatingPoint p = points.points[i];
    uint32_t j = i;
    while (j > 0 && points.points[j - 1].hertz > p.hertz) {
      points.points[j] = points.points[j - 1];
      --j;
    }
    points.points[j] = p;
  }
}

}  // namespace

ArrayView<const DumpRange> dump_ranges() { return ArrayView<const DumpRange>(kDumpTable.ranges, kDumpRangeCount); }
uint32_t dump_register_count() { return count_dump_registers(); }

// --- recovery (15.4) ---
class AdrenoA3xxGpu::Recovery final : public IAdrenoA3xxRecoveryHost {
 public:
  explicit Recovery(AdrenoA3xxGpu& gpu) : gpu_(gpu) {}
  void count_fault(bool found, uint64_t cookie) override {
    ++gpu_.faults_;
    gpu_.blamed_ = found ? cookie : 0;
    gpu_.hang_.blamed_fence = gpu_.blamed_;
  }
  void capture() override { gpu_.capture_locked(gpu_.hang_); }
  bool reinitialize() override { return gpu_.reinitialize_locked(); }
  void retired(uint64_t cookie, uint32_t) override {
    if (Job* job = gpu_.find_job(cookie)) *job = Job();
    gpu_.fences_.signal(cookie, cookie == gpu_.blamed_);
  }
  void resubmit(uint64_t cookie, uint32_t) override {
    Job* job = gpu_.find_job(cookie);
    if (!job) [[unlikely]] return;
    // (The ring is empty after the reset, so this fails only on allocation; the job is then left to the next hang check.)
    (void)gpu_.emit_job_locked(*job, false, false);
  }

 private:
  AdrenoA3xxGpu& gpu_;
};

AdrenoA3xxGpu::Job* AdrenoA3xxGpu::find_job(uint64_t fence) {
  for (Job& job : jobs_)
    if (job.fence == fence && fence != 0) return &job;
  return nullptr;
}

AdrenoA3xxGpu::StartError AdrenoA3xxGpu::start(const GpuConfig& config) {
  if (running_) return StartError::None;
  if (!config.registers || !config.allocator || !config.time || !config.power || !config.firmware || !config.firmware->loaded() || !config.chip.valid() ||
      config.points.count == 0) [[unlikely]]
    return StartError::BadConfig;
  config_ = config;
  registers_ = config.registers;
  allocator_ = config.allocator;
  time_ = config.time;
  points_ = config.points;
  sort_points(points_);
  point_ = points_.count - 1;   // 7 step 1: the highest point
  init_error_ = InitError::None;
  for (Job& job : jobs_) job = Job();
  hang_ = HangReport();

  // 10.1: the ring below 4 GiB (CP_RB_BASE is 32 bits), the memptrs block beside it.
  crash_dump_ = UniquePointer<List<uint32_t>>::make(*allocator_, *allocator_);
  if (!crash_dump_ || !hang_check_.init(*allocator_) || !ring_memory_.allocate(*allocator_, kRingBytes, 4096, driver::DmaZone::Below4G) ||
      !memptrs_memory_.allocate(*allocator_, adreno_cs::kMemptrsBytes, 4096, driver::DmaZone::Below4G) ||
      !ring_.attach(ring_memory_.view(), ring_memory_.bus()) ||
      !memptrs_.attach(memptrs_memory_.view().first(adreno_cs::kMemptrsBytes), memptrs_memory_.bus())) [[unlikely]] {
    ring_memory_.release();
    memptrs_memory_.release();
    crash_dump_ = UniquePointer<List<uint32_t>>();
    hang_check_.release();
    return StartError::OutOfMemory;
  }
  {
    kernel::ScopedMutex guard(lock_);
    if (!power_up_locked()) [[unlikely]] {
      const bool power = init_error_ == InitError::None;
      ring_memory_.release();
      memptrs_memory_.release();
      crash_dump_ = UniquePointer<List<uint32_t>>();
      hang_check_.release();
      return power ? StartError::Power : init_error_ == InitError::OutOfMemory ? StartError::OutOfMemory : StartError::Init;
    }
  }
  (void)deferred_.start("adreno-a3xx", &on_deferred, this);
  irq_attached_ = config.has_interrupt && config.interrupts &&
                  config.interrupts->attach(config.interrupt, config.level, config.active_high, &on_interrupt, this, "adreno-a3xx");
  const uint64_t now = time_->now_us();
  last_activity_us_ = last_hang_check_us_ = last_load_us_ = now;
  last_busy_ = busy_cycles();
  running_ = true;
  return StartError::None;
}

void AdrenoA3xxGpu::stop() {
  if (!running_) return;
  if (irq_attached_) config_.interrupts->detach(config_.interrupt, &on_interrupt, this);
  irq_attached_ = false;
  deferred_.stop();
  {
    kernel::ScopedMutex guard(lock_);
    retire_locked();
    fail_all_locked();
    if (powered()) {
      // (stopping anyway: a VBIF that does not halt is reported by suspend(), not here)
      (void)halt_vbif(*registers_, config_.chip, *time_);
      config_.power->power_off();
      __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
    }
  }
  running_ = false;
  ring_memory_.release();
  memptrs_memory_.release();
  crash_dump_ = UniquePointer<List<uint32_t>>();
  hang_check_.release();
}

void AdrenoA3xxGpu::fail_all_locked() {
  (void)schedule_.retire(0, schedule_.last_issued(0), [](uint64_t, uint32_t) {});
  for (Job& job : jobs_) {
    if (job.fence) fences_.signal(job.fence, true);
    job = Job();
  }
  // (fences created but never admitted)
  fences_.signal(fences_.last_created(), true);
}

bool AdrenoA3xxGpu::power_up_locked() {
  if (powered()) return true;
  if (!config_.power->power_on(points_.points[point_])) [[unlikely]] return false;
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  InitParams params;
  params.chip = config_.chip;
  params.gmem_ocmem_offset = config_.gmem_ocmem_offset;
  params.ring = &ring_;
  params.memptrs = &memptrs_;
  params.pm4 = &config_.firmware->pm4();
  params.pfp = &config_.firmware->pfp();
  params.last_fence_issued = schedule_.last_issued(0);
  init_error_ = initialize_hardware(*registers_, *allocator_, params, *time_);
  if (init_error_ != InitError::None) [[unlikely]] {
    __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
    config_.power->power_off();
    return false;
  }
  hang_check_.reset();
  return true;
}

bool AdrenoA3xxGpu::power_down_locked(bool wait_idle) {
  if (!powered()) return true;
  if (wait_idle) {
    adreno_cs::MmioRptrReader rptr(*registers_, reg::kCpRbRptr);
    AdrenoA3xxIdleTest idle(*registers_);
    if (adreno_cs::wait_idle(rptr, ring_.committed(), idle, *time_) != adreno_cs::IdleStatus::Idle) [[unlikely]] return false;
  }
  if (!halt_vbif(*registers_, config_.chip, *time_)) [[unlikely]] return false;
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
  ++suspends_;
  return true;
}

AdrenoA3xxGpu::SubmitStatus AdrenoA3xxGpu::emit_job_locked(const Job& job, bool same_context, bool without_commands) {
  List<uint32_t> stream(*allocator_);
  adreno_cs::StreamWriter writer(Generation::A3xx, stream);
  adreno_cs::SubmitParams params;
  params.generation = Generation::A3xx;
  params.memptrs = &memptrs_;
  params.seqno = job.seqno;
  params.same_context = same_context;
  params.cmds = without_commands ? ArrayView<const adreno_cs::SubmitCmd>() : ArrayView<const adreno_cs::SubmitCmd>(job.cmds, job.cmd_count);
  (void)adreno_cs::emit_submit(writer, params);
  if (!writer.ok()) [[unlikely]] return writer.error() == adreno_cs::WriterError::OutOfMemory ? SubmitStatus::OutOfMemory : SubmitStatus::BadArgument;
  adreno_cs::WptrDoorbell doorbell(*registers_, Generation::A3xx, *time_);
  adreno_cs::MmioRptrReader rptr(*registers_, reg::kCpRbRptr);
  const adreno_cs::BringUpError sent = adreno_cs::submit_to_ring(ring_, memptrs_, Generation::A3xx, adreno_cs::RptrPolicy(), *allocator_, stream.view(),
                                                                 doorbell, rptr, *time_);
  if (sent == adreno_cs::BringUpError::OutOfMemory) [[unlikely]] return SubmitStatus::OutOfMemory;
  if (sent != adreno_cs::BringUpError::None) [[unlikely]] return SubmitStatus::Ring;
  return SubmitStatus::Ok;
}

AdrenoA3xxGpu::SubmitStatus AdrenoA3xxGpu::submit(ArrayView<const adreno_cs::SubmitCmd> cmds, uint32_t context, uint64_t* fence) {
  *fence = 0;
  if (!running_) [[unlikely]] return SubmitStatus::NotRunning;
  // 10.3: checked before anything is queued.
  if (cmds.empty() || cmds.size() > kMaxCmdsPerJob) [[unlikely]] return SubmitStatus::BadArgument;
  for (const adreno_cs::SubmitCmd& cmd : cmds) {
    const bool type_ok = cmd.type == adreno_cs::CmdType::Buffer || cmd.type == adreno_cs::CmdType::IbTarget || cmd.type == adreno_cs::CmdType::ContextRestore;
    if (!type_ok || cmd.dwords == 0 || cmd.dwords > adreno_cs::kMaxIbDwords || (cmd.address & 3) != 0 || cmd.address > 0xFFFFFFFFull ||
        uint64_t{cmd.dwords} * 4 > 0x1'0000'0000ull - cmd.address) [[unlikely]]
      return SubmitStatus::BadArgument;
  }
  const uint64_t deadline = time_->now_us() + kSubmitWaitUs;
  for (;;) {
    {
      kernel::ScopedMutex guard(lock_);
      if (schedule_.inflight(0) < kMaxInflight) {
        if (!power_up_locked()) [[unlikely]] return SubmitStatus::Power;
        Job* slot = nullptr;
        for (Job& job : jobs_)
          if (job.fence == 0) slot = slot ? slot : &job;
        if (!slot) [[unlikely]] return SubmitStatus::Busy;
        Job job;
        job.fence = fences_.create();
        job.context = context;
        job.cmd_count = static_cast<uint32_t>(cmds.size());
        for (uint32_t i = 0; i < job.cmd_count; ++i) job.cmds[i] = cmds[i];
        if (schedule_.admit(0, job.fence, &job.seqno) != adreno_cs::AdrenoCsRingSchedule::Admit::Ok) [[unlikely]] {
          fences_.signal(job.fence, true);
          return SubmitStatus::Busy;
        }
        const bool same_context = schedule_.switch_context(0, context);
        *slot = job;
        const SubmitStatus status = emit_job_locked(*slot, same_context, false);
        // A job that could not be written stays admitted with its sequence number: it is given up by the hang check's recovery like a hung one.
        // (Retiring it here would let a later fence pass over it.)
        *fence = job.fence;
        last_activity_us_ = time_->now_us();
        if (status != SubmitStatus::Ok) [[unlikely]] return status;
        break;
      }
    }
    // Full: let jobs retire.
    service();
    if (time_->now_us() >= deadline) [[unlikely]] return SubmitStatus::Busy;
    time_->delay_us(kPollUs);
  }
  if (!irq_attached_) service();
  return SubmitStatus::Ok;
}

driver::FenceStatus AdrenoA3xxGpu::wait(uint64_t fence, uint64_t timeout_us) {
  const uint64_t start = time_->now_us();
  const bool blocking = irq_attached_ && deferred_.threaded();
  for (;;) {
    const driver::FenceStatus status = fences_.wait(fence, blocking ? 1000 : 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    service();
    if (fences_.finished(fence)) return fences_.wait(fence, 0);
    if (time_->now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    if (!blocking) time_->delay_us(kPollUs);
  }
}

void AdrenoA3xxGpu::service() {
  if (!running_) return;
  if (!irq_attached_) (void)on_interrupt(this);
  (void)deferred_.pump();
  tick();
}

bool AdrenoA3xxGpu::on_interrupt(void* context) {
  AdrenoA3xxGpu& self = *static_cast<AdrenoA3xxGpu*>(context);
  if (!self.powered()) return false;
  // 14: read, clear with the same value, hand over.
  const uint32_t status = self.registers_->read32(byte(reg::kRbbmInt0Status));
  if ((status & int0::kEnabled) == 0 || status == 0xFFFFFFFFu) return false;
  self.registers_->write32(byte(reg::kRbbmIntClearCmd), status);
  __atomic_or_fetch(&self.pending_bits_, status, __ATOMIC_ACQ_REL);
  self.deferred_.signal();
  return true;
}

void AdrenoA3xxGpu::on_deferred(void* context) {
  AdrenoA3xxGpu& self = *static_cast<AdrenoA3xxGpu*>(context);
  kernel::ScopedMutex guard(self.lock_);
  self.deferred_locked();
}

void AdrenoA3xxGpu::deferred_locked() {
  const uint32_t bits = __atomic_exchange_n(&pending_bits_, 0u, __ATOMIC_ACQ_REL);
  ignored_interrupts_ += (bits & (int0::kAhbError | int0::kAtbBusOverflow)) != 0;
  if ((bits & int0::kFatal) != 0 && powered()) [[unlikely]] {
    ++error_interrupts_;
    retire_locked();
    if (schedule_.inflight(0) != 0) {
      recover_locked(true, bits & int0::kFatal);
      return;
    }
  }
  retire_locked();
}

void AdrenoA3xxGpu::retire_locked() {
  if (!memptrs_.valid()) return;
  memptrs_.invalidate();
  const uint32_t completed = memptrs_.fence();
  // (A fence later than anything submitted is garbage from a hung GPU: retire only what was issued.)
  const uint32_t issued = schedule_.last_issued(0);
  const uint32_t upto = adreno_cs::fence_before(issued, completed) ? issued : completed;
  const uint32_t retired = schedule_.retire(0, upto, [&](uint64_t cookie, uint32_t) {
    if (Job* job = find_job(cookie)) *job = Job();
    fences_.signal(cookie);
  });
  if (retired) {
    last_activity_us_ = time_->now_us();
    hang_check_.reset();
  }
}

void AdrenoA3xxGpu::capture_locked(HangReport& report) {
  report.valid = true;
  for (uint32_t i = 0; i < 8; ++i) report.scratch[i] = registers_->read32(byte(reg::kCpScratchReg0 + i));
  report.rbbm_status = registers_->read32(byte(reg::kRbbmStatus));
  report.hw_fault = registers_->read32(byte(reg::kCpHwFault));
  report.protect_status = registers_->read32(byte(reg::kCpProtectStatus));
  const adreno_cs::CpRegisters& cp = adreno_cs::cp_registers(Generation::A3xx);
  report.ib1_base = registers_->read32(byte(cp.ib1_base));
  report.ib1_size = registers_->read32(byte(cp.ib1_rem_size));
  report.ib2_base = registers_->read32(byte(cp.ib2_base));
  report.ib2_size = registers_->read32(byte(cp.ib2_rem_size));
  report.fence = memptrs_.fence();
  if (!crash_dump_) return;
  crash_dump_->clear();
  if (!crash_dump_->reserve(dump_register_count())) [[unlikely]] return;   // (the report above is kept; the dump is left empty)
  for (const DumpRange& range : dump_ranges()) {
    for (uint32_t r = range.first; r <= range.last; ++r) (void)crash_dump_->push_back(registers_->read32(byte(r)));
  }
}

ArrayView<const uint32_t> AdrenoA3xxGpu::crash_dump() const {
  return crash_dump_ ? crash_dump_->view() : ArrayView<const uint32_t>();
}

HangReport AdrenoA3xxGpu::last_hang() const {
  kernel::ScopedMutex guard(lock_);
  return hang_;
}

bool AdrenoA3xxGpu::reinitialize_locked() {
  // 15.4: software reset, posted by the read back, released; then the power cycle and the whole of section 7.
  registers_->write32(byte(reg::kRbbmSwResetCmd), 1);
  (void)registers_->read32(byte(reg::kRbbmSwResetCmd));
  registers_->write32(byte(reg::kRbbmSwResetCmd), 0);
  // (the VBIF of a hung GPU may not halt: the reset already stopped it)
  (void)halt_vbif(*registers_, config_.chip, *time_);
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  config_.power->power_off();
  return power_up_locked();
}

void AdrenoA3xxGpu::recover_locked(bool from_interrupt, uint32_t bits) {
  if (in_recovery_) [[unlikely]] return;
  in_recovery_ = true;
  hang_ = HangReport();
  hang_.from_interrupt = from_interrupt;
  hang_.int_status = bits;
  blamed_ = 0;
  Recovery host(*this);
  const AdrenoA3xxRecoveryResult result = run_recovery(schedule_, memptrs_, host);
  ++recoveries_;
  if (!result.reinitialized) [[unlikely]] {
    // The GPU did not come back: every job fails; the next submit tries the power-up again.
    fail_all_locked();
  }
  hang_check_.reset();
  last_hang_check_us_ = time_->now_us();
  in_recovery_ = false;
}

void AdrenoA3xxGpu::tick() {
  if (!running_) return;
  kernel::ScopedMutex guard(lock_);
  tick_locked(time_->now_us());
}

void AdrenoA3xxGpu::tick_locked(uint64_t now) {
  if (!powered()) return;
  if (schedule_.inflight(0) != 0) {
    if (now - last_hang_check_us_ >= kHangCheckUs) {
      last_hang_check_us_ = now;
      retire_locked();
      if (schedule_.inflight(0) != 0) {
        if (hang_check_.check(*registers_, memptrs_.fence(), schedule_.last_issued(0)) == AdrenoA3xxHangMonitor::Verdict::Hung) [[unlikely]] {
          recover_locked(false, 0);
          return;
        }
      }
    }
  } else {
    last_hang_check_us_ = now;
    hang_check_.reset();
  }
  if (now - last_load_us_ >= kLoadPeriodUs) sample_load_locked(now);
  // 15.1: runtime suspend after 66 ms without work (not while SYSPROF 2 holds the GPU on).
  if (sysprof_power_ == 0 && schedule_.inflight(0) == 0 && now - last_activity_us_ >= kRuntimeSuspendUs) (void)power_down_locked(true);
}

uint64_t AdrenoA3xxGpu::busy_cycles() {
  if (!powered()) return 0;
  const uint64_t low = registers_->read32(byte(reg::kRbbmPerfctrRbbm1Lo));
  const uint64_t high = registers_->read32(byte(reg::kRbbmPerfctrRbbm1Hi));
  return high << 32 | low;
}

void AdrenoA3xxGpu::sample_load_locked(uint64_t now) {
  const uint64_t busy = busy_cycles();
  const uint64_t elapsed = now - last_load_us_;
  const uint64_t delta = busy >= last_busy_ ? busy - last_busy_ : 0;   // (a counter reset by a power cycle reads lower: no sample)
  last_busy_ = busy;
  last_load_us_ = now;
  const uint64_t mhz = current_hz() / 1'000'000;
  const uint64_t possible = elapsed * (mhz ? mhz : 1);
  const uint64_t percent = possible ? delta * 100 / possible : 0;
  load_percent_ = percent > 100 ? 100u : static_cast<uint32_t>(percent);
  uint32_t wanted = point_;
  if (load_percent_ >= kLoadUpPercent && point_ + 1 < points_.count) wanted = point_ + 1;
  else if (load_percent_ <= kLoadDownPercent && point_ > 0) wanted = point_ - 1;
  if (wanted != point_ && config_.power->set_point(points_.points[wanted])) point_ = wanted;
}

bool AdrenoA3xxGpu::suspend() {
  if (!running_) return true;
  const uint64_t start = time_->now_us();
  while (inflight() != 0 && time_->now_us() - start < kSystemSuspendWaitUs) {
    service();
    if (inflight() != 0) time_->delay_us(kPollUs);
  }
  kernel::ScopedMutex guard(lock_);
  retire_locked();
  if (schedule_.inflight(0) != 0) [[unlikely]] return false;
  return power_down_locked(true);
}

bool AdrenoA3xxGpu::change_sysprof(uint32_t from, uint32_t to) {
  if (from > 2 || to > 2) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  if ((from >= 1 && sysprof_files_ == 0) || (from == 2 && sysprof_power_ == 0)) [[unlikely]] return false;
  if (from != 2 && to == 2 && running_ && !power_up_locked()) [[unlikely]] return false;
  sysprof_files_ = sysprof_files_ - (from >= 1) + (to >= 1);
  sysprof_power_ = sysprof_power_ - (from == 2) + (to == 2);
  last_activity_us_ = time_ ? time_->now_us() : 0;
  return true;
}

void AdrenoA3xxGpu::resume() {
  // Nothing to do now: power_up_locked() runs the full initialisation at the next submit (15.1).
  kernel::ScopedMutex guard(lock_);
  last_activity_us_ = time_ ? time_->now_us() : 0;
}

}  // namespace hardware::adreno_a3xx
