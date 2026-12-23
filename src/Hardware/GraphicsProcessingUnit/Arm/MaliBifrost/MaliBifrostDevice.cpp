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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDevice.hpp"

namespace hardware::mali_bifrost {

namespace {
// Recoveries in a row without a chain finishing in between: then the GPU is given up (a reset that "works" but leaves an MMU that never goes idle).
constexpr uint32_t kMaxRecoveriesInRow = 4;
constexpr uint64_t kPolledWaitSliceUs = 100;
constexpr uint64_t kThreadedWaitSliceUs = 1'000;
}  // namespace

const char* device_start_error_name(DeviceStartError error) {
  static constexpr const char* kNames[] = {"none", "bad configuration", "reset failed", "not a Bifrost GPU", "no usable units", "AArch64 page tables needed",
                                           "out of memory"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* submit_error_name(SubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "lost", "bad context", "bad chain", "queue full", "power failed"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* chain_error_name(ChainError error) {
  static constexpr const char* kNames[] = {"none", "fault", "terminated", "timed out", "cancelled", "lost"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

const char* counter_error_name(CounterError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "lost", "bad context", "bad counter set", "busy", "not the owner", "buffer too small",
                                           "out of memory", "no address space", "power failed", "timed out", "MMU hung"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

// --- The order of completion. A slot's chains may end out of order (a soft-stopped chain resumes after the one queued behind it), but a fence timeline is
// signalled in order: every chain keeps an entry from submission until it ends, and entries leave from the front only.

bool MaliBifrostDevice::interrupt_driven(uint32_t which) const { return which < 3 && attached_[which]; }

DeviceStatistics MaliBifrostDevice::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  DeviceStatistics copy = statistics_;
  copy.job_interrupts = __atomic_load_n(&job_interrupts_, __ATOMIC_RELAXED);
  copy.mmu_interrupts = __atomic_load_n(&mmu_interrupts_, __ATOMIC_RELAXED);
  return copy;
}

uint32_t MaliBifrostDevice::busy_chains() const {
  uint32_t n = 0;
  for (const SlotQueue& q : queues_) n += q.outstanding;
  return n;
}

void MaliBifrostDevice::retire_in_order(uint32_t slot) {
  SlotQueue& q = queues_[slot];
  while (q.outstanding != 0) {
    Outstanding& front = q.order[q.order_head];
    if (front.state == OrderState::Running) break;
    const bool failed = front.state == OrderState::Failed;
    if (failed) {
      q.failure_fences[q.failure_next % driver::FenceTimeline::kRememberedFailures] = front.fence;
      q.failures[q.failure_next % driver::FenceTimeline::kRememberedFailures] = front.failure;
      ++q.failure_next;
    }
    q.timeline.signal(front.fence, failed);
    front = Outstanding();
    q.order_head = (q.order_head + 1) % kSlotQueueDepth;
    --q.outstanding;
  }
  if (busy_chains() == 0) idle_since_us_ = time_->now_us();
}

MaliBifrostDevice::Outstanding* MaliBifrostDevice::order_entry(uint32_t slot, uint64_t fence) {
  SlotQueue& q = queues_[slot];
  if (q.outstanding == 0) [[unlikely]] return nullptr;
  const uint64_t first = q.order[q.order_head].fence;
  if (fence < first || fence - first >= q.outstanding) [[unlikely]] return nullptr;
  return &q.order[(q.order_head + (fence - first)) % kSlotQueueDepth];
}

void MaliBifrostDevice::finish_chain(uint32_t slot, uint64_t fence) {
  Outstanding* entry = order_entry(slot, fence);
  if (!entry) [[unlikely]] return;
  entry->state = OrderState::Done;
  ++statistics_.chains_done;
  recoveries_in_row_ = 0;
  retire_in_order(slot);
}

void MaliBifrostDevice::fail_chain(uint32_t slot, uint64_t fence, ChainError error, uint32_t status) {
  Outstanding* entry = order_entry(slot, fence);
  if (!entry) [[unlikely]] return;
  entry->state = OrderState::Failed;
  entry->failure.error = error;
  entry->failure.status = status;
  ++statistics_.chains_failed;
  retire_in_order(slot);
}

ChainFailure MaliBifrostDevice::chain_failure(const JobHandle& handle) const {
  if (handle.slot >= kSubmitSlots || handle.fence == 0) return ChainFailure();
  kernel::ScopedMutex guard(mutex_);
  const SlotQueue& q = queues_[handle.slot];
  const uint32_t remembered = q.failure_next < driver::FenceTimeline::kRememberedFailures ? q.failure_next : driver::FenceTimeline::kRememberedFailures;
  for (uint32_t i = 0; i < remembered; ++i)
    if (q.failure_fences[i] == handle.fence) return q.failures[i];
  return ChainFailure();
}

// --- Bring-up

DeviceStartError MaliBifrostDevice::start(const DeviceConfig& config) {
  if (started()) return DeviceStartError::None;
  if (!config.allocator || !config.registers || !config.time || config.registers->length() < reg::kWindowBytes) [[unlikely]] return DeviceStartError::BadConfig;
  config_ = config;
  allocator_ = config.allocator;
  registers_ = config.registers;
  time_ = config.time;
  interrupts_ = config.interrupts;
  power_ = config.power;
  lost_ = false;
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  gpu_ = UniquePointer<MaliBifrostGpuControl>::make(*allocator_, *registers_, *time_);
  spaces_ = UniquePointer<MaliBifrostAddressSpaces>::make(*allocator_, *registers_, *time_);
  slots_ = UniquePointer<MaliBifrostJobSlots>::make(*allocator_, *registers_, *time_);
  contexts_ = UniquePointer<Hive<MaliBifrostContext>>::make(*allocator_, *allocator_);
  auto undo = [&](DeviceStartError error) {
    contexts_ = UniquePointer<Hive<MaliBifrostContext>>();
    slots_ = UniquePointer<MaliBifrostJobSlots>();
    spaces_ = UniquePointer<MaliBifrostAddressSpaces>();
    gpu_ = UniquePointer<MaliBifrostGpuControl>();
    return error;
  };
  if (!gpu_ || !spaces_ || !slots_ || !contexts_) [[unlikely]] return undo(DeviceStartError::OutOfMemory);

  // Step 6: the first reset (the part, and so its errata, is not known yet).
  gpu_->set_interrupt_attached(false);
  first_reset_ = gpu_->reset(0);
  if (first_reset_ == ResetResult::Failed || first_reset_ == ResetResult::ProtectedModeStuck) [[unlikely]] return undo(DeviceStartError::ResetFailed);
  // Step 7: identification and the feature registers.
  const Identification id = identify(decode_gpu_id(registers_->read32(reg::kGpuId)), config.reading);
  if (!id.model) [[unlikely]] return undo(DeviceStartError::NotBifrost);
  RawFeatures raw;
  read_raw_features(*registers_, has(id.features, Feature::CoherencyReg), &raw);
  const PropertiesError decoded = decode_properties(raw, config.reading, &properties_);
  if (decoded == PropertiesError::NotBifrost) [[unlikely]] return undo(DeviceStartError::NotBifrost);
  if (decoded != PropertiesError::None) [[unlikely]] return undo(DeviceStartError::Unusable);
  const uint32_t features = properties_.id.features;
  if (config.force_aarch64 && !has(features, Feature::Aarch64Mmu)) [[unlikely]] return undo(DeviceStartError::NoAarch64Mmu);
  page_format_ = config.force_aarch64 ? PageFormat::Aarch64 : PageFormat::MaliLpae;
  // Step 8: coherency; the configuration values of every power-on.
  coherency_ = choose_coherency(config.dma_coherent, raw.coherency_features);
  config_values_ = config_values(properties_, coherency_.protocol, config.overrides);
  counter_layout_ = mali_bifrost::counter_layout(properties_);
  slots_->configure(kSubmitSlots, has(features, Feature::JobchainDisambiguation), has(features, Feature::FlushReduction), properties_.raw.shader_present,
                    has(properties_.id.issues, Issue::Tmix8438));
  spaces_->configure(raw.as_present);

  kernel::ScopedMutex guard(mutex_);
  // Steps 11 to 13 (the reset just done stands for this one).
  if (!hardware_init(false)) [[unlikely]] {
    hardware_quiet();
    return undo(DeviceStartError::ResetFailed);
  }
  // Steps 10, 12 and 13: the lines. A missing or refused line is polled.
  const LineSetup* lines[3] = {&config.job, &config.mmu, &config.gpu};
  driver::InterruptRoutine routines[3] = {&job_line, &mmu_line, &MaliBifrostGpuControl::interrupt_routine};
  void* contexts[3] = {this, this, gpu_.get()};
  static constexpr const char* kNames[3] = {"mali-job", "mali-mmu", "mali-gpu"};
  for (uint32_t i = 0; i < 3; ++i) {
    attached_[i] = interrupts_ && lines[i]->present &&
                   interrupts_->attach(lines[i]->number, lines[i]->level, lines[i]->active_high, routines[i], contexts[i], kNames[i]);
  }
  gpu_->set_interrupt_attached(attached_[2]);
  (void)job_work_.start("mali-job", &job_work_routine, this);   // (no thread: poll() pumps it)
  (void)mmu_work_.start("mali-mmu", &mmu_work_routine, this);
  idle_since_us_ = time_->now_us();
  accepting_ = true;
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&housekeeping_, kernel::spawn(&housekeeping_main, this, "mali-bifrost"), __ATOMIC_RELEASE);
  return DeviceStartError::None;
}

bool MaliBifrostDevice::hardware_init(bool reset) {
  const uint32_t issues = properties_.id.issues;
  if (reset) {
    const ResetResult result = gpu_->reset(issues);
    if (result == ResetResult::Failed || result == ResetResult::ProtectedModeStuck) [[unlikely]] return false;
  }
  program_coherency(*registers_, coherency_.protocol, has(properties_.id.features, Feature::CoherencyReg));
  program_config(*registers_, config_values_);
  const PowerResult power = gpu_->power_on(static_cast<uint32_t>(properties_.raw.l2_present), properties_.core_mask,
                                           static_cast<uint32_t>(properties_.raw.tiler_present));
  if (!power.ok()) [[unlikely]] ++statistics_.power_timeouts;   // (logged, not fatal: section 7 step 11)
  spaces_->reset();
  slots_->forget();
  slots_->enable_interrupts();
  gpu_->set_quiet(false);
  spaces_->set_quiet(false);
  slots_->set_quiet(false);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  if (reset) counters_after_reset();
  return true;
}

void MaliBifrostDevice::hardware_quiet() {
  gpu_->set_quiet(true);
  spaces_->set_quiet(true);
  slots_->set_quiet(true);
  slots_->mask_interrupts();
  spaces_->mask_interrupts();
  registers_->write32(reg::kGpuIntMask, 0);
}

void MaliBifrostDevice::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) return;
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
    accepting_ = false;
  }
  if (kernel::Thread* thread = __atomic_load_n(&housekeeping_, __ATOMIC_ACQUIRE)) {
    (void)kernel::join(thread, 0);
    __atomic_store_n(&housekeeping_, nullptr, __ATOMIC_RELEASE);
  }
  {
    kernel::ScopedMutex guard(mutex_);
    if (powered_) {
      in_recovery_ = true;
      (void)slots_->quiesce(*this);   // (collected chains end as they ended; the rest are failed below)
      in_recovery_ = false;
    }
    fail_everything(ChainError::Lost);
    counters_release(powered_);
    for (MaliBifrostContext& context : *contexts_) {
      if (powered_) (void)spaces_->release(context.vm, true);
      context.vm.shutdown();
    }
    contexts_->clear();
    if (powered_) {
      hardware_quiet();
      (void)gpu_->power_off(static_cast<uint32_t>(properties_.raw.l2_present), properties_.core_mask, static_cast<uint32_t>(properties_.raw.tiler_present),
                            properties_.id.issues);
      __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
      if (power_) power_->runtime_suspend();
    }
  }
  const LineSetup* lines[3] = {&config_.job, &config_.mmu, &config_.gpu};
  driver::InterruptRoutine routines[3] = {&job_line, &mmu_line, &MaliBifrostGpuControl::interrupt_routine};
  void* contexts[3] = {this, this, gpu_.get()};
  for (uint32_t i = 0; i < 3; ++i) {
    if (attached_[i]) interrupts_->detach(lines[i]->number, routines[i], contexts[i]);
    attached_[i] = false;
  }
  job_work_.stop();
  mmu_work_.stop();
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  crash_dump_ = UniquePointer<ByteBuffer>();
  contexts_ = UniquePointer<Hive<MaliBifrostContext>>();
  slots_ = UniquePointer<MaliBifrostJobSlots>();
  spaces_ = UniquePointer<MaliBifrostAddressSpaces>();
  gpu_ = UniquePointer<MaliBifrostGpuControl>();
}

// --- Contexts and memory

MaliBifrostContext* MaliBifrostDevice::create_context() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || lost_ || contexts_->count() >= kMaxContexts) [[unlikely]] return nullptr;
  VmConfig vm;
  vm.format = page_format_;
  vm.coherent = config_.dma_coherent && coherency_.protocol != reg::kCoherencyNone;
  vm.va_bits = properties_.va_bits;
  vm.pa_bits = properties_.pa_bits;
  MaliBifrostContext* context = contexts_->emplace(*allocator_, vm);
  if (!context) [[unlikely]] return nullptr;
  if (!context->vm.initialize()) [[unlikely]] {
    (void)contexts_->erase(context);
    return nullptr;
  }
  return context;
}

void MaliBifrostDevice::flush_or_recover(MaliBifrostContext& context, VmRange range) {
  if (spaces_->flush(context.vm, range, powered_) != MmuStatus::Ok) [[unlikely]] recover(kSubmitSlots, 0);
}

VmError MaliBifrostDevice::create_buffer(MaliBifrostContext& context, uint64_t bytes, uint32_t flags, MaliBifrostBuffer** out) {
  *out = nullptr;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !contexts_->contains(&context) || context.dying) [[unlikely]] return VmError::NotReady;
  VmRange changed;
  const VmError error = context.vm.create_buffer(bytes, flags, out, &changed);
  if (error != VmError::None) return error;
  flush_or_recover(context, changed);
  return VmError::None;
}

void MaliBifrostDevice::destroy_buffer(MaliBifrostContext& context, MaliBifrostBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !contexts_->contains(&context)) [[unlikely]] return;
  VmRange changed;
  context.vm.destroy_buffer(buffer, &changed);
  flush_or_recover(context, changed);
}

void MaliBifrostDevice::destroy_context(MaliBifrostContext* context) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_ || !contexts_->contains(context)) [[unlikely]] return;
    context->dying = true;
    if (counters_.owner == context) counters_release(powered_);
    // Queued chains are failed at once; running ones are hard-stopped, each exactly (the other chain of the slot belongs to someone else).
    for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) {
      SlotQueue& q = queues_[slot];
      uint32_t kept = 0;
      for (uint32_t i = 0; i < q.count; ++i) {
        const Pending pending = q.queue[(q.head + i) % kSlotQueueDepth];
        if (pending.context == context) {
          --context->chains;
          fail_chain(slot, pending.fence, ChainError::Cancelled, 0);
          continue;
        }
        q.queue[(q.head + kept) % kSlotQueueDepth] = pending;
        ++kept;
      }
      q.count = kept;
      if (powered_) {
        for (uint32_t nth = slots_->in_flight(slot); nth-- > 0;) {
          const Chain* chain = slots_->chain(slot, nth);
          if (chain && chain->owner == context) slots_->hard_stop_chain(slot, nth, *this);
        }
      }
    }
  }
  // The hard-stopped chains end through the job interrupt; a GPU that does not stop them is reset by the chain timeout.
  const uint64_t deadline = time_->now_us() + 2 * kChainTimeoutUs;
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (context->chains == 0) break;
      if (time_->now_us() >= deadline) [[unlikely]] {
        recover(kSubmitSlots, 0);   // (its chains end Cancelled there)
        if (context->chains != 0) fail_everything(ChainError::Lost);
        break;
      }
    }
    if (!threaded()) poll();
    time_->delay_us(kPolledWaitSliceUs);
  }
  kernel::ScopedMutex guard(mutex_);
  if (spaces_->release(context->vm, powered_) != MmuStatus::Ok) [[unlikely]] recover(kSubmitSlots, 0);
  context->vm.shutdown();
  (void)contexts_->erase(context);
}

// --- Chains

SubmitError MaliBifrostDevice::submit(MaliBifrostContext& context, const Submission& submission, JobHandle* handle) {
  *handle = JobHandle();
  const uint32_t slot = submission.fragment ? 0 : 1;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return SubmitError::Stopped;
  if (lost_) [[unlikely]] return SubmitError::Lost;
  if (!accepting_) [[unlikely]] return SubmitError::Stopped;
  if (!contexts_->contains(&context) || context.dying) [[unlikely]] return SubmitError::BadContext;
  if (submission.head == 0 || (submission.head & (kJobAlignment - 1)) != 0 || !context.vm.translate(submission.head).has_value()) [[unlikely]]
    return SubmitError::BadChain;
  SlotQueue& q = queues_[slot];
  if (q.outstanding >= kSlotQueueDepth || q.count >= kSlotQueueDepth) return SubmitError::QueueFull;
  if (!powered_ && !runtime_resume_locked()) [[unlikely]] {
    lose_device();
    return SubmitError::PowerFailed;
  }
  Pending pending;
  pending.context = &context;
  pending.head = submission.head;
  pending.cycle_counter = submission.cycle_counter;
  // Section 10 step 6: LATEST_FLUSH_ID when the job is created (the GPU is powered here: an unpowered GPU would read 0, a full flush).
  pending.flush_id = has(properties_.id.features, Feature::FlushReduction) ? gpu_->latest_flush_id() : 0;
  pending.fence = q.timeline.create();
  Outstanding& entry = q.order[(q.order_head + q.outstanding) % kSlotQueueDepth];
  entry = Outstanding();
  entry.fence = pending.fence;
  ++q.outstanding;
  q.queue[(q.head + q.count) % kSlotQueueDepth] = pending;
  ++q.count;
  ++context.chains;
  handle->slot = slot;
  handle->fence = pending.fence;
  kick(slot);
  return SubmitError::None;
}

bool MaliBifrostDevice::push_front(uint32_t slot, const Pending& pending) {
  SlotQueue& q = queues_[slot];
  if (q.count >= kSlotQueueDepth) [[unlikely]] return false;
  q.head = (q.head + kSlotQueueDepth - 1) % kSlotQueueDepth;
  q.queue[q.head] = pending;
  ++q.count;
  return true;
}

void MaliBifrostDevice::kick(uint32_t slot) {
  if (!powered_ || in_recovery_ || lost_ || slot >= kSubmitSlots) return;
  SlotQueue& q = queues_[slot];
  while (q.count != 0 && !q.stopping) {
    Pending& pending = q.queue[q.head];
    if (!slots_->has_room(slot)) break;
    uint32_t as = 0;
    const BindStatus bound = spaces_->bind(pending.context->vm, &as);
    if (bound == BindStatus::NoAddressSpace) break;   // (a reference goes when a chain ends; kicked again then)
    if (bound == BindStatus::Hung) [[unlikely]] {
      recover(kSubmitSlots, 0);
      return;
    }
    Chain chain;
    chain.head = pending.head;
    chain.fence = pending.fence;
    chain.started_us = time_->now_us();
    chain.owner = pending.context;
    chain.as = as;
    chain.flush_id = pending.flush_id;
    chain.cycle_counter = pending.cycle_counter;
    if (pending.cycle_counter) gpu_->cycle_counter_get();
    if (!slots_->start(slot, chain)) [[unlikely]] {
      if (pending.cycle_counter) gpu_->cycle_counter_put();
      spaces_->put(as);
      break;
    }
    statistics_.chains_resubmitted += pending.resubmitted;
    q.head = (q.head + 1) % kSlotQueueDepth;
    --q.count;
  }
}

void MaliBifrostDevice::chain_ended(uint32_t slot, const Chain& chain, const ChainResult& result) {
  if (slot >= kSubmitSlots) [[unlikely]] return;
  MaliBifrostContext* context = static_cast<MaliBifrostContext*>(chain.owner);
  spaces_->put(chain.as);
  if (chain.cycle_counter) gpu_->cycle_counter_put();
  const bool guilty = in_recovery_ && slot == guilty_slot_ && chain.fence == guilty_fence_;
  // A chain that ends for good leaves its context's count; one that runs again keeps it.
  auto end = [&](bool failed, ChainError error, uint32_t status) {
    if (context && context->chains) --context->chains;
    if (failed) {
      fail_chain(slot, chain.fence, error, status);
    } else {
      finish_chain(slot, chain.fence);
    }
  };
  auto again = [&](uint64_t head) {
    Pending pending;
    pending.context = context;
    pending.head = head;
    pending.fence = chain.fence;
    pending.flush_id = 0;   // (a full start flush)
    pending.cycle_counter = chain.cycle_counter;
    pending.resubmitted = true;
    if (in_recovery_) {
      SlotQueue& q = queues_[slot];
      if (q.requeue_count < kMaxChainsPerSlot * 2) {
        q.requeue[q.requeue_count++] = pending;
        return;
      }
    } else if (push_front(slot, pending)) {
      return;
    }
    end(true, ChainError::Lost, 0);   // (no room to run it again: cannot happen with the queue limits)
  };
  switch (result.end) {
    case ChainEnd::Done: end(false, ChainError::None, result.status); break;
    case ChainEnd::Failed: end(true, ChainError::Fault, result.status); break;
    case ChainEnd::Terminated:
      end(true, context && context->dying ? ChainError::Cancelled : guilty ? ChainError::TimedOut : ChainError::Terminated, result.status);
      break;
    case ChainEnd::Stopped:
      ++statistics_.chains_stopped;
      queues_[slot].stopping = false;
      if (guilty) {
        ++statistics_.chains_timed_out;
        end(true, ChainError::TimedOut, result.status);
      } else if (!context || context->dying) {
        end(true, ChainError::Cancelled, result.status);
      } else if (result.tail == 0) {
        end(false, ChainError::None, result.status);   // (stopped after its last job: nothing is left to run)
      } else {
        again(result.tail);
      }
      break;
    case ChainEnd::Abandoned:
      if (guilty) {
        ++statistics_.chains_timed_out;
        end(true, ChainError::TimedOut, result.status);
      } else if (!context || context->dying) {
        end(true, ChainError::Cancelled, result.status);
      } else {
        again(chain.head);
      }
      break;
  }
}

void MaliBifrostDevice::soft_stop(uint32_t slot) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !powered_ || slot >= kSubmitSlots || slots_->in_flight(slot) != 1) return;
  // Only the one chain on the slot: no queued chain may start before the stopped one resumes (it is put back first).
  queues_[slot].stopping = true;
  slots_->soft_stop(slot);
}

driver::FenceStatus MaliBifrostDevice::wait(const JobHandle& handle, uint64_t timeout_us) {
  if (handle.fence == 0 || handle.slot >= kSubmitSlots || !started()) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = queues_[handle.slot].timeline;
  const uint64_t begin = time_->now_us();
  for (;;) {
    if (!threaded()) poll();
    if (timeline.finished(handle.fence)) return timeline.wait(handle.fence, 0);
    const uint64_t now = time_->now_us();
    if (now - begin >= timeout_us) return driver::FenceStatus::TimedOut;
    if (threaded()) {
      // (the housekeeping thread and the deferred work do the work; this thread only waits)
      (void)timeline.wait(handle.fence, kThreadedWaitSliceUs);
    } else {
      time_->delay_us(kPolledWaitSliceUs);
    }
  }
}

// --- Interrupts and deferred work

bool MaliBifrostDevice::job_line(void* context) {
  MaliBifrostDevice* device = static_cast<MaliBifrostDevice*>(context);
  if (!device->slots_->handle_interrupt()) return false;
  __atomic_add_fetch(&device->job_interrupts_, 1u, __ATOMIC_RELAXED);
  device->job_work_.signal();
  return true;
}

bool MaliBifrostDevice::mmu_line(void* context) {
  MaliBifrostDevice* device = static_cast<MaliBifrostDevice*>(context);
  if (!device->spaces_->handle_interrupt()) return false;
  __atomic_add_fetch(&device->mmu_interrupts_, 1u, __ATOMIC_RELAXED);
  device->mmu_work_.signal();
  return true;
}

void MaliBifrostDevice::service_jobs_locked() {
  slots_->service(*this, false);
  // Section 14 "Job": the mask comes back once RAWSTAT has read 0 (CLEAR is not written again: a completion after the last read stays pending).
  registers_->write32(reg::kJobIntMask, kJobIrqAll);
  for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) kick(slot);
}

void MaliBifrostDevice::service_faults_locked() {
  const FaultSummary summary = spaces_->service_faults(true);
  statistics_.heap_growths += summary.heap_growths;
  statistics_.fatal_faults += summary.fatal;
  statistics_.bus_errors += summary.bus_errors;
  if (summary.fatal != 0 && !summary.hung) [[unlikely]] {
    MaliBifrostContext* victim = nullptr;
    for (MaliBifrostContext& context : *contexts_)
      if (context.vm.bound_as == static_cast<int32_t>(summary.last_as)) victim = &context;
    capture_crash(victim, 0);
  }
  if (summary.hung) [[unlikely]] recover(kSubmitSlots, 0);
}

void MaliBifrostDevice::job_work_routine(void* context) {
  MaliBifrostDevice* device = static_cast<MaliBifrostDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  if (!device->started_ || !device->powered_ || device->lost_) return;
  device->service_jobs_locked();
}

void MaliBifrostDevice::mmu_work_routine(void* context) {
  MaliBifrostDevice* device = static_cast<MaliBifrostDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  if (!device->started_ || !device->powered_ || device->lost_) return;
  device->service_faults_locked();
}

void MaliBifrostDevice::housekeeping_main(void* context) {
  MaliBifrostDevice* device = static_cast<MaliBifrostDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

void MaliBifrostDevice::poll() {
  if (!started()) return;
  if (!attached_[0]) (void)job_line(this);
  if (!attached_[1]) (void)mmu_line(this);
  if (!attached_[2]) (void)gpu_->handle_interrupt();
  (void)job_work_.pump();
  (void)mmu_work_.pump();
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || lost_) return;
  if (!powered_) return;
  check_timeouts();
  // Runtime PM: nothing queued or running for 50 ms (and nobody keeps the cycle counter) powers the GPU down.
  if (powered_ && busy_chains() == 0 && gpu_->cycle_counter_users() == 0 && time_->now_us() - idle_since_us_ >= kAutosuspendUs) runtime_suspend_locked();
}

void MaliBifrostDevice::check_timeouts() {
  const uint64_t now = time_->now_us();
  for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) {
    const Chain* oldest = slots_->oldest(slot);
    if (!oldest || now - oldest->started_us < kChainTimeoutUs) continue;
    // Section 10 "Timeouts": first the interrupt handler's work (a late interrupt is not a hang), then the reset.
    slots_->service(*this, false);
    registers_->write32(reg::kJobIntMask, kJobIrqAll);
    oldest = slots_->oldest(slot);
    if (!oldest || now - oldest->started_us < kChainTimeoutUs) {
      kick(slot);
      continue;
    }
    capture_crash(static_cast<MaliBifrostContext*>(oldest->owner), oldest->head);   // (before the reset: the registers show the hang)
    recover(slot, oldest->fence);
    return;   // (every slot was quieted and restarted)
  }
}

// --- Reset and recovery (section 15)

void MaliBifrostDevice::recover(uint32_t guilty_slot, uint64_t guilty_fence) {
  if (in_recovery_ || lost_) return;
  if (++recoveries_in_row_ > kMaxRecoveriesInRow) [[unlikely]] {
    lose_device();
    return;
  }
  in_recovery_ = true;
  guilty_slot_ = guilty_slot;
  guilty_fence_ = guilty_fence;
  ++statistics_.resets;
  for (SlotQueue& q : queues_) q.requeue_count = 0;
  // Steps 1 to 4.
  (void)slots_->quiesce(*this);
  for (SlotQueue& q : queues_) q.stopping = false;
  hardware_quiet();
  // Step 5: the device reset (power on, MMU reset, job interrupts).
  if (!hardware_init(true)) [[unlikely]] {
    ++statistics_.failed_resets;
    in_recovery_ = false;
    lose_device();
    return;
  }
  // Step 6: the chains that had not completed run again, in their order, before what was queued.
  for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) {
    SlotQueue& q = queues_[slot];
    for (uint32_t i = q.requeue_count; i-- > 0;) {
      if (!push_front(slot, q.requeue[i])) [[unlikely]] {
        MaliBifrostContext* context = q.requeue[i].context;
        if (context && context->chains) --context->chains;
        fail_chain(slot, q.requeue[i].fence, ChainError::Lost, 0);
      }
    }
    q.requeue_count = 0;
  }
  in_recovery_ = false;
  guilty_slot_ = kSubmitSlots;
  guilty_fence_ = 0;
  for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) kick(slot);
}

void MaliBifrostDevice::fail_everything(ChainError error) {
  for (uint32_t slot = 0; slot < kSubmitSlots; ++slot) {
    // Chains on the hardware: given up (their address-space references go with the bindings).
    for (uint32_t nth = 0; nth < slots_->in_flight(slot); ++nth) {
      const Chain* chain = slots_->chain(slot, nth);
      if (!chain) continue;
      MaliBifrostContext* context = static_cast<MaliBifrostContext*>(chain->owner);
      if (context && context->chains) --context->chains;
      if (chain->cycle_counter) gpu_->cycle_counter_put();
      spaces_->put(chain->as);
      fail_chain(slot, chain->fence, error, 0);
    }
    SlotQueue& q = queues_[slot];
    for (uint32_t i = 0; i < q.count; ++i) {
      const Pending& pending = q.queue[(q.head + i) % kSlotQueueDepth];
      if (pending.context && pending.context->chains) --pending.context->chains;
      fail_chain(slot, pending.fence, error, 0);
    }
    for (uint32_t i = 0; i < q.requeue_count; ++i) {
      if (q.requeue[i].context && q.requeue[i].context->chains) --q.requeue[i].context->chains;
      fail_chain(slot, q.requeue[i].fence, error, 0);
    }
    q.count = q.head = q.requeue_count = 0;
    q.stopping = false;
    // (every entry left in the order is now failed or finished: they leave the order at once)
    while (q.outstanding != 0) {
      Outstanding& front = q.order[q.order_head];
      if (front.state == OrderState::Running) {
        front.state = OrderState::Failed;
        front.failure.error = error;
      }
      retire_in_order(slot);
    }
  }
  slots_->forget();
}

void MaliBifrostDevice::lose_device() {
  __atomic_store_n(&lost_, true, __ATOMIC_RELEASE);
  counters_.bound = false;   // (the bindings are forgotten below; the owner still disables the session)
  counters_.dead = counters_.owner != nullptr;
  accepting_ = false;
  fail_everything(ChainError::Lost);
  if (powered_) {
    hardware_quiet();
    spaces_->forget_all();
  }
}

// --- Power

void MaliBifrostDevice::runtime_suspend_locked() {
  if (!powered_) return;
  // Section 15 "Runtime PM": the lines masked and ignored, the GPU's domains off; every address-space binding is forgotten with them.
  hardware_quiet();
  const PowerOffResult off = gpu_->power_off(static_cast<uint32_t>(properties_.raw.l2_present), properties_.core_mask,
                                             static_cast<uint32_t>(properties_.raw.tiler_present), properties_.id.issues);
  if (!off.ok()) [[unlikely]] ++statistics_.power_timeouts;
  spaces_->forget_all();
  slots_->forget();
  counters_.bound = false;   // (bound again by the reset of the resume)
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  if (power_) power_->runtime_suspend();
  ++statistics_.runtime_suspends;
}

bool MaliBifrostDevice::runtime_resume_locked() {
  if (powered_) return true;
  if (power_ && !power_->runtime_resume()) [[unlikely]] return false;
  // A full device reset: soft reset, power on, MMU reset, job interrupts.
  if (!hardware_init(true)) [[unlikely]] {
    ++statistics_.failed_resets;
    if (power_) power_->runtime_suspend();
    return false;
  }
  ++statistics_.runtime_resumes;
  idle_since_us_ = time_->now_us();
  return true;
}

bool MaliBifrostDevice::suspend() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_ || system_suspended_) return true;
    accepting_ = false;
  }
  // The running chains finish (or time out and are reset away).
  const uint64_t deadline = time_->now_us() + 2 * kChainTimeoutUs;
  for (;;) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (busy_chains() == 0 || lost_) break;
      if (time_->now_us() >= deadline) [[unlikely]] {
        accepting_ = !lost_;
        return false;
      }
    }
    if (!threaded()) poll();
    time_->delay_us(kPolledWaitSliceUs);
  }
  kernel::ScopedMutex guard(mutex_);
  runtime_suspend_locked();
  if (power_) power_->system_suspend();
  system_suspended_ = true;
  return true;
}

bool MaliBifrostDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !system_suspended_) return !lost_;
  system_suspended_ = false;
  if (lost_) return false;
  if ((power_ && !power_->system_resume()) || !runtime_resume_locked()) [[unlikely]] {
    lose_device();
    return false;
  }
  accepting_ = true;
  return true;
}

// --- Crash dumps (section 15 "Crash dumps")

void MaliBifrostDevice::capture_crash(MaliBifrostContext* context, uint64_t job_chain) {
  if (!allocator_ || !powered_) [[unlikely]] return;
  auto failed = [&] { ++statistics_.crash_dumps_failed; };
  ByteBuffer registers(*allocator_);
  if (!collect_crash_registers(*registers_, properties_, registers)) [[unlikely]] return failed();
  List<CrashSource> sources(*allocator_);
  bool listed = true;
  if (context) {
    const bool coherent = config_.dma_coherent;
    context->vm.for_each_buffer([&](MaliBifrostBuffer& buffer) {
      auto add = [&](const driver::DmaBuffer& memory, uint64_t gpu_va) {
        if (!memory.valid()) return;
        if (!coherent) memory.invalidate();   // (the GPU's writes, not stale CPU lines)
        CrashSource source;
        source.gpu_va = gpu_va;
        source.contents = memory.view();
        source.bus = memory.bus();
        listed = listed && sources.push_back(source);
      };
      if (!buffer.heap()) {
        add(buffer.memory, buffer.gpu_va);
        return;
      }
      uint64_t chunk = 0;
      for (const driver::DmaBuffer& memory : buffer.chunks) add(memory, buffer.gpu_va + vm_layout::kHeapChunkBytes * chunk++);
    });
  }
  if (!listed) [[unlikely]] return failed();
  UniquePointer<ByteBuffer> dump = UniquePointer<ByteBuffer>::make(*allocator_, *allocator_);
  if (!dump || !build_crash_dump(registers.view(), job_chain, properties_.raw.gpu_id, sources.view(), crash_dump::kMaxBytes, *dump)) [[unlikely]]
    return failed();
  crash_dump_ = util::move(dump);
  ++statistics_.crash_dumps;
}

bool MaliBifrostDevice::copy_crash_dump(ByteBuffer& out) const {
  out.clear();
  kernel::ScopedMutex guard(mutex_);
  if (!crash_dump_) return false;
  return out.append(crash_dump_->view());
}

// --- Performance counters (section 15 "Performance counters")

bool MaliBifrostDevice::counters_enabled() const {
  kernel::ScopedMutex guard(mutex_);
  return counters_.owner != nullptr;
}

CounterError MaliBifrostDevice::counters_enable(MaliBifrostContext& context, uint32_t counter_set) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return CounterError::Stopped;
  if (lost_) [[unlikely]] return CounterError::Lost;
  if (!accepting_) [[unlikely]] return CounterError::Stopped;
  if (!contexts_->contains(&context) || context.dying) [[unlikely]] return CounterError::BadContext;
  if (counter_set >= perfcnt::kCounterSets) [[unlikely]] return CounterError::BadArgument;
  if (counters_.owner) [[unlikely]] return CounterError::Busy;
  if (!powered_ && !runtime_resume_locked()) [[unlikely]] {
    lose_device();
    return CounterError::PowerFailed;
  }
  // The dump buffer, mapped in the owner's address space (non-executable).
  MaliBifrostBuffer* buffer = nullptr;
  VmRange changed;
  if (context.vm.create_buffer(counter_layout_.bytes(), bo_flag::kNoExec, &buffer, &changed) != VmError::None) [[unlikely]] return CounterError::OutOfMemory;
  flush_or_recover(context, changed);
  if (lost_) [[unlikely]] {
    context.vm.destroy_buffer(buffer, &changed);
    return CounterError::Lost;
  }
  // Step 1: clear, bind the address space and keep a reference, start the cycle counter, the enables, PERFCNT_CFG.
  counters_clear(*registers_);
  uint32_t as = 0;
  const BindStatus bound = spaces_->bind(context.vm, &as);
  if (bound != BindStatus::Ok) [[unlikely]] {
    context.vm.destroy_buffer(buffer, &changed);
    if (bound == BindStatus::Hung) {
      recover(kSubmitSlots, 0);
      return CounterError::Hung;
    }
    flush_or_recover(context, changed);
    return CounterError::NoAddressSpace;
  }
  gpu_->cycle_counter_get();
  counters_program(*registers_, as, counter_set, CounterEnables());
  counters_ = CounterSession();
  counters_.owner = &context;
  counters_.buffer = buffer;
  counters_.counter_set = counter_set;
  counters_.as = as;
  counters_.bound = true;
  counters_.cycle_counter = true;
  return CounterError::None;
}

CounterError MaliBifrostDevice::counters_disable(MaliBifrostContext& context) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return CounterError::Stopped;
  if (counters_.owner != &context) [[unlikely]] return CounterError::NotOwner;
  counters_release(powered_ && !lost_);
  return CounterError::None;
}

void MaliBifrostDevice::counters_release(bool registers) {
  if (!counters_.owner) return;
  MaliBifrostContext& owner = *counters_.owner;
  // Step 4: PERFCNT_CFG = OFF and the enables = 0, the cycle counter stopped with its last user, the address-space reference given back.
  if (registers && counters_.bound) counters_off(*registers_);
  if (counters_.cycle_counter) registers ? gpu_->cycle_counter_put() : gpu_->cycle_counter_drop();
  if (counters_.bound) spaces_->put(counters_.as);
  MaliBifrostBuffer* buffer = counters_.buffer;
  counters_ = CounterSession();
  if (buffer) {
    VmRange changed;
    owner.vm.destroy_buffer(buffer, &changed);
    if (registers) flush_or_recover(owner, changed);
  }
  if (busy_chains() == 0) idle_since_us_ = time_->now_us();
}

void MaliBifrostDevice::counters_after_reset() {
  // Step 5: a reset lost the counter configuration, every binding and the running cycle counter. The register part of step 1 runs again (address space,
  // cycle counter, enables, PERFCNT_CFG); only if that fails is the session dead.
  if (!counters_.owner) {
    gpu_->cycle_counter_restart();
    return;
  }
  counters_.bound = false;
  counters_.interrupted = true;
  ++statistics_.counter_reenables;
  uint32_t as = 0;
  if (!counters_.dead && spaces_->bind(counters_.owner->vm, &as) != BindStatus::Ok) [[unlikely]] counters_.dead = true;
  if (counters_.dead) [[unlikely]] {
    if (counters_.cycle_counter) gpu_->cycle_counter_drop();   // (the reset stopped it; the other users start it again below)
    counters_.cycle_counter = false;
    gpu_->cycle_counter_restart();
    return;
  }
  counters_.as = as;
  counters_.bound = true;
  gpu_->cycle_counter_restart();
  counters_program(*registers_, as, counters_.counter_set, CounterEnables());
}

CounterError MaliBifrostDevice::counters_dump(MaliBifrostContext& context, ByteView out, uint32_t* state) {
  *state = 0;
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return CounterError::Stopped;
  if (counters_.owner != &context) [[unlikely]] return CounterError::NotOwner;
  if (counters_.dead) [[unlikely]] {
    *state = perfcnt::kStateDead;
    return CounterError::None;
  }
  if (lost_) [[unlikely]] return CounterError::Lost;
  if (system_suspended_) [[unlikely]] return CounterError::Stopped;
  const uint64_t bytes = counter_layout_.bytes();
  if (out.size() < bytes) [[unlikely]] return CounterError::BufferTooSmall;
  if (!powered_ && !runtime_resume_locked()) [[unlikely]] {   // (the session keeps the GPU awake; this covers a resume that has not run yet)
    lose_device();
    return CounterError::PowerFailed;
  }
  if (counters_.dead) [[unlikely]] {
    *state = perfcnt::kStateDead;
    return CounterError::None;
  }
  const SampleResult sampled = counters_sample(*gpu_, counters_.buffer->gpu_va, coherency_.protocol);
  if (sampled != SampleResult::Done) [[unlikely]] {
    ++statistics_.counter_timeouts;
    return CounterError::TimedOut;
  }
  ++statistics_.counter_samples;
  // Without IO coherency the CPU's view of the buffer may hold stale lines.
  if (!config_.dma_coherent) counters_.buffer->memory.invalidate();
  if (!out.first(bytes).copy_from(ConstByteView(counters_.buffer->view().first(bytes)))) [[unlikely]] return CounterError::BufferTooSmall;
  if (counters_.interrupted) *state |= perfcnt::kStateInterrupted;
  counters_.interrupted = false;
  return CounterError::None;
}

}  // namespace hardware::mali_bifrost
