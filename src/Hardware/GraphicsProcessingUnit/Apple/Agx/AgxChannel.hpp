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

// The firmware channels (Agx.md 10.9): rings of fixed-size messages in shared memory with a state structure holding a read and a write
// index (message numbers), and the GPU firmware's endpoint messages that go with them (6.3).
//
// Sending: wait while the ring is full, write the message at the write index, `dsb sy`, store the new write index with release ordering;
// the caller then rings the doorbell. Waiting for consumption: poll the read index without sleeping for 10 ms, then every 5 ms, giving up
// after 1000 ms. Receiving: while the firmware's write index differs from the local read index, copy the message, advance and publish the
// read index (release).
//
// Thread-safe for senders (a mutex per channel). A receive channel has one reader: the device's dispatcher.
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::agx {

namespace channel {
// ChannelState (Agx.Firmware.md 6.1) and FwCtlChannelState (6.2).
inline constexpr uint32_t kStateBytes = 0x30, kStateRead = 0x00, kStateWrite = 0x20;
inline constexpr uint32_t kFwCtlStateBytes = 0x20, kFwCtlStateRead = 0x00, kFwCtlStateWrite = 0x10;

// Ring sizes (messages) and message sizes of 10.9.
inline constexpr uint32_t kPipeMessages = 0x100, kDeviceControlMessages = 0x100, kFwCtlMessages = 0x100, kEventMessages = 0x100;
inline constexpr uint32_t kFirmwareLogSubrings = 6, kFirmwareLogMessages = 0x100, kKernelTraceMessages = 0x200, kStatisticsMessages = 0x100;
inline constexpr uint32_t kFwCtlMessageBytes = 0x14, kEventMessageBytes = 4 + 0x34, kFirmwareLogMessageBytes = 0x38,
                          kFirmwareLogPayloadBytes = 0xd8, kKernelTraceMessageBytes = 0x38;

// Waits (10.9).
inline constexpr uint64_t kFullRetryUs = 8'000;          // between checks of a full ring
inline constexpr uint64_t kBusyPollUs = 10'000;          // consumption: polled without sleeping this long ...
inline constexpr uint64_t kBusyStepUs = 10;              // (each step a short spin)
inline constexpr uint64_t kSleepPollUs = 5'000;          // ... then every 5 ms ...
inline constexpr uint64_t kConsumeTimeoutUs = 1'000'000; // ... for at most 1000 ms
}  // namespace channel

// The GPU firmware's application endpoints and messages (6.3).
namespace fwmsg {
inline constexpr uint8_t kEndpointFirmware = 0x20, kEndpointDoorbell = 0x21;
inline constexpr uint64_t kTypeShift = 48;
inline constexpr uint64_t kInit = 0x81, kRxDoorbell = 0x42, kTxDoorbell = 0x83, kFwCtl = 0x84;
inline constexpr uint32_t kDoorbellKickFirmware = 0x10, kDoorbellDeviceControl = 0x11;

constexpr uint64_t init(uint64_t initdata_gpu) { return (kInit << kTypeShift) | (initdata_gpu & ((uint64_t{1} << 44) - 1)); }
constexpr uint64_t doorbell(uint32_t number) { return (kTxDoorbell << kTypeShift) | (number & 0xFFFF); }
constexpr uint64_t fwctl() { return kFwCtl << kTypeShift; }
constexpr uint32_t type_of(uint64_t payload) { return static_cast<uint32_t>(payload >> kTypeShift); }
// The doorbell of a submission pipe: pipe type (0 vertex, 1 fragment, 2 compute) | priority << 2.
constexpr uint32_t pipe_doorbell(uint32_t pipe_type, uint32_t priority) { return (pipe_type & 3) | ((priority & 3) << 2); }
}  // namespace fwmsg

// Where a ring's indices are in its state structure.
struct AgxRingState {
  uint32_t bytes, read, write;
  static constexpr AgxRingState channel() { return {channel::kStateBytes, channel::kStateRead, channel::kStateWrite}; }
  static constexpr AgxRingState fwctl() { return {channel::kFwCtlStateBytes, channel::kFwCtlStateRead, channel::kFwCtlStateWrite}; }
};

// A ring the driver sends on (pipes, device control, FwCtl).
class AgxTxChannel {
 public:
  // `state`: the state structure (zeroed memory); `ring`: count x message_bytes.
  AgxTxChannel(ByteView state, ByteView ring, AgxRingState layout, uint32_t message_bytes, uint32_t count, driver::ITimeSource& time)
      : state_(state), ring_(ring), layout_(layout), message_bytes_(message_bytes), count_(count), time_(time) {}
  [[nodiscard]] bool valid() const;

  // Queues `message` (at most message_bytes; the rest of the slot is zeroed). `write_index` receives the index after it, for
  // wait_consumed(). TimedOut when the ring stays full for 1000 ms (the reference driver waits without a limit, not expecting it).
  [[nodiscard]] Status send(ConstByteView message, uint32_t* write_index);
  // Until the firmware's read index has reached `write_index` (it may be past it when other senders queued behind): TimedOut after 1000 ms.
  [[nodiscard]] Status wait_consumed(uint32_t write_index);
  // The message whose send() returned `write_index` has been taken by the firmware.
  bool consumed(uint32_t write_index) const;

  uint32_t read_index() const;
  uint32_t write_index() const;
  uint32_t count() const { return count_; }

 private:
  uint32_t* index_at(uint32_t offset) const;   // the one cast: 4-byte aligned inside a state checked by valid()

  ByteView state_, ring_;
  AgxRingState layout_;
  uint32_t message_bytes_, count_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
};

// A ring the firmware sends on (event, firmware log, kernel trace, statistics).
class AgxRxChannel {
 public:
  AgxRxChannel(ByteView state, ByteView ring, uint32_t message_bytes, uint32_t count)
      : state_(state), ring_(ring), message_bytes_(message_bytes), count_(count) {}
  [[nodiscard]] bool valid() const;

  enum class Receive : uint8_t { Message, Empty, Corrupt };
  // Copies the next message into `out` (message_bytes) and publishes the new read index. Corrupt when the firmware's write index lies
  // outside the ring (nothing is read; the channel is then not drained further).
  [[nodiscard]] Receive receive(ByteView out);
  uint32_t read_index() const { return read_; }
  uint32_t message_bytes() const { return message_bytes_; }

 private:
  uint32_t* index_at(uint32_t offset) const;

  ByteView state_, ring_;
  uint32_t message_bytes_, count_;
  uint32_t read_ = 0;   // the local read index (the driver owns the published one)
};

}  // namespace hardware::agx
