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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicTimesync.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

namespace {
constexpr uint32_t kBootUp = reg::kChannelTimesync, kBootDown = reg::kChannelTimesync + 1;
constexpr uint32_t kPeriodicUp = reg::kChannelTimesyncPeriodic;
constexpr uint64_t kMicrosecondsPerSecond = 1'000'000;
}  // namespace

void encode_time_message(ConstByteView header, uint64_t us, ByteView out24) {
  ByteWriter w(out24.first(kTimesyncMessageBytes));
  w.bytes(header.first(kTimesyncHeaderBytes));
  w.le64(us / kMicrosecondsPerSecond);
  w.le64(us % kMicrosecondsPerSecond);
  out24[5] = static_cast<uint8_t>(TimesyncType::SyncReq);
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Boot timesync

QcomAicBootTimesync::QcomAicBootTimesync(QcomAicMhi& mhi, allocators::IAllocator& allocator, IQcomAicWallClock* clock)
    : mhi_(mhi), allocator_(allocator), clock_(clock) {}

MhiStatus QcomAicBootTimesync::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return MhiStatus::BadArgument;
  if (!memory_.allocate(allocator_, kCacheLineBytes * (1 + kSlots), kCacheLineBytes)) [[unlikely]] return MhiStatus::NoMemory;
  for (bool& busy : slot_busy_) busy = false;
  open_ = true;
  const MhiStatus status = mhi_.post_receive(kBootDown, QcomAicMhi::Buffer{memory_.bus(), kTimesyncHeaderBytes, kCookieReceive});
  if (status != MhiStatus::Ok) [[unlikely]] {
    open_ = false;
    memory_.release();
  }
  return status;
}

void QcomAicBootTimesync::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  memory_.release();
}

void QcomAicBootTimesync::post_receive() {
  if (mhi_.post_receive(kBootDown, QcomAicMhi::Buffer{memory_.bus(), kTimesyncHeaderBytes, kCookieReceive}) != MhiStatus::Ok) [[unlikely]] ++ignored_;
}

void QcomAicBootTimesync::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) return;
  if (channel == kBootUp) {
    if (cookie < kSlots) slot_busy_[cookie] = false;
    return;
  }
  if (channel != kBootDown || cookie != kCookieReceive || code == CompletionCode::Invalid) return;
  if (code != CompletionCode::Eot && code != CompletionCode::Success) [[unlikely]] {
    ++ignored_;
    post_receive();
    return;
  }
  ByteView receive = memory_.view().first(kTimesyncHeaderBytes);
  driver::dma_invalidate(receive);
  uint8_t header[kTimesyncHeaderBytes];
  ByteView(header).copy_from(ConstByteView(receive));
  // The buffer goes back first (13.3), then the answer.
  post_receive();
  if (bytes < kTimesyncHeaderBytes) [[unlikely]] {
    ++ignored_;
    return;
  }
  const TimesyncType type = static_cast<TimesyncType>(header[5]);
  if (type == TimesyncType::AckToHost) {
    ++acks_;
    return;
  }
  if (type != TimesyncType::CmdToHost) [[unlikely]] {
    ++ignored_;
    return;
  }
  uint64_t now = 0;
  uint32_t slot = kSlots;
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (!slot_busy_[i]) {
      slot = i;
      break;
    }
  }
  if (!clock_ || slot == kSlots || !clock_->utc_us(&now)) {
    ++unanswered_;   // no wall clock (R3), or the previous answers are still in flight
    return;
  }
  ByteView reply = memory_.view().subview(kCacheLineBytes * (1 + uint64_t{slot}), kTimesyncMessageBytes);
  encode_time_message(ConstByteView(header), now, reply);
  driver::dma_clean(reply);
  slot_busy_[slot] = true;
  const QcomAicMhi::Buffer one{memory_.bus() + kCacheLineBytes * (1 + uint64_t{slot}), kTimesyncMessageBytes, slot};
  if (mhi_.queue(kBootUp, ArrayView<const QcomAicMhi::Buffer>(&one, 1)) != MhiStatus::Ok) [[unlikely]] {
    slot_busy_[slot] = false;
    ++unanswered_;
    return;
  }
  ++answered_;
}

uint32_t QcomAicBootTimesync::answered() {
  kernel::ScopedMutex lock(mutex_);
  return answered_;
}
uint32_t QcomAicBootTimesync::unanswered() {
  kernel::ScopedMutex lock(mutex_);
  return unanswered_;
}
uint32_t QcomAicBootTimesync::acks() {
  kernel::ScopedMutex lock(mutex_);
  return acks_;
}
uint32_t QcomAicBootTimesync::ignored() {
  kernel::ScopedMutex lock(mutex_);
  return ignored_;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Periodic timesync

QcomAicPeriodicTimesync::QcomAicPeriodicTimesync(QcomAicMhi& mhi, allocators::IAllocator& allocator, IQcomAicWallClock* clock, uint64_t period_us)
    : mhi_(mhi), allocator_(allocator), clock_(clock), period_us_(period_us) {}

MhiStatus QcomAicPeriodicTimesync::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return MhiStatus::BadArgument;
  if (!message_.allocate(allocator_, kTimesyncMessageBytes, kCacheLineBytes)) [[unlikely]] return MhiStatus::NoMemory;
  open_ = true;
  in_flight_ = false;
  started_ = false;
  return MhiStatus::Ok;
}

void QcomAicPeriodicTimesync::close() {
  kernel::ScopedMutex lock(mutex_);
  open_ = false;
  in_flight_ = false;
  message_.release();
}

QcomAicPeriodicTimesync::Tick QcomAicPeriodicTimesync::tick(uint64_t now_us) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) return Tick::NotOpen;
  if (started_ && now_us - next_due_us_ > UINT64_MAX / 2) return Tick::NotDue;   // now < next_due, without trusting a wrap
  started_ = true;
  next_due_us_ = now_us + period_us_;
  if (in_flight_) {
    ++skipped_;   // the previous message has not completed: skip this period (13.3)
    return Tick::Skipped;
  }
  uint64_t utc = 0;
  if (!clock_ || !clock_->utc_us(&utc)) return Tick::NoClock;
  uint64_t ticks = 0;
  if (mhi_.read_qtimer(&ticks) != MhiStatus::Ok) [[unlikely]] return Tick::LinkDown;
  // offset = host UTC - card QTimer, both in microseconds (u64 arithmetic, as the card reads it back).
  const uint64_t offset = utc - qtimer_ticks_to_us(ticks);
  uint8_t header[kTimesyncHeaderBytes] = {};
  header[0] = static_cast<uint8_t>(kTimesyncSignature);
  header[1] = static_cast<uint8_t>(kTimesyncSignature >> 8);
  encode_time_message(ConstByteView(header), offset, message_.view());
  message_.clean();
  const QcomAicMhi::Buffer one{message_.bus(), kTimesyncMessageBytes, kCookieMessage};
  if (mhi_.queue(kPeriodicUp, ArrayView<const QcomAicMhi::Buffer>(&one, 1)) != MhiStatus::Ok) [[unlikely]] return Tick::SendFailed;
  in_flight_ = true;
  ++sent_;
  last_offset_us_ = offset;
  return Tick::Sent;
}

void QcomAicPeriodicTimesync::on_transfer(uint32_t channel, uint64_t cookie, uint32_t, CompletionCode) {
  kernel::ScopedMutex lock(mutex_);
  if (channel == kPeriodicUp && cookie == kCookieMessage) in_flight_ = false;   // completed or dropped: the buffer is ours again
}

uint32_t QcomAicPeriodicTimesync::sent() {
  kernel::ScopedMutex lock(mutex_);
  return sent_;
}
uint32_t QcomAicPeriodicTimesync::skipped() {
  kernel::ScopedMutex lock(mutex_);
  return skipped_;
}
uint64_t QcomAicPeriodicTimesync::last_offset_us() {
  kernel::ScopedMutex lock(mutex_);
  return last_offset_us_;
}

}  // namespace hardware::qcom_aic
