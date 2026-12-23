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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFixup.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Kernel/Interrupts.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::Generation;

namespace {

// Interrupt bits that report progress, not errors (14).
constexpr uint32_t kProgressBits = reg::kInt0RbbmGpuIdle | reg::kInt0CpIb2Int | reg::kInt0CpIb1Int | reg::kInt0CpRbInt | reg::kInt0CpRbDoneTs |
                                   reg::kInt0CpVsDoneTs | reg::kInt0CpPsDoneTs | reg::kInt0CacheFlushTs;
constexpr uint32_t kAhbErrorClear = 1u << 4;   // RBBM_AHB_CMD (14)
constexpr uint64_t kGmemBaseParam = 0x100000;   // GET_PARAM GMEM_BASE before A6xx gen 3 (17)
constexpr uint64_t kUcheTrapBaseParam = 0xffff0000ffff0000ull;
// One ring and one scheduler priority level in this kernel: PRIORITIES = rings x priorities = 1.
constexpr uint64_t kPriorities = 1;

// A 64-bit counter of LO/HI registers that runs while it is read: HI, LO, HI again, retried when HI moved (6).
uint64_t read_counter64(driver::IRegisterSpace& regs, uint32_t lo_register, uint32_t hi_register) {
  uint32_t hi = regs.read32(reg::byte(hi_register)), lo = 0;
  for (uint32_t tries = 0; tries < 3; ++tries) {
    lo = regs.read32(reg::byte(lo_register));
    const uint32_t again = regs.read32(reg::byte(hi_register));
    if (again == hi) break;
    hi = again;
  }
  return (uint64_t{hi} << 32) | lo;
}

}  // namespace

uint32_t busy_permille(const GpuBusySample& before, const GpuBusySample& after) {
  if (after.time_us <= before.time_us || after.busy_cycles < before.busy_cycles || after.core_rate_hz == 0) [[unlikely]] return 0;
  const uint64_t busy = after.busy_cycles - before.busy_cycles;
  const uint64_t elapsed_us = after.time_us - before.time_us;
  // Cycles the core clock ran in the interval: rate x microseconds / 10^6, without overflowing the product.
  uint64_t possible = 0;
  if (__builtin_mul_overflow(after.core_rate_hz, elapsed_us, &possible)) {
    possible = (after.core_rate_hz / 1'000'000) * elapsed_us;
  } else {
    possible /= 1'000'000;
  }
  if (possible == 0) [[unlikely]] return 0;
  uint64_t scaled = 0;
  if (__builtin_mul_overflow(busy, uint64_t{1000}, &scaled)) return 1000;
  const uint64_t permille = scaled / possible;
  return permille > 1000 ? 1000 : static_cast<uint32_t>(permille);
}

const char* gpu_start_error_name(GpuStartError error) {
  static constexpr const char* kNames[] = {"none", "bad configuration", "no chip", "the GPU is behind an IOMMU this kernel has no driver for",
                                           "firmware missing or bad", "out of memory", "power-up failed", "hardware initialization failed",
                                           "the CP did not start"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* gpu_submit_error_name(GpuSubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "bad command buffer", "queue full", "no power", "ring stuck", "out of memory"};
  const uint8_t index = static_cast<uint8_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- Start and stop ---

GpuStartError AdrenoA4xxGpu::start(const Config& config) {
  if (started()) [[unlikely]] return GpuStartError::BadConfig;
  if (!config.allocator || !config.time || !config.registers || !config.resources || !config.firmware || !config.device) [[unlikely]]
    return GpuStartError::BadConfig;
  if (!config.chip) [[unlikely]] return GpuStartError::NoChip;
  if (config.iommu) [[unlikely]] return GpuStartError::NoIommu;
  config_ = config;
  allocators::IAllocator& allocator = *config.allocator;
  if (!build_power_plan(*config.device, *config.chip, &plan_)) [[unlikely]] return GpuStartError::BadConfig;
  // The operating points: the node's, else the part's (4). The GPU starts at the fastest point the cooling state allows.
  opps_ = config.opps;
  if (opps_.count == 0) catalog_opp_table(*config.chip, &opps_);
  if (opps_.count > kMaxOperatingPoints) [[unlikely]] return GpuStartError::BadConfig;
  cooling_ = cooling_ < opps_.count ? cooling_ : opps_.count - 1;
  level_ = cooling_;
  scaling_ = config.frequency_scaling;
  have_sample_ = false;
  plan_.core_rate_hz = opps_.points[level_].hz;
  plan_.core_microvolts = opps_.points[level_].microvolts;
  queue_ = UniquePointer<Queue>::make(allocator);
  pm4_bytes_ = UniquePointer<ByteBuffer>::make(allocator, allocator);
  pfp_bytes_ = UniquePointer<ByteBuffer>::make(allocator, allocator);
  if (!queue_ || !pm4_bytes_ || !pfp_bytes_) [[unlikely]] {
    release_all();
    return GpuStartError::OutOfMemory;
  }
  // Firmware, once (8): kept for every power-up.
  if (!adreno_cs::read_firmware(*config.firmware, kPm4Firmware, *pm4_bytes_) || !adreno_cs::read_firmware(*config.firmware, kPfpFirmware, *pfp_bytes_) ||
      !pm4_.parse(pm4_bytes_->view()) || !pfp_.parse(pfp_bytes_->view())) [[unlikely]] {
    release_all();
    return GpuStartError::Firmware;
  }
  // The ring (32 KiB) and the shared block, below 4 GiB: their GPU addresses are their bus addresses (no IOMMU).
  if (!ring_memory_.allocate(allocator, kRingBytes, 4096, driver::DmaZone::Below4G) ||
      !memptrs_memory_.allocate(allocator, 4096, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
    release_all();
    return GpuStartError::OutOfMemory;
  }
  if (ring_memory_.bus() + kRingBytes > kGpuVaEnd || memptrs_memory_.bus() + 4096 > kGpuVaEnd ||
      !ring_.attach(ring_memory_.view().first(kRingBytes), ring_memory_.bus()) ||
      !memptrs_.attach(memptrs_memory_.view().first(adreno_cs::kMemptrsBytes), memptrs_memory_.bus())) [[unlikely]] {
    release_all();
    return GpuStartError::OutOfMemory;
  }
  if (config.chip->power_on_fixup && !build_fixup()) [[unlikely]] {
    release_all();
    return GpuStartError::OutOfMemory;
  }
  head_ = 0;
  __atomic_store_n(&pending_count_, 0u, __ATOMIC_RELEASE);
  stats_ = GpuStatistics();
  busy_base_ = 0;
  last_always_on_ = 0;
  broken_ = false;
  suspended_ = false;
  stopping_ = false;
  __atomic_store_n(&irq_bits_, 0u, __ATOMIC_RELEASE);
  (void)work_.start("adreno-a4xx", &work_routine, this);   // (no thread: poll() pumps it)
  attached_ = config.interrupts && config.has_interrupt &&
              config.interrupts->attach(config.interrupt, config.level, config.active_high, &interrupt_routine, this, "adreno-a4xx");
  {
    kernel::ScopedMutex guard(mutex_);
    // Power up and run the start sequence once, so that a GPU that does not answer is found here.
    if (!power_on_locked()) [[unlikely]] {
      const GpuStartError error = power_failure_ != PowerStep::None ? GpuStartError::Power
                                  : (init_failure_ == InitError::NotIdle || init_failure_ == InitError::Stream || init_failure_ == InitError::Firmware)
                                      ? GpuStartError::Cp
                                  : init_failure_ == InitError::OutOfMemory ? GpuStartError::OutOfMemory
                                                                             : GpuStartError::Init;
      release_all();
      return error;
    }
    accepting_ = true;
    __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  }
  if (config.threads) housekeeping_ = kernel::spawn(&housekeeping_main, this, "adreno-a4xx-hk");
  return GpuStartError::None;
}

void AdrenoA4xxGpu::stop() {
  if (!started()) return;
  {
    kernel::ScopedMutex guard(mutex_);
    accepting_ = false;
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  }
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    fail_all_locked();
    power_off_locked();
    __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  }
  release_all();
}

void AdrenoA4xxGpu::release_all() {
  if (attached_) {
    config_.interrupts->detach(config_.interrupt, &interrupt_routine, this);
    attached_ = false;
  }
  work_.stop();
  ring_ = adreno_cs::Ring();
  memptrs_ = adreno_cs::Memptrs();
  ring_memory_.release();
  memptrs_memory_.release();
  fixup_memory_.release();
  fixup_dwords_ = 0;
  fixup_pending_ = false;
  pm4_ = adreno_cs::FirmwareImage();
  pfp_ = adreno_cs::FirmwareImage();
  pm4_bytes_ = UniquePointer<ByteBuffer>();
  pfp_bytes_ = UniquePointer<ByteBuffer>();
  queue_ = UniquePointer<Queue>();
  crash_dump_ = UniquePointer<CrashDump>();
  __atomic_store_n(&pending_count_, 0u, __ATOMIC_RELEASE);
}

bool AdrenoA4xxGpu::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || suspended_) return true;
  accepting_ = false;
  // Let the ring drain (the routine retires from the fence word itself, so the deferred work is not needed meanwhile).
  for (uint64_t waited = 0; (pending_count_ > 0 || !gpu_idle_locked()) && powered_ && waited < kSuspendDrainUs; waited += 1000) {
    service_locked();
    if (pending_count_ > 0 || !gpu_idle_locked()) config_.time->delay_us(1000);
  }
  service_locked();
  if (pending_count_ > 0 || !gpu_idle_locked()) [[unlikely]] {
    accepting_ = !broken_;
    return false;
  }
  power_off_locked();
  suspended_ = true;
  return true;
}

void AdrenoA4xxGpu::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  suspended_ = false;
  accepting_ = !broken_;   // (powered up again by the next submission)
}

// --- Power ---

bool AdrenoA4xxGpu::power_on_locked() {
  if (powered_) return true;
  power_failure_ = PowerStep::None;
  init_failure_ = InitError::None;
  PowerStep step = PowerStep::None;
  if (!power_up(plan_, *config_.resources, *config_.registers, *config_.time, &step)) [[unlikely]] {
    power_failure_ = step;
    return false;
  }
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++stats_.power_ups;
  interrupt_mask_ = kInterruptMask;
  if (!hardware_start_locked()) [[unlikely]] {
    power_off_locked();
    return false;
  }
  idle_since_us_ = last_progress_us_ = config_.time->now_us();
  return true;
}

void AdrenoA4xxGpu::power_off_locked() {
  if (!powered_) return;
  bank_busy_counter_locked();   // (the counters are lost with the power)
  have_sample_ = false;         // frequency scaling stops first (15); the next power-up starts a new interval
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  // An interrupt routine that saw the GPU powered may still be reading it: let it finish before the clocks stop.
  while (__atomic_load_n(&in_interrupt_, __ATOMIC_ACQUIRE) != 0) kernel::cpu_relax();
  config_.registers->write32(reg::byte(reg::kCpMeCntl), adreno_cs::kMeCntlHalt);
  power_down(plan_, *config_.resources, *config_.registers);
  ++stats_.power_downs;
}

bool AdrenoA4xxGpu::hardware_start_locked(bool rams_kept) {
  const MicrocodeLoad load = choose_microcode_load(*config_.chip, pm4_, pfp_, rams_kept);
  InitParams init;
  init.chip = config_.chip;
  init.gmem_base = config_.gmem_base;
  init.iommu = IommuKind::None;
  init.interrupt_mask = interrupt_mask_;
  init.bootstrap = load == MicrocodeLoad::Bootstrap;
  init.sptp_hardware_collapse = config_.sptp_hardware_collapse;
  init_failure_ = init_hardware(*config_.registers, init);
  if (init_failure_ != InitError::None) [[unlikely]] return false;
  CpStartParams cp;
  cp.ring = &ring_;
  cp.memptrs = &memptrs_;
  cp.pm4 = &pm4_;
  cp.pfp = &pfp_;
  // Everything after the last fence signalled is either replayed or was never sent: a later value in memory is stale (7 step 18).
  cp.last_fence_issued = static_cast<uint32_t>(timeline_.last_signalled());
  cp.error_checking = true;
  cp.load = load;
  cp.chip = config_.chip;
  init_failure_ = start_cp(*config_.registers, *config_.allocator, cp, *config_.time);
  last_load_ = load;
  if (init_failure_ == InitError::None) ++stats_.microcode_loads[static_cast<uint8_t>(load)];
  // init_hardware leaves peak-power detection in its non-turbo state (throttle masked); at the turbo level unmask it as a level change does (15).
  if (init_failure_ == InitError::None && level_ == 0) peak_power_level_change(*config_.registers, *config_.chip, true);
  have_context_ = false;
  last_seen_fence_ = memptrs_.fence();
  fixup_pending_ = fixup_dwords_ != 0;   // (the first submission after every power-up and reset)
  return init_failure_ == InitError::None;
}

bool AdrenoA4xxGpu::build_fixup() {
  List<uint32_t> words(*config_.allocator);
  adreno_cs::StreamWriter writer(Generation::A4xx, words);
  write_power_on_fixup(writer);
  if (!writer.ok()) [[unlikely]] return false;
  const ArrayView<uint32_t> view = words.view();
  if (!fixup_memory_.allocate(*config_.allocator, view.size() * 4, 4096, driver::DmaZone::Below4G) ||
      fixup_memory_.bus() > kGpuVaEnd - fixup_memory_.size()) [[unlikely]] {
    fixup_memory_.release();
    return false;
  }
  const ByteView bytes = fixup_memory_.view();
  for (uint64_t i = 0; i < view.size(); ++i)
    for (uint32_t k = 0; k < 4; ++k) bytes[i * 4 + k] = static_cast<uint8_t>(view[i] >> (8 * k));   // (little-endian, as the CP reads it)
  fixup_memory_.clean();
  fixup_dwords_ = static_cast<uint32_t>(view.size());
  return true;
}

// --- Buffers ---

bool AdrenoA4xxGpu::create_buffer(uint64_t bytes, GpuBuffer* out) {
  if (!started() || bytes == 0 || bytes > kGpuVaEnd) [[unlikely]] return false;
  GpuBuffer buffer;
  if (!buffer.memory.allocate(*config_.allocator, bytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] return false;
  if (buffer.memory.bus() > kGpuVaEnd - buffer.memory.size()) [[unlikely]] return false;   // (Below4G guarantees it; a 32-bit address must hold)
  buffer.gpu = static_cast<uint32_t>(buffer.memory.bus());
  buffer.memory.clean();   // (zeroed by the CPU: make that what the GPU sees)
  *out = util::move(buffer);
  return true;
}

void AdrenoA4xxGpu::destroy_buffer(GpuBuffer* buffer) {
  buffer->memory.release();
  buffer->gpu = 0;
}

// --- Submission (10) ---

GpuSubmitError AdrenoA4xxGpu::write_submission_locked(const Pending& pending) {
  const uint32_t seqno = static_cast<uint32_t>(pending.fence);
  const GpuSubmit& s = pending.submit;
  List<uint32_t> stream(*config_.allocator);
  adreno_cs::StreamWriter writer(Generation::A4xx, stream);
  const bool restore = !have_context_ || s.context != last_context_;
  if (fixup_pending_) {
    // The power-on fixup (15), with register protection off around it.
    writer.set_protected_mode(false);
    writer.indirect_buffer_with(adreno_cs::op::kCpIndirectBuffer, fixup_memory_.bus(), fixup_dwords_);
    writer.filler();
    writer.set_protected_mode(true);
  }
  for (uint32_t i = 0; i < s.count; ++i) {
    const CommandBuffer& buffer = s.buffers[i];
    if (buffer.type == CommandBufferType::IbTarget) continue;
    if (buffer.type == CommandBufferType::ContextRestore && !restore) continue;
    writer.indirect_buffer_with(adreno_cs::op::kCpIndirectBuffer, buffer.gpu, buffer.dwords);   // 0x3f: CP_INDIRECT_BUFFER_PFE
    writer.filler();
  }
  writer.write_register(reg::kCpScratch(2), seqno);
  writer.event_write(adreno_cs::event::kHlsqFlush);
  writer.wait_for_idle();
  writer.event_write(adreno_cs::event::kCacheFlushTs, true, memptrs_.address_of(adreno_cs::kMemptrsFence), seqno);
  if (!writer.ok()) [[unlikely]] return writer.error() == adreno_cs::WriterError::OutOfMemory ? GpuSubmitError::OutOfMemory : GpuSubmitError::BadBuffer;
  adreno_cs::MmioRptrReader rptr(*config_.registers, reg::kCpRbRptr);
  // Space for the whole submission first, so that a ring that does not drain leaves nothing half written.
  if (stream.view().size() > ring_.size_dwords() - 1) [[unlikely]] return GpuSubmitError::BadBuffer;
  if (ring_.reserve(static_cast<uint32_t>(stream.view().size()), rptr, *config_.time) != adreno_cs::RingStatus::Ok) [[unlikely]] return GpuSubmitError::RingStuck;
  if (ring_.write_stream(Generation::A4xx, stream.view(), rptr, *config_.time) != adreno_cs::RingStatus::Ok) [[unlikely]] return GpuSubmitError::RingStuck;
  // Write barrier (the commit cleans the ring and fences), then WPTR.
  adreno_cs::WptrDoorbell doorbell(*config_.registers, Generation::A4xx, *config_.time);
  if (doorbell.ring(ring_.commit()) != adreno_cs::WptrStatus::Written) [[unlikely]] return GpuSubmitError::RingStuck;
  last_context_ = s.context;
  have_context_ = true;
  fixup_pending_ = false;
  return GpuSubmitError::None;
}

GpuSubmitError AdrenoA4xxGpu::submit(const GpuSubmit& s, uint64_t* fence) {
  if (s.count == 0 || s.count > kMaxCommandBuffers) [[unlikely]] return GpuSubmitError::BadBuffer;
  for (uint32_t i = 0; i < s.count; ++i) {
    const CommandBuffer& b = s.buffers[i];
    const uint8_t type = static_cast<uint8_t>(b.type);
    if ((b.gpu & 3) != 0 || b.gpu == 0 || b.dwords == 0 || b.dwords > kMaxIbDwords || type < 1 || type > 3 ||
        uint64_t{b.gpu} + uint64_t{b.dwords} * 4 > kGpuVaEnd) [[unlikely]]
      return GpuSubmitError::BadBuffer;
  }
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_ || suspended_ || broken_) [[unlikely]] return GpuSubmitError::Stopped;
  if (pending_count_ == kMaxInflight) retire_locked();
  if (pending_count_ == kMaxInflight) [[unlikely]] return GpuSubmitError::QueueFull;
  if (!powered_ && !power_on_locked()) [[unlikely]] return GpuSubmitError::NoPower;
  Pending& slot = queue_->entries[(head_ + pending_count_) % kMaxInflight];
  slot.fence = timeline_.last_created() + 1;   // (fences are only created here, under the mutex)
  slot.submit = s;
  const GpuSubmitError error = write_submission_locked(slot);
  if (error != GpuSubmitError::None) [[unlikely]] return error;
  const uint64_t created = timeline_.create();
  (void)created;
  if (pending_count_ == 0) last_progress_us_ = config_.time->now_us();
  __atomic_store_n(&pending_count_, pending_count_ + 1, __ATOMIC_RELEASE);
  ++stats_.submits;
  *fence = slot.fence;
  return GpuSubmitError::None;
}

driver::FenceStatus AdrenoA4xxGpu::wait(uint64_t fence, uint64_t timeout_us) {
  if (fence == 0 || fence > timeline_.last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  for (;;) {
    const driver::FenceStatus status = timeline_.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t left = timeout_us - waited;
    if (housekeeping_ && attached_ && work_.threaded()) {
      // (the interrupt, its thread and the housekeeping thread do the work; this thread only sleeps)
      const uint64_t slice = left < kHousekeepingUs ? left : kHousekeepingUs;
      (void)timeline_.wait(fence, slice);
      waited += slice;
    } else {
      poll();
      if (timeline_.finished(fence)) continue;
      const uint64_t slice = left < 100 ? left : 100;
      config_.time->delay_us(slice);
      waited += slice;
    }
  }
}

// --- Completion and interrupts (10, 14) ---

bool AdrenoA4xxGpu::interrupt_routine(void* context) {
  AdrenoA4xxGpu* self = static_cast<AdrenoA4xxGpu*>(context);
  __atomic_add_fetch(&self->in_interrupt_, 1u, __ATOMIC_ACQ_REL);
  bool handled = false;
  if (__atomic_load_n(&self->powered_, __ATOMIC_ACQUIRE)) {
    driver::IRegisterSpace& regs = *self->config_.registers;
    const uint32_t status = regs.read32(reg::byte(reg::kRbbmInt0Status));
    // (all-ones: the GPU is not answering; leave the line to whoever shares it)
    if (status != 0 && status != 0xFFFFFFFFu) {
      regs.write32(reg::byte(reg::kRbbmIntClearCmd), status);
      // MISC_HANG_DETECT: every GPU interrupt off until recovery has run (KGSL, 14).
      if (status & reg::kInt0MiscHangDetect) regs.write32(reg::byte(reg::kRbbmInt0Mask), 0);
      __atomic_or_fetch(&self->irq_bits_, status, __ATOMIC_ACQ_REL);
      self->work_.signal();
      handled = true;
    }
  }
  __atomic_sub_fetch(&self->in_interrupt_, 1u, __ATOMIC_ACQ_REL);
  return handled;
}

void AdrenoA4xxGpu::work_routine(void* context) {
  AdrenoA4xxGpu* self = static_cast<AdrenoA4xxGpu*>(context);
  kernel::ScopedMutex guard(self->mutex_);
  self->service_locked();
}

void AdrenoA4xxGpu::service_locked() {
  const uint32_t bits = __atomic_exchange_n(&irq_bits_, 0u, __ATOMIC_ACQ_REL);
  if (bits) {
    ++stats_.interrupts;
    handle_errors_locked(bits);
  }
  if (!powered_) return;
  retire_locked();
  if (bits & reg::kInt0MiscHangDetect) recover_locked();
}

void AdrenoA4xxGpu::handle_errors_locked(uint32_t bits) {
  const uint32_t errors = bits & ~kProgressBits;
  if (errors == 0) return;
  stats_.last_error_bits = errors;
  driver::IRegisterSpace& regs = *config_.registers;
  const bool on = powered_;
  if (errors & reg::kInt0RbbmAhbError) {
    ++stats_.ahb_errors;
    if (on) {
      stats_.last_ahb_error = regs.read32(reg::byte(reg::kRbbmAhbErrorStatus));
      regs.write32(reg::byte(reg::kRbbmAhbCmd), kAhbErrorClear);
    }
  }
  if (errors & reg::kInt0CpRegProtectFault) {
    ++stats_.protect_faults;
    if (on) stats_.last_protect_status = regs.read32(reg::byte(reg::kCpProtectStatus));
  }
  if (errors & reg::kInt0CpHwFault) {
    ++stats_.hw_faults;
    if (on) {
      stats_.last_hw_fault = regs.read32(reg::byte(reg::kCpHwFault));
      // It can repeat without end: masked until the next reset (KGSL, 14).
      interrupt_mask_ &= ~reg::kInt0CpHwFault;
      if ((bits & reg::kInt0MiscHangDetect) == 0) regs.write32(reg::byte(reg::kRbbmInt0Mask), interrupt_mask_);
    }
  }
  if (errors & reg::kInt0MiscHangDetect) ++stats_.hang_detect_interrupts;
  const uint32_t others = errors & ~(reg::kInt0RbbmAhbError | reg::kInt0CpRegProtectFault | reg::kInt0CpHwFault | reg::kInt0MiscHangDetect);
  stats_.other_errors += static_cast<uint32_t>(__builtin_popcount(others));
}

void AdrenoA4xxGpu::retire_locked() {
  if (!memptrs_.valid()) [[unlikely]] return;
  memptrs_.invalidate();
  const uint32_t done = memptrs_.fence();
  const uint64_t now = config_.time->now_us();
  if (done != last_seen_fence_) {
    last_seen_fence_ = done;
    last_progress_us_ = now;
  }
  while (pending_count_ > 0) {
    const Pending& oldest = queue_->entries[head_];
    if (!adreno_cs::fence_passed(done, static_cast<uint32_t>(oldest.fence))) break;
    timeline_.signal(oldest.fence);
    head_ = (head_ + 1) % kMaxInflight;
    __atomic_store_n(&pending_count_, pending_count_ - 1, __ATOMIC_RELEASE);
    ++stats_.retired;
    last_progress_us_ = now;
    if (pending_count_ == 0) idle_since_us_ = now;
  }
}

void AdrenoA4xxGpu::fail_all_locked() {
  while (pending_count_ > 0) {
    timeline_.signal(queue_->entries[head_].fence, true);
    head_ = (head_ + 1) % kMaxInflight;
    __atomic_store_n(&pending_count_, pending_count_ - 1, __ATOMIC_RELEASE);
    ++stats_.failed;
  }
}

// --- Hang detection and recovery (10, 15) ---

void AdrenoA4xxGpu::recover_locked() {
  ++stats_.hangs;
  driver::IRegisterSpace& regs = *config_.registers;
  for (uint32_t i = 0; i < 8; ++i) stats_.scratch[i] = regs.read32(reg::byte(reg::kCpScratch(i)));
  // The state at the hang, before anything below changes it (15). A dump not yet taken is replaced by the newer one.
  if (config_.crash_dumps) {
    UniquePointer<CrashDump> dump = UniquePointer<CrashDump>::make(*config_.allocator, *config_.allocator);
    if (dump && dump->capture(regs, *config_.chip, config_.shader_memory)) {
      ++stats_.crash_dumps;
    } else {
      ++stats_.crash_dump_failures;
    }
    if (dump && !dump->empty()) crash_dump_ = util::move(dump);
  }
  // What finished before the hang still counts; the oldest submission left is the one the GPU hung on.
  retire_locked();
  if (pending_count_ > 0) {
    const uint64_t hung = queue_->entries[head_].fence;
    timeline_.signal(hung, true);
    head_ = (head_ + 1) % kMaxInflight;
    __atomic_store_n(&pending_count_, pending_count_ - 1, __ATOMIC_RELEASE);
    ++stats_.failed;
    // The fence word moves past it, as if it had finished (Linux advances the fence by one).
    memptrs_.set_fence(static_cast<uint32_t>(hung));
    memptrs_.clean();
  }
  interrupt_mask_ = kInterruptMask;
  // 1. Soft reset with the power kept on, when the bus drains.
  bool ok = false;
  if (halt_vbif(regs, *config_.time)) {
    bank_busy_counter_locked();   // (the soft reset clears the counters)
    soft_reset(regs);
    ++stats_.soft_resets;
    // The instruction RAMs keep their contents over a soft reset: a warm start reloads only the jump tables (8, 15).
    ok = sptp_power_up(regs, *config_.chip, *config_.time) && hardware_start_locked(true);
  }
  // 2. Otherwise a full power cycle, up to five times 20 ms apart.
  for (uint32_t attempt = 0; !ok && attempt < kResetRetries; ++attempt) {
    if (attempt > 0) config_.time->delay_us(kResetRetryDelayUs);
    ++stats_.power_cycles;
    power_off_locked();
    ok = power_on_locked();
  }
  if (!ok) [[unlikely]] {
    ++stats_.recovery_failures;
    __atomic_store_n(&broken_, true, __ATOMIC_RELEASE);
    accepting_ = false;
    fail_all_locked();
    power_off_locked();
    return;
  }
  ++stats_.recoveries;
  // 3. Everything still pending goes into the fresh ring again, in order.
  for (uint32_t i = 0; i < pending_count_; ++i) {
    if (write_submission_locked(queue_->entries[(head_ + i) % kMaxInflight]) != GpuSubmitError::None) [[unlikely]] {
      fail_all_locked();
      break;
    }
  }
  const uint64_t now = config_.time->now_us();
  last_progress_us_ = now;
  if (pending_count_ == 0) idle_since_us_ = now;
}

void AdrenoA4xxGpu::poll() {
  if (!started()) return;
  // Polling mode: the interrupt routine, run by hand.
  if (!attached_ && interrupt_routine(this)) {
    kernel::ScopedMutex guard(mutex_);
    ++stats_.polled_interrupts;
  }
  if (!work_.threaded()) (void)work_.pump();
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_) return;
  service_locked();
  if (!powered_) return;
  const uint64_t now = config_.time->now_us();
  if (pending_count_ > 0 && now - last_progress_us_ >= uint64_t{kHangCheckMs} * 1000) {
    recover_locked();
  } else if (pending_count_ == 0 && now - idle_since_us_ >= kAutosuspendUs && gpu_idle_locked()) {
    power_off_locked();   // runtime suspend (15); the next submission powers up and re-initializes
  } else {
    frequency_tick_locked(now);
  }
}

void AdrenoA4xxGpu::housekeeping_main(void* context) {
  AdrenoA4xxGpu* self = static_cast<AdrenoA4xxGpu*>(context);
  while (!__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) {
    self->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

// --- GET_PARAM (17) ---

ParamStatus AdrenoA4xxGpu::get_param(GpuParam param, uint64_t* value) {
  if (!started()) [[unlikely]] return ParamStatus::NoPower;
  const ChipInfo& chip = *config_.chip;
  switch (param) {
    case GpuParam::GpuId: *value = chip.revn; return ParamStatus::Ok;
    case GpuParam::GmemSize: *value = chip.gmem_bytes; return ParamStatus::Ok;
    case GpuParam::ChipId: *value = chip.chip_id; return ParamStatus::Ok;
    case GpuParam::MaxFrequency: *value = opps_.points[0].hz; return ParamStatus::Ok;   // the fast rate, whatever the level now
    case GpuParam::GmemBase: *value = kGmemBaseParam; return ParamStatus::Ok;
    case GpuParam::Priorities: *value = kPriorities; return ParamStatus::Ok;
    case GpuParam::PageTable: *value = 0; return ParamStatus::Ok;
    case GpuParam::Raytracing: *value = 0; return ParamStatus::Ok;
    case GpuParam::UcheTrapBase: *value = kUcheTrapBaseParam; return ParamStatus::Ok;
    case GpuParam::HasPrr: *value = 0; return ParamStatus::Ok;
    case GpuParam::Aqe: *value = 0; return ParamStatus::Ok;
    case GpuParam::VaStart:
    case GpuParam::VaSize: return ParamStatus::Invalid;   // no per-process page tables
    case GpuParam::HighestBankBit:
    case GpuParam::UbwcSwizzle:
    case GpuParam::MacrotileMode: return ParamStatus::NotFound;   // no UBWC
    case GpuParam::Faults: {
      kernel::ScopedMutex guard(mutex_);
      *value = stats_.hangs;
      return ParamStatus::Ok;
    }
    case GpuParam::Suspends: {
      kernel::ScopedMutex guard(mutex_);
      *value = stats_.power_downs;
      return ParamStatus::Ok;
    }
    case GpuParam::Timestamp: {
      kernel::ScopedMutex guard(mutex_);
      if (broken_ || (!powered_ && !power_on_locked())) [[unlikely]] return ParamStatus::NoPower;
      // RBBM_PERFCTR_CP_0, the free-running GPU clock counter.
      *value = read_counter64(*config_.registers, reg::kRbbmPerfctrCp0Lo, reg::kRbbmPerfctrCp0Hi);
      idle_since_us_ = pending_count_ == 0 ? config_.time->now_us() : idle_since_us_;
      return ParamStatus::Ok;
    }
  }
  return ParamStatus::Invalid;
}

bool AdrenoA4xxGpu::gpu_idle_locked() {
  // With SP/TP hardware power collapse on, the GPU counts as idle only once the hardware has powered SP/TP down (KGSL, 15).
  return !powered_ || sptp_idle(*config_.registers, *config_.chip);
}

// --- Busy statistics for frequency scaling (15) ---

void AdrenoA4xxGpu::bank_busy_counter_locked() {
  if (!powered_) return;
  driver::IRegisterSpace& regs = *config_.registers;
  busy_base_ += read_counter64(regs, reg::kRbbmPerfctrRbbm1Lo, reg::kRbbmPerfctrRbbm1Hi);
  last_always_on_ = read_counter64(regs, reg::kRbbmAlwaysonCounterLo, reg::kRbbmAlwaysonCounterHi);
}

GpuBusySample AdrenoA4xxGpu::busy_sample() {
  kernel::ScopedMutex guard(mutex_);
  return busy_sample_locked();
}

GpuBusySample AdrenoA4xxGpu::busy_sample_locked() {
  GpuBusySample sample;
  sample.time_us = config_.time ? config_.time->now_us() : 0;
  sample.core_rate_hz = plan_.core_rate_hz;
  sample.busy_cycles = busy_base_;
  sample.always_on = last_always_on_;
  sample.powered = started_ && powered_;
  if (sample.powered) {
    driver::IRegisterSpace& regs = *config_.registers;
    sample.busy_cycles += read_counter64(regs, reg::kRbbmPerfctrRbbm1Lo, reg::kRbbmPerfctrRbbm1Hi);
    sample.always_on = read_counter64(regs, reg::kRbbmAlwaysonCounterLo, reg::kRbbmAlwaysonCounterHi);
  }
  return sample;
}

// --- Frequency scaling (4, 15) ---

void AdrenoA4xxGpu::frequency_tick_locked(uint64_t now) {
  if (!scaling_ || !powered_ || opps_.count < 2) return;
  if (!have_sample_) {
    last_sample_ = busy_sample_locked();
    have_sample_ = true;
    return;
  }
  if (now - last_sample_.time_us < kFrequencySampleUs) return;
  const GpuBusySample sample = busy_sample_locked();
  const uint32_t load = busy_permille(last_sample_, sample);
  last_sample_ = sample;
  const uint32_t level = choose_level(opps_, level_, load, cooling_);
  if (level != level_) (void)set_level_locked(level);   // (a refusal is counted; the next sample tries again)
}

bool AdrenoA4xxGpu::set_level_locked(uint32_t level) {
  if (level >= opps_.count) [[unlikely]] return false;
  if (level == level_) return true;
  const OperatingPoint& from = opps_.points[level_];
  const OperatingPoint& to = opps_.points[level];
  if (!powered_) {
    // Powered down: the next power-up sets the clock and the votes at this point.
    level_ = level;
    plan_.core_rate_hz = to.hz;
    plan_.core_microvolts = to.microvolts;
    return true;
  }
  driver::IResourceControl& resources = *config_.resources;
  const driver::PlatformDevice& device = *config_.device;
  const bool faster = to.hz > from.hz;
  PowerPlan next = plan_;
  next.core_rate_hz = to.hz;
  next.core_microvolts = to.microvolts;
  // Faster: more bandwidth before the clock rises. Slower: the clock first, then the smaller votes. A refused step puts back what was changed.
  if (faster) {
    const uint32_t kbps = bandwidth_kbps(to.hz);
    for (uint32_t i = 0; i < plan_.path_count; ++i) {
      if (resources.set_bandwidth(device, plan_.paths[i], kbps, kbps) != driver::ResourceStatus::Ok) [[unlikely]] {
        const uint32_t old = bandwidth_kbps(from.hz);
        for (uint32_t k = i + 1; k > 0; --k) (void)resources.set_bandwidth(device, plan_.paths[k - 1], old, old);
        ++stats_.frequency_failures;
        return false;
      }
    }
  }
  if (set_core_rate(next, resources) != driver::ResourceStatus::Ok) [[unlikely]] {
    if (faster) {
      const uint32_t old = bandwidth_kbps(from.hz);
      for (uint32_t i = plan_.path_count; i > 0; --i) (void)resources.set_bandwidth(device, plan_.paths[i - 1], old, old);
    }
    ++stats_.frequency_failures;
    return false;
  }
  if (!faster) {
    const uint32_t kbps = bandwidth_kbps(to.hz);
    // A smaller vote the platform refuses leaves the larger one standing: wasteful, not wrong, so the level change stands.
    for (uint32_t i = 0; i < plan_.path_count; ++i) (void)resources.set_bandwidth(device, plan_.paths[i], kbps, kbps);
  }
  // Peak-power detection follows the turbo level (A430 patch 1; nothing elsewhere).
  if ((level_ == 0) != (level == 0)) peak_power_level_change(*config_.registers, *config_.chip, level == 0);
  level_ = level;
  plan_.core_rate_hz = to.hz;
  plan_.core_microvolts = to.microvolts;
  ++stats_.frequency_changes;
  return true;
}

OppTable AdrenoA4xxGpu::operating_points() {
  kernel::ScopedMutex guard(mutex_);
  return opps_;
}

uint32_t AdrenoA4xxGpu::frequency_level() {
  kernel::ScopedMutex guard(mutex_);
  return level_;
}

bool AdrenoA4xxGpu::set_frequency_scaling(bool on) {
  kernel::ScopedMutex guard(mutex_);
  scaling_ = on;
  have_sample_ = false;
  if (on || !started_) return true;
  return set_level_locked(cooling_);
}

bool AdrenoA4xxGpu::set_cooling_state(uint32_t state) {
  kernel::ScopedMutex guard(mutex_);
  const uint32_t slowest = opps_.count == 0 ? 0 : opps_.count - 1;
  cooling_ = state < slowest ? state : slowest;
  if (!started_) return true;
  // Too fast for the new state: down to it now. Without scaling the GPU also comes back up to the fastest allowed level.
  if (level_ < cooling_ || (!scaling_ && level_ != cooling_)) return set_level_locked(cooling_);
  return true;
}

bool AdrenoA4xxGpu::boost_frequency() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !scaling_) return true;
  have_sample_ = false;
  return set_level_locked(cooling_);
}

uint32_t AdrenoA4xxGpu::cooling_state() {
  kernel::ScopedMutex guard(mutex_);
  return cooling_;
}

uint32_t AdrenoA4xxGpu::max_cooling_state() {
  kernel::ScopedMutex guard(mutex_);
  return opps_.count == 0 ? 0 : opps_.count - 1;
}

UniquePointer<CrashDump> AdrenoA4xxGpu::take_crash_dump() {
  kernel::ScopedMutex guard(mutex_);
  return util::move(crash_dump_);
}

GpuStatistics AdrenoA4xxGpu::statistics() {
  kernel::ScopedMutex guard(mutex_);
  return stats_;
}

}  // namespace hardware::adreno_a4xx
