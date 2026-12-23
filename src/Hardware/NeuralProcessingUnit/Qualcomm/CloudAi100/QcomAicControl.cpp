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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControl.hpp"

namespace hardware::qcom_aic {

namespace {
constexpr uint32_t kUp = reg::kChannelControl, kDown = reg::kChannelControl + 1;
constexpr uint32_t kMaxReleased = control::kMaxResponseBytes / 16;   // DEACTIVATE_FROM_DEV transactions that fit in one response
}  // namespace

const char* device_state_name(DeviceState state) {
  switch (state) {
    case DeviceState::Offline: return "offline";
    case DeviceState::Boot: return "booting";
    case DeviceState::Online: return "online";
  }
  return "unknown";
}

const char* control_status_name(ControlStatus status) {
  switch (status) {
    case ControlStatus::Ok: return "ok";
    case ControlStatus::NoDevice: return "no device";
    case ControlStatus::NoMemory: return "out of memory";
    case ControlStatus::Busy: return "busy";
    case ControlStatus::NoSpace: return "control channel full";
    case ControlStatus::Timeout: return "no response";
    case ControlStatus::Pipe: return "response CRC mismatch";
    case ControlStatus::TooLarge: return "message too large";
    case ControlStatus::BadResponse: return "unexpected response";
    case ControlStatus::VersionMismatch: return "unsupported control protocol version";
    case ControlStatus::DeviceStatus: return "device reported an error";
    case ControlStatus::TransportError: return "MHI transfer refused";
  }
  return "unknown";
}

QcomAicControl::QcomAicControl(QcomAicMhi& mhi, driver::ITimeSource& time, allocators::IAllocator& allocator, IQcomAicControlEvents* events,
                               uint64_t response_timeout_us)
    : mhi_(mhi), time_(time), allocator_(allocator), events_(events), timeout_us_(response_timeout_us) {}

ControlStatus QcomAicControl::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return ControlStatus::Busy;
  if (!receive_.valid() && !receive_.allocate(allocator_, uint64_t{kSlots} * kBufferBytes)) [[unlikely]] return ControlStatus::NoMemory;
  open_ = true;
  crc_generate_ = true;   // 7.8 step 1 / 10.2.3: generate, do not check, until STATUS says
  crc_check_ = false;
  stats_ = Stats{};
  __atomic_store_n(&state_, static_cast<uint8_t>(DeviceState::Boot), __ATOMIC_RELEASE);
  return ControlStatus::Ok;
}

void QcomAicControl::set_offline() {
  kernel::ScopedMutex lock(mutex_);
  __atomic_store_n(&state_, static_cast<uint8_t>(DeviceState::Offline), __ATOMIC_RELEASE);
  for (Slot& s : slots_)
    if (s.used && s.waiting && s.outcome == Outcome::Waiting) s.outcome = Outcome::Gone;
}

void QcomAicControl::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  __atomic_store_n(&state_, static_cast<uint8_t>(DeviceState::Offline), __ATOMIC_RELEASE);
  for (Slot& s : slots_) {
    if (!s.used) continue;
    if (s.waiting) {
      if (s.outcome == Outcome::Waiting) s.outcome = Outcome::Gone;   // the waiter frees the slot
      continue;
    }
    // The channel was reset: the device holds no transmit element any more.
    s.tx_done = true;
    release_slot(s);
  }
  if (posted_count_ == 0) receive_.release();   // (still posted: the device may write them; kept until the destructor)
}

bool QcomAicControl::crc_generated() {
  kernel::ScopedMutex lock(mutex_);
  return crc_generate_;
}

bool QcomAicControl::crc_checked() {
  kernel::ScopedMutex lock(mutex_);
  return crc_check_;
}

QcomAicControl::Stats QcomAicControl::stats() {
  kernel::ScopedMutex lock(mutex_);
  return stats_;
}

uint32_t QcomAicControl::posted_receive_buffers() {
  kernel::ScopedMutex lock(mutex_);
  return posted_count_;
}

uint32_t QcomAicControl::slots_in_use() {
  kernel::ScopedMutex lock(mutex_);
  uint32_t n = 0;
  for (const Slot& s : slots_) n += s.used;
  return n;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Requests

ControlStatus QcomAicControl::request(control::MessageWriter& writer, ByteBuffer& message, ByteBuffer& response) {
  if (state() != DeviceState::Online) [[unlikely]] return ControlStatus::NoDevice;
  return send(writer, message, response, false);
}

ControlStatus QcomAicControl::bring_up(control::StatusResponse* out) {
  if (state() != DeviceState::Boot) [[unlikely]] return ControlStatus::NoDevice;
  ByteBuffer message(allocator_), response(allocator_);
  control::MessageWriter writer(message);
  if (!writer.begin(0, control::kNoPartition) || !writer.add_status()) [[unlikely]] return ControlStatus::NoMemory;
  ControlStatus status = send(writer, message, response, true);
  control::StatusResponse st{};
  bool found = false;
  if (status == ControlStatus::Ok) {
    control::TransactionReader reader(response.view());
    control::Transaction t;
    while (!found && reader.next(&t)) found = control::decode_status(t, &st);
    if (!found) [[unlikely]] {
      status = ControlStatus::BadResponse;
    } else if (!control::version_supported(st.major, st.minor)) [[unlikely]] {
      status = ControlStatus::VersionMismatch;
    } else if (st.status != 0) [[unlikely]] {
      status = ControlStatus::DeviceStatus;
    } else if ((st.flags & control::kStatusFlagCrc) != 0 && !control::crc_matches(response.view())) [[unlikely]] {
      status = ControlStatus::Pipe;   // the device uses CRC: this response is checked too (10.2.3)
    }
  }
  if (out && found) *out = st;
  kernel::ScopedMutex lock(mutex_);
  if (status != ControlStatus::Ok) [[unlikely]] {
    __atomic_store_n(&state_, static_cast<uint8_t>(DeviceState::Offline), __ATOMIC_RELEASE);
    return status;
  }
  crc_check_ = (st.flags & control::kStatusFlagCrc) != 0;
  crc_generate_ = crc_check_;
  __atomic_store_n(&state_, static_cast<uint8_t>(DeviceState::Online), __ATOMIC_RELEASE);
  return ControlStatus::Ok;
}

ControlStatus QcomAicControl::send(control::MessageWriter& writer, ByteBuffer& message, ByteBuffer& response, bool bring_up) {
  if (message.size() > control::kMaxRequestBytes || message.size() < control::kHeaderBytes) [[unlikely]] return ControlStatus::TooLarge;
  const uint32_t chunks = static_cast<uint32_t>((message.size() + kBufferBytes - 1) / kBufferBytes);
  uint32_t index = kSlots;
  QcomAicMhi::Buffer buffers[kMaxChunks];
  {
    kernel::ScopedMutex lock(mutex_);
    if (!open_ || (!bring_up && state() != DeviceState::Online)) [[unlikely]] return ControlStatus::NoDevice;
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (!slots_[i].used) {
        index = i;
        break;
      }
    }
    if (index == kSlots) return ControlStatus::Busy;
    Slot& s = slots_[index];
    // 10.2.4 step 2: sequence number and CRC under the lock.
    if (!writer.finish(next_sequence_, crc_generate_)) [[unlikely]] return ControlStatus::TooLarge;
    if (!s.tx.allocate(allocator_, message.size())) [[unlikely]] return ControlStatus::NoMemory;
    ByteBuffer& kept = s.response.emplace(allocator_);
    if (!kept.reserve_more(control::kMaxResponseBytes)) [[unlikely]] {
      s.response.reset();
      s.tx.release();
      return ControlStatus::NoMemory;
    }
    s.tx.view().first(message.size()).copy_from(message.view());
    s.tx.clean();
    s.used = true;
    s.waiting = true;
    s.tx_done = false;
    s.tx_left = chunks;
    s.sequence = next_sequence_++;
    s.outcome = Outcome::Waiting;
    ++waiting_count_;
    ++stats_.requests;
    // 10.2.2: the receive buffer before the request.
    if (!post_needed()) [[unlikely]] {
      s.waiting = false;
      --waiting_count_;
      s.tx_done = true;
      release_slot(s);
      return ControlStatus::TransportError;
    }
    for (uint32_t c = 0; c < chunks; ++c) {
      const uint64_t at = uint64_t{c} * kBufferBytes;
      const uint32_t bytes = static_cast<uint32_t>(message.size() - at < kBufferBytes ? message.size() - at : kBufferBytes);
      buffers[c] = QcomAicMhi::Buffer{s.tx.bus() + at, bytes, kCookieSend | (uint64_t{index} << 4) | c};
    }
  }
  // Queue the whole message, waiting up to 20 x 100 ms for room (6.5).
  for (uint32_t attempt = 0;; ++attempt) {
    MhiStatus queued;
    {
      kernel::ScopedMutex lock(mutex_);
      queued = open_ ? mhi_.queue(kUp, ArrayView<const QcomAicMhi::Buffer>(buffers, chunks)) : MhiStatus::BadChannel;
      if (queued != MhiStatus::Ok && (queued != MhiStatus::RingFull || attempt >= kControlSpaceRetries)) [[unlikely]] {
        Slot& s = slots_[index];
        s.waiting = false;
        --waiting_count_;
        s.tx_done = true;
        release_slot(s);
        if (posted_count_ > waiting_count_) ++stats_.lost_receive_buffers;   // stays posted for the next request (16.7)
        return queued == MhiStatus::RingFull ? ControlStatus::NoSpace : ControlStatus::TransportError;
      }
    }
    if (queued == MhiStatus::Ok) break;
    (void)mhi_.process_events();
    time_.delay_us(kControlSpaceRetryUs);
  }
  // 10.2.4 step 3: wait for the response with this sequence number.
  const uint64_t start = time_.now_us();
  for (;;) {
    {
      kernel::ScopedMutex lock(mutex_);
      Slot& s = slots_[index];
      if (s.outcome != Outcome::Waiting) return finish_wait(s, response, false);
      if (time_.now_us() - start >= timeout_us_) {
        ++stats_.timeouts;
        return finish_wait(s, response, true);
      }
    }
    (void)mhi_.process_events();
    {
      kernel::ScopedMutex lock(mutex_);
      if (slots_[index].outcome != Outcome::Waiting) continue;
    }
    time_.delay_us(kPollUs);
  }
}

ControlStatus QcomAicControl::finish_wait(Slot& s, ByteBuffer& response, bool timed_out) {
  ControlStatus status = ControlStatus::Timeout;
  if (!timed_out) {
    switch (s.outcome) {
      case Outcome::Delivered:
        response.clear();
        status = response.append(s.response.value().view()) ? ControlStatus::Ok : ControlStatus::NoMemory;
        break;
      case Outcome::BadCrc:
        status = ControlStatus::Pipe;
        break;
      case Outcome::TooLarge:
        status = ControlStatus::TooLarge;
        break;
      case Outcome::Gone:
      case Outcome::Waiting:
        status = ControlStatus::NoDevice;
        break;
    }
  }
  s.waiting = false;
  --waiting_count_;
  s.response.reset();
  if (s.tx_done || !open_) {
    s.tx_done = true;
    release_slot(s);
  }
  // (Otherwise the transmit completion releases the slot: the device may still read its buffer.)
  if (!open_ && posted_count_ == 0) receive_.release();
  return status;
}

void QcomAicControl::release_slot(Slot& s) {
  s.tx.release();
  s.response.reset();
  s.used = false;
  s.waiting = false;
  s.tx_left = 0;
}

bool QcomAicControl::post_needed() {
  while (posted_count_ < waiting_count_) {
    uint32_t free = kSlots;
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (!posted_[i]) {
        free = i;
        break;
      }
    }
    if (free == kSlots) [[unlikely]] return false;
    const MhiStatus status = mhi_.post_receive(kDown, QcomAicMhi::Buffer{receive_.bus() + uint64_t{free} * kBufferBytes, kBufferBytes, kCookieReceive | free});
    if (status != MhiStatus::Ok) [[unlikely]] return false;
    posted_[free] = true;
    ++posted_count_;
  }
  return true;
}

QcomAicControl::Slot* QcomAicControl::waiter(uint32_t sequence) {
  for (Slot& s : slots_)
    if (s.used && s.waiting && s.outcome == Outcome::Waiting && s.sequence == sequence) return &s;
  return nullptr;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// The receive path

void QcomAicControl::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  uint32_t released[kMaxReleased];
  uint32_t count = 0;
  {
    kernel::ScopedMutex lock(mutex_);
    if (channel == kDown && (cookie & ~uint64_t{0xfff}) == kCookieReceive && (cookie & 0xfff) < kSlots) {
      count = receive(static_cast<uint32_t>(cookie & 0xfff), bytes, code, released);
    } else if (channel == kUp && (cookie & ~uint64_t{0xfff}) == kCookieSend) {
      const uint64_t index = (cookie >> 4) & 0xff;
      if (index < kSlots && slots_[index].used && slots_[index].tx_left > 0 && --slots_[index].tx_left == 0) {
        Slot& s = slots_[index];
        s.tx_done = true;
        if (!s.waiting) release_slot(s);   // its request timed out or was abandoned: the memory is free now
      }
    }
  }
  if (events_)
    for (uint32_t i = 0; i < count; ++i) events_->on_orphan_deactivate(released[i]);
}

uint32_t QcomAicControl::receive(uint32_t index, uint32_t bytes, CompletionCode code, uint32_t* released) {
  if (!posted_[index]) [[unlikely]] return 0;
  posted_[index] = false;
  --posted_count_;
  if (code == CompletionCode::Invalid) return 0;   // the channel was reset
  if (code != CompletionCode::Eot && code != CompletionCode::Success && code != CompletionCode::Overflow) [[unlikely]] {
    ++stats_.dropped_failed;
    return 0;
  }
  ByteView buffer = receive_.view().subview(uint64_t{index} * kBufferBytes, kBufferBytes);
  driver::dma_invalidate(buffer);
  const ConstByteView received = ConstByteView(buffer).first(bytes < kBufferBytes ? bytes : kBufferBytes);
  if (code == CompletionCode::Overflow) [[unlikely]] {
    // More than 4 KiB: the request it answers fails with "no space" (10.2.5), if its header can be read.
    ++stats_.dropped_failed;
    control::Header h;
    if (control::decode_header(received, &h) && h.magic == control::kMagic)
      if (Slot* s = waiter(h.sequence)) s->outcome = Outcome::TooLarge;
    return 0;
  }
  control::Header h;
  if (control::check_response(received, &h) != control::ResponseError::None) [[unlikely]] {
    ++stats_.dropped_malformed;
    return 0;
  }
  const ConstByteView message = received.first(h.length);
  if (crc_check_ && !control::crc_matches(message)) [[unlikely]] {
    ++stats_.dropped_crc;
    if (Slot* s = waiter(h.sequence)) s->outcome = Outcome::BadCrc;
    return 0;
  }
  if (Slot* s = waiter(h.sequence)) {
    ByteBuffer& kept = s->response.value();
    kept.clear();
    s->outcome = kept.append(message) ? Outcome::Delivered : Outcome::TooLarge;   // (reserved: does not allocate)
    ++stats_.responses;
    return 0;
  }
  ++stats_.orphans;
  return scan_orphan(message, released);
}

uint32_t QcomAicControl::scan_orphan(ConstByteView message, uint32_t* released) {
  // 10.2.7: an orphaned response still frees the DBCs its deactivates name.
  uint32_t count = 0;
  control::TransactionReader reader(message);
  control::Transaction t;
  while (reader.next(&t) && count < kMaxReleased) {
    control::DeactivateResponse d;
    if (control::decode_deactivate(t, &d) && d.status == 0 && d.dbc_id < control::kMaxDbc) {
      released[count++] = d.dbc_id;
      ++stats_.orphan_deactivates;
    }
  }
  return count;
}

}  // namespace hardware::qcom_aic
