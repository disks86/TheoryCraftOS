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

// GSP-RM answering RPCs, on top of the queue model of FakeNvGspQueue.hpp, written from docs/Hardware/Nvidia/GspRm.md sections 10.4 and 10.5
// (it includes nothing of the unit). It answers in the order the commands arrived.
//
// Assumptions of this model (points the document leaves open):
// - A reply carries the RPC header of its request with rpc_result set, the same function and the same sequence number.
// - GSP_RM_ALLOC (103), GSP_RM_CONTROL (76) and FREE (10) replies carry the request's payload back with the RM status written into its
//   `status` field (10.5: "the reply carries the same with status"); the parameters are what the test's hook makes of them.
// - The boot RPCs (72, 73) and any RPC sent with sequence 0 get no reply.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <mutex>
#include <vector>
#include "FakeNvGspQueue.hpp"

namespace drivertest {

class FakeNvGspRm {
 public:
  static constexpr uint32_t kFree = 10, kControl = 76, kAlloc = 103;

  struct Command {
    uint32_t function = 0, sequence = 0;
    std::vector<uint8_t> payload;
  };

  explicit FakeNvGspRm(FakeNvGspQueue& queue) : queue_(queue) {}

  // What happens to each command; the default replies as described above with rm_status. Return false to send no reply.
  std::function<bool(const Command&, std::vector<uint8_t>& reply_payload, uint32_t& rpc_result)> hook;
  uint32_t rm_status = 0;
  bool silent = false;   // take commands but answer nothing (a hung GSP)

  // Takes every published command and answers it. Returns the number of commands taken.
  uint32_t service() {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t taken = 0;
    for (FakeNvGspQueue::Rpc& rpc : queue_.take_commands()) {
      ++taken;
      Command command{rpc.function, rpc.sequence, rpc.payload};
      log.push_back(command);
      if (silent) continue;
      std::vector<uint8_t> reply = command.payload;
      uint32_t result = 0;
      bool answer = command.sequence != 0 && command.function != 72 && command.function != 73;
      if (answer) apply_status(command.function, reply);
      if (hook) answer = hook(command, reply, result);
      if (answer && !queue_.post(command.function, command.sequence, reply, result)) queue_.violations.push_back("message queue full");
    }
    return taken;
  }

  // Posts an event (function 0x1000 and up).
  bool event(uint32_t function, const std::vector<uint8_t>& payload, uint32_t result = 0) {
    std::lock_guard<std::mutex> guard(mutex_);
    return queue_.post(function, 0, payload, result);
  }

  std::vector<Command> log;

  static uint32_t get32(const std::vector<uint8_t>& v, uint64_t at) {
    uint32_t value = 0;
    if (at + 4 <= v.size()) memcpy(&value, v.data() + at, 4);
    return value;
  }
  static void put32(std::vector<uint8_t>& v, uint64_t at, uint32_t value) {
    if (at + 4 <= v.size()) memcpy(v.data() + at, &value, 4);
  }

 private:
  void apply_status(uint32_t function, std::vector<uint8_t>& reply) const {
    if (function == kAlloc) put32(reply, 0x10, rm_status);     // rpc_gsp_rm_alloc_v03_00.status
    if (function == kControl) put32(reply, 0x0c, rm_status);   // rpc_gsp_rm_control_v03_00.status
    if (function == kFree) put32(reply, 0x0c, rm_status);      // NVOS00_PARAMETERS.status
  }

  FakeNvGspQueue& queue_;
  std::mutex mutex_;
};

}  // namespace drivertest
