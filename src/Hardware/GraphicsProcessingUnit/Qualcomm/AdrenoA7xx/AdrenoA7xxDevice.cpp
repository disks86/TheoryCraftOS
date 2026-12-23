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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxUbwc.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a7xx {

const char* device_error_name(DeviceError error) {
  switch (error) {
    case DeviceError::None: return "running";
    case DeviceError::BadConfig: return "missing window or service";
    case DeviceError::NoContextBank: return "no GPU SMMU context bank (no system SMMU driver)";
    case DeviceError::RegisterMap: return "register windows do not cover the chip";
    case DeviceError::GpuMemory: return "GPU address space failed";
    case DeviceError::GmuMemory: return "GMU address space failed";
    case DeviceError::NoSqe: return "no SQE firmware";
    case DeviceError::BadSqe: return "bad SQE firmware";
    case DeviceError::Zap: return "zap shader failed";
    case DeviceError::GmuProbe: return "GMU probe failed";
    case DeviceError::Buffers: return "out of GPU memory for the kernel buffers";
    case DeviceError::PowerUp: return "GMU power-up failed";
    case DeviceError::GxTimeout: return "GMU did not grant GX";
    case DeviceError::HwInit: return "GPU init refused";
    case DeviceError::CpStart: return "CP start failed";
    case DeviceError::NotPrepared: return "not prepared";
    case DeviceError::Lost: return "device lost";
  }
  return "unknown";
}

const char* recovery_cause_name(RecoveryCause cause) {
  switch (cause) {
    case RecoveryCause::HangInterrupt: return "HANG_DETECT";
    case RecoveryCause::CpError: return "CP hardware error";
    case RecoveryCause::FuseViolation: return "software-fuse violation";
    case RecoveryCause::Preemption: return "preemption failure";
    case RecoveryCause::SoftwareHang: return "software hang check";
    case RecoveryCause::GmuFault: return "GMU fault";
    case RecoveryCause::DrainTimeout: return "rings did not drain";
    case RecoveryCause::Doorbell: return "WPTR write lost";
    case RecoveryCause::RingFull: return "ring stuck full";
    case RecoveryCause::Explicit: return "requested";
  }
  return "unknown";
}

// ------------------------------------------------------------------------------------------------------------------- fast-routine helpers

// The time source of the GPU fast routine: it never sleeps. Its clock is its own and moves only by the waits made through it, and each
// microsecond of wait is a short spin, so the 100 us fence poll of section 14.1 is at most 100 register reads plus the spins.
class AdrenoA7xxDevice::SpinTime final : public driver::ITimeSource {
 public:
  static constexpr uint32_t kSpinsPerUs = 64;
  uint64_t now_us() const override { return now_; }
  void delay_us(uint64_t us) override {
    for (uint64_t i = 0; i < us * kSpinsPerUs; ++i) relax();
    now_ += us;
  }

 private:
  static void relax() {
#if defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#else
    asm volatile("" ::: "memory");
#endif
  }
  uint64_t now_ = 0;
};

// What the handler finds, recorded for the deferred work (interrupt context: atomics only).
class AdrenoA7xxDevice::Sink final : public IA7xxInterruptSink {
 public:
  explicit Sink(AdrenoA7xxDevice& device) : device_(device) {}
  void hang_detected() override { events |= kEventHang; }
  void cp_error(const CpError& error) override {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&device_.cp_error_slot_, &expected, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
      device_.irq_cp_error_ = error;
      __atomic_store_n(&device_.cp_error_slot_, 2u, __ATOMIC_RELEASE);
    }
    events |= kEventCpError;
  }
  void bus_error(uint32_t) override { __atomic_fetch_add(&device_.bus_errors_, 1u, __ATOMIC_RELAXED); }
  void fuse_violation(uint32_t, bool fatal) override {
    __atomic_fetch_add(&device_.fuse_violations_, 1u, __ATOMIC_RELAXED);
    events |= fatal ? kEventFuseFatal : 0u;
  }
  void retire() override { events |= kEventRetire; }
  void preemption_done() override { events |= kEventPreempt; }
  uint32_t events = 0;

 private:
  AdrenoA7xxDevice& device_;
};

namespace {
// Counts a fast routine in flight for as long as it lives.
class IrqScope {
 public:
  explicit IrqScope(uint32_t& counter) : counter_(counter) { __atomic_fetch_add(&counter_, 1u, __ATOMIC_SEQ_CST); }
  ~IrqScope() { __atomic_fetch_sub(&counter_, 1u, __ATOMIC_RELEASE); }

 private:
  uint32_t& counter_;
};
}  // namespace

bool AdrenoA7xxDevice::on_gpu_line(void* context) {
  AdrenoA7xxDevice& device = *static_cast<AdrenoA7xxDevice*>(context);
  IrqScope scope(device.in_irq_);
  if (!__atomic_load_n(&device.powered_, __ATOMIC_SEQ_CST)) return false;   // GX registers are not there
  SpinTime spin;
  Sink sink(device);
  const InterruptOutcome out = service_gpu_interrupt(device.map_, *device.config_.chip, spin, sink);
  if (out.fence_timeout) [[unlikely]] {
    // Section 14.1 step 2: the register file may be collapsed; the status was not read. Counted and left to the deferred work.
    __atomic_fetch_add(&device.fence_timeouts_, 1u, __ATOMIC_RELAXED);
    device.post(kEventFenceTimeout);
    return true;
  }
  if (out.status == 0) return false;
  if (sink.events != 0) device.post(sink.events);
  return true;
}

bool AdrenoA7xxDevice::on_gmu_line(void* context) {
  AdrenoA7xxDevice& device = *static_cast<AdrenoA7xxDevice*>(context);
  IrqScope scope(device.in_irq_);
  if (!device.gmu_.on_gmu_line()) return false;
  device.post(kEventGmu);
  return true;
}

bool AdrenoA7xxDevice::on_hfi_line(void* context) {
  AdrenoA7xxDevice& device = *static_cast<AdrenoA7xxDevice*>(context);
  IrqScope scope(device.in_irq_);
  if (!device.gmu_.on_hfi_line()) return false;
  device.post(kEventGmu);
  return true;
}

void AdrenoA7xxDevice::quiesce() {
  __atomic_store_n(&powered_, false, __ATOMIC_SEQ_CST);
  // A fast routine that saw the GPU powered may still be reading it: wait for it to leave before the power-down touches the same registers.
  while (__atomic_load_n(&in_irq_, __ATOMIC_SEQ_CST) != 0) time_.delay_us(1);
}

// ------------------------------------------------------------------------------------------------------------------- life cycle

AdrenoA7xxDevice::AdrenoA7xxDevice(const DeviceConfig& config)
    : config_(config),
      allocator_(*config.allocator),
      time_(*config.time),
      gpu_memory_(*config.allocator, config.smmu),
      gmu_memory_(*config.allocator, config.smmu.coherent_walk),
      gmu_(*config.allocator),
      submitter_(map_, *config.chip, buffers_, *config.time, *config.allocator),
      pending_(*config.allocator) {}
// (The factory checks chip, allocator and time before it builds the device: they are references from here on.)

AdrenoA7xxDevice::~AdrenoA7xxDevice() { stop(); }

DeviceError AdrenoA7xxDevice::prepare() {
  kernel::ScopedMutex guard(control_);
  return prepare_locked();
}

DeviceError AdrenoA7xxDevice::power_on() {
  kernel::ScopedMutex guard(control_);
  if (powered()) return DeviceError::None;
  return power_on_locked();
}

DeviceError AdrenoA7xxDevice::prepare_locked() {
  if (prepared_) return DeviceError::None;
  if (lost_) [[unlikely]] return report_.error = DeviceError::Lost;
  const ChipConfig& chip = *config_.chip;
  const bool gmu_chip = has_gmu(chip);
  const auto fail = [&](DeviceError error) {
    unprepare_locked();
    report_.error = error;
    return error;
  };
  if (!config_.gmu_chip || config_.gmu_chip->chip_id != chip.chip_id || !config_.gpu || !config_.gmu || !config_.resources ||
      !config_.gpu_device || !config_.board.gmu_node) [[unlikely]]
    return fail(DeviceError::BadConfig);
  if (gmu_chip && (!config_.rscc || !config_.pdc || !config_.cx_mem)) [[unlikely]] return fail(DeviceError::BadConfig);
  // 18.2 step 4 needs both banks first: without them nothing below can be reached (R1).
  if (!config_.gpu_bank || (gmu_chip && !config_.gmu_bank)) [[unlikely]] return fail(DeviceError::NoContextBank);

  // Section 4.1: the register map over the windows.
  adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{config_.gpu, config_.gmu, config_.gmu_offset, gmu_chip ? config_.rscc : nullptr,
                                                  gmu_chip ? config_.pdc : nullptr, nullptr, gmu_chip ? config_.cx_mem : nullptr};
  if (map_.bind(*config_.gmu_chip, config_.gmu_chip->power, spaces) != adreno_gmu::AdrenoGmuRegisterMap::Status::Ok) [[unlikely]]
    return fail(DeviceError::RegisterMap);
  if (!ubwc_values(chip, chip.ubwc, &ubwc_)) [[unlikely]] return fail(DeviceError::BadConfig);

  // Sections 9.1-9.3: the GPU spaces on the GPU stream's bank, the GMU space on the GMU stream's bank.
  report_.memory = gpu_memory_.initialize();
  if (report_.memory != MemoryStatus::Ok) [[unlikely]] return fail(DeviceError::GpuMemory);
  gpu_bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>::make(allocator_, *config_.gpu_bank, time_);
  if (!gpu_bank_) [[unlikely]] {
    report_.memory = MemoryStatus::NoMemory;
    return fail(DeviceError::GpuMemory);
  }
  report_.memory = gpu_memory_.attach(*gpu_bank_);
  if (report_.memory != MemoryStatus::Ok) [[unlikely]] return fail(DeviceError::GpuMemory);
  if (gmu_chip) {
    report_.memory = gmu_memory_.initialize();
    if (report_.memory == MemoryStatus::Ok) report_.memory = gmu_memory_.attach(*config_.gmu_bank, time_);
    if (report_.memory != MemoryStatus::Ok) [[unlikely]] return fail(DeviceError::GmuMemory);
  }

  // Section 8.1: the SQE image, uploaded read-only.
  if (!config_.firmware || !config_.gmu_chip->sqe_firmware) [[unlikely]] return fail(DeviceError::NoSqe);
  {
    ByteBuffer file(allocator_);
    if (!adreno_gmu::read_firmware(*config_.firmware, StringView(config_.gmu_chip->sqe_firmware), file)) [[unlikely]]
      return fail(DeviceError::NoSqe);
    report_.sqe = sqe_.load(gpu_memory_, *config_.gmu_chip, file.view(), ConstByteView());
    if (report_.sqe != adreno_gmu::AdrenoGmuSqe::Status::Ok) [[unlikely]] return fail(DeviceError::BadSqe);
  }

  // Section 8.4: the zap decision, once per system boot.
  adreno_gmu::ZapNode zap_node;
  zap_node.has_child = config_.board.zap.has_child;
  zap_node.has_memory_region = config_.board.zap.has_memory_region;
  zap_node.firmware_name = config_.board.zap.firmware_name.view();
  report_.zap = zap_.prepare(config_.secure, *config_.gmu_chip, zap_node);
  if (report_.zap != adreno_gmu::AdrenoGmuZap::Result::Ready) [[unlikely]] return fail(DeviceError::Zap);

  // Section 7.1 steps 3-6 (and 15.11).
  GmuProbeInput input;
  input.chip = config_.chip;
  input.gmu_chip = config_.gmu_chip;
  input.board = &config_.board;
  input.supported_hw = config_.supported_hw;
  input.map = &map_;
  input.time = &time_;
  input.resources = config_.resources;
  input.gpu_device = config_.gpu_device;
  input.firmware = config_.firmware;
  input.gmu_memory = gmu_chip ? &gmu_memory_ : nullptr;
  input.command_db = config_.command_db;
  input.aoss = config_.aoss;
  input.llcc = config_.llcc;
  input.secure = config_.secure;
  input.domains = config_.domains;
  report_.gmu_probe = gmu_.probe(input);
  if (!report_.gmu_probe.ok()) [[unlikely]] return fail(DeviceError::GmuProbe);

  // Section 7.1 step 7.
  ring_count_ = config_.rings != 0 ? config_.rings : has_quirk(chip, kQuirkPreemption) ? kMaxRings : 1;
  if (buffers_.allocate(gpu_memory_, chip, ring_count_) != AdrenoA7xxKernelBuffers::Status::Ok) [[unlikely]] return fail(DeviceError::Buffers);
  prepared_ = true;
  report_.error = DeviceError::None;
  return DeviceError::None;
}

void AdrenoA7xxDevice::unprepare_locked() {
  perf_count_ = 0;   // the power-up list goes with the buffers
  buffers_.release(gpu_memory_);
  (void)gmu_.unprobe();
  sqe_.release(gpu_memory_);
  gmu_memory_.detach();
  gpu_memory_.detach();
  gpu_bank_ = UniquePointer<adreno_cs::AdrenoCsContextBank>();
  prepared_ = false;
}

DeviceError AdrenoA7xxDevice::power_on_locked() {
  if (!prepared_ || lost_) [[unlikely]] return DeviceError::NotPrepared;
  report_.power = gmu_.power_up();
  if (!report_.power.ok()) [[unlikely]] return report_.error = DeviceError::PowerUp;
  // Section 7.3: the whole init under the OOB GPU_SET vote.
  if (gmu_.hold_gx() != GxAccess::Held) [[unlikely]] {
    (void)gmu_.power_down(false, false);
    return report_.error = DeviceError::GxTimeout;
  }
  HwInitInput hw;
  hw.chip = config_.chip;
  hw.gmu_chip = config_.gmu_chip;
  hw.ubwc = ubwc_;
  hw.secure = config_.secure;
  report_.hw_init = run_hw_init(map_, hw, time_);
  if (!report_.hw_init.ok()) [[unlikely]] {
    gmu_.release_gx();
    (void)gmu_.power_down(true, false);
    return report_.error = DeviceError::HwInit;
  }
  CpStartInput cp;
  cp.chip = config_.chip;
  cp.gmu_chip = config_.gmu_chip;
  cp.buffers = &buffers_;
  cp.sqe_address = sqe_.sqe_address();
  cp.zap = &zap_;
  cp.global_ttbr0 = gpu_memory_.kernel_ttbr();
  report_.cp = run_cp_start(map_, cp, time_, allocator_);
  gmu_.release_gx();
  if (!report_.cp.ok()) [[unlikely]] {
    // The CP may be stuck in the middle of its init: the GX side of the bus is halted too.
    (void)gmu_.power_down(true, true);
    return report_.error = DeviceError::CpStart;
  }
  submitter_.restart();
  sample_ = HangSample{};
  restore_perf_locked();
  report_.error = DeviceError::None;
  __atomic_store_n(&powered_, true, __ATOMIC_SEQ_CST);
  return DeviceError::None;
}

void AdrenoA7xxDevice::power_off_locked(bool hung) {
  quiesce();
  (void)gmu_.power_down(true, hung);
  sample_ = HangSample{};
}

void AdrenoA7xxDevice::attach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  if (!lines) return;
  const BoardResources& board = config_.board;
  gpu_line_attached_ = lines->attach(board.gpu_irq.number, board.gpu_irq.level, board.gpu_irq.active_high, &on_gpu_line, this, "adreno-a7xx");
  if (!has_gmu(*config_.chip)) return;
  const bool gmu = lines->attach(board.gmu_irq.number, board.gmu_irq.level, board.gmu_irq.active_high, &on_gmu_line, this, "adreno-a7xx-gmu");
  const bool hfi = lines->attach(board.hfi_irq.number, board.hfi_irq.level, board.hfi_irq.active_high, &on_hfi_line, this, "adreno-a7xx-hfi");
  if (gmu && hfi) {
    gmu_lines_attached_ = true;
    return;
  }
  // Both or neither: poll() runs the two routines together.
  if (gmu) lines->detach(board.gmu_irq.number, &on_gmu_line, this);
  if (hfi) lines->detach(board.hfi_irq.number, &on_hfi_line, this);
}

void AdrenoA7xxDevice::detach_lines() {
  driver::IInterruptLines* lines = config_.interrupts;
  const BoardResources& board = config_.board;
  if (lines && gpu_line_attached_) lines->detach(board.gpu_irq.number, &on_gpu_line, this);
  if (lines && gmu_lines_attached_) {
    lines->detach(board.gmu_irq.number, &on_gmu_line, this);
    lines->detach(board.hfi_irq.number, &on_hfi_line, this);
  }
  gpu_line_attached_ = gmu_lines_attached_ = false;
}

DeviceError AdrenoA7xxDevice::start() {
  {
    kernel::ScopedMutex guard(control_);
    if (started_) return DeviceError::None;
    const DeviceError prepared = prepare_locked();
    if (prepared != DeviceError::None) [[unlikely]] return prepared;
  }
  attach_lines();
  (void)work_.start("adreno-a7xx", &on_work, this);   // false: the work runs from poll()
  DeviceError error;
  {
    kernel::ScopedMutex guard(control_);
    error = power_on_locked();
    if (error == DeviceError::None) {
      started_ = true;
      return error;
    }
  }
  // Undone without control_ held: stopping the work joins a thread that may be waiting for it.
  detach_lines();
  work_.stop();
  kernel::ScopedMutex guard(control_);
  unprepare_locked();
  __atomic_store_n(&events_, 0u, __ATOMIC_RELEASE);
  report_.error = error;
  return error;
}

void AdrenoA7xxDevice::stop() {
  {
    kernel::ScopedMutex guard(control_);
    if (!started_) return;
    if (powered()) {
      (void)drain_locked();
      power_off_locked(false);
    }
    started_ = false;
  }
  detach_lines();
  work_.stop();
  kernel::ScopedMutex guard(control_);
  fail_all_locked();
  unprepare_locked();
  __atomic_store_n(&events_, 0u, __ATOMIC_RELEASE);
}

bool AdrenoA7xxDevice::suspend() {
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_) return !lost_;
  if (!powered()) return true;
  // Section 15.6: everything submitted must finish first. A ring that does not drain is a hang.
  if (!drain_locked()) [[unlikely]] {
    (void)recover_locked(RecoveryCause::DrainTimeout);
    return false;
  }
  power_off_locked(false);   // 15.7 steps 1-9
  // Step 10.
  buffers_.reset_rings();
  if (buffers_.preemption()) (void)buffers_.reset_preemption_records(gpu_memory_.kernel_ttbr());
  return true;
}

bool AdrenoA7xxDevice::resume() {
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_) [[unlikely]] return false;
  if (powered()) return true;
  return power_on_locked() == DeviceError::None;
}

// ------------------------------------------------------------------------------------------------------------------- submission

uint32_t AdrenoA7xxDevice::inflight(uint32_t ring) { return submitter_.schedule().inflight(ring); }

AdrenoA7xxDevice::Pending* AdrenoA7xxDevice::find_pending_locked(uint32_t ring, uint64_t fence) {
  ObjectCursor cursor;
  for (bool more = pending_.first(&cursor); more; more = pending_.next(&cursor)) {
    Pending* entry = pending_.element(cursor);
    if (entry->request.ring == ring && entry->fence == fence) return entry;
  }
  return nullptr;
}

SubmitStatus AdrenoA7xxDevice::submit(const DeviceSubmit& request, uint64_t* fence) {
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_ || !powered()) [[unlikely]] return SubmitStatus::NotStarted;
  if (request.ring >= buffers_.rings() || request.cmds.empty() || request.context_seqno == 0) [[unlikely]] return SubmitStatus::BadRequest;
  if (submitter_.schedule().inflight(request.ring) >= adreno_cs::kMaxInflightPerRing) return SubmitStatus::Full;
  Pending* entry = pending_.emplace(allocator_);
  if (!entry) [[unlikely]] return SubmitStatus::OutOfMemory;
  if (!entry->cmds.append(request.cmds)) [[unlikely]] {
    (void)pending_.erase(entry);
    return SubmitStatus::OutOfMemory;
  }
  driver::FenceTimeline& timeline = timelines_[request.ring];
  // Every fence of a ring is created under control_, so the next number is known before the submit gets it as its cookie.
  const uint64_t next = timeline.last_created() + 1;
  SubmitRequest& r = entry->request;
  r.ring = request.ring;
  r.cmds = entry->cmds.view();
  r.ttbr0 = request.ttbr0;
  r.asid = request.asid;
  r.context_seqno = request.context_seqno;
  r.sysprof = request.sysprof;
  r.allow_preempt = request.allow_preempt;
  r.cookie = next;
  uint32_t seqno = 0;
  const SubmitStatus status = submitter_.submit(r, &seqno);
  if (status == SubmitStatus::Doorbell) [[unlikely]] {
    // The submit is on the ring and admitted, only the doorbell was lost: it gets its fence, and the recovery writes it again.
    entry->fence = timeline.create();
    entry->seqno = submitter_.schedule().last_issued(request.ring);
    *fence = entry->fence;
    (void)recover_locked(RecoveryCause::Doorbell);
    return lost_ ? SubmitStatus::Doorbell : SubmitStatus::Ok;
  }
  if (status != SubmitStatus::Ok) {
    (void)pending_.erase(entry);
    if (status == SubmitStatus::RingFull) [[unlikely]] (void)recover_locked(RecoveryCause::RingFull);
    return status;
  }
  entry->fence = timeline.create();
  entry->seqno = seqno;
  *fence = entry->fence;
  return SubmitStatus::Ok;
}

driver::FenceStatus AdrenoA7xxDevice::wait(uint32_t ring, uint64_t fence, uint64_t timeout_us) {
  if (ring >= kMaxRings || fence == 0 || fence > timelines_[ring].last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = timelines_[ring];
  uint64_t waited = 0;
  for (;;) {
    const bool polled = !work_.threaded() || !gpu_line_attached_;
    const uint64_t left = timeout_us > waited ? timeout_us - waited : 0;
    const uint64_t slice = polled ? 0 : (left < kWaitSliceUs ? left : kWaitSliceUs);
    const driver::FenceStatus status = timeline.wait(fence, slice);
    if (status != driver::FenceStatus::TimedOut) return status;
    if (left == 0) return driver::FenceStatus::TimedOut;
    poll();
    if (timeline.finished(fence)) continue;   // the poll retired it: read its status
    if (polled) {
      time_.delay_us(kPollIntervalUs);
      waited += kPollIntervalUs;
    } else {
      waited += slice;
    }
  }
}

void AdrenoA7xxDevice::poll() {
  if (!gpu_line_attached_) (void)on_gpu_line(this);
  if (!gmu_lines_attached_ && has_gmu(*config_.chip)) {
    (void)on_gmu_line(this);
    (void)on_hfi_line(this);
  }
  if (!work_.threaded()) (void)work_.pump();
  (void)hang_check();
}

// ------------------------------------------------------------------------------------------------------------------- deferred work

void AdrenoA7xxDevice::on_work(void* context) {
  AdrenoA7xxDevice& device = *static_cast<AdrenoA7xxDevice*>(context);
  kernel::ScopedMutex guard(device.control_);
  device.work_locked();
}

void AdrenoA7xxDevice::retire_locked() {
  (void)submitter_.retire([&](uint32_t ring, uint64_t cookie, uint32_t) {
    if (Pending* entry = find_pending_locked(ring, cookie)) (void)pending_.erase(entry);
    timelines_[ring].signal(cookie);
  });
}

void AdrenoA7xxDevice::work_locked() {
  const uint32_t events = __atomic_exchange_n(&events_, 0u, __ATOMIC_ACQ_REL);
  if (__atomic_load_n(&cp_error_slot_, __ATOMIC_ACQUIRE) == 2) {
    last_cp_error_ = irq_cp_error_;
    __atomic_store_n(&cp_error_slot_, 0u, __ATOMIC_RELEASE);
  }
  if (!started_ || lost_ || !powered()) return;
  // What really finished is retired first, so a hang is blamed on the right submission.
  retire_locked();
  bool recover = false;
  RecoveryCause cause = RecoveryCause::Explicit;
  if ((events & kEventGmu) != 0 && gmu_.take_faults()) {
    recover = true;
    cause = RecoveryCause::GmuFault;
  } else if ((events & kEventHang) != 0) {
    recover = true;
    cause = RecoveryCause::HangInterrupt;
  } else if ((events & kEventCpError) != 0) {
    recover = true;
    cause = RecoveryCause::CpError;
  } else if ((events & kEventFuseFatal) != 0) {
    recover = true;
    cause = RecoveryCause::FuseViolation;
  }
  if (!recover && (events & kEventPreempt) != 0) {
    const PreemptOutcome outcome = submitter_.preemption_interrupt();
    if (outcome == PreemptOutcome::Failed || outcome == PreemptOutcome::WakeTimeout) [[unlikely]] {
      recover = true;
      cause = RecoveryCause::Preemption;
    }
  }
  if (!recover && (events & (kEventRetire | kEventPreempt)) != 0) {
    const PreemptOutcome outcome = submitter_.check_preemption();
    if (outcome == PreemptOutcome::Failed || outcome == PreemptOutcome::WakeTimeout) [[unlikely]] {
      recover = true;
      cause = RecoveryCause::Preemption;
    }
  }
  if (recover) (void)recover_locked(cause);
}

DeviceRecovery AdrenoA7xxDevice::recover(RecoveryCause cause) {
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_) [[unlikely]] {
    DeviceRecovery none;
    none.cause = cause;
    none.power = lost_ ? DeviceError::Lost : DeviceError::NotPrepared;
    return none;
  }
  return recover_locked(cause);
}

DeviceRecovery AdrenoA7xxDevice::recover_locked(RecoveryCause cause) {
  DeviceRecovery rec;
  rec.cause = cause;
  ++faults_;
  if (powered()) retire_locked();
  // The submission the hang is blamed on: the oldest one in flight on the ring the CP was running.
  adreno_cs::AdrenoCsRingSchedule& schedule = submitter_.schedule();
  const uint32_t ring = submitter_.current_ring();
  uint64_t cookie = 0;
  uint32_t seqno = 0;
  if (ring < buffers_.rings() && schedule.oldest(ring, &cookie, &seqno)) {
    (void)schedule.retire(ring, seqno, [&](uint64_t failed, uint32_t) {
      if (Pending* entry = find_pending_locked(ring, failed)) (void)pending_.erase(entry);
      timelines_[ring].signal(failed, true);
    });
    rec.blamed = true;
    rec.blamed_ring = ring;
    rec.blamed_seqno = seqno;
  }
  // Steps 1-4 (the GMU half), then step 5: power up again and replay.
  quiesce();
  rec.gmu = gmu_.recover();
  sample_ = HangSample{};
  rec.power = power_on_locked();
  if (rec.power != DeviceError::None) [[unlikely]] {
    lost_ = true;
    fail_all_locked();
    report_.error = DeviceError::Lost;
    last_recovery_ = rec;
    return rec;
  }
  bool replay_failed = false;
  for (uint32_t r = 0; r < buffers_.rings() && !replay_failed; ++r) {
    (void)schedule.for_each_inflight(r, [&](uint64_t entry_cookie, uint32_t entry_seqno) {
      if (replay_failed) return;
      Pending* entry = find_pending_locked(r, entry_cookie);
      if (!entry || submitter_.replay(entry->request, entry_seqno) != SubmitStatus::Ok) [[unlikely]] {
        replay_failed = true;
        return;
      }
      ++rec.replayed;
    });
  }
  if (replay_failed) [[unlikely]] {
    // The rings are not what the schedule says: nothing can be trusted any more.
    quiesce();
    (void)gmu_.power_down(true, true);
    lost_ = true;
    fail_all_locked();
    rec.power = report_.error = DeviceError::Lost;
  }
  last_recovery_ = rec;
  return rec;
}

void AdrenoA7xxDevice::fail_all_locked() {
  adreno_cs::AdrenoCsRingSchedule& schedule = submitter_.schedule();
  for (uint32_t r = 0; r < kMaxRings; ++r) {
    (void)schedule.retire(r, schedule.last_issued(r), [&](uint64_t cookie, uint32_t) { timelines_[r].signal(cookie, true); });
  }
  pending_.clear();
}

bool AdrenoA7xxDevice::drain_locked() {
  const uint64_t start = time_.now_us();
  for (;;) {
    retire_locked();
    bool busy = false;
    for (uint32_t r = 0; r < buffers_.rings(); ++r) busy |= submitter_.schedule().inflight(r) != 0;
    if (!busy) return true;
    if (time_.now_us() - start >= kDrainTimeoutUs) [[unlikely]] return false;
    // The thread half cannot run while control_ is held: its work is done here.
    if (!gpu_line_attached_) (void)on_gpu_line(this);
    work_locked();
    if (lost_ || !powered()) [[unlikely]] return false;
    time_.delay_us(kPollIntervalUs);
  }
}

// ------------------------------------------------------------------------------------------------------------------- hang check (15.9)

bool AdrenoA7xxDevice::hang_check() {
  kernel::ScopedMutex guard(control_);
  return hang_check_locked();
}

bool AdrenoA7xxDevice::hang_check_locked() {
  using namespace reg::gpu;
  if (!started_ || lost_ || !powered()) return false;
  // Interrupts the deferred work has not handled yet are handled first: a CP waiting for its CP_SW to be answered is not hung.
  if (__atomic_load_n(&events_, __ATOMIC_ACQUIRE) != 0) {
    work_locked();
    if (lost_ || !powered()) [[unlikely]] return false;
  }
  if (submitter_.preemption_watchdog_expired()) [[unlikely]] {
    (void)recover_locked(RecoveryCause::Preemption);
    return true;
  }
  // GX may be collapsed between submissions with IFPC: the CP position cannot be sampled (section 15.9).
  if (has_quirk(*config_.chip, kQuirkIfpc)) return false;
  retire_locked();   // finished work whose interrupt the deferred work has not handled yet is not in flight
  // While a ring switch is in flight the CP does not move: that is the preemption watchdog's to judge (10.6).
  if (submitter_.preempt_state() != PreemptState::Idle) {
    sample_.valid = false;
    return false;
  }
  bool busy = false;
  for (uint32_t r = 0; r < buffers_.rings(); ++r) busy |= submitter_.schedule().inflight(r) != 0;
  if (!busy) {
    sample_.valid = false;
    return false;
  }
  const uint64_t now = time_.now_us();
  if (sample_.valid && now - sample_.taken_us < kHangCheckUs) return false;
  const GxAccess gx = gmu_.hold_gx();
  if (gx != GxAccess::Held) [[unlikely]] {
    if (gx == GxAccess::Timeout) {
      (void)recover_locked(RecoveryCause::GmuFault);
      return true;
    }
    return false;
  }
  HangSample s;
  s.valid = true;
  s.taken_us = now;
  s.ring = submitter_.current_ring();
  adreno_cs::Memptrs& memptrs = buffers_.memptrs(s.ring);
  memptrs.invalidate();
  s.fence = memptrs.fence();
  s.ib1_base = map_.gpu_read(kCpIb1Base) | uint64_t{map_.gpu_read(kCpIb1Base + 1)} << 32;
  s.ib1_rem = map_.gpu_read(kCpIb1RemSize);
  s.ib2_base = map_.gpu_read(kCpIb2Base) | uint64_t{map_.gpu_read(kCpIb2Base + 1)} << 32;
  s.ib2_rem = map_.gpu_read(kCpIb2RemSize);
  s.roq_rem = kCpRoqAvailRb_Rem.take(map_.gpu_read(kCpRoqAvailRb));
  gmu_.release_gx();
  const bool stuck = sample_.valid && sample_.ring == s.ring && sample_.fence == s.fence && sample_.ib1_base == s.ib1_base &&
                     sample_.ib1_rem == s.ib1_rem && sample_.ib2_base == s.ib2_base && sample_.ib2_rem == s.ib2_rem && sample_.roq_rem == s.roq_rem;
  sample_ = s;
  if (!stuck) return false;
  (void)recover_locked(RecoveryCause::SoftwareHang);
  return true;
}

// ------------------------------------------------------------------------------------------------------------------- user interface

MemoryStatus AdrenoA7xxDevice::create_process_space(bool user_managed, UniquePointer<adreno_cs::AdrenoCsAddressSpace>* out) {
  kernel::ScopedMutex guard(control_);
  if (!prepared_) [[unlikely]] return MemoryStatus::NotReady;
  return gpu_memory_.create_process_space(user_managed, out);
}

// ------------------------------------------------------------------------------------------------- performance counters

PerfStatus AdrenoA7xxDevice::program_perf_locked(const PerfRegisters& r, uint32_t countable) {
  // GX is held by the caller. The list first (under its lock, so the CP never restores a half-written triple), then the register itself.
  if (has_gmu(*config_.chip)) {
    using ListStatus = adreno_gmu::AdrenoGmuPowerUpList::Status;
    const ListStatus list = buffers_.power_up_list().set_perfcounter(map_, time_, r.aperture, r.select, countable, false);
    if (list == ListStatus::Busy) [[unlikely]] return PerfStatus::Busy;
    if (list == ListStatus::Full || list == ListStatus::TooLarge) [[unlikely]] return PerfStatus::Full;
    if (list != ListStatus::Ok) [[unlikely]] return PerfStatus::NotPowered;   // not allocated or not filled: the CP was never started
  }
  if (r.pipe == Pipe::None) {
    map_.gpu_write(r.select, countable);   // a global select is not banked
  } else {
    write_pipe(map_, *config_.chip, r.pipe, r.select, countable);
  }
  return PerfStatus::Ok;
}

void AdrenoA7xxDevice::restore_perf_locked() {
  // After a power-up from slumber the CP restores nothing (10.5): every selection is programmed again, and the list re-checked.
  if (perf_count_ == 0) return;
  if (gmu_.hold_gx() != GxAccess::Held) [[unlikely]] {
    perf_restore_failures_ += perf_count_;
    return;
  }
  uint32_t kept = 0;
  for (uint32_t i = 0; i < perf_count_; ++i) {
    PerfRegisters r;
    const PerfSelection selection = perf_[i];
    if (perf_registers(*config_.chip, selection.group, selection.counter, &r) != PerfStatus::Ok ||
        program_perf_locked(r, selection.countable) != PerfStatus::Ok) [[unlikely]] {
      ++perf_restore_failures_;
      continue;
    }
    perf_[kept++] = selection;
  }
  perf_count_ = kept;
  if (kept != 0) {
    if (!has_gmu(*config_.chip) || !buffers_.power_up_list().restore_perfctr_cntl(map_)) map_.gpu_write(reg::gpu::kRbbmPerfctrCntl, 1);
  }
  gmu_.release_gx();
}

PerfStatus AdrenoA7xxDevice::select_perf_counter(uint32_t group, uint32_t counter, uint32_t countable) {
  PerfRegisters r;
  const PerfStatus check = perf_registers(*config_.chip, group, counter, &r);
  if (check != PerfStatus::Ok) [[unlikely]] return check;
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_ || !powered()) [[unlikely]] return PerfStatus::NotPowered;
  uint32_t index = perf_count_;
  for (uint32_t i = 0; i < perf_count_; ++i) index = perf_[i].group == group && perf_[i].counter == counter ? i : index;
  if (index == perf_count_ && perf_count_ == kMaxPerfSelections) [[unlikely]] return PerfStatus::Full;
  const GxAccess gx = gmu_.hold_gx();
  if (gx != GxAccess::Held) [[unlikely]] return gx == GxAccess::Timeout ? PerfStatus::GxTimeout : PerfStatus::NotPowered;
  const bool first = perf_count_ == 0;
  const PerfStatus status = program_perf_locked(r, countable);
  // Without a GMU there is no list to turn the counters on with its first entry.
  if (status == PerfStatus::Ok && first && !has_gmu(*config_.chip)) map_.gpu_write(reg::gpu::kRbbmPerfctrCntl, 1);
  gmu_.release_gx();
  if (status != PerfStatus::Ok) [[unlikely]] return status;
  perf_[index] = PerfSelection{static_cast<uint8_t>(group), static_cast<uint8_t>(counter), countable};
  perf_count_ += index == perf_count_;
  return PerfStatus::Ok;
}

PerfStatus AdrenoA7xxDevice::release_perf_counter(uint32_t group, uint32_t counter) {
  PerfRegisters r;
  const PerfStatus check = perf_registers(*config_.chip, group, counter, &r);
  if (check != PerfStatus::Ok) [[unlikely]] return check;
  kernel::ScopedMutex guard(control_);
  uint32_t index = perf_count_;
  for (uint32_t i = 0; i < perf_count_; ++i) index = perf_[i].group == group && perf_[i].counter == counter ? i : index;
  if (index == perf_count_) [[unlikely]] return PerfStatus::NotSelected;
  if (!started_ || lost_ || !powered()) [[unlikely]] return PerfStatus::NotPowered;
  const GxAccess gx = gmu_.hold_gx();
  if (gx != GxAccess::Held) [[unlikely]] return gx == GxAccess::Timeout ? PerfStatus::GxTimeout : PerfStatus::NotPowered;
  PerfStatus status = PerfStatus::Ok;
  if (has_gmu(*config_.chip)) {
    using ListStatus = adreno_gmu::AdrenoGmuPowerUpList::Status;
    const ListStatus list = buffers_.power_up_list().remove_perfcounter(map_, time_, r.aperture, r.select);
    // NotFound: a selection the last power-up could not put back; there is nothing to drop from the list.
    status = list == ListStatus::Busy ? PerfStatus::Busy : PerfStatus::Ok;
  } else if (perf_count_ == 1) {
    map_.gpu_write(reg::gpu::kRbbmPerfctrCntl, 0);
  }
  gmu_.release_gx();
  if (status != PerfStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = index; i + 1 < perf_count_; ++i) perf_[i] = perf_[i + 1];
  --perf_count_;
  return PerfStatus::Ok;
}

PerfStatus AdrenoA7xxDevice::read_perf_counter(uint32_t group, uint32_t counter, uint64_t* value) {
  PerfRegisters r;
  const PerfStatus check = perf_registers(*config_.chip, group, counter, &r, true);
  if (check != PerfStatus::Ok) [[unlikely]] return check;
  kernel::ScopedMutex guard(control_);
  if (!started_ || lost_ || !powered()) [[unlikely]] return PerfStatus::NotPowered;
  const GxAccess gx = gmu_.hold_gx();
  if (gx != GxAccess::Held) [[unlikely]] return gx == GxAccess::Timeout ? PerfStatus::GxTimeout : PerfStatus::NotPowered;
  // The counters are not banked: only their selects are. High, low, high until both high reads agree.
  bool ok = false;
  for (uint32_t i = 0; i < kSplitReadTries && !ok; ++i) {
    const uint32_t h1 = map_.gpu_read(r.counter + 1);
    const uint32_t l = map_.gpu_read(r.counter);
    const uint32_t h2 = map_.gpu_read(r.counter + 1);
    ok = h1 == h2;
    *value = uint64_t{h1} << 32 | l;
  }
  gmu_.release_gx();
  // Four torn reads in a row: a counter running at an impossible rate, or a dead bus. The value is not trustworthy.
  if (!ok) [[unlikely]] return PerfStatus::Unstable;
  return PerfStatus::Ok;
}

ParamStatus AdrenoA7xxDevice::query_param(Param param, uint64_t* value) {
  kernel::ScopedMutex guard(control_);
  if (!prepared_) [[unlikely]] return ParamStatus::NotReady;
  ParamState state;
  state.chip = config_.chip;
  state.speed_bin_fuse = config_.speed_bin_fuse;
  const adreno_gmu::FrequencyTable& table = gmu_.gpu_table();
  state.max_hz = table.count ? table.entry[table.count - 1].hz : 0;
  state.rings = buffers_.rings();
  state.faults = faults_;
  state.suspends = gmu_.suspends();
  state.process = gpu_memory_.process_range();
  state.ubwc = ubwc_;
  state.raytracing_fused = gmu_.raytracing_fused();
  state.prr = false;   // no PRR page is set up (section 17 HAS_PRR: the system SMMU driver would provide it, R1)
  state.map = powered() ? &map_ : nullptr;
  return adreno_a7xx::query_param(state, param, value);
}

}  // namespace hardware::adreno_a7xx
