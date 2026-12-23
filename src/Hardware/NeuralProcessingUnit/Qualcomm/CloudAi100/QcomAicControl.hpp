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

// The NNC control channel, QAIC_CONTROL 10/11 (docs/Hardware/Qualcomm/CloudAi100.md 6.4, 6.5, 7.8, 7.10, 10.2.2-10.2.7, 16.7): the request flow
// (a 4 KiB receive buffer posted first, the request queued whole as a chain of buffers of at most 4 KiB, a wait of up to 60 s for the response with
// the same sequence number), the receive path (failed transfers, bad magic and bad CRC dropped, responses matched by sequence number, orphaned
// responses scanned for DEACTIVATE_FROM_DEV), the CRC mode, and the bring-up: the STATUS version check and the switch to ONLINE.
//
// Buffers. Receive buffers come from a pool of kSlots 4 KiB buffers; a request posts one only when fewer are posted than requests wait, so a buffer
// that stayed posted because its request could not be queued (16.7) serves the next request. Each request copies its message into a DMA buffer of
// its own, owned by its slot until the device has consumed it: a request that times out leaves its slot to the transmit completion (or close()),
// never freeing memory the device may still read.
//
// Threads. Any number of threads may call request() at once (up to kSlots in flight). mutex_ guards every slot and counter; it is never held while
// the event pass runs or while waiting. A waiter runs QcomAicMhi::process_events() itself between delays, so the channel works with and without an
// interrupt thread. on_transfer() (from the event pass) takes mutex_. Lock order: mutex_, then the MHI's ring lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicControlWire.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_aic {

// 7.10.
enum class DeviceState : uint8_t { Offline, Boot, Online };
const char* device_state_name(DeviceState state);

enum class ControlStatus : uint8_t {
  Ok,
  NoDevice,         // not ONLINE (or the channel is not open)
  NoMemory,
  Busy,             // every request slot is in use: try again
  NoSpace,          // the transmit ring stayed full for 20 x 100 ms
  Timeout,          // no response within the timeout
  Pipe,             // the response failed its CRC (10.2.3)
  TooLarge,         // a request above 64 KiB, or a response above 4 KiB
  BadResponse,      // a bring-up response without the expected transaction
  VersionMismatch,  // 10.2.6
  DeviceStatus,     // the STATUS response's status was nonzero
  TransportError,   // the MHI channel refused the buffers
};
const char* control_status_name(ControlStatus status);

// What the control channel tells the rest of the device: a DEACTIVATE_FROM_DEV with status 0 found in a response that matched no request (10.2.7).
class IQcomAicControlEvents {
 public:
  virtual void on_orphan_deactivate(uint32_t dbc_id) = 0;

 protected:
  constexpr IQcomAicControlEvents() = default;
  ~IQcomAicControlEvents() = default;
};

class QcomAicControl final : public IQcomAicChannelClient {
 public:
  static constexpr uint32_t kSlots = 8;
  static constexpr uint32_t kBufferBytes = 4096;           // 9.4: transmit buffers of at most 4 KiB, responses into 4 KiB buffers
  static constexpr uint32_t kMaxChunks = control::kMaxRequestBytes / kBufferBytes;   // 16
  static constexpr uint64_t kPollUs = 1'000;

  struct Stats {
    uint32_t requests = 0, responses = 0, timeouts = 0;
    uint32_t dropped_failed = 0;      // receive transfers that failed or overflowed
    uint32_t dropped_malformed = 0;   // bad magic, a header or transactions that break 10.2.1
    uint32_t dropped_crc = 0;         // bad CRC (the waiter, if any, fails with Pipe)
    uint32_t orphans = 0;             // responses that matched no request
    uint32_t orphan_deactivates = 0;
    uint32_t lost_receive_buffers = 0;   // posted for a request that could not be queued (16.7), reused later
  };

  QcomAicControl(QcomAicMhi& mhi, driver::ITimeSource& time, allocators::IAllocator& allocator, IQcomAicControlEvents* events = nullptr,
                 uint64_t response_timeout_us = kControlResponseTimeoutUs);
  QcomAicControl(const QcomAicControl&) = delete;
  QcomAicControl& operator=(const QcomAicControl&) = delete;
  ~QcomAicControl() { close(); }

  // 7.8 step 1, after start_pair(kChannelControl): the receive pool, CRC generation on and checking off, state BOOT.
  [[nodiscard]] ControlStatus open();
  // 7.8 steps 2-4: STATUS with handle 0 and partition -1, the version check, the CRC mode from the response's flags; ONLINE on success.
  [[nodiscard]] ControlStatus bring_up(control::StatusResponse* status = nullptr);
  // After the channels were reset (pending buffers came back as Invalid): OFFLINE, every waiter woken with NoDevice, all memory freed once the
  // device no longer holds it.
  void close();
  // OFFLINE without touching the channel (the device went away: SYS_ERR, reset). Waiters fail with NoDevice.
  void set_offline();

  // 10.2.4. `message` was built by `writer` (begin() and the transactions; finish() is done here with the next sequence number under the lock).
  // On Ok `response` holds the whole response message (header included, at most 4 KiB, CRC checked when the device uses CRC). Only while ONLINE,
  // except during bring-up.
  [[nodiscard]] ControlStatus request(control::MessageWriter& writer, ByteBuffer& message, ByteBuffer& response);

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  DeviceState state() const { return static_cast<DeviceState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  bool crc_generated();
  bool crc_checked();
  Stats stats();
  uint32_t posted_receive_buffers();
  uint32_t slots_in_use();

 private:
  enum class Outcome : uint8_t { Waiting, Delivered, BadCrc, TooLarge, Gone };
  struct Slot {
    bool used = false;
    bool waiting = false;     // a request() is waiting on it
    bool tx_done = true;      // the device consumed every transmit element
    uint32_t tx_left = 0;
    uint32_t sequence = 0;
    Outcome outcome = Outcome::Waiting;
    driver::DmaBuffer tx;
    Optional<ByteBuffer> response;
  };
  static constexpr uint64_t kCookieReceive = 0x1000;   // | receive buffer
  static constexpr uint64_t kCookieSend = 0x2000;      // | slot << 4 | chunk

  [[nodiscard]] ControlStatus send(control::MessageWriter& writer, ByteBuffer& message, ByteBuffer& response, bool bring_up);
  // Returns how many DBC IDs of orphaned deactivates it wrote into `released` (called out after mutex_ is released).
  uint32_t receive(uint32_t index, uint32_t bytes, CompletionCode code, uint32_t* released);
  [[nodiscard]] bool post_needed();
  void release_slot(Slot& slot);
  uint32_t scan_orphan(ConstByteView message, uint32_t* released);
  Slot* waiter(uint32_t sequence);
  [[nodiscard]] ControlStatus finish_wait(Slot& slot, ByteBuffer& response, bool timed_out);

  QcomAicMhi& mhi_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  IQcomAicControlEvents* events_;
  const uint64_t timeout_us_;
  kernel::Mutex mutex_;

  driver::DmaBuffer receive_;   // kSlots x kBufferBytes
  bool posted_[kSlots] = {};
  uint32_t posted_count_ = 0;
  uint32_t waiting_count_ = 0;
  Slot slots_[kSlots];
  bool open_ = false;
  bool crc_generate_ = true;
  bool crc_check_ = false;
  uint32_t next_sequence_ = 0;
  uint8_t state_ = static_cast<uint8_t>(DeviceState::Offline);
  Stats stats_;
};

}  // namespace hardware::qcom_aic
