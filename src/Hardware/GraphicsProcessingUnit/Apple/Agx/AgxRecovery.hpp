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

// The event ring's consumer (Agx.md 10.9, 10.12, 10.13, 14.2 to 14.4).
//
// AgxEventHandler takes each event-ring message and does what the document says:
//   Flag          the slots it names complete up to their stamps (10.12).
//   Fault         read the fault registers: "fault" (EIO) when FAULT_INFO bit 0 is set, else "unknown" (ENODATA); fail the pending work
//                 from Globals pending_stamps; recover (14.2 steps 1, 3, 4).
//   Timeout       "fault" when the registers hold one, else "timeout" (ETIMEDOUT) for the culprit's slot and "killed" (ECANCELED) for every
//                 other pending slot; recover (steps 2 to 4).
//   GrowTVB       the heap holding that buffer slot grows by 10 blocks, then GrowTVBAck {slot, VM slot, counter, FwStatus halt_count} on
//                 device control, whatever the growth's result (10.13).
//   ChannelError  fail that slot's commands up to the value with "channel error" (EIO), then RecoverChannel {pipe type, the owning work
//                 queue's QueueInfo, value} on device control (step 5).
// crashed() is 14.3: every pending command fails with "no device" and from then on refused() is true, so the caller answers every submit,
// queue and context operation with ENODEV.
//
// Recovery (step 4): FwStatus halted is polled without sleeping for up to 100 ms; once nonzero the handler writes halted = 0 then resume = 1
// with sequentially consistent stores. TimedOut when the firmware never halted: the GPU is left as it is (the document gives no recovery).
//
// Thread-safe for one consumer of the event ring (the dispatcher) plus any number of refused() readers.
#pragma once
#include <stdint.h>
#include "AgxFirmwareStruct.hpp"
#include "AgxIdentity.hpp"
#include "AgxMessages.hpp"
#include "AgxTilerHeap.hpp"
#include "AgxWorkQueue.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::agx {

namespace recovery {
inline constexpr uint64_t kHaltPollUs = 100000;   // 14.2 step 4
inline constexpr uint32_t kPendingStamps = 0x100;
}  // namespace recovery

// What the handler needs from the device (AgxGpu in the driver, a model in the tests).
class IAgxRecoveryHost {
 public:
  virtual GpuFault read_fault() = 0;
  virtual AgxFwView globals() = 0;
  virtual AgxFwView fw_status() = 0;
  // A device-control message, its doorbell (0x11) and the wait for the firmware to take it (1000 ms).
  [[nodiscard]] virtual Status device_control(ConstByteView message) = 0;

 protected:
  constexpr IAgxRecoveryHost() = default;
  ~IAgxRecoveryHost() = default;
};

struct AgxRecoveryCounters {
  uint64_t flags = 0, faults = 0, timeouts = 0, grows = 0, grow_failures = 0, channel_errors = 0, recovered = 0, never_halted = 0;
  uint64_t pending_entries = 0;   // pending-stamp entries failed and cleared
};

class AgxEventHandler {
 public:
  // `manager` may be null when no render queue exists (GrowTVB is then answered with the growth NotFound).
  AgxEventHandler(IAgxRecoveryHost& host, AgxEventRouter& router, AgxBufferManager* manager, driver::ITimeSource& time, FirmwareLayout layout)
      : host_(host), router_(router), manager_(manager), time_(time), layout_(layout), encoder_(layout) {}

  // One event. Ok when handled; TimedOut when a fault or timeout left a firmware that never halted; the device-control status when an
  // acknowledgement or RecoverChannel could not be sent; NoDevice after crashed(); Invalid for Malformed and Unknown messages.
  [[nodiscard]] Status handle(const AgxEventMessage& message, IAgxCompletionSink& sink);
  // 14.3.
  void crashed(IAgxCompletionSink& sink);
  bool refused() const { return __atomic_load_n(&crashed_, __ATOMIC_ACQUIRE); }

  const GpuFault& last_fault() const { return last_fault_; }
  Status last_grow() const { return last_grow_; }
  const AgxRecoveryCounters& counters() const { return counters_; }

 private:
  void fail_pending(Status error, int32_t culprit, bool timeout, IAgxCompletionSink& sink);
  [[nodiscard]] Status resume();

  IAgxRecoveryHost& host_;
  AgxEventRouter& router_;
  AgxBufferManager* manager_;
  driver::ITimeSource& time_;
  FirmwareLayout layout_;
  AgxDeviceControl encoder_;
  GpuFault last_fault_;
  Status last_grow_ = Status::Ok;
  AgxRecoveryCounters counters_;
  bool crashed_ = false;
};

}  // namespace hardware::agx
