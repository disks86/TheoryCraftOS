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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwschedServer.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kMsgqBit = 1u << 0;
constexpr uint32_t kReadBufferDwords = 256;   // the longest message a header can describe, plus one
constexpr uint32_t kExtendedWindowStart = 0xc0000000u, kExtendedWindowBytes = 512u * 1024 * 1024;

bool is_acknowledgement(uint32_t header) {
  const uint32_t type = HfiHeader::type(header & ~(kHfiHeaderNop | kHfiHeaderRecord));
  return type == HfiHeader::kTypeAck || type == HfiHeader::kTypeAckV1;
}

// Page aligned, inside the 32-bit space, and not at GMU address 0 (0 means "not mapped for the GMU" in a reply).
[[nodiscard]] bool valid_window(const HwschedWindow& window) {
  if (window.bytes == 0) return true;
  const bool aligned = ((window.start | window.bytes) & (AdrenoGmuHwschedServer::kPage - 1)) == 0;
  return aligned && window.start != 0 && uint64_t{window.start} + window.bytes <= (uint64_t{1} << 32);
}

// Rounds `value` up to `align` (a power of two); false when that leaves 32 bits.
[[nodiscard]] bool round_up(uint32_t value, uint64_t align, uint32_t* out) {
  const uint64_t rounded = (uint64_t{value} + align - 1) & ~(align - 1);
  if (rounded > UINT32_MAX) [[unlikely]] return false;
  *out = static_cast<uint32_t>(rounded);
  return true;
}

uint64_t page_or_more(uint32_t log2) {
  const uint64_t align = uint64_t{1} << log2;
  return align < AdrenoGmuHwschedServer::kPage ? AdrenoGmuHwschedServer::kPage : align;
}

}  // namespace

HwschedParse parse_priority_update_done(ArrayView<const uint32_t> message, PriorityUpdateDone* out) {
  *out = PriorityUpdateDone{};
  if (message.empty()) [[unlikely]] return HwschedParse::Truncated;
  if (HfiHeader::id(message[0]) != kHfiContextPriUpdateDone) [[unlikely]] return HwschedParse::WrongId;
  const uint32_t said = HfiHeader::dwords(message[0]);
  if (said < 4 || said > message.size()) [[unlikely]] return HwschedParse::Truncated;
  *out = PriorityUpdateDone{message[1], message[2], message[3]};
  return HwschedParse::Ok;
}

HwschedParse parse_syncobj_query(ArrayView<const uint32_t> message, SyncobjQuery* out) {
  *out = SyncobjQuery{};
  if (message.empty()) [[unlikely]] return HwschedParse::Truncated;
  if (HfiHeader::id(message[0]) != kHfiSyncobjQuery) [[unlikely]] return HwschedParse::WrongId;
  const uint32_t said = HfiHeader::dwords(message[0]);
  if (said < 8 || said > message.size()) [[unlikely]] return HwschedParse::Truncated;
  out->version = message[1];
  out->context = message[2];
  out->timestamp = message[3];
  for (uint32_t i = 0; i < 4; ++i) out->mask[i] = message[4 + i];
  return HwschedParse::Ok;
}

bool default_hwsched_windows(const ChipInfo& chip, HwschedWindows* out) {
  *out = HwschedWindows{};
  if (generation(chip) == Generation::A6xx) return false;
  out->uncached = HwschedWindow{kExtendedWindowStart, kExtendedWindowBytes};
  return true;
}

bool AdrenoGmuHwschedServer::bind(AdrenoGmuHfiChannel& channel, AdrenoGmuHfiQueues& queues, AdrenoGmuRegisterMap& map,
                                  IAdrenoGmuRequestMemory& memory, IAdrenoGmuHwschedEvents& events, IAdrenoGmuCounters* counters,
                                  const HwschedWindows& windows, bool legacy_forms) {
  release_all();
  if (!valid_window(windows.uncached) || !valid_window(windows.cached)) [[unlikely]] return false;
  has_uncached_ = windows.uncached.bytes != 0;
  has_cached_ = windows.cached.bytes != 0;
  if (has_uncached_ && !uncached_.reset(windows.uncached.start, windows.uncached.bytes)) [[unlikely]] return false;
  if (has_cached_ && !cached_.reset(windows.cached.start, windows.cached.bytes)) [[unlikely]] return false;
  channel_ = &channel;
  queues_ = &queues;
  map_ = &map;
  memory_ = &memory;
  events_ = &events;
  counters_ = counters;
  legacy_ = legacy_forms;
  phase_ = Phase::Stopped;
  channel.set_request_handler(this);
  return true;
}

void AdrenoGmuHwschedServer::set_phase(Phase phase) {
  if (phase == Phase::Stopped) {
    stop();
    return;
  }
  phase_ = phase;
  if (channel_) channel_->set_request_handler(this);
}

void AdrenoGmuHwschedServer::stop() {
  phase_ = Phase::Stopped;
  if (channel_ && channel_->request_handler() == this) channel_->set_request_handler(nullptr);
}

void AdrenoGmuHwschedServer::release_all() {
  for (uint32_t i = 0; i < allocation_count_; ++i) {
    Allocation& a = allocation_[i];
    memory_->release(a.buffer);
    if (a.gmu_address != 0) {
      const bool cached = (a.flags & kMemGmuCachedWindow) != 0;
      (void)(cached ? cached_.release(a.gmu_address) : uncached_.release(a.gmu_address));
    }
    a = Allocation{};
  }
  allocation_count_ = 0;
}

const AdrenoGmuHwschedServer::Allocation* AdrenoGmuHwschedServer::find(uint32_t gmu_handle) const {
  for (uint32_t i = 0; i < allocation_count_; ++i)
    if (allocation_[i].gmu_handle == gmu_handle) return &allocation_[i];
  return nullptr;
}

HfiResult AdrenoGmuHwschedServer::refuse(Refusal why) {
  refusal_ = why;
  return HfiResult::RequestFailed;
}

HfiResult AdrenoGmuHwschedServer::reply(uint32_t id, const HfiPayload& payload) {
  const HfiResult sent = channel_->send_reply(id, payload);
  if (sent != HfiResult::Ok) [[unlikely]] {
    refusal_ = Refusal::ReplyFailed;
    return sent;
  }
  ++served_;
  return HfiResult::Ok;
}

HfiResult AdrenoGmuHwschedServer::serve_mem_alloc(ArrayView<const uint32_t> message) {
  MemAllocRequest request;
  if (parse_mem_alloc(message, legacy_, &request) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
  HfiPayload payload;
  // A handle the firmware already has (a repeated request): the same buffer again, if it is the same request.
  if (const Allocation* known = find(request.gmu_handle)) {
    if (known->kind != request.kind || known->bytes < request.bytes) [[unlikely]] return refuse(Refusal::HandleMismatch);
    if (!build_mem_alloc_reply(request, known->buffer.gpu_address, known->gmu_address, &payload)) [[unlikely]] return refuse(Refusal::Malformed);
    return reply(kHfiMemAlloc, payload);
  }
  if (allocation_count_ == kMaxAllocations) [[unlikely]] return refuse(Refusal::TooMany);
  const bool uncached_flag = (request.flags & kMemGmuUncachedWindow) != 0, cached_flag = (request.flags & kMemGmuCachedWindow) != 0;
  const bool mmio = is_mmio_kind(request.kind);
  const bool on_gmu = (request.flags & kMemGmuAccess) != 0 || mmio;
  if (uncached_flag && cached_flag) [[unlikely]] return refuse(Refusal::Malformed);
  // Size and GMU address: whole pages at least, and the request's own alignments (9.2: bits 7:0 the address, 15:8 the mapping size).
  uint32_t bytes = 0;
  if (!round_up(request.bytes, page_or_more(request.mapping_align_log2()), &bytes)) [[unlikely]] return refuse(Refusal::Malformed);
  uint32_t gmu_address = 0;
  RangeAllocator<kMaxAllocations + 1>* window = nullptr;
  if (on_gmu) {
    const bool has = cached_flag ? has_cached_ : has_uncached_;
    if (!has) [[unlikely]] return refuse(Refusal::NoWindow);
    window = cached_flag ? &cached_ : &uncached_;
    const Optional<uint64_t> placed = window->allocate(bytes, page_or_more(request.gmu_align_log2()));
    if (!placed.has_value()) [[unlikely]] return refuse(Refusal::NoSpace);
    gmu_address = static_cast<uint32_t>(placed.value());
  }
  Allocation allocation;
  const bool allocated = mmio ? memory_->map_registers(request.kind, bytes, gmu_address, &allocation.buffer)
                              : memory_->allocate(request.kind, request.flags, bytes, gmu_address, &allocation.buffer);
  if (!allocated) [[unlikely]] {
    if (window) (void)window->release(gmu_address);
    return refuse(Refusal::AllocationFailed);
  }
  if (!mmio && (request.flags & kMemHostZeroInit) != 0) allocation.buffer.host.fill(0);
  allocation.gmu_handle = request.gmu_handle;
  allocation.kind = request.kind;
  allocation.flags = request.flags;
  allocation.bytes = bytes;
  allocation.gmu_address = gmu_address;
  allocation.registers = mmio;
  allocation_[allocation_count_++] = allocation;
  if (!build_mem_alloc_reply(request, allocation.buffer.gpu_address, gmu_address, &payload)) [[unlikely]] return refuse(Refusal::Malformed);
  return reply(kHfiMemAlloc, payload);
}

HfiResult AdrenoGmuHwschedServer::serve_counter(ArrayView<const uint32_t> message) {
  GmuCounterRequest request;
  if (parse_gmu_counter(message, kHfiGmuCntrRegister, &request) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
  uint32_t low = 0, high = 0;
  // No counter free (or no allocator): 0 and 0, which the firmware takes as "no counter" (9.4).
  if (!counters_ || !counters_->reserve(request.group, request.countable, &low, &high)) {
    low = 0;
    high = 0;
  }
  HfiPayload payload;
  if (!build_gmu_counter_reply(request, low, high, &payload)) [[unlikely]] {
    if (low != 0 || high != 0) counters_->release(request.group, request.countable);
    return refuse(Refusal::Malformed);
  }
  return reply(kHfiGmuCntrRegister, payload);
}

HfiResult AdrenoGmuHwschedServer::serve_context_bad(ArrayView<const uint32_t> message) {
  ContextBad bad;
  if (parse_context_bad(message, legacy_, &bad) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
  const uint32_t error = events_->context_bad(bad);
  HfiPayload payload;
  if (!build_context_bad_reply(bad.header, error, &payload)) [[unlikely]] return refuse(Refusal::Malformed);
  return reply(kHfiContextBad, payload);
}

HfiResult AdrenoGmuHwschedServer::serve(ArrayView<const uint32_t> message) {
  if (message.empty() || !channel_) [[unlikely]] return refuse(Refusal::Malformed);
  const uint32_t id = HfiHeader::id(message[0]);
  if (id == kHfiError) {   // fatal in every phase
    GmuErrorReport report;
    if (parse_error_message(message, &report) != HwschedParse::Ok) [[unlikely]] report.header = message[0];
    events_->fault(report);
    return HfiResult::FirmwareError;
  }
  if (phase_ == Phase::Stopped) [[unlikely]] {
    unexpected_id_ = id;
    return HfiResult::Unexpected;
  }
  switch (id) {
    case kHfiMemAlloc: return serve_mem_alloc(message);
    case kHfiGmuCntrRegister: return serve_counter(message);
    case kHfiProcessTrace:
      if (parse_header_only(message, id) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      events_->drain_trace();
      ++served_;
      return HfiResult::Ok;
    case kHfiPlatformLa: {
      PlatformLaRequest request;
      if (parse_platform_la(message, &request) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      if (!events_->scale_gmu(request.gmu_level)) [[unlikely]] return refuse(Refusal::EventRefused);
      ++served_;
      return HfiResult::Ok;
    }
    default: break;
  }
  if (phase_ != Phase::Running) [[unlikely]] {   // Hfi.md 9.1 step 7: any other message during the start is an error
    unexpected_id_ = id;
    return HfiResult::Unexpected;
  }
  switch (id) {
    case kHfiTsRetire: {
      TsRetire retire;
      if (parse_ts_retire(message, &retire) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      events_->retired(retire);
      ++served_;
      return HfiResult::Ok;
    }
    case kHfiContextBad: return serve_context_bad(message);
    case kHfiGmuCntrRelease: {
      GmuCounterRequest request;
      if (parse_gmu_counter(message, kHfiGmuCntrRelease, &request) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      if (counters_) counters_->release(request.group, request.countable);
      ++served_;
      return HfiResult::Ok;
    }
    case kHfiContextPriUpdateDone: {
      PriorityUpdateDone done;
      if (parse_priority_update_done(message, &done) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      events_->priority_updated(done);
      ++served_;
      return HfiResult::Ok;
    }
    case kHfiSyncobjQuery: {
      SyncobjQuery query;
      if (parse_syncobj_query(message, &query) != HwschedParse::Ok) [[unlikely]] return refuse(Refusal::Malformed);
      events_->syncobj_query(query);
      ++served_;
      return HfiResult::Ok;
    }
    case kHfiDebug:
    case kHfiLogBlock:   // logged only (Hfi.md 4)
      ++log_messages_;
      return HfiResult::Ok;
    default:
      unexpected_id_ = id;
      return HfiResult::Unexpected;
  }
}

HfiResult AdrenoGmuHwschedServer::process_messages() {
  if (!channel_ || !queues_ || !map_ || !queues_->ready()) [[unlikely]] return HfiResult::NotReady;
  map_->gmu_write(reg::gmu::kGmuGmu2hostIntrClr, kMsgqBit);
  uint32_t buffer[kReadBufferDwords];
  for (;;) {
    uint32_t length = 0;
    const AdrenoGmuHfiQueues::Status read = queues_->read(AdrenoGmuHfiQueues::kResponse, ArrayView<uint32_t>(buffer, kReadBufferDwords), &length);
    if (read == AdrenoGmuHfiQueues::Status::Empty) return HfiResult::Ok;
    if (read != AdrenoGmuHfiQueues::Status::Ok) [[unlikely]] return HfiResult::Corrupt;
    if (is_acknowledgement(buffer[0])) {   // nobody waits for it any more
      ++stale_;
      continue;
    }
    const HfiResult served = serve(ArrayView<const uint32_t>(buffer, length));
    if (served != HfiResult::Ok) [[unlikely]] return served;
  }
}

}  // namespace hardware::adreno_gmu
