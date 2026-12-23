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

// Time synchronisation with the card (docs/Hardware/Qualcomm/CloudAi100.md 5.1, 6.5, 13.3):
// - QcomAicBootTimesync, QAIC_TIMESYNC 20/21 while the SBL runs (AIC100 family): an 8-byte receive buffer stays posted; a CMD_TO_HOST is answered,
//   after the buffer is posted again, with the received header turned into SYNC_REQ and the host's UTC time in seconds and microseconds.
// - QcomAicPeriodicTimesync, QAIC_TIMESYNC_PERIODIC 22/23 in mission mode: every period (1 s) a SYNC_REQ carrying the offset host UTC - card QTimer
//   (both in microseconds), one in flight at most (a period whose previous message has not completed is skipped). Nothing is received on 23.
//
// The host's UTC time comes from an IQcomAicWallClock. The shared layer has no wall clock for units yet (integration request R3); without one the
// boot request is not answered (counted in unanswered()) and no periodic message is sent (tick() answers NoClock): a time the host does not know is
// never sent as if it were known.
//
// Threads. Every entry point takes mutex_; lock order mutex_, then the MHI's ring lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::qcom_aic {

// UTC microseconds since 1970-01-01. False while the time is not known.
class IQcomAicWallClock {
 public:
  [[nodiscard]] virtual bool utc_us(uint64_t* out) = 0;

 protected:
  constexpr IQcomAicWallClock() = default;
  ~IQcomAicWallClock() = default;
};

// --- 13.3 messages
inline constexpr uint16_t kTimesyncSignature = 0x55aa;
inline constexpr uint32_t kTimesyncHeaderBytes = 8;
inline constexpr uint32_t kTimesyncMessageBytes = 24;
enum class TimesyncType : uint8_t { CmdToHost = 0, SyncReq = 1, AckToHost = 2 };

// A time message: `header` (8 bytes; its msg_type at offset 5 is replaced by SYNC_REQ) followed by tv_sec u64 and tv_usec u64 of `us`.
void encode_time_message(ConstByteView header, uint64_t us, ByteView out24);

class QcomAicBootTimesync final : public IQcomAicChannelClient {
 public:
  QcomAicBootTimesync(QcomAicMhi& mhi, allocators::IAllocator& allocator, IQcomAicWallClock* clock);
  QcomAicBootTimesync(const QcomAicBootTimesync&) = delete;
  QcomAicBootTimesync& operator=(const QcomAicBootTimesync&) = delete;
  ~QcomAicBootTimesync() { close(); }

  [[nodiscard]] MhiStatus open();   // after start_pair(kChannelTimesync)
  void close();                     // after the channels were reset

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  uint32_t answered();
  uint32_t unanswered();   // CMD_TO_HOST that could not be answered (no wall clock, no free slot)
  uint32_t acks();
  uint32_t ignored();      // short messages, unknown types, failed transfers

 private:
  static constexpr uint32_t kSlots = 2;
  static constexpr uint64_t kCookieReceive = 0x10;   // replies: the slot number

  void post_receive();

  QcomAicMhi& mhi_;
  allocators::IAllocator& allocator_;
  IQcomAicWallClock* clock_;
  kernel::Mutex mutex_;
  driver::DmaBuffer memory_;   // the receive buffer at 0, then kSlots reply slots of kTimesyncMessageBytes
  bool slot_busy_[kSlots] = {};
  bool open_ = false;
  uint32_t answered_ = 0, unanswered_ = 0, acks_ = 0, ignored_ = 0;
};

class QcomAicPeriodicTimesync final : public IQcomAicChannelClient {
 public:
  enum class Tick : uint8_t { Sent, NotDue, Skipped, NoClock, LinkDown, NotOpen, SendFailed };

  QcomAicPeriodicTimesync(QcomAicMhi& mhi, allocators::IAllocator& allocator, IQcomAicWallClock* clock, uint64_t period_us = kTimesyncPeriodUs);
  QcomAicPeriodicTimesync(const QcomAicPeriodicTimesync&) = delete;
  QcomAicPeriodicTimesync& operator=(const QcomAicPeriodicTimesync&) = delete;
  ~QcomAicPeriodicTimesync() { close(); }

  [[nodiscard]] MhiStatus open();   // after start_pair(kChannelTimesyncPeriodic); the first message is due at once
  void close();

  // Called from the device's thread whenever it runs; sends when a period has passed since the last attempt (`now_us` from the unit's time source).
  Tick tick(uint64_t now_us);

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  uint32_t sent();
  uint32_t skipped();
  uint64_t last_offset_us();

 private:
  static constexpr uint64_t kCookieMessage = 0x20;

  QcomAicMhi& mhi_;
  allocators::IAllocator& allocator_;
  IQcomAicWallClock* clock_;
  const uint64_t period_us_;
  kernel::Mutex mutex_;
  driver::DmaBuffer message_;
  bool open_ = false;
  bool in_flight_ = false;
  bool started_ = false;
  uint64_t next_due_us_ = 0;
  uint32_t sent_ = 0, skipped_ = 0;
  uint64_t last_offset_us_ = 0;
};

}  // namespace hardware::qcom_aic
