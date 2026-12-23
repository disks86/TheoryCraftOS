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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr uint32_t kHostMlock = 1;   // the host class's MLOCK in the HW06+ pre-fence (10.1)

// The submit sequence of a job, emitted to a sink that either counts slots (NvTegraPushCounter) or writes them (NvTegraPushBuffer). The values matter
// only for the second; both see the same pushes.
struct Plan {
  const NvTegraSocInfo* soc;
  const NvTegraHost1xLayout* layout;
  const NvTegraJob* job;
  uint32_t start;   // the syncpoint's max before the job
  uint32_t end;
};

// The absolute threshold of a wait command (10.4: a relative wait counts the job's own increments; on HW06+ the leading condition-4 increment comes
// first).
uint32_t wait_threshold(const Plan& plan, const NvTegraCommand& command) {
  if (command.kind != NvTegraCommandKind::WaitRelative) return command.value;
  return plan.start + (plan.soc->wide() ? 1u : 0u) + command.value;
}

template <class Sink>
void emit_wait(const Plan& plan, Sink& sink, uint32_t syncpoint, uint32_t threshold) {
  if (plan.soc->has_wait32()) {
    // LOAD_SYNCPT_PAYLOAD_32 then WAIT_SYNCPT_32 (mask 0b101: words to 0x4e and 0x50), then a NOP: four words, one wide push.
    sink.push_wide(op::setclass(host_method::kLoadSyncptPayload32, host1x_class::kHost1x, 0b101), threshold, syncpoint, op::nop());
  } else {
    sink.push(op::setclass(host_method::kWaitSyncpt, host1x_class::kHost1x, 1), op::wait_syncpt(syncpoint, threshold));
  }
}

template <class Sink>
void emit_legacy(const Plan& plan, Sink& sink) {
  const NvTegraJob& job = *plan.job;
  const uint32_t engine = job.engine_class;
  if (job.serialize) sink.push(op::setclass(host_method::kWaitSyncpt, host1x_class::kHost1x, 1), op::wait_syncpt(job.syncpoint, plan.start));
  if (job.syncpoint_base >= 0) {
    sink.push(op::setclass(host_method::kLoadSyncptBase, host1x_class::kHost1x, 1), op::load_syncpt_base(static_cast<uint32_t>(job.syncpoint_base), plan.start));
  }
  sink.push(op::setclass(0, engine, 0), op::nop());
  for (const NvTegraCommand& command : job.commands) {
    if (command.kind == NvTegraCommandKind::Gather) {
      sink.push(op::gather(command.words), static_cast<uint32_t>(command.address));
      continue;
    }
    const uint32_t syncpoint = command.kind == NvTegraCommandKind::WaitRelative ? job.syncpoint : command.syncpoint;
    emit_wait(plan, sink, syncpoint, wait_threshold(plan, command));
    sink.push(op::setclass(0, engine, 0), op::nop());
  }
}

template <class Sink>
void emit_wide(const Plan& plan, Sink& sink) {
  const NvTegraJob& job = *plan.job;
  const NvTegraHost1xLayout& layout = *plan.layout;
  const uint32_t engine = job.engine_class;
  const uint32_t stream_register = job.engine_stream_id_offset / 4;
  const uint32_t idle = op::incr_syncpt(job.syncpoint, syncpt_cond::kEngineIdle, layout.incr_cond_shift, layout.incr_index_mask);
  uint64_t next = 0;
  // 1. The pre-fences: only when the first command is an absolute wait.
  if (!job.commands.empty() && job.commands[0].kind == NvTegraCommandKind::Wait) {
    sink.push(op::acquire_mlock(kHostMlock), op::setclass(0, host1x_class::kHost1x, 0));
    sink.push(op::setpayload(0), op::setstreamid(kInvalidStreamId));
    while (next < job.commands.size() && job.commands[next].kind == NvTegraCommandKind::Wait) {
      emit_wait(plan, sink, job.commands[next].syncpoint, job.commands[next].value);
      ++next;
    }
    sink.push(op::nop(), op::release_mlock(kHostMlock));
  }
  // 2. The engine's MLOCK, stream ID 0 until the job's own is set.
  sink.push(op::acquire_mlock(engine), op::setclass(0, engine, 0));
  sink.push(op::setpayload(0), op::setstreamid(stream_register));
  // 3. Wait for the engine to be idle.
  sink.push(op::nonincr(host_method::kIncrSyncpt, 1), idle);
  emit_wait(plan, sink, job.syncpoint, plan.start + 1);
  // 4. The job's stream ID.
  auto switch_stream = [&] {
    sink.push(op::setclass(0, engine, 0), op::setpayload(job.stream_id));
    sink.push(op::setstreamid(stream_register), op::nop());
  };
  switch_stream();
  // 5. The gathers and the in-job waits.
  for (; next < job.commands.size(); ++next) {
    const NvTegraCommand& command = job.commands[next];
    if (command.kind == NvTegraCommandKind::Gather) {
      if (command.address >> 32) {
        sink.push_wide(op::gather_wide(command.words), static_cast<uint32_t>(command.address), static_cast<uint32_t>(command.address >> 32), op::nop());
      } else {
        sink.push(op::gather(command.words), static_cast<uint32_t>(command.address));
      }
      continue;
    }
    const uint32_t syncpoint = command.kind == NvTegraCommandKind::WaitRelative ? job.syncpoint : command.syncpoint;
    emit_wait(plan, sink, syncpoint, wait_threshold(plan, command));
    switch_stream();
  }
  // 6. The engine idle again, 7. the MLOCK released.
  sink.push(op::nonincr(host_method::kIncrSyncpt, 1), idle);
  emit_wait(plan, sink, job.syncpoint, plan.end);
  sink.push(op::nop(), op::release_mlock(engine));
}

template <class Sink>
void emit(const Plan& plan, Sink& sink) {
  if (plan.soc->wide()) {
    emit_wide(plan, sink);
  } else {
    emit_legacy(plan, sink);
  }
}

}  // namespace

const char* submit_error_name(NvTegraSubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "bad job", "syncpoint locked", "gather address", "busy"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool NvTegraChannel::start(const Config& config, allocators::IAllocator& allocator) {
  kernel::ScopedMutex guard(mutex_);
  if (running_) return true;
  if (!config.soc || !config.main || !config.syncpoints || !config.time || !config.sync_mutex || config.index >= config.soc->channels) [[unlikely]] return false;
  config_ = config;
  layout_ = host1x_layout(*config.soc);
  base_ = layout_.channel_offset(config.index);
  // Before Tegra186 DMASTART and GATHER take 32-bit addresses (4.1).
  if (!push_buffer_.initialize(allocator, !config.soc->wide())) [[unlikely]] return false;
  head_ = count_ = 0;
  paused_ = false;
  has_hang_ = false;
  statistics_ = NvTegraChannelStatistics{};
  cdma_start();
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return true;
}

void NvTegraChannel::cdma_start() {
  driver::IRegisterSpace& r = *config_.main;
  const uint64_t start = push_buffer_.bus();
  // Tegra186: the channel's MLOCK timeout, INTRMASK first (5.2). Channel registers lose it with the power, so on every start.
  if (layout_.ch_mlock_timeout != kNoRegister && config_.mlock_timeout != 0) {
    r.write32(base_ + layout_.ch_intrmask, kChannelIntrMaskMlockTimeout);
    r.write32(base_ + layout_.ch_mlock_timeout, config_.mlock_timeout);
  }
  r.write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  r.write32(base_ + layout_.ch_dmastart, static_cast<uint32_t>(start));
  if (layout_.ch_high_halves) r.write32(base_ + layout_.ch_dmastart + 4, static_cast<uint32_t>(start >> 32));
  r.write32(base_ + layout_.ch_dmaput, push_buffer_.position());
  if (layout_.ch_high_halves) r.write32(base_ + layout_.ch_dmaput + 4, 0);
  r.write32(base_ + layout_.ch_dmaend, kPushBufferDmaEnd);
  if (layout_.ch_high_halves) r.write32(base_ + layout_.ch_dmaend + 4, 0);
  r.write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop | kDmaCtrlDmaGetRst | kDmaCtrlDmaInitGet);   // GET = PUT
  r.write32(base_ + layout_.ch_dmactrl, 0);
  flushed_ = push_buffer_.position();
}

void NvTegraChannel::cdma_flush() {
  const uint32_t position = push_buffer_.position();
  if (position == flushed_) return;
  push_buffer_.clean();
  config_.main->write32(base_ + layout_.ch_dmaput, position);
  flushed_ = position;
}

void NvTegraChannel::set_cmdproc_stop(bool stop) {
  if (layout_.ch_cmdproc_stop != kNoRegister) {
    config_.main->write32(base_ + layout_.ch_cmdproc_stop, stop ? 1u : 0u);
    return;
  }
  // HW01-05: one bit per channel in a sync register all channels share.
  kernel::ScopedMutex guard(*config_.sync_mutex);
  const uint32_t bit = 1u << config_.index;
  (void)config_.main->update32(layout_.sync_cmdproc_stop, bit, stop ? bit : 0);
}

void NvTegraChannel::freeze() {
  set_cmdproc_stop(true);
  config_.main->write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  if (layout_.ch_teardown != kNoRegister) {
    config_.main->write32(base_ + layout_.ch_teardown, 1);
  } else {
    config_.main->write32(layout_.sync_ch_teardown, 1u << config_.index);
  }
}

void NvTegraChannel::resume_at(uint32_t get) {
  driver::IRegisterSpace& r = *config_.main;
  const uint64_t start = push_buffer_.bus();
  set_cmdproc_stop(false);
  r.write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  r.write32(base_ + layout_.ch_dmastart, static_cast<uint32_t>(start));
  if (layout_.ch_high_halves) r.write32(base_ + layout_.ch_dmastart + 4, static_cast<uint32_t>(start >> 32));
  r.write32(base_ + layout_.ch_dmaend, kPushBufferDmaEnd);
  if (layout_.ch_high_halves) r.write32(base_ + layout_.ch_dmaend + 4, 0);
  r.write32(base_ + layout_.ch_dmaput, get);
  r.write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop | kDmaCtrlDmaGetRst | kDmaCtrlDmaInitGet);   // GET = get
  r.write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  push_buffer_.clean();
  r.write32(base_ + layout_.ch_dmaput, push_buffer_.position());
  r.write32(base_ + layout_.ch_dmactrl, 0);
  flushed_ = push_buffer_.position();
}

void NvTegraChannel::prepare_job(uint32_t syncpoint) {
  driver::IRegisterSpace& r = *config_.main;
  if (layout_.ch_smmu_streamid != kNoRegister) r.write32(base_ + layout_.ch_smmu_streamid, config_.host1x_stream_id);
  // The gather filter (10.7): HW06+ through the hypervisor's bitmap, HW04/05 through CHANNELCTRL. Set once; later jobs find it set.
  if (layout_.ch_channelctrl != kNoRegister) {
    const uint32_t value = r.read32(base_ + layout_.ch_channelctrl);
    if ((value & kChannelCtrlKernelFilterGbuffer) == 0) r.write32(base_ + layout_.ch_channelctrl, value | kChannelCtrlKernelFilterGbuffer);
  } else if (config_.hypervisor && layout_.kernel_filter_gbuffer != kNoRegister) {
    kernel::ScopedMutex guard(*config_.sync_mutex);
    const uint32_t bit = 1u << (config_.index % 32);
    const uint32_t value = config_.hypervisor->read32(layout_.filter_word(config_.index));
    if ((value & bit) == 0) config_.hypervisor->write32(layout_.filter_word(config_.index), value | bit);
  }
  if (layout_.ch_app_base != kNoRegister) r.write32(layout_.ch_app(syncpoint), (config_.index << kChAppShift) & kChAppMask);
}

NvTegraSubmitError NvTegraChannel::submit(const NvTegraJob& job, NvTegraJobHandle* handle) {
  *handle = NvTegraJobHandle{};
  if (job.commands.empty() || job.commands.size() > kMaxJobCommands) [[unlikely]] return NvTegraSubmitError::BadJob;
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || paused_) [[unlikely]] return NvTegraSubmitError::Stopped;
  NvTegraSyncpoints& syncpoints = *config_.syncpoints;
  if (!syncpoints.allocated(job.syncpoint)) [[unlikely]] return NvTegraSubmitError::BadJob;
  if (syncpoints.locked(job.syncpoint)) [[unlikely]] return NvTegraSubmitError::SyncpointLocked;
  if (job.syncpoint_base >= 0 && (config_.soc->wide() || static_cast<uint32_t>(job.syncpoint_base) >= syncpoints.base_count())) [[unlikely]] return NvTegraSubmitError::BadJob;
  for (const NvTegraCommand& command : job.commands) {
    if (command.kind == NvTegraCommandKind::Gather) {
      if (command.words == 0 || command.words > 0x3FFF) [[unlikely]] return NvTegraSubmitError::BadJob;
      if (!config_.soc->wide() && (command.address >> 32) != 0) [[unlikely]] return NvTegraSubmitError::GatherAddress;
    } else if (command.kind == NvTegraCommandKind::Wait) {
      if (command.syncpoint >= config_.soc->syncpoints) [[unlikely]] return NvTegraSubmitError::BadJob;
    } else if (command.value > job.increments) [[unlikely]] {
      return NvTegraSubmitError::BadJob;   // a relative wait beyond the job's own increments would wait for the next job
    }
  }
  if (count_ == kChannelQueueDepth) return NvTegraSubmitError::Busy;
  const uint32_t extra = config_.soc->wide() ? 2u : 0u;   // the two condition-4 increments of 10.6
  if (job.increments > 0xFFFFFFFFu - extra) [[unlikely]] return NvTegraSubmitError::BadJob;
  Plan plan{config_.soc, &layout_, &job, syncpoints.max(job.syncpoint), 0};
  plan.end = plan.start + job.increments + extra;
  NvTegraPushCounter counter(push_buffer_.slot());
  emit(plan, counter);
  if (counter.slots() > push_buffer_.free_slots()) return NvTegraSubmitError::Busy;
  // Committed from here on: the max moves, the slots are written.
  (void)syncpoints.add_to_max(job.syncpoint, job.increments + extra);
  prepare_job(job.syncpoint);
  Job& tracked = queue_[(head_ + count_) % kChannelQueueDepth];
  tracked = Job{};
  tracked.fence = timeline_.create();   // (under the mutex: fences are handed out in queue order)
  tracked.timeout_us = job.timeout_us ? job.timeout_us : kDefaultJobTimeoutUs;
  tracked.syncpoint = job.syncpoint;
  tracked.end = plan.end;
  tracked.engine_class = job.engine_class;
  tracked.first_slot = static_cast<uint16_t>(push_buffer_.slot());
  tracked.slots = static_cast<uint16_t>(counter.slots());
  tracked.recovery = job.syncpoint_recovery;
  ++count_;
  emit(plan, push_buffer_);
  ++statistics_.submitted;
  if (count_ == 1) start_head_timer();
  cdma_flush();
  handle->fence = tracked.fence;
  handle->syncpoint = job.syncpoint;
  handle->end = plan.end;
  update_locked();
  return NvTegraSubmitError::None;
}

void NvTegraChannel::start_head_timer() {
  if (count_ == 0) return;
  Job& head = at(0);
  head.deadline_us = config_.time->now_us() + head.timeout_us;
}

void NvTegraChannel::pop_head(bool failed) {
  Job& head = at(0);
  push_buffer_.release_slots(head.slots);
  timeline_.signal(head.fence, failed);
  head_ = (head_ + 1) % kChannelQueueDepth;
  --count_;
  start_head_timer();
}

bool NvTegraChannel::fetcher_passed(const Job& job) {
  const uint32_t get = config_.main->read32(base_ + layout_.ch_dmaget);
  const uint32_t get_slot = (get / kPushBufferSlotBytes) % kPushBufferSlots;   // (GET at the RESTART word is slot 0 again)
  const uint32_t fetched = (get_slot + kPushBufferSlots - job.first_slot) % kPushBufferSlots;
  const uint32_t pushed = (push_buffer_.slot() + kPushBufferSlots - job.first_slot) % kPushBufferSlots;
  return fetched >= job.slots && fetched <= pushed;
}

void NvTegraChannel::update_locked() {
  NvTegraSyncpoints& syncpoints = *config_.syncpoints;
  while (count_ != 0) {
    Job& head = at(0);
    if (head.cancelled) {
      // Skipped by the fetcher (10.3): its slots are free once GET lies between the job's end and the write position.
      if (!fetcher_passed(head)) break;
      pop_head(true);
      continue;
    }
    if (!syncpoints.reached(head.syncpoint, head.end)) {
      // Not done: the threshold interrupt tells when (or it was reached meanwhile, and the loop goes on).
      if (!syncpoints.arm(head.syncpoint, head.end)) break;
      continue;
    }
    ++statistics_.completed;
    pop_head(false);
  }
}

void NvTegraChannel::update() {
  kernel::ScopedMutex guard(mutex_);
  if (running_ && !paused_) update_locked();
}

void NvTegraChannel::cancel(Job& job) {
  // Overwrite the job's slots so that the fetcher passes over them (10.3): on wide chips a RESTART_W over the whole job, else no-op INCRs.
  const uint32_t first = job.first_slot;
  for (uint32_t i = 0; i < job.slots; ++i) {
    const uint32_t slot = (first + i) % kPushBufferSlots;
    if (config_.soc->wide()) {
      if (i == 0) {
        const uint32_t next_slot = (first + job.slots) % kPushBufferSlots;
        push_buffer_.rewrite_slot(slot, op::restart_wide(next_slot * 2), 0);
        continue;
      }
    }
    push_buffer_.rewrite_slot(slot, op::kCancelledSlotWord, op::kCancelledSlotWord);
  }
  job.cancelled = true;
  ++statistics_.cancelled;
}

void NvTegraChannel::release_owned_mlocks() {
  if (layout_.mlock_base == kNoRegister) return;
  driver::IRegisterSpace& r = *config_.main;
  for (uint32_t n = 0; n < config_.soc->mlocks; ++n) {
    const uint32_t owner = r.read32(layout_.mlock_owner(n));
    const bool mine = (owner & kMlockOwnerChOwns) != 0 && ((owner & kMlockOwnerChidMask) >> kMlockOwnerChidShift) == config_.index;
    if (mine) r.write32(layout_.mlock(n), 0);
  }
}

void NvTegraChannel::dump_locked(NvTegraChannelDump* out) {
  driver::IRegisterSpace& r = *config_.main;
  NvTegraChannelDump& d = *out;
  d = NvTegraChannelDump{};
  d.channel = config_.index;
  d.dma_start = r.read32(base_ + layout_.ch_dmastart);
  if (layout_.ch_high_halves) d.dma_start |= uint64_t{r.read32(base_ + layout_.ch_dmastart + 4)} << 32;
  d.dma_put = r.read32(base_ + layout_.ch_dmaput);
  d.dma_get = r.read32(base_ + layout_.ch_dmaget);
  d.dma_end = r.read32(base_ + layout_.ch_dmaend);
  d.dma_ctrl = r.read32(base_ + layout_.ch_dmactrl);
  d.fifo_status = r.read32(base_ + layout_.ch_fifo_status);
  d.fifo_empty = (d.fifo_status & layout_.ch_fifo_empty) != 0;
  if (!config_.soc->wide()) {
    d.legacy = true;
    d.cb_read = r.read32(layout_.cbread(config_.index));
    const uint32_t cbstat = r.read32(layout_.cbstat(config_.index));
    d.cb_offset = cbstat & kCbStatOffsetMask;
    d.cb_class = (cbstat >> kCbStatClassShift) & kCbStatClassMask;
    const uint32_t setup = r.read32(layout_.cf_setup(config_.index));
    d.fifo_base = setup & layout_.cf_field_mask;
    d.fifo_limit = (setup >> kCfSetupLimitShift) & layout_.cf_field_mask;
    {
      // CFPEEK is one register set for every channel.
      kernel::ScopedMutex guard(*config_.sync_mutex);
      const uint32_t select = kCfPeekEnable | (config_.index & layout_.cfpeek_channel_mask) << kCfPeekChannelShift;
      r.write32(layout_.cfpeek_ctrl, select | d.fifo_base);
      d.peek_pointers = r.read32(layout_.cfpeek_ptrs);
      for (uint32_t address = d.fifo_base; address <= d.fifo_limit && d.fifo_word_count < kDumpFifoWords; ++address) {
        r.write32(layout_.cfpeek_ctrl, select | (address & layout_.cf_field_mask));
        d.fifo_words[d.fifo_word_count++] = r.read32(layout_.cfpeek_read);
      }
      r.write32(layout_.cfpeek_ctrl, 0);
    }
    for (uint32_t n = 0; n < config_.soc->mlocks && n < 32; ++n) {
      const uint32_t owner = r.read32(layout_.mlock_owner(n));
      const bool mine = (owner & kMlockOwnerChOwns) != 0 && ((owner & kMlockOwnerChidMask) >> kMlockOwnerChidShift) == config_.index;
      d.mlocks_held |= uint32_t{mine} << n;
    }
  } else {
    d.cmdp_offset = r.read32(base_ + layout_.ch_cmdp_offset);
    d.cmdp_class = r.read32(base_ + layout_.ch_cmdp_class);
    d.channel_status = r.read32(base_ + layout_.ch_channelstat);
  }
  d.queued = count_;
  if (count_ != 0) {
    const Job& head = at(0);
    d.head_syncpoint = head.syncpoint;
    d.head_end = head.end;
    d.head_value = config_.syncpoints->read(head.syncpoint);
    d.head_class = head.engine_class;
  }
}

bool NvTegraChannel::dump(NvTegraChannelDump* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || paused_) [[unlikely]] return false;
  dump_locked(out);
  return true;
}

bool NvTegraChannel::last_hang(NvTegraChannelDump* out) {
  kernel::ScopedMutex guard(mutex_);
  if (!has_hang_) return false;
  *out = last_hang_;
  return true;
}

void NvTegraChannel::recover(Job& hung) {
  NvTegraSyncpoints& syncpoints = *config_.syncpoints;
  dump_locked(&last_hang_);
  has_hang_ = true;
  freeze();
  // HW01-05: an MLOCK the channel acquired with EXTEND in a gather stays held after the teardown; release it so the other channels go on.
  release_owned_mlocks();
  // HW08+: a hung engine keeps its MLOCK until it is released through the common region (10.3 step 3, 16).
  const uint32_t mlock = common_mlock_register(config_.soc->revision, hung.engine_class);
  if (config_.common && mlock != kNoRegister) config_.common->write32(mlock, 0);
  // The restart point: the next job's first slot, or the end of what was pushed.
  const uint32_t restart = count_ > 1 ? uint32_t{at(1).first_slot} * kPushBufferSlotBytes : push_buffer_.position();
  if (hung.recovery) {
    // Legacy SUBMIT: complete the syncpoint from the CPU, so its waiters are released; later jobs run unchanged.
    const uint32_t missing = hung.end - syncpoints.read(hung.syncpoint);
    for (uint32_t i = 0; i < missing && i < 0x10000; ++i) syncpoints.cpu_increment_counted(hung.syncpoint);
  } else {
    // CHANNEL_SUBMIT: the syncpoint is locked, every later job on it is skipped.
    syncpoints.lock(hung.syncpoint);
    for (uint32_t n = 1; n < count_; ++n) {
      Job& later = at(n);
      if (!later.cancelled && later.syncpoint == hung.syncpoint) cancel(later);
    }
  }
  ++statistics_.timed_out;
  ++statistics_.recoveries;
  pop_head(true);
  resume_at(restart);
}

void NvTegraChannel::check_timeout() {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || paused_) return;
  update_locked();
  if (count_ == 0 || at(0).cancelled) return;   // (a cancelled job is no-ops: the fetcher passes it without help)
  Job& head = at(0);
  if (config_.time->now_us() < head.deadline_us) return;
  // 1. Stop the command processor; 2. the job may have finished late.
  set_cmdproc_stop(true);
  if (config_.syncpoints->reached(head.syncpoint, head.end)) {
    set_cmdproc_stop(false);
    ++statistics_.late;
    update_locked();
    return;
  }
  recover(head);
  update_locked();
}

void NvTegraChannel::poll() { check_timeout(); }

driver::FenceStatus NvTegraChannel::wait(const NvTegraJobHandle& handle, uint64_t timeout_us, bool pump) {
  if (handle.fence == 0) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  constexpr uint64_t kSlice = 100;
  for (;;) {
    if (pump) poll();
    if (timeline_.finished(handle.fence)) return timeline_.wait(handle.fence, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    const uint64_t slice = timeout_us - waited < kSlice ? timeout_us - waited : kSlice;
    if (pump) {
      config_.time->delay_us(slice);
    } else {
      (void)timeline_.wait(handle.fence, slice);
    }
    waited += slice;
  }
}

bool NvTegraChannel::idle() {
  kernel::ScopedMutex guard(mutex_);
  if (running_ && !paused_) update_locked();
  return count_ == 0;
}

void NvTegraChannel::pause() {
  kernel::ScopedMutex guard(mutex_);
  if (!running_) return;
  config_.main->write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  paused_ = true;
}

void NvTegraChannel::restart() {
  kernel::ScopedMutex guard(mutex_);
  if (!running_ || count_ != 0) return;
  paused_ = false;
  push_buffer_.reset();
  cdma_start();
}

uint32_t NvTegraChannel::queued() {
  kernel::ScopedMutex guard(mutex_);
  return count_;
}

NvTegraChannelStatistics NvTegraChannel::statistics() {
  kernel::ScopedMutex guard(mutex_);
  return statistics_;
}

void NvTegraChannel::stop(uint64_t drain_us) {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) return;
  }
  // Let the queue drain (10.3 "Stop: wait until all jobs of the channel completed").
  uint64_t waited = 0;
  while (!idle() && waited < drain_us) {
    config_.time->delay_us(100);
    waited += 100;
    check_timeout();
  }
  kernel::ScopedMutex guard(mutex_);
  if (paused_) {
    // (the device is powered down and the queue was empty when it was)
    __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
    paused_ = false;
    push_buffer_.release();
    return;
  }
  if (count_ != 0) {
    freeze();
    release_owned_mlocks();
    const uint32_t mlock = count_ ? common_mlock_register(config_.soc->revision, at(0).engine_class) : kNoRegister;
    if (config_.common && mlock != kNoRegister) config_.common->write32(mlock, 0);
    while (count_ != 0) pop_head(true);
    set_cmdproc_stop(false);
  }
  config_.main->write32(base_ + layout_.ch_dmactrl, kDmaCtrlDmaStop);
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  push_buffer_.release();
}

}  // namespace hardware::nv_tegra
