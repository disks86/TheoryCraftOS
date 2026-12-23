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

// A model of the GPU firmware behind RTKit endpoints 0x20 and 0x21 (docs/Hardware/Apple/Agx.md 6.3, 7.2 steps 14 to 16, 9.1.3, 10.9), on top of
// FakeAgxAsc. Written from the document: it reaches every structure the way the firmware does, from the InitData address INIT carries, through
// the firmware address space (`translate`), with the offsets typed in from Agx.Firmware.md (InitData 10.30, RuntimePointers 10.24, FwStatus
// 10.4, ChannelState 6.1, FwCtlChannelState 6.2), not taken from the unit's generated tables.
//
// It checks the protocol (INIT once, before any doorbell; doorbell numbers in range), takes device-control messages when DEVCTRL rings, serves
// FwCtl flushes (slot state 1 -> 2, 9.1.4) when FWCTL rings, counts KICKFW, and lets the test write firmware-to-AP rings and ring the AP's
// receive doorbell. Switches: `consume_device_control`, `serve_fwctl`.
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeAgxAsc.hpp"

namespace drivertest {

class FakeAgxFirmware {
 public:
  // `v13`: the 13.x InitData layout (8 bytes of version words first).
  FakeAgxFirmware(FakeAgxAsc& asc, bool v13, uint32_t device_control_bytes) : asc_(asc), v13_(v13), dc_bytes_(device_control_bytes) {
    asc_.on_application = [this](const FakeAgxAsc::Sent& message, std::vector<FakeAgxAsc::Sent>& replies) { handle(message, replies); };
  }
  ~FakeAgxFirmware() { asc_.on_application = nullptr; }

  // Firmware virtual address -> memory (the test resolves it through the unit's firmware address space, as the UAT would).
  std::function<uint8_t*(uint64_t va, uint64_t bytes)> translate;
  uint8_t* handoff = nullptr;   // the handoff region, for FwCtl flushes
  bool consume_device_control = true;
  bool serve_fwctl = true;

  // --- what the test checks
  bool init_seen() const { return init_count_ > 0; }
  uint32_t init_count() const { return init_count_; }
  uint64_t initdata() const { return initdata_; }
  const std::vector<uint32_t>& doorbells() const { return doorbells_; }
  uint32_t kicks() const { return kicks_; }
  const std::vector<std::vector<uint8_t>>& device_control() const { return device_control_; }
  const std::vector<std::string>& violations() const { return violations_; }
  uint32_t flushes() const { return flushes_; }

  // --- what the test drives (firmware -> AP)
  enum Ring { Event, KernelTrace, Statistics };
  // Writes one message into a receive ring at the firmware's write index and advances it. False when the ring is full or unknown.
  bool post(Ring ring, const std::vector<uint8_t>& message, uint32_t message_bytes, uint32_t count) {
    const uint64_t offsets[] = {0xD0, 0xF0, 0x100};
    return post_raw(offsets[ring], 0, message, message_bytes, count);
  }
  // A firmware log line: ring entry {2, pad, index} on sub-ring `level`, payload {3, seq, timestamp, text}.
  bool post_log(uint32_t level, uint32_t index, const std::string& text, uint32_t entry_type = 2, uint32_t payload_type = 3, bool terminate = true) {
    uint8_t* rp = runtime_pointers();
    if (!rp) return false;
    const uint64_t buffer = load<uint64_t>(rp + 0x1B0);
    uint8_t* payload = buffer ? translate(buffer + (uint64_t{level} * 0x100 + (index & 0xFF)) * 0xD8, 0xD8) : nullptr;
    if (!payload) return false;
    memset(payload, 0, 0xD8);
    store<uint32_t>(payload, payload_type);
    store<uint32_t>(payload + 4, ++sequence_);
    store<uint64_t>(payload + 8, 0x1234500 + sequence_);
    for (size_t i = 0; i < text.size() && i < 0xC8; ++i) payload[0x10 + i] = uint8_t(text[i]);
    if (!terminate) memset(payload + 0x10, 'x', 0xC8);
    std::vector<uint8_t> entry(0x38, 0);
    put<uint32_t>(entry, 0, entry_type);
    put<uint64_t>(entry, 8, index);
    return post_raw(0xE0, level, entry, 0x38, 0x100);
  }
  // Rings the AP: 0x42 << 48 on endpoint 0x20.
  void ring_ap() { asc_.emit(0x20, uint64_t{0x42} << 48); }
  // Corrupts a receive ring's write index (outside the ring).
  void corrupt(Ring ring) {
    const uint64_t offsets[] = {0xD0, 0xF0, 0x100};
    uint8_t* state = ring_state(offsets[ring], 0);
    if (state) store<uint32_t>(state + 0x20, 0xFFFF);
  }

  template <class T>
  static void put(std::vector<uint8_t>& bytes, size_t offset, T value) {
    memcpy(bytes.data() + offset, &value, sizeof(T));
  }

 private:
  template <class T>
  static T load(const uint8_t* p) {
    T v;
    __atomic_load(reinterpret_cast<const T*>(p), &v, __ATOMIC_ACQUIRE);
    return v;
  }
  template <class T>
  static void store(uint8_t* p, T v) {
    __atomic_store(reinterpret_cast<T*>(p), &v, __ATOMIC_RELEASE);
  }
  uint8_t* initdata_bytes() { return initdata_ && translate ? translate(initdata_, 0xBC) : nullptr; }
  uint8_t* runtime_pointers() {
    uint8_t* id = initdata_bytes();
    if (!id) return nullptr;
    const uint64_t rp = load<uint64_t>(id + (v13_ ? 0x18 : 0x10));
    return rp ? translate(rp, 0x1B8) : nullptr;
  }
  // The ChannelRing descriptor at `offset` of RuntimePointers: {state u64, ring u64}.
  uint8_t* ring_state(uint64_t offset, uint32_t subring) {
    uint8_t* rp = runtime_pointers();
    if (!rp) return nullptr;
    const uint64_t state = load<uint64_t>(rp + offset);
    return state ? translate(state + uint64_t{subring} * 0x30, 0x30) : nullptr;
  }
  bool post_raw(uint64_t offset, uint32_t subring, const std::vector<uint8_t>& message, uint32_t message_bytes, uint32_t count) {
    uint8_t* rp = runtime_pointers();
    uint8_t* state = ring_state(offset, subring);
    if (!rp || !state) return false;
    const uint64_t ring = load<uint64_t>(rp + offset + 8) + uint64_t{subring} * count * message_bytes;
    const uint32_t write = load<uint32_t>(state + 0x20), read = load<uint32_t>(state + 0x0);
    if ((write + 1) % count == read) return false;
    uint8_t* slot = translate(ring + uint64_t{write} * message_bytes, message_bytes);
    if (!slot) return false;
    memset(slot, 0, message_bytes);
    memcpy(slot, message.data(), std::min<size_t>(message.size(), message_bytes));
    store<uint32_t>(state + 0x20, (write + 1) % count);
    return true;
  }

  void handle(const FakeAgxAsc::Sent& message, std::vector<FakeAgxAsc::Sent>&) {
    const uint32_t type = static_cast<uint32_t>(message.payload >> 48);
    if (message.endpoint == 0x20 && type == 0x81) {
      if (init_count_++ != 0) violations_.push_back("INIT sent twice");
      uint64_t address = message.payload & ((uint64_t{1} << 44) - 1);
      if (address & (uint64_t{1} << 43)) address |= ~((uint64_t{1} << 44) - 1);   // the firmware's addresses are in the upper half
      initdata_ = address;
      if (!initdata_bytes()) violations_.push_back("INIT names unmapped memory");
      return;
    }
    if (message.endpoint == 0x21 && type == 0x83) {
      const uint32_t number = static_cast<uint32_t>(message.payload & 0xFFFF);
      doorbells_.push_back(number);
      if (!init_count_) violations_.push_back("doorbell before INIT");
      if (number > 0x11 || (number & 3) == 3) violations_.push_back("doorbell number out of range");
      if (number == 0x10) ++kicks_;
      if (number == 0x11 && consume_device_control) take_device_control();
      return;
    }
    if (message.endpoint == 0x21 && type == 0x84) {
      if (serve_fwctl) take_fwctl();
      return;
    }
    violations_.push_back("unexpected GPU message " + std::to_string(message.endpoint) + ":" + std::to_string(type));
  }

  void take_device_control() {
    uint8_t* rp = runtime_pointers();
    uint8_t* state = ring_state(0xC0, 0);
    if (!rp || !state) {
      violations_.push_back("DEVCTRL without a device-control ring");
      return;
    }
    const uint64_t ring = load<uint64_t>(rp + 0xC8);
    uint32_t read = load<uint32_t>(state + 0x0);
    const uint32_t write = load<uint32_t>(state + 0x20);
    while (read != write) {
      const uint8_t* m = translate(ring + uint64_t{read} * dc_bytes_, dc_bytes_);
      if (!m) break;
      device_control_.emplace_back(m, m + dc_bytes_);
      read = (read + 1) % 0x100;
    }
    store<uint32_t>(state + 0x0, read);
  }

  void take_fwctl() {
    uint8_t* id = initdata_bytes();
    const uint64_t status_va = id ? load<uint64_t>(id + (v13_ ? 0x28 : 0x20)) : 0;
    uint8_t* status = status_va ? translate(status_va, 0x80) : nullptr;
    if (!status || !handoff) {
      violations_.push_back("FWCTL without a FwCtl ring");
      return;
    }
    uint8_t* state = translate(load<uint64_t>(status + 0x0), 0x20);
    const uint64_t ring = load<uint64_t>(status + 0x8);
    if (!state) return;
    uint32_t read = load<uint32_t>(state + 0x0);
    const uint32_t write = load<uint32_t>(state + 0x10);
    while (read != write) {
      const uint8_t* m = translate(ring + uint64_t{read} * 0x14, 0x14);
      if (!m) break;
      const uint32_t slot = load<uint32_t>(m + 0xC);
      uint8_t* flush = handoff + 0x20 + slot * 24;
      if (slot > 64 || load<uint64_t>(flush) != 1) violations_.push_back("FwCtl names a slot not requested");
      else store<uint64_t>(flush, 2);
      ++flushes_;
      read = (read + 1) % 0x100;
    }
    store<uint32_t>(state + 0x0, read);
  }

  FakeAgxAsc& asc_;
  bool v13_;
  uint32_t dc_bytes_;
  uint32_t init_count_ = 0, kicks_ = 0, flushes_ = 0, sequence_ = 0;
  uint64_t initdata_ = 0;
  std::vector<uint32_t> doorbells_;
  std::vector<std::vector<uint8_t>> device_control_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
