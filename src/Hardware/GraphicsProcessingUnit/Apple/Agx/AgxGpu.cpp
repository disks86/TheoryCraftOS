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

#include "AgxGpu.hpp"

namespace hardware::agx {

namespace {
// The largest message of a receive ring (statistics from 13.0b4: 4 + 0x3c).
constexpr uint32_t kLargestRxMessage = 0x40;
static_assert(channel::kEventMessageBytes <= kLargestRxMessage && channel::kFirmwareLogMessageBytes <= kLargestRxMessage &&
                  channel::kKernelTraceMessageBytes <= kLargestRxMessage,
              "a receive buffer holds every ring's message");

constexpr const char* kStepResources = "missing resources";

void fail(const char** failure, const char* step) {
  if (failure != nullptr) *failure = step;
}
}  // namespace

// --- Bring-up

Status AgxGpu::start(const AgxGpuResources& resources, const char** failure) {
  fail(failure, nullptr);
  if (started_ || mailbox_.has_value()) [[unlikely]] {
    fail(failure, "already started");
    return Status::Busy;
  }
  listener_ = resources.listener;
  const Status status = bring_up(resources, failure);
  if (status != Status::Ok) [[unlikely]] {
    teardown();
    return status;
  }
  started_ = true;
  return Status::Ok;
}

Status AgxGpu::bring_up(const AgxGpuResources& r, const char** failure) {
  if (r.asc == nullptr || r.sgx == nullptr || r.power == nullptr || r.handoff.empty() || r.ttbs.empty() || r.pagetables.empty()) [[unlikely]] {
    fail(failure, kStepResources);
    return Status::Invalid;
  }
  chip_ = &chip_config(r.soc);
  layout_ = r.layout;
  sgx_ = r.sgx;
  fault_control_ = r.fault_control;
  identity_ = GpuIdentity();
  __atomic_store_n(&crashed_, false, __ATOMIC_RELEASE);
  crash_reported_ = false;
  device_control_encoder_.emplace(layout_);

  // Step 2: the coprocessor runs.
  mailbox_.emplace(*r.asc, time_);
  if (!mailbox_->valid()) [[unlikely]] {
    fail(failure, "asc window");
    return Status::Invalid;
  }
  mailbox_->start_coprocessor();

  // Step 4: the UAT.
  handoff_.emplace(r.handoff);
  ttbs_.emplace(r.ttbs);
  if (!handoff_->valid() || !ttbs_->valid()) [[unlikely]] {
    fail(failure, "UAT regions");
    return Status::Invalid;
  }
  Status status = handoff_->initialize(time_);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "handoff");
    return status;
  }
  space_.emplace(allocator_, tlb_, chip_->uat_oas);
  status = space_->initialize(r.pagetables, r.pagetables_bus);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "firmware address space");
    return status;
  }
  space_->install(*ttbs_);

  // Step 5: the identity against the chip table.
  status = read_identity(*r.sgx, r.soc, &identity_);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "identity");
    return status;
  }

  // Step 7: the event stamps (driver-visible shared, the firmware's private).
  status = space_->allocate(AgxKernelHeap::Shared, event::kStampArrayBytes, AgxHeap::kGranule, &shared_stamps_);
  if (status == Status::Ok) status = space_->allocate(AgxKernelHeap::Private, event::kStampArrayBytes, AgxHeap::kGranule, &firmware_stamps_);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "event stamps");
    return status;
  }
  event_slots_.emplace(shared_stamps_.cpu, shared_stamps_.gpu, firmware_stamps_.cpu, firmware_stamps_.gpu);
  if (!event_slots_->valid()) [[unlikely]] {
    fail(failure, "event stamps");
    return Status::Invalid;
  }
  event_slots_->initialize();

  // Steps 8 to 10.
  init_data_.emplace(*space_);
  AgxInitInputs inputs;
  inputs.chip = chip_;
  inputs.identity = identity_;
  inputs.layout = layout_;
  inputs.power = *r.power;
  inputs.ttb_base = r.ttbs_bus;
  inputs.fault_control = r.fault_control;
  status = init_data_->build(inputs);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "InitData");
    return status;
  }
  compare_calibration(r);
  status = create_channels();
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "channels");
    return status;
  }
  cache_flush_.emplace(*handoff_, *ttbs_, *fwctl_, *this, time_);

  // Step 11: RTKit over the mailbox (its interrupt path starts after the handshake, see the header).
  rtkit_.emplace(*mailbox_, time_, static_cast<IAgxRtkitHost&>(*this));
  interrupts_.emplace(*mailbox_, time_);

  // Step 12: Initialize waits on device control for the doorbell of step 16.
  uint8_t message[0x40];
  const ByteView initialize(message, device_control_encoder_->message_bytes());
  uint32_t index = 0;
  status = device_control_encoder_->initialize(initialize);
  if (status == Status::Ok) status = device_control_->send(initialize, &index);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "Initialize");
    return status;
  }

  // Steps 13 and 14.
  {
    kernel::ScopedMutex guard(rtkit_lock_);
    status = rtkit_->boot();
    if (status != Status::Ok) [[unlikely]] {
      fail(failure, "RTKit boot");
      return status;
    }
    status = rtkit_->start_endpoint(fwmsg::kEndpointFirmware);
    if (status == Status::Ok) status = rtkit_->start_endpoint(fwmsg::kEndpointDoorbell);
    if (status != Status::Ok) [[unlikely]] {
      fail(failure, "GPU endpoints");
      return status;
    }
  }
  interrupts_->start(r.lines, r.recv_not_empty, &dispatch, this);

  // Step 15: INIT.
  status = send(fwmsg::kEndpointFirmware, fwmsg::init(init_data_->initdata_gpu()));
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "INIT");
    return status;
  }
  // Step 16: DEVCTRL (the queued Initialize), then KICKFW. Initialize is not waited for (7.2).
  status = ring_doorbell(fwmsg::kDoorbellDeviceControl);
  if (status == Status::Ok) status = ring_doorbell(fwmsg::kDoorbellKickFirmware);
  if (status != Status::Ok) [[unlikely]] {
    fail(failure, "doorbells");
    return status;
  }
  // From now on firmware-cached unmaps go through the firmware (9.1.4).
  space_->set_cache_flush(&*cache_flush_);
  return Status::Ok;
}

Status AgxGpu::create_channels() {
  AgxInitData& data = *init_data_;
  const auto tx = [&](Optional<AgxTxChannel>& out, const AgxChannelMemory& memory, AgxRingState layout) {
    out.emplace(memory.state.cpu, memory.ring.cpu, layout, memory.message_bytes, memory.count, time_);
    return out->valid();
  };
  bool ok = tx(device_control_, data.ring(AgxInitData::Ring::DeviceControl), AgxRingState::channel());
  ok &= tx(fwctl_, data.ring(AgxInitData::Ring::FwCtl), AgxRingState::fwctl());
  for (uint32_t priority = 0; priority < kPriorities; ++priority)
    for (uint32_t pipe = 0; pipe < kPipeTypes; ++pipe) ok &= tx(pipes_[priority][pipe], data.pipe(priority, pipe), AgxRingState::channel());

  const auto rx = [&](Optional<AgxRxChannel>& out, const AgxChannelMemory& memory) {
    out.emplace(memory.state.cpu, memory.ring.cpu, memory.message_bytes, memory.count);
    return out->valid();
  };
  ok &= rx(event_, data.ring(AgxInitData::Ring::Event));
  ok &= rx(ktrace_, data.ring(AgxInitData::Ring::KernelTrace));
  ok &= rx(stats_, data.ring(AgxInitData::Ring::Statistics));
  // The firmware log: six ChannelStates one after the other, six sub-rings of 0x100 messages one after the other (see the status file).
  const AgxChannelMemory& log = data.ring(AgxInitData::Ring::FirmwareLog);
  const uint64_t subring_bytes = uint64_t{channel::kFirmwareLogMessages} * channel::kFirmwareLogMessageBytes;
  for (uint32_t i = 0; i < channel::kFirmwareLogSubrings; ++i) {
    ByteView state, ring;
    if (!log.state.cpu.try_subview(uint64_t{i} * channel::kStateBytes, channel::kStateBytes, &state) ||
        !log.ring.cpu.try_subview(i * subring_bytes, subring_bytes, &ring)) [[unlikely]]
      return Status::Invalid;
    firmware_log_[i].emplace(state, ring, channel::kFirmwareLogMessageBytes, channel::kFirmwareLogMessages);
    ok &= firmware_log_[i]->valid();
  }
  return ok ? Status::Ok : Status::Invalid;
}

void AgxGpu::compare_calibration(const AgxGpuResources& r) {
  const ConstByteView blobs[2] = {r.hw_cal_a, r.hw_cal_b};
  AgxFwView built[2] = {init_data_->hwdata_a(), init_data_->hwdata_b()};
  for (uint32_t which = 0; which < 2; ++which) {
    mismatch_[which] = kNoMismatch;
    const ConstByteView blob = blobs[which];
    const ConstByteView mine = built[which].bytes();
    for (uint64_t i = 0; i < blob.size(); ++i) {
      uint8_t ours = 0;
      if (!mine.try_get(i, &ours) || ours != blob[i]) {
        mismatch_[which] = i;
        break;
      }
    }
    if (mismatch_[which] != kNoMismatch) log(AgxLogLevel::Notice, which == 0 ? StringView("HwDataA differs from hw-cal-a") : StringView("HwDataB differs from hw-cal-b"));
  }
}

// --- Stop

Status AgxGpu::stop() {
  const bool was_up = mailbox_.has_value();
  if (!was_up) return Status::Ok;
  Status status = Status::Ok;
  if (space_.has_value()) space_->set_cache_flush(nullptr);
  if (interrupts_.has_value()) interrupts_->stop();
  if (rtkit_.has_value()) {
    kernel::ScopedMutex guard(rtkit_lock_);
    if (rtkit_->running()) status = rtkit_->shutdown();
  }
  teardown();
  return status;
}

void AgxGpu::teardown() {
  if (space_.has_value()) space_->set_cache_flush(nullptr);
  if (interrupts_.has_value()) interrupts_->stop();
  interrupts_.reset();
  rtkit_.reset();   // gives its buffers back (unmapped first)
  cache_flush_.reset();
  device_control_.reset();
  fwctl_.reset();
  for (auto& row : pipes_)
    for (Optional<AgxTxChannel>& pipe : row) pipe.reset();
  event_.reset();
  ktrace_.reset();
  stats_.reset();
  for (Optional<AgxRxChannel>& subring : firmware_log_) subring.reset();
  event_slots_.reset();
  if (space_.has_value()) {
    if (shared_stamps_.valid()) (void)space_->free(AgxKernelHeap::Shared, shared_stamps_.gpu);
    if (firmware_stamps_.valid()) (void)space_->free(AgxKernelHeap::Private, firmware_stamps_.gpu);
  }
  shared_stamps_ = AgxAllocation();
  firmware_stamps_ = AgxAllocation();
  {
    kernel::ScopedMutex guard(retire_lock_);
    retired_count_ = 0;   // their memory goes with the heaps below
  }
  if (init_data_.has_value()) init_data_->release();
  init_data_.reset();
  if (space_.has_value()) space_->shutdown();   // clears the firmware's tables: nothing freed above stays reachable
  space_.reset();
  sgx_ = nullptr;
  for (RtkitMapping& mapping : rtkit_mappings_) {
    mapping.memory.release();
    mapping.va = 0;
  }
  ttbs_.reset();
  handoff_.reset();
  mailbox_.reset();
  device_control_encoder_.reset();
  started_ = false;
}

// --- Messages to the firmware

Status AgxGpu::send(uint8_t endpoint, uint64_t payload) {
  if (has_crashed()) [[unlikely]] return Status::NoDevice;
  kernel::ScopedMutex guard(rtkit_lock_);
  if (!rtkit_.has_value()) [[unlikely]] return Status::NoDevice;
  return rtkit_->send(endpoint, payload);
}

Status AgxGpu::device_control(ConstByteView message) {
  if (has_crashed() || !device_control_.has_value()) [[unlikely]] return Status::NoDevice;
  kernel::ScopedMutex guard(device_control_lock_);
  uint32_t index = 0;
  Status status = device_control_->send(message, &index);
  if (status == Status::Ok) status = ring_doorbell(fwmsg::kDoorbellDeviceControl);
  if (status == Status::Ok) status = device_control_->wait_consumed(index);
  return status;
}

Status AgxGpu::flush_object_cache_if_wanted() {
  if (!space_.has_value()) [[unlikely]] return Status::NoDevice;
  if (!space_->object_cache_flush_wanted()) return Status::Ok;
  uint8_t bytes[0x40];
  const ByteView message(bytes, device_control_encoder_->message_bytes());
  Status status = device_control_encoder_->object_cache_flush(message);
  if (status == Status::Ok) status = device_control(message);
  if (status != Status::Ok) [[unlikely]] return status;   // the freed objects stay held: the firmware may still cache them
  space_->object_cache_flushed();
  return Status::Ok;
}

Status AgxGpu::destroy_context(const AgxAllocation& context) {
  ByteView bytes;
  if (!context.cpu.try_subview(0, 0x24, &bytes)) [[unlikely]] return Status::Invalid;
  AgxContextBytes current;   // as the firmware left them
  current.byte0 = __atomic_load_n(&bytes[0], __ATOMIC_ACQUIRE);
  current.byte1 = __atomic_load_n(&bytes[1], __ATOMIC_ACQUIRE);
  current.byte4 = __atomic_load_n(&bytes[4], __ATOMIC_ACQUIRE);
  current.byte23 = __atomic_load_n(&bytes[0x23], __ATOMIC_ACQUIRE);
  uint8_t storage[0x40];
  const ByteView message(storage, device_control_encoder_->message_bytes());
  Status status = device_control_encoder_->destroy_context(message, current, context.gpu);
  if (status == Status::Ok) status = device_control(message);
  if (status != Status::Ok) [[unlikely]] return status;
  return space_->free(AgxKernelHeap::Shared, context.gpu);
}

Status AgxGpu::retire_context(const AgxAllocation& context) {
  if (!context.valid() || !space_.has_value()) [[unlikely]] return Status::Invalid;
  {
    kernel::ScopedMutex guard(retire_lock_);
    if (retired_count_ < kRetiredContexts) {
      retired_[retired_count_++] = context;
      return Status::Ok;
    }
  }
  return destroy_context(context);   // no room in the list: destroyed now instead of later
}

Status AgxGpu::reap_contexts() {
  if (!space_.has_value() || !device_control_encoder_.has_value()) [[unlikely]] return Status::NoDevice;
  // One reaper at a time, so no context is destroyed twice. Each stays listed until the firmware destroyed it, so a failure leaves it for
  // the next attempt and a retire_context meanwhile can never fill the place it would go back to.
  kernel::ScopedMutex reaping(reap_lock_);
  for (;;) {
    AgxAllocation context;
    {
      kernel::ScopedMutex guard(retire_lock_);
      if (retired_count_ == 0) return Status::Ok;
      context = retired_[0];
    }
    const Status status = destroy_context(context);
    if (status != Status::Ok) [[unlikely]] return status;
    kernel::ScopedMutex guard(retire_lock_);
    // Only retire_context changes the list meanwhile, and it appends: the context is still first.
    for (uint32_t i = 1; i < retired_count_; ++i) retired_[i - 1] = retired_[i];
    --retired_count_;
  }
}

Status AgxGpu::before_kernel_allocation() {
  const Status status = reap_contexts();
  if (status != Status::Ok) [[unlikely]] return status;
  return flush_object_cache_if_wanted();
}

uint64_t AgxGpu::retired_contexts() const {
  kernel::ScopedMutex guard(retire_lock_);
  return retired_count_;
}

// --- IAgxRtkitHost

Status AgxGpu::allocate_buffer(uint8_t endpoint, uint64_t bytes, RtkitBuffer* out) {
  for (RtkitMapping& mapping : rtkit_mappings_) {
    if (mapping.va != 0) continue;
    if (bytes == 0 || bytes > UINT64_MAX - (uat::kPageBytes - 1)) [[unlikely]] return Status::Invalid;
    const uint64_t rounded = (bytes + uat::kPageBytes - 1) & ~(uat::kPageBytes - 1);   // the UAT maps 16 KiB pages
    if (!mapping.memory.allocate(allocator_, rounded, uat::kPageBytes)) [[unlikely]] return Status::OutOfMemory;
    uint64_t va = 0;
    const Status status = space_->map_rtkit_buffer(mapping.memory.bus(), rounded, &va);
    if (status != Status::Ok) [[unlikely]] {
      mapping.memory.release();
      return status;
    }
    mapping.va = va;
    mapping.endpoint = endpoint;
    out->cpu = mapping.memory.view().first(bytes);
    out->iova = va;
    return Status::Ok;
  }
  return Status::Busy;   // more buffers than the four system endpoints that ask for one
}

void AgxGpu::free_buffer(uint8_t endpoint, const RtkitBuffer& buffer) {
  for (RtkitMapping& mapping : rtkit_mappings_) {
    if (mapping.va == 0 || mapping.va != buffer.iova || mapping.endpoint != endpoint) continue;
    // Unmapped before the memory goes back: the coprocessor can no longer reach it. A failed unmap keeps the memory (never reused).
    if (space_.has_value() && space_->unmap_rtkit_buffer(mapping.va) != Status::Ok) [[unlikely]] return;
    mapping.memory.release();
    mapping.va = 0;
    return;
  }
}

void AgxGpu::application_message(uint8_t endpoint, uint64_t payload) {
  if (endpoint == fwmsg::kEndpointFirmware && fwmsg::type_of(payload) == fwmsg::kRxDoorbell) {
    count(counters_.rx_doorbells);
    __atomic_store_n(&rx_pending_, true, __ATOMIC_RELEASE);
    return;
  }
  count(counters_.unknown_messages);   // 6.3: the doorbell is the firmware's only message to the AP
}

void AgxGpu::syslog_line(StringView context, StringView text) {
  count(counters_.log_lines);
  if (listener_ != nullptr) listener_->log(AgxLogSource::Syslog, AgxLogLevel::Info, context, text);
}

void AgxGpu::crashed(ConstByteView crash_log) {
  __atomic_store_n(&crashed_, true, __ATOMIC_RELEASE);
  if (crash_reported_) return;
  crash_reported_ = true;
  if (listener_ != nullptr) listener_->crashed(crash_log);
}

void AgxGpu::log(AgxLogLevel level, StringView text) {
  if (listener_ != nullptr) listener_->log(AgxLogSource::Driver, level, StringView(), text);
}

// --- Dispatch

void AgxGpu::dispatch(void* context) {
  AgxGpu& self = *static_cast<AgxGpu*>(context);
  {
    kernel::ScopedMutex guard(self.rtkit_lock_);
    if (!self.rtkit_.has_value()) return;
    (void)self.rtkit_->poll();   // a failed echo is counted by the RTKit layer; the rest is drained
  }
  if (__atomic_exchange_n(&self.rx_pending_, false, __ATOMIC_ACQ_REL)) self.drain_rings();
}

void AgxGpu::service() {
  if (!interrupts_.has_value()) return;
  interrupts_->poll();
  // A doorbell taken by a wait loop of the RTKit layer (inside the handshake) is drained here as well.
  if (__atomic_exchange_n(&rx_pending_, false, __ATOMIC_ACQ_REL)) drain_rings();
}

void AgxGpu::drain_rings() {
  kernel::ScopedMutex guard(rx_lock_);
  if (!event_.has_value()) return;
  uint8_t bytes[kLargestRxMessage];
  const ByteView buffer(bytes, sizeof(bytes));
  // 10.9: firmware log, kernel trace, statistics, then events.
  drain_firmware_log();
  for (;;) {
    const AgxRxChannel::Receive got = ktrace_->receive(buffer);
    if (got == AgxRxChannel::Receive::Empty) break;
    if (got == AgxRxChannel::Receive::Corrupt) [[unlikely]] {
      count(counters_.corrupt_rings);
      break;
    }
    AgxKernelTrace trace;
    if (agx_decode_kernel_trace(buffer.first(ktrace_->message_bytes()), &trace)) count(counters_.kernel_traces);
  }
  for (;;) {
    const AgxRxChannel::Receive got = stats_->receive(buffer);
    if (got == AgxRxChannel::Receive::Empty) break;
    if (got == AgxRxChannel::Receive::Corrupt) [[unlikely]] {
      count(counters_.corrupt_rings);
      break;
    }
    AgxStatistic statistic;
    if (!agx_decode_statistic(buffer.first(stats_->message_bytes()), &statistic)) [[unlikely]] continue;
    count(counters_.statistics);
    if (statistic.has_power) __atomic_store_n(&counters_.last_power, statistic.power, __ATOMIC_RELAXED);
  }
  for (;;) {
    const AgxRxChannel::Receive got = event_->receive(buffer);
    if (got == AgxRxChannel::Receive::Empty) break;
    if (got == AgxRxChannel::Receive::Corrupt) [[unlikely]] {
      count(counters_.corrupt_rings);
      break;
    }
    const AgxEventMessage message = agx_decode_event(buffer.first(event_->message_bytes()));
    if (message.kind == AgxEventKind::Malformed) [[unlikely]] {
      count(counters_.malformed_events);
      continue;
    }
    if (message.kind == AgxEventKind::Unknown) {
      count(counters_.unknown_events);
      log(AgxLogLevel::Warning, "unknown firmware event");
      continue;
    }
    count(counters_.events);
    if (listener_ != nullptr) listener_->event(message);
  }
}

void AgxGpu::drain_firmware_log() {
  uint8_t bytes[kLargestRxMessage];
  const ByteView buffer(bytes, sizeof(bytes));
  const ConstByteView payloads = init_data_->firmware_log_payload().cpu;
  for (uint32_t subring = 0; subring < channel::kFirmwareLogSubrings; ++subring) {
    AgxRxChannel& ring = *firmware_log_[subring];
    for (;;) {
      const AgxRxChannel::Receive got = ring.receive(buffer);
      if (got == AgxRxChannel::Receive::Empty) break;
      if (got == AgxRxChannel::Receive::Corrupt) [[unlikely]] {
        count(counters_.corrupt_rings);
        break;
      }
      AgxFirmwareLogLine line;
      if (agx_decode_firmware_log(subring, buffer.first(ring.message_bytes()), payloads, &line) != AgxLogDecode::Line) {
        count(counters_.log_skipped);
        continue;
      }
      count(counters_.log_lines);
      if (listener_ != nullptr) listener_->log(AgxLogSource::Firmware, line.level, StringView(), line.text);
    }
  }
}

AgxGpu::Counters AgxGpu::counters() const {
  Counters out;
  const auto load = [](const uint64_t& value) { return __atomic_load_n(&value, __ATOMIC_RELAXED); };
  out.rx_doorbells = load(counters_.rx_doorbells);
  out.events = load(counters_.events);
  out.unknown_events = load(counters_.unknown_events);
  out.malformed_events = load(counters_.malformed_events);
  out.log_lines = load(counters_.log_lines);
  out.log_skipped = load(counters_.log_skipped);
  out.kernel_traces = load(counters_.kernel_traces);
  out.statistics = load(counters_.statistics);
  out.corrupt_rings = load(counters_.corrupt_rings);
  out.unknown_messages = load(counters_.unknown_messages);
  out.last_power = load(counters_.last_power);
  return out;
}

}  // namespace hardware::agx
