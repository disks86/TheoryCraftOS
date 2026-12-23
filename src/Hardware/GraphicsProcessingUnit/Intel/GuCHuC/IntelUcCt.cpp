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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"

namespace hardware::intel_uc {

namespace {

// Events that complete a request sent earlier: their sender reserved their length as G2H credit (8.6 receiving, step 5; 10.3; 9.1; 10.8).
constexpr uint16_t kCompletionEvents[] = {
    abi::kActionSchedContextModeDone,      abi::kActionDeregisterContextDone, abi::kActionTlbInvalidationDone,
    abi::kActionPageReclamationDone,       abi::kActionNotifyMultiQueueContextCgpSyncDone,
};

bool completes_request(uint16_t action) {
  for (const uint16_t a : kCompletionEvents)
    if (a == action) return true;
  return false;
}

// Free dwords between the writer's tail and the reader's head, one dword kept empty so that head == tail always means "empty".
constexpr uint32_t ring_space(uint32_t tail, uint32_t head, uint32_t size) { return (size + head - tail - 1) % size; }
constexpr uint32_t ring_used(uint32_t tail, uint32_t head, uint32_t size) { return (size + tail - head) % size; }

}  // namespace

const char* uc_ct_status_name(UcCtStatus status) {
  switch (status) {
    case UcCtStatus::Ok: return "ok";
    case UcCtStatus::NotEnabled: return "CT not enabled";
    case UcCtStatus::Broken: return "CT channel broken";
    case UcCtStatus::OutOfMemory: return "no memory for the CT buffers";
    case UcCtStatus::RegisterFailed: return "CT registration failed";
    case UcCtStatus::BadRequest: return "bad CT request";
    case UcCtStatus::NoSpace: return "no CT space";
    case UcCtStatus::Timeout: return "no answer from the GuC";
    case UcCtStatus::Failure: return "GuC answered failure";
    case UcCtStatus::RetryExhausted: return "GuC kept asking for a retry";
    case UcCtStatus::ResponseTooLong: return "GuC answer too long";
    case UcCtStatus::Busy: return "requests outstanding";
  }
  return "unknown";
}

const char* uc_ct_break_name(UcCtBreak reason) {
  switch (reason) {
    case UcCtBreak::None: return "none";
    case UcCtBreak::DescriptorStatus: return "descriptor status";
    case UcCtBreak::BadIndex: return "index outside the ring";
    case UcCtBreak::BadLength: return "message longer than the ring holds";
    case UcCtBreak::BadFormat: return "message not in HXG format";
    case UcCtBreak::BadOrigin: return "message not from the GuC";
    case UcCtBreak::BadType: return "message of an unexpected type";
    case UcCtBreak::UntrackedFence: return "answer to an untracked fence";
    case UcCtBreak::NoProgress: return "no space for 1 s";
    case UcCtBreak::ResponseTimeout: return "no answer for 1 s";
  }
  return "unknown";
}

UcCtChannel::UcCtChannel(UcMmioTransport& mmio, IUcGgtt& ggtt, driver::ITimeSource& time, const UcPlatform& platform, uint64_t ggtt_floor,
                         uint64_t ggtt_top)
    : mmio_(mmio),
      ggtt_(ggtt),
      time_(time),
      layout_(uc_ct_layout(platform)),
      geometry_(uc_ct_geometry(layout_)),
      floor_(ggtt_floor),
      top_(ggtt_top) {
  const uint32_t g2h_dwords = geometry_.g2h_ring_bytes / 4;
  credits_total_ = g2h_dwords - g2h_dwords / geometry_.g2h_reserve_divisor;
}

uint64_t UcCtChannel::h2g_descriptor_ggtt() const { return h2g_memory_.ggtt() + geometry_.h2g_descriptor; }
uint64_t UcCtChannel::h2g_ring_ggtt() const { return h2g_memory_.ggtt() + geometry_.h2g_ring; }
uint64_t UcCtChannel::g2h_descriptor_ggtt() const { return (geometry_.split ? g2h_memory_.ggtt() : h2g_memory_.ggtt()) + geometry_.g2h_descriptor; }
uint64_t UcCtChannel::g2h_ring_ggtt() const { return (geometry_.split ? g2h_memory_.ggtt() : h2g_memory_.ggtt()) + geometry_.g2h_ring; }

UcCtCounters UcCtChannel::counters() const {
  UcCtCounters c;
  {
    kernel::ScopedMutex hold(h2g_.mutex);
    c.sent = h2g_.sent;
    c.wraps = h2g_.wraps;
  }
  {
    kernel::ScopedMutex hold(g2h_.mutex);
    c.received = g2h_.received;
    c.events = g2h_.events;
    c.skipped = g2h_.skipped;
    c.credit_underflows = g2h_.credit_underflows;
    c.fast_failures = g2h_.fast_failures;
  }
  return c;
}

// --- Set-up

bool UcCtChannel::reset_rings() {
  const ByteView h2g = h2g_memory_.cpu();
  const ByteView g2h = geometry_.split ? g2h_memory_.cpu() : h2g;
  const UcSharedDwords h2g_desc(h2g.subview(geometry_.h2g_descriptor, kCtDescriptorBytes));
  const UcSharedDwords h2g_ring(h2g.subview(geometry_.h2g_ring, geometry_.h2g_ring_bytes));
  const UcSharedDwords g2h_desc(g2h.subview(geometry_.g2h_descriptor, kCtDescriptorBytes));
  const UcSharedDwords g2h_ring(g2h.subview(geometry_.g2h_ring, geometry_.g2h_ring_bytes));
  if (!h2g_desc.valid() || !h2g_ring.valid() || !g2h_desc.valid() || !g2h_ring.valid()) [[unlikely]] return false;
  // The views change only under their side's lock: a receiver that runs from an interrupt while the channel is re-enabled sees either the
  // old views (and stops, the channel being down) or the new ones.
  {
    kernel::ScopedMutex hold(h2g_.mutex);
    h2g_desc_ = h2g_desc;
    h2g_ring_ = h2g_ring;
  }
  {
    kernel::ScopedMutex hold(g2h_.mutex);
    g2h_desc_ = g2h_desc;
    g2h_ring_ = g2h_ring;
  }
  // Zero both rings and both descriptors before registering (8.6).
  UcSharedDwords(h2g).fill(0, h2g.size() / 4, 0);
  if (geometry_.split) UcSharedDwords(g2h).fill(0, g2h.size() / 4, 0);
  UcSharedDwords::publish_fence();
  h2g_memory_.cpu_wrote(h2g);
  if (geometry_.split) g2h_memory_.cpu_wrote(g2h);
  {
    kernel::ScopedMutex hold(h2g_.mutex);
    h2g_.tail = 0;
    h2g_.head_cache = 0;
  }
  {
    kernel::ScopedMutex hold(g2h_.mutex);
    g2h_.head = 0;
  }
  __atomic_store_n(&credits_, credits_total_, __ATOMIC_RELEASE);
  kernel::ScopedMutex hold(pending_mutex_);
  for (FastRecord& record : fast_) record = FastRecord();
  fast_next_ = 0;
  return true;
}

bool UcCtChannel::self_config(uint16_t key, uint64_t value, uint32_t length) {
  const uint32_t request[] = {hxg_request(HxgType::Request, abi::kActionHost2gucSelfCfg), klv_header(key, static_cast<uint16_t>(length)),
                              static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
  UcMmioReply reply;
  const UcMmioStatus status = mmio_.send(ArrayView<const uint32_t>(request, 4), &reply);
  // DATA0 is the number of keys the GuC took: exactly this one.
  return status == UcMmioStatus::Ok && reply.data0 == 1;
}

UcCtStatus UcCtChannel::register_rings() {
  const bool ok = self_config(abi::kKlvSelfCfgH2gCtbDescriptorAddr, h2g_descriptor_ggtt(), 2) &&
                  self_config(abi::kKlvSelfCfgH2gCtbAddr, h2g_ring_ggtt(), 2) &&
                  self_config(abi::kKlvSelfCfgH2gCtbSize, geometry_.h2g_ring_bytes, 1) &&
                  self_config(abi::kKlvSelfCfgG2hCtbDescriptorAddr, g2h_descriptor_ggtt(), 2) &&
                  self_config(abi::kKlvSelfCfgG2hCtbAddr, g2h_ring_ggtt(), 2) &&
                  self_config(abi::kKlvSelfCfgG2hCtbSize, geometry_.g2h_ring_bytes, 1);
  if (!ok) [[unlikely]] return UcCtStatus::RegisterFailed;
  const uint32_t control[] = {hxg_request(HxgType::Request, abi::kActionHost2gucControlCtb), 1};
  UcMmioReply reply;
  if (mmio_.send(ArrayView<const uint32_t>(control, 2), &reply) != UcMmioStatus::Ok || reply.data0 != 0) [[unlikely]] return UcCtStatus::RegisterFailed;
  return UcCtStatus::Ok;
}

UcCtStatus UcCtChannel::enable() {
  __atomic_store_n(&enabled_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
  abort_waiters();
  if (!h2g_memory_.valid()) {
    if (!h2g_memory_.allocate(ggtt_, geometry_.h2g_allocation_bytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]]
      return UcCtStatus::OutOfMemory;
  }
  if (geometry_.split && !g2h_memory_.valid()) {
    if (!g2h_memory_.allocate(ggtt_, geometry_.g2h_allocation_bytes, UcMemoryPlace::System, floor_, top_)) [[unlikely]]
      return UcCtStatus::OutOfMemory;
  }
  if (!reset_rings()) [[unlikely]] return UcCtStatus::OutOfMemory;
  __atomic_store_n(&broken_, 0u, __ATOMIC_RELEASE);
  const UcCtStatus status = register_rings();
  if (status != UcCtStatus::Ok) [[unlikely]] return status;
  __atomic_store_n(&enabled_, 1u, __ATOMIC_RELEASE);
  return UcCtStatus::Ok;
}

UcCtStatus UcCtChannel::disable(bool tell_guc) {
  // A stopped channel is still registered in the GuC: it counts as up here.
  const bool was_stopped = __atomic_exchange_n(&stopped_, 0u, __ATOMIC_ACQ_REL) != 0;
  const bool was = (__atomic_exchange_n(&enabled_, 0u, __ATOMIC_ACQ_REL) != 0) | was_stopped;
  abort_waiters();
  if (!was || !tell_guc) return UcCtStatus::Ok;
  const uint32_t control[] = {hxg_request(HxgType::Request, abi::kActionHost2gucControlCtb), 0};
  UcMmioReply reply;
  if (mmio_.send(ArrayView<const uint32_t>(control, 2), &reply) != UcMmioStatus::Ok || reply.data0 != 0) [[unlikely]] return UcCtStatus::RegisterFailed;
  return UcCtStatus::Ok;
}

UcCtStatus UcCtChannel::stop() {
  kernel::ScopedMutex hold(h2g_.mutex);
  if (!enabled()) [[unlikely]] return UcCtStatus::NotEnabled;
  // Senders write (and take credit) only under this mutex and only while enabled: once it is clear below, nothing new goes out. All credit
  // back means no blocking request waits and no completion event is due, so no answer can arrive for a request the stop would abort.
  if (credits_available() != credits_total_) return UcCtStatus::Busy;   // (an ordinary outcome: the caller tries again later)
  __atomic_store_n(&enabled_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&stopped_, 1u, __ATOMIC_RELEASE);
  return UcCtStatus::Ok;
}

UcCtStatus UcCtChannel::restart() {
  kernel::ScopedMutex hold(h2g_.mutex);
  if (!stopped() || !h2g_ring_.valid()) [[unlikely]] return UcCtStatus::NotEnabled;
  const uint32_t size = static_cast<uint32_t>(h2g_ring_.count());
  h2g_memory_.device_wrote(h2g_desc_.bytes());
  const uint32_t head = h2g_desc_.load(kCtDescHead);
  if (head >= size) [[unlikely]] {
    __atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
    h2g_desc_.store(kCtDescStatus, h2g_desc_.load(kCtDescStatus) | kCtStatusOverflow);
    h2g_memory_.cpu_wrote(h2g_desc_.bytes());
    mark_broken(UcCtBreak::BadIndex);
    return UcCtStatus::Broken;
  }
  h2g_ring_.fill(0, size, 0);
  h2g_.tail = head;
  h2g_.head_cache = head;
  UcSharedDwords::publish_fence();
  h2g_memory_.cpu_wrote(h2g_ring_.bytes());
  h2g_desc_.store(kCtDescTail, head);
  h2g_memory_.cpu_wrote(h2g_desc_.bytes());
  __atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&enabled_, 1u, __ATOMIC_RELEASE);
  return UcCtStatus::Ok;
}

void UcCtChannel::release() {
  __atomic_store_n(&enabled_, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&stopped_, 0u, __ATOMIC_RELEASE);
  abort_waiters();
  {
    kernel::ScopedMutex writer(h2g_.mutex);
    h2g_desc_ = UcSharedDwords();
    h2g_ring_ = UcSharedDwords();
  }
  {
    kernel::ScopedMutex reader(g2h_.mutex);
    g2h_desc_ = UcSharedDwords();
    g2h_ring_ = UcSharedDwords();
  }
  h2g_memory_.release();
  g2h_memory_.release();
}

void UcCtChannel::abort_waiters() {
  kernel::ScopedMutex hold(pending_mutex_);
  for (Waiter& waiter : waiters_)
    if (waiter.state == SlotState::Waiting || waiter.state == SlotState::Busy) waiter.state = SlotState::Aborted;
}

void UcCtChannel::mark_broken(UcCtBreak reason) {
  uint32_t expected = 0;
  if (!__atomic_compare_exchange_n(&broken_, &expected, static_cast<uint32_t>(reason), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
  abort_waiters();
  if (listener_) listener_->on_broken(reason);
}

// --- Credit

bool UcCtChannel::take_credit(uint32_t dwords) {
  uint32_t current = __atomic_load_n(&credits_, __ATOMIC_ACQUIRE);
  for (;;) {
    if (current < dwords) return false;   // (no room now: an ordinary outcome)
    if (__atomic_compare_exchange_n(&credits_, &current, current - dwords, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
  }
}

void UcCtChannel::give_credit(uint32_t dwords) {
  uint32_t current = __atomic_load_n(&credits_, __ATOMIC_ACQUIRE);
  for (;;) {
    uint32_t next = current + dwords;
    const bool over = dwords > credits_total_ - current;
    // More back than was taken: a completion event nobody reserved for. Keep the count sane and note it.
    next = over ? credits_total_ : next;
    if (__atomic_compare_exchange_n(&credits_, &current, next, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      if (over) [[unlikely]] ++g2h_.credit_underflows;   // (called with receive_mutex_ held)
      return;
    }
  }
}

uint16_t UcCtChannel::next_fence(bool tracked) {
  const uint16_t n = __atomic_fetch_add(&h2g_.fence, uint16_t{1}, __ATOMIC_RELAXED);
  return static_cast<uint16_t>((n & kCtFenceMask) | (tracked ? 0 : kCtFenceUntracked));
}

// --- Sending

UcCtChannel::Write UcCtChannel::write_message(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit) {
  kernel::ScopedMutex hold(h2g_.mutex);
  const Write result = write_locked(fence, message, credit);
  if (result == Write::Done) publish_locked();
  return result;
}

void UcCtChannel::publish_locked() {
  UcSharedDwords::publish_fence();   // the messages before the new tail
  h2g_desc_.store(kCtDescTail, h2g_.tail);
  h2g_memory_.cpu_wrote(h2g_desc_.bytes());
  mmio_.notify_guc();
}

UcCtChannel::Write UcCtChannel::write_locked(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit) {
  if (!enabled()) [[unlikely]] return Write::Down;
  if (broken()) [[unlikely]] return Write::Broken;
  const uint32_t size = static_cast<uint32_t>(h2g_ring_.count());
  const uint32_t needed = static_cast<uint32_t>(message.size()) + 1;
  uint32_t tail = h2g_.tail;
  const bool wrap = needed > size - tail;
  const uint32_t required = wrap ? (size - tail) + needed : needed;
  if (ring_space(tail, h2g_.head_cache, size) < required) {
    h2g_memory_.device_wrote(h2g_desc_.bytes());
    const uint32_t head = h2g_desc_.load(kCtDescHead);
    if (head >= size) [[unlikely]] {
      // A head beyond the ring is corruption: flag it in the descriptor and stop using the channel (8.6 sending, step 1).
      h2g_desc_.store(kCtDescStatus, h2g_desc_.load(kCtDescStatus) | kCtStatusOverflow);
      h2g_memory_.cpu_wrote(h2g_desc_.bytes());
      mark_broken(UcCtBreak::BadIndex);
      return Write::Broken;
    }
    h2g_.head_cache = head;
    if (ring_space(tail, head, size) < required) return Write::NoRoom;
  }
  if (credit != 0 && !take_credit(credit)) return Write::NoRoom;
  if (wrap) {
    // Zero-fill to the end (zero dwords are empty CT headers the GuC skips), publish tail 0 and go on from the start.
    h2g_ring_.fill(tail, size - tail, 0);
    UcSharedDwords::publish_fence();
    h2g_memory_.cpu_wrote(h2g_ring_.subview(tail, size - tail).bytes());
    h2g_desc_.store(kCtDescTail, 0);
    h2g_memory_.cpu_wrote(h2g_desc_.bytes());
    tail = 0;
    ++h2g_.wraps;
  }
  h2g_ring_.store(tail, ct_header(fence, static_cast<uint32_t>(message.size())));
  uint32_t at = tail + 1;
  for (const uint32_t dword : message) h2g_ring_.store(at++, dword);
  h2g_memory_.cpu_wrote(h2g_ring_.subview(tail, needed).bytes());
  // A message ending exactly at the ring's end also starts the next lap (counted as a wrap, with nothing to fill).
  const bool lap = at == size;
  tail = lap ? 0 : at;
  h2g_.wraps += lap;
  h2g_.tail = tail;
  ++h2g_.sent;
  return Write::Done;
}

UcCtStatus UcCtChannel::send_with_wait(uint16_t fence, ArrayView<const uint32_t> message, uint32_t credit, UcCtWait wait) {
  uint64_t deadline = time_.now_us() + kCtSpaceTimeoutUs;
  uint32_t last_head = 0xFFFFFFFF, last_credit = 0xFFFFFFFF;
  for (;;) {
    switch (write_message(fence, message, credit)) {
      case Write::Done: return UcCtStatus::Ok;
      case Write::Broken: return UcCtStatus::Broken;
      case Write::Down: return UcCtStatus::NotEnabled;
      case Write::NoRoom: break;
    }
    if (wait == UcCtWait::No) return UcCtStatus::NoSpace;
    // The clock is read before the state is looked at: a caller preempted between the two must not see an old state with a late time.
    const uint64_t now = time_.now_us();
    (void)try_receive();   // answers and completion events give credit back
    // Progress (the GuC moved its head or credit came back) restarts the 1 s allowance.
    uint32_t head = 0;
    {
      kernel::ScopedMutex hold(h2g_.mutex);
      if (h2g_desc_.valid()) head = h2g_desc_.load(kCtDescHead);
    }
    const uint32_t credit_now = credits_available();
    if (head != last_head || credit_now != last_credit) {
      last_head = head;
      last_credit = credit_now;
      deadline = now + kCtSpaceTimeoutUs;
    } else if (now >= deadline) [[unlikely]] {
      mark_broken(UcCtBreak::NoProgress);
      return UcCtStatus::Broken;
    }
    time_.delay_us(kCtWaitPollUs);
  }
}

UcCtStatus UcCtChannel::send_fast(ArrayView<const uint32_t> message, uint32_t g2h_dwords, UcCtWait wait) {
  if (message.empty() || message.size() > kCtMaxHxgDwords || g2h_dwords > kCtMaxMessageDwords) [[unlikely]] return UcCtStatus::BadRequest;
  if (hxg_origin(message[0]) != HxgOrigin::Host || hxg_type(message[0]) != HxgType::FastRequest) [[unlikely]] return UcCtStatus::BadRequest;
  if (!enabled()) [[unlikely]] return UcCtStatus::NotEnabled;
  if (broken()) [[unlikely]] return UcCtStatus::Broken;
  const uint16_t fence = next_fence(false);
  {
    // Recorded before sending, so that a failure answer that comes at once finds its action (and the credit it held).
    kernel::ScopedMutex hold(pending_mutex_);
    fast_[fast_next_ % kCtFastRecord] = FastRecord{fence, hxg_action(message[0]), g2h_dwords};
    ++fast_next_;
  }
  return send_with_wait(fence, message, g2h_dwords, wait);
}

UcCtStatus UcCtChannel::send_fast_batch(ArrayView<const uint32_t> messages, ArrayView<const uint8_t> lengths, UcCtWait wait) {
  // Check every message first: nothing is sent when one of them is malformed.
  uint64_t total = 0;
  for (const uint8_t length : lengths) {
    if (length == 0 || length > messages.size() - total) [[unlikely]] return UcCtStatus::BadRequest;
    const uint32_t header = messages[total];
    if (hxg_origin(header) != HxgOrigin::Host || hxg_type(header) != HxgType::FastRequest) [[unlikely]] return UcCtStatus::BadRequest;
    total += length;
  }
  if (total != messages.size() || lengths.size() > kCtMaxBatch) [[unlikely]] return UcCtStatus::BadRequest;
  if (!enabled()) [[unlikely]] return UcCtStatus::NotEnabled;
  if (broken()) [[unlikely]] return UcCtStatus::Broken;
  uint64_t next = 0, offset = 0;
  uint64_t deadline = time_.now_us() + kCtSpaceTimeoutUs;
  uint32_t last_head = 0xFFFFFFFF;
  while (next < lengths.size()) {
    Write result = Write::Done;
    {
      kernel::ScopedMutex hold(h2g_.mutex);
      const uint64_t first = next;
      while (next < lengths.size()) {
        const ArrayView<const uint32_t> message = messages.subview(offset, lengths[next]);
        const uint16_t fence = next_fence(false);
        {
          kernel::ScopedMutex record(pending_mutex_);
          fast_[fast_next_ % kCtFastRecord] = FastRecord{fence, hxg_action(message[0]), 0};
          ++fast_next_;
        }
        result = write_locked(fence, message, 0);
        if (result != Write::Done) break;
        offset += lengths[next];
        ++next;
      }
      // One tail update and one doorbell for everything written in this round.
      if (next > first) publish_locked();
      if (result == Write::Done) break;
    }
    if (result == Write::Broken) return UcCtStatus::Broken;
    if (result == Write::Down) return UcCtStatus::NotEnabled;
    if (wait == UcCtWait::No) return UcCtStatus::NoSpace;
    const uint64_t now = time_.now_us();   // (before the state is looked at, as in send_with_wait)
    (void)try_receive();
    uint32_t head = 0;
    {
      kernel::ScopedMutex hold(h2g_.mutex);
      if (h2g_desc_.valid()) head = h2g_desc_.load(kCtDescHead);
    }
    if (head != last_head) {
      last_head = head;
      deadline = now + kCtSpaceTimeoutUs;
    } else if (now >= deadline) [[unlikely]] {
      mark_broken(UcCtBreak::NoProgress);
      return UcCtStatus::Broken;
    }
    time_.delay_us(kCtWaitPollUs);
  }
  return UcCtStatus::Ok;
}

UcCtStatus UcCtChannel::send_blocking(ArrayView<const uint32_t> message, ArrayView<uint32_t> response, UcCtReply* reply) {
  if (message.empty() || message.size() > kCtMaxHxgDwords) [[unlikely]] return UcCtStatus::BadRequest;
  if (hxg_origin(message[0]) != HxgOrigin::Host || hxg_type(message[0]) != HxgType::Request) [[unlikely]] return UcCtStatus::BadRequest;
  UcCtReply result;
  for (;;) {
    if (!enabled()) [[unlikely]] return UcCtStatus::NotEnabled;
    if (broken()) [[unlikely]] return UcCtStatus::Broken;
    // A waiter slot; when all are taken, let the others finish (bounded like any wait).
    const uint16_t fence = next_fence(true);
    Waiter* slot = nullptr;
    const uint64_t slot_deadline = time_.now_us() + kCtResponseTimeoutUs;
    for (;;) {
      const uint64_t now = time_.now_us();   // (before the slots are looked at, as in send_with_wait)
      {
        kernel::ScopedMutex hold(pending_mutex_);
        for (Waiter& waiter : waiters_) {
          if (waiter.state != SlotState::Free) continue;
          waiter = Waiter();
          waiter.fence = fence;
          waiter.state = SlotState::Waiting;
          waiter.buffer = response;
          slot = &waiter;
          break;
        }
      }
      if (slot) break;
      if (now >= slot_deadline) [[unlikely]] return UcCtStatus::Timeout;
      (void)try_receive();
      time_.delay_us(kCtWaitPollUs);
    }
    auto free_slot = [&] {
      kernel::ScopedMutex hold(pending_mutex_);
      *slot = Waiter();
    };
    const UcCtStatus sent = send_with_wait(fence, message, kCtBlockingCreditDwords, UcCtWait::Yes);
    if (sent != UcCtStatus::Ok) [[unlikely]] {
      free_slot();
      return sent;
    }
    // Wait for the answer with this fence. Every busy answer starts a new 1 s wait.
    uint64_t deadline = time_.now_us() + kCtResponseTimeoutUs;
    uint64_t busy_seen = 0;
    Waiter answer;
    for (;;) {
      const uint64_t now = time_.now_us();   // (before the answer is looked at, as in send_with_wait)
      (void)try_receive();
      {
        kernel::ScopedMutex hold(pending_mutex_);
        answer = *slot;
      }
      if (answer.state == SlotState::Answered || answer.state == SlotState::Aborted) break;
      if (answer.busy_seen != busy_seen) {
        busy_seen = answer.busy_seen;
        result.busy = static_cast<uint32_t>(busy_seen);
        deadline = now + kCtResponseTimeoutUs;
      } else if (now >= deadline) [[unlikely]] {
        free_slot();
        mark_broken(UcCtBreak::ResponseTimeout);
        if (reply) *reply = result;
        return UcCtStatus::Timeout;
      }
      time_.delay_us(kCtWaitPollUs);
    }
    free_slot();
    if (answer.state == SlotState::Aborted) [[unlikely]] {
      if (reply) *reply = result;
      return broken() ? UcCtStatus::Broken : UcCtStatus::NotEnabled;
    }
    result.header = answer.header;
    result.length = answer.length;
    switch (hxg_type(answer.header)) {
      case HxgType::ResponseSuccess:
        result.data0 = hxg_success_data0(answer.header);
        if (reply) *reply = result;
        return answer.overflow ? UcCtStatus::ResponseTooLong : UcCtStatus::Ok;
      case HxgType::ResponseFailure:
        result.error = hxg_failure_error(answer.header);
        result.hint = hxg_failure_hint(answer.header);
        if (reply) *reply = result;
        return UcCtStatus::Failure;
      default:   // NoResponseRetry (the receiver passes no other type to a waiter)
        if (result.retries >= kCtMaxRetries) [[unlikely]] {
          if (reply) *reply = result;
          return UcCtStatus::RetryExhausted;
        }
        ++result.retries;
        time_.delay_us(kCtRetryStepUs * result.retries);
        continue;
    }
  }
}

// --- Receiving

void UcCtChannel::receive() {
  kernel::ScopedMutex hold(g2h_.mutex);
  drain();
}

bool UcCtChannel::try_receive() {
  if (!g2h_.mutex.try_lock()) return false;
  drain();
  g2h_.mutex.unlock();
  return true;
}

void UcCtChannel::drain() {
  for (;;) {
    if (!enabled() || broken() || !g2h_ring_.valid()) return;
    const ConstByteView descriptor = g2h_desc_.bytes();
    (geometry_.split ? g2h_memory_ : h2g_memory_).device_wrote(descriptor);
    const uint32_t status = g2h_desc_.load(kCtDescStatus);
    if ((status & ~kCtStatusDisabled) != 0) [[unlikely]] {
      mark_broken(UcCtBreak::DescriptorStatus);
      return;
    }
    const uint32_t size = static_cast<uint32_t>(g2h_ring_.count());
    const uint32_t tail = g2h_desc_.load(kCtDescTail);
    const uint32_t head = g2h_.head;
    if (tail >= size) [[unlikely]] {
      mark_broken(UcCtBreak::BadIndex);
      return;
    }
    const uint32_t available = ring_used(tail, head, size);
    if (available == 0) return;
    UcSharedDwords::consume_fence();   // the message before the tail we read
    (geometry_.split ? g2h_memory_ : h2g_memory_).device_wrote(g2h_ring_.bytes());
    const uint32_t header = g2h_ring_.load(head);
    const uint32_t hxg_dwords = ct_header_length(header);
    const uint32_t length = hxg_dwords + 1;
    if (length > available) [[unlikely]] {
      mark_broken(UcCtBreak::BadLength);
      return;
    }
    if (hxg_dwords == 0) {
      // An empty CT header (zero fill before a wrap): skip it.
      g2h_.head = (head + 1) % size;
      g2h_desc_.store(kCtDescHead, g2h_.head);
      ++g2h_.skipped;
      continue;
    }
    if (ct_header_format(header) != kCtFormatHxg) [[unlikely]] {
      mark_broken(UcCtBreak::BadFormat);
      return;
    }
    g2h_.message[0] = header;
    for (uint32_t i = 1; i < length; ++i) g2h_.message[i] = g2h_ring_.load((head + i) % size);
    g2h_.head = (head + length) % size;
    UcSharedDwords::publish_fence();   // done reading before the GuC may overwrite
    g2h_desc_.store(kCtDescHead, g2h_.head);
    (geometry_.split ? g2h_memory_ : h2g_memory_).cpu_wrote(descriptor);
    ++g2h_.received;
    handle(ArrayView<const uint32_t>(g2h_.message, length));
  }
}

void UcCtChannel::handle(ArrayView<const uint32_t> message) {
  const uint16_t fence = ct_header_fence(message[0]);
  const ArrayView<const uint32_t> hxg = message.subview(1);
  const uint32_t header = hxg[0];
  if (hxg_origin(header) != HxgOrigin::Guc) [[unlikely]] {
    mark_broken(UcCtBreak::BadOrigin);
    return;
  }
  const HxgType type = hxg_type(header);
  if (type == HxgType::Event) {
    const uint16_t action = hxg_action(header);
    ++g2h_.events;
    if (completes_request(action)) give_credit(static_cast<uint32_t>(message.size()));
    if (listener_) listener_->on_event(action, hxg_request_data0(header), hxg.subview(1));
    return;
  }
  const bool answer = type == HxgType::ResponseSuccess || type == HxgType::ResponseFailure || type == HxgType::NoResponseBusy ||
                      type == HxgType::NoResponseRetry;
  if (!answer) [[unlikely]] {
    mark_broken(UcCtBreak::BadType);
    return;
  }
  if (fence & kCtFenceUntracked) {
    // Only a refusal answers a fast request.
    if (type != HxgType::ResponseFailure) [[unlikely]] {
      mark_broken(UcCtBreak::UntrackedFence);
      return;
    }
    uint16_t action = 0;
    uint32_t credit = 0;
    {
      kernel::ScopedMutex hold(pending_mutex_);
      for (FastRecord& record : fast_) {
        if (record.fence != fence || record.action == 0) continue;
        action = record.action;
        credit = record.credit;
        record = FastRecord();
        break;
      }
    }
    // A refused request causes no completion event: give back what it reserved for one.
    if (credit != 0) give_credit(credit);
    ++g2h_.fast_failures;
    if (listener_) listener_->on_fast_request_failed(fence, action, hxg_failure_error(header), hxg_failure_hint(header));
    return;
  }
  bool found = false;
  {
    kernel::ScopedMutex hold(pending_mutex_);
    for (Waiter& waiter : waiters_) {
      if (waiter.fence != fence || (waiter.state != SlotState::Waiting && waiter.state != SlotState::Busy)) continue;
      found = true;
      if (type == HxgType::NoResponseBusy) {
        waiter.state = SlotState::Busy;
        ++waiter.busy_seen;
        break;
      }
      waiter.header = header;
      waiter.length = static_cast<uint32_t>(hxg.size()) - 1;
      waiter.overflow = waiter.length > waiter.buffer.size();
      if (!waiter.overflow) {
        for (uint32_t i = 0; i < waiter.length; ++i) waiter.buffer[i] = hxg[i + 1];
      }
      waiter.state = SlotState::Answered;
      break;
    }
  }
  if (!found) [[unlikely]] {
    mark_broken(UcCtBreak::UntrackedFence);
    return;
  }
  // The answer took the place the request reserved; a busy indication does not end the request.
  if (type != HxgType::NoResponseBusy) give_credit(kCtBlockingCreditDwords);
}

}  // namespace hardware::intel_uc
