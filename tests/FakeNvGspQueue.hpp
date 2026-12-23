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

// The GSP side of the shared RPC queues, written from docs/Hardware/Nvidia/GspRm.md sections 10.1 to 10.4 only (it includes nothing of the
// unit): it checks what the host wrote into the command queue and writes messages into the message queue as GSP-RM would.
//
// Assumptions of this model (points the document leaves open):
// - GSP initialises the message-queue header the same way the host initialises the command-queue header (10.1 lists one header layout for
//   both owners), with flags 1.
// - A host element's RPC `length` covers only what that element carries; GSP's first element of a long message carries the full length
//   in its header and 65488 bytes, the rest following in CONTINUATION_RECORD (71) elements (10.4 step 4).
// - GSP checks the checksum of every command element (10.3 step 2 defines it); a mismatch is a violation here.
// - seqNum of command elements counts up by one per element from 0; GSP's own seqNum counts per message element the same way.
// - A CONTINUATION_RECORD element is appended to the RPC before it.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

namespace drivertest {

class FakeNvGspQueue {
 public:
  static constexpr uint32_t kQueueBytes = 0x40000, kEntry = 4096, kEntries = 63, kCommand = 0x1000, kStatus = 0x41000;
  static constexpr uint32_t kContinuation = 71;

  struct Rpc {
    uint32_t function = 0, sequence = 0, result = 0, result_private = 0;
    uint32_t elements = 0;
    std::vector<uint8_t> payload;
  };

  FakeNvGspQueue(uint8_t* shared, uint64_t bus_address) : shared_(shared), bus_(bus_address) {}

  // What GSP checks of the shared memory at start: the PTE array and the host's command-queue header. `commands_pending`: the host may
  // already have queued commands (the boot RPCs of 7.1 step 5 go in before GSP starts), so the write pointer is not checked.
  void check_setup(bool commands_pending = false) {
    for (uint32_t page = 0; page < 129; ++page) {
      if (load64(page * 8) != bus_ + uint64_t{page} * 4096) violation("PTE " + std::to_string(page) + " wrong");
    }
    const uint32_t h = kCommand;
    if (load32(h + 0x00) != 0 || load32(h + 0x04) != kQueueBytes || load32(h + 0x08) != kEntry || load32(h + 0x0c) != kEntries || (!commands_pending && load32(h + 0x10) != 0) ||
        load32(h + 0x14) != 1 || load32(h + 0x18) != 0x20 || load32(h + 0x1c) != kEntry || load32(h + 0x20) != 0) {
      violation("command queue header not as 10.1 gives it");
    }
  }

  // GSP initialises its own (message) queue header.
  void init_status_queue() {
    const uint32_t h = kStatus;
    store32(h + 0x00, 0);
    store32(h + 0x04, kQueueBytes);
    store32(h + 0x08, kEntry);
    store32(h + 0x0c, kEntries);
    store32(h + 0x10, 0);
    store32(h + 0x14, 1);
    store32(h + 0x18, 0x20);
    store32(h + 0x1c, kEntry);
    store32(h + 0x20, 0);
  }

  // Takes every complete command element the host has published.
  std::vector<Rpc> take_commands() {
    std::vector<Rpc> rpcs = std::move(held_);
    held_.clear();
    bool last_full = !rpcs.empty();   // nothing new: a held RPC stays held
    uint32_t read = load32(kStatus + 0x20);
    const uint32_t write = load32(kCommand + 0x10);
    if (write >= kEntries) violation("command write pointer out of range");
    while (read != write && write < kEntries) {
      std::vector<uint8_t> first = entries(kCommand, read, 1);
      const uint32_t count = get32(first, 0x28);
      if (count == 0 || count > 16) {
        violation("bad elemCount");
        break;
      }
      std::vector<uint8_t> element = entries(kCommand, read, count);
      const uint32_t sum = get32(element, 0x20);
      put32(element, 0x20, 0);
      if (checksum(element) != sum) violation("checksum mismatch");
      if (get32(element, 0x24) != command_sequence_) violation("seqNum " + std::to_string(get32(element, 0x24)) + " expected " + std::to_string(command_sequence_));
      ++command_sequence_;
      if (get32(element, 0x30) != 0x03000000 || get32(element, 0x34) != 0x43505256) violation("bad RPC header version or signature");
      const uint32_t length = get32(element, 0x38);
      if (length < 32 || (48 + length + kEntry - 1) / kEntry != count) violation("elemCount does not match the RPC length");
      if (get32(element, 0x40) != 0xffffffffu || get32(element, 0x44) != 0xffffffffu) violation("rpc_result fields not 0xffffffff");
      for (uint64_t i = 48 + length; i < element.size(); ++i) {
        if (element[i] != 0) {
          violation("padding after the RPC not zero");
          break;
        }
      }
      Rpc rpc;
      rpc.function = get32(element, 0x3c);
      rpc.sequence = get32(element, 0x48);
      rpc.elements = 1;
      if (length >= 32 && 48 + uint64_t{length} <= element.size()) rpc.payload.assign(element.begin() + 80, element.begin() + 48 + length);
      if (rpc.function == kContinuation && !rpcs.empty()) {
        rpcs.back().payload.insert(rpcs.back().payload.end(), rpc.payload.begin(), rpc.payload.end());
        rpcs.back().elements += 1;
      } else {
        rpcs.push_back(std::move(rpc));
      }
      read = (read + count) % kEntries;
      store32(kStatus + 0x20, read);   // GSP's read pointer of the command queue
      last_full = length - 32 == kFullChunk;
    }
    // A message longer than the ring is consumed while the host still writes it: with hold_full_tail, an RPC whose last element was
    // full is kept until an element that is not its continuation arrives (so an RPC of an exact multiple of 65456 bytes is never
    // answered in that mode).
    if (hold_full_tail && last_full && !rpcs.empty()) {
      held_.push_back(std::move(rpcs.back()));
      rpcs.pop_back();
    }
    return rpcs;
  }
  bool hold_full_tail = false;

  // Posts a message (splitting into continuation records above 65488 bytes). False when the message queue has no room.
  bool post(uint32_t function, uint32_t sequence, const std::vector<uint8_t>& payload, uint32_t result = 0) {
    const uint64_t total = 32 + payload.size();
    uint64_t done = 0;
    bool first = true;
    while (first || done < payload.size()) {
      const uint64_t max = 65488 - 32;
      const uint64_t chunk = payload.size() - done < max ? payload.size() - done : max;
      const uint32_t length = first ? static_cast<uint32_t>(total) : static_cast<uint32_t>(32 + chunk);
      const uint32_t carried = static_cast<uint32_t>(32 + chunk);
      if (!post_element(first ? function : kContinuation, sequence, length, carried, payload.data() + done, chunk, result)) return false;
      done += chunk;
      first = false;
    }
    return true;
  }

  // Writes an arbitrary element (for corruption tests): the raw bytes go to the next entries and the write pointer advances by `count`.
  void post_raw(const std::vector<uint8_t>& element, uint32_t count) {
    const uint32_t write = load32(kStatus + 0x10);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t entry = (write + i) % kEntries;
      memcpy(shared_ + kStatus + (entry + 1) * kEntry, element.data() + uint64_t{i} * kEntry, kEntry);
    }
    store32(kStatus + 0x10, (write + count) % kEntries);
  }
  void set_status_write_pointer(uint32_t value) { store32(kStatus + 0x10, value); }
  void set_command_read_pointer(uint32_t value) { store32(kStatus + 0x20, value); }
  uint32_t host_status_read_pointer() const { return load32(kCommand + 0x20); }
  uint32_t command_write_pointer() const { return load32(kCommand + 0x10); }

  static uint32_t checksum(const std::vector<uint8_t>& element) {
    uint64_t sum = 0;
    for (uint64_t i = 0; i + 8 <= element.size(); i += 8) {
      uint64_t word;
      memcpy(&word, element.data() + i, 8);
      sum ^= word;
    }
    return static_cast<uint32_t>(sum >> 32) ^ static_cast<uint32_t>(sum);
  }

  std::vector<std::string> violations;
  static constexpr uint32_t kFullChunk = 65488 - 32;

 private:
  std::vector<Rpc> held_;   // (hold_full_tail)

  bool post_element(uint32_t function, uint32_t sequence, uint32_t length, uint32_t carried, const uint8_t* data, uint64_t bytes, uint32_t result) {
    const uint32_t count = (48 + carried + kEntry - 1) / kEntry;
    const uint32_t write = load32(kStatus + 0x10), read = load32(kCommand + 0x20);
    const uint32_t free_entries = (read + kEntries - write - 1) % kEntries;
    if (free_entries < count) return false;
    std::vector<uint8_t> element(uint64_t{count} * kEntry, 0);
    put32(element, 0x24, status_sequence_++);
    put32(element, 0x28, count);
    put32(element, 0x30, 0x03000000);
    put32(element, 0x34, 0x43505256);
    put32(element, 0x38, length);
    put32(element, 0x3c, function);
    put32(element, 0x40, result);
    put32(element, 0x44, 0);
    put32(element, 0x48, sequence);
    if (bytes) memcpy(element.data() + 80, data, bytes);
    put32(element, 0x20, checksum(element));
    post_raw(element, count);
    return true;
  }

  std::vector<uint8_t> entries(uint32_t queue, uint32_t first, uint32_t count) const {
    std::vector<uint8_t> out(uint64_t{count} * kEntry);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t entry = (first + i) % kEntries;
      memcpy(out.data() + uint64_t{i} * kEntry, shared_ + queue + (entry + 1) * kEntry, kEntry);
    }
    return out;
  }
  static uint32_t get32(const std::vector<uint8_t>& v, uint64_t at) {
    uint32_t value;
    memcpy(&value, v.data() + at, 4);
    return value;
  }
  static void put32(std::vector<uint8_t>& v, uint64_t at, uint32_t value) { memcpy(v.data() + at, &value, 4); }
  uint32_t load32(uint64_t at) const { return __atomic_load_n(reinterpret_cast<const uint32_t*>(shared_ + at), __ATOMIC_ACQUIRE); }
  uint64_t load64(uint64_t at) const { return __atomic_load_n(reinterpret_cast<const uint64_t*>(shared_ + at), __ATOMIC_ACQUIRE); }
  void store32(uint64_t at, uint32_t value) { __atomic_store_n(reinterpret_cast<uint32_t*>(shared_ + at), value, __ATOMIC_RELEASE); }
  void violation(const std::string& text) { violations.push_back(text); }

  uint8_t* shared_;
  uint64_t bus_;
  uint32_t command_sequence_ = 0, status_sequence_ = 0;
};

}  // namespace drivertest
