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

// A model of the card's side of Sahara (docs/Hardware/Qualcomm/CloudAi100.md 8.4, 8.5, 16.6) on top of the MHI model (tests/FakeQcomAicMhi.hpp):
// the SBL that asks for images with READ_DATA and ends them with END_OF_IMAGE, and the crash path that offers a memory dump with MEM_DEBUG64 and
// answers MEM_READ64 with raw memory. Written from the document: it checks every host packet against 8.4/8.5 and records what it got.
//
// Assumptions of this model:
// - A packet waits until the host has a receive buffer posted on channel 3 (packets keep their order).
// - The device sends one packet at a time and waits for the host's answer before the next (a READ_DATA reply, a RESET, DONE). After an
//   END_OF_IMAGE with a nonzero status (no answer, 8.4 step 3) it goes on with its script at once.
// - Non-streaming (AIC100): a READ_DATA reply must arrive as one MHI transfer (the MHI model joins a CHAIN into one message); streaming (AIC200):
//   as complete transfers of at most 0xffff bytes each, until the requested length has arrived.
// - An 8-byte message {7, 8} while data is expected is the host's RESET, not data (the test images never start with those words).
// - The memory dump: MEM_READ64 is answered with exactly the requested bytes of `memory` (address -> bytes), or with what the switches say.
#pragma once
#include <stdint.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include "FakeQcomAicMhi.hpp"

namespace drivertest {

class FakeQcomAicSahara {
 public:
  static constexpr uint32_t kUp = 2, kDown = 3;
  enum Cmd : uint32_t { Hello = 1, HelloResp = 2, ReadData = 3, EndOfImage = 4, Done = 5, Reset = 7, MemDebug64 = 0x10, MemRead64 = 0x11 };

  struct Step {
    enum Kind { Read, End, Raw } kind;
    uint32_t image = 0, offset = 0, length = 0, status = 0;
    std::vector<uint8_t> raw;   // Raw: sent as it is; the next step follows the host's answer (if `expect_answer`)
    bool expect_answer = true;
  };
  struct Answer {   // what the host sent back for one step
    uint32_t cmd = 0;            // HelloResp, Done, Reset, or ReadData for data
    std::vector<uint8_t> data;   // the data of a READ_DATA reply (all transfers joined)
    uint32_t transfers = 0;      // how many MHI transfers carried it
  };

  // --- switches
  bool streaming = false;
  // Dump replies: answer the nth MEM_READ64 (0-based) with these bytes instead of the memory (empty: no answer at all).
  std::map<uint32_t, std::vector<uint8_t>> dump_reply_override;
  bool unknown_memory_reads_zero = false;   // MEM_READ64 outside `memory`: zeros instead of a violation and no answer

  // --- state
  std::map<uint32_t, std::vector<uint8_t>> images;   // the bytes the host should send, by image ID (to check data)
  std::map<uint64_t, std::vector<uint8_t>> memory;   // dump memory: base address -> bytes
  std::deque<Step> script;
  std::vector<Answer> answers;
  std::vector<std::vector<uint8_t>> mem_reads;       // every MEM_READ64 packet
  std::vector<std::string> violations;
  uint32_t hello_resp_mode = 0xffffffffu;
  bool dumping = false;

  explicit FakeQcomAicSahara(FakeQcomAicMhi& mhi) : mhi_(mhi) {
    mhi_.on_message = [this](uint32_t channel, const std::vector<uint8_t>& message) {
      if (channel == kUp) host_message(message);
    };
    mhi_.on_posted = [this](uint32_t channel) {
      if (channel == kDown) flush();
    };
  }

  static std::vector<uint8_t> packet(std::initializer_list<uint32_t> words) {
    std::vector<uint8_t> p;
    for (uint32_t w : words)
      for (int i = 0; i < 4; ++i) p.push_back(static_cast<uint8_t>(w >> (8 * i)));
    return p;
  }
  static void put64(std::vector<uint8_t>& p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  static uint32_t word(const std::vector<uint8_t>& p, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= p.size()) memcpy(&v, p.data() + at, 4);
    return v;
  }
  static uint64_t qword(const std::vector<uint8_t>& p, size_t at) { return word(p, at) | (uint64_t{word(p, at + 4)} << 32); }

  static std::vector<uint8_t> hello_packet(uint32_t mode, uint32_t version = 2, uint32_t length = 0x30) {
    std::vector<uint8_t> p = packet({Hello, length, version, 1, 0x1000, mode});
    p.resize(length < 24 ? 24 : length, 0);
    p.resize(length);
    return p;
  }

  // The device starts: HELLO in `mode`; the script runs once the host answers.
  void start(uint32_t mode = 0) { send(hello_packet(mode)); }
  // Sends a packet as soon as the host has a receive buffer posted (the device waits for one; packets keep their order).
  void send(const std::vector<uint8_t>& p) {
    outbox_.push_back(p);
    flush();
  }
  size_t waiting() const { return outbox_.size(); }
  // MEM_DEBUG64 with a table at `address` of `length` bytes.
  void offer_dump(uint64_t address, uint64_t length) {
    std::vector<uint8_t> p = packet({MemDebug64, 0x18});
    put64(p, address);
    put64(p, length);
    dumping = true;
    send(p);
  }
  static std::vector<uint8_t> table_entry(uint64_t type, uint64_t address, uint64_t length, const char* description, const char* file) {
    std::vector<uint8_t> e;
    put64(e, type);
    put64(e, address);
    put64(e, length);
    std::vector<uint8_t> text(40, 'x');   // the strings fill their fields, unterminated
    for (size_t i = 0; i < 20 && description[i]; ++i) text[i] = static_cast<uint8_t>(description[i]);
    for (size_t i = 0; i < 20 && file[i]; ++i) text[20 + i] = static_cast<uint8_t>(file[i]);
    e.insert(e.end(), text.begin(), text.end());
    return e;
  }
  bool idle() const { return script.empty() && !awaiting_; }

 private:
  void next_step() {
    awaiting_ = false;
    while (!script.empty()) {
      Step s = script.front();
      script.pop_front();
      current_ = s;
      if (s.kind == Step::Read) {
        awaiting_ = true;
        received_.clear();
        transfers_ = 0;
        send(packet({ReadData, 0x14, s.image, s.offset, s.length}));
        return;
      }
      if (s.kind == Step::End) {
        send(packet({EndOfImage, 0x10, s.image, s.status}));
        if (s.status == 0) {
          awaiting_ = true;
          return;
        }
        continue;   // no answer for a failed image
      }
      send(s.raw);
      if (s.expect_answer) {
        awaiting_ = true;
        return;
      }
    }
  }

  void host_message(const std::vector<uint8_t>& m) {
    const uint32_t cmd = word(m, 0), length = word(m, 4);
    if (dumping) {
      if (cmd == MemRead64) {
        if (m.size() != 0x18 || length != 0x18) violations.push_back("MEM_READ64 of the wrong length");
        mem_reads.push_back(m);
        dump_read(qword(m, 8), qword(m, 16));
        return;
      }
      if (cmd == Reset && m.size() == 8 && length == 8) {
        dumping = false;
        answers.push_back(Answer{Reset, {}, 1});
        return;
      }
      violations.push_back("unexpected packet in dump mode: cmd " + std::to_string(cmd));
      return;
    }
    if (awaiting_ && current_.kind == Step::Read) {
      if (m.size() == 8 && cmd == Reset && length == 8) {
        answers.push_back(Answer{Reset, {}, 1});
        next_step();
        return;
      }
      ++transfers_;
      if (m.size() > 0xffff && streaming) violations.push_back("streaming transfer larger than 0xffff bytes");
      received_.insert(received_.end(), m.begin(), m.end());
      if (!streaming && received_.size() != current_.length) violations.push_back("non-streaming reply not one transfer of the requested length");
      if (received_.size() < current_.length) return;
      if (received_.size() > current_.length) violations.push_back("more data than requested");
      auto it = images.find(current_.image);
      if (it != images.end()) {
        const std::vector<uint8_t>& image = it->second;
        if (current_.offset + received_.size() > image.size() ||
            memcmp(image.data() + current_.offset, received_.data(), received_.size()) != 0)
          violations.push_back("READ_DATA reply differs from the image");
      }
      answers.push_back(Answer{ReadData, received_, transfers_});
      next_step();
      return;
    }
    if (cmd == HelloResp) {
      if (m.size() != 0x30 || length != 0x30 || word(m, 8) != 2 || word(m, 12) != 2 || word(m, 16) != 0) violations.push_back("bad HELLO_RESP");
      for (size_t i = 24; i < m.size(); ++i)
        if (m[i] != 0) violations.push_back("HELLO_RESP reserved bytes not zero");
      hello_resp_mode = word(m, 20);
      answers.push_back(Answer{HelloResp, {}, 1});
      next_step();
      return;
    }
    if (cmd == Done || cmd == Reset) {
      if (m.size() != 8 || length != 8) violations.push_back("DONE/RESET of the wrong length");
      answers.push_back(Answer{cmd, {}, 1});
      if (awaiting_) next_step();
      return;
    }
    violations.push_back("unexpected host packet: cmd " + std::to_string(cmd));
  }

  void dump_read(uint64_t address, uint64_t length) {
    const uint32_t n = static_cast<uint32_t>(mem_reads.size() - 1);
    auto o = dump_reply_override.find(n);
    if (o != dump_reply_override.end()) {
      if (!o->second.empty()) send(o->second);   // empty: the device never answers
      return;
    }
    if (length == 0x10) violations.push_back("MEM_READ64 of exactly 0x10 bytes");
    for (const auto& [base, bytes] : memory) {
      if (address >= base && address - base + length <= bytes.size()) {
        send(std::vector<uint8_t>(bytes.begin() + static_cast<long>(address - base), bytes.begin() + static_cast<long>(address - base + length)));
        return;
      }
    }
    if (unknown_memory_reads_zero && length <= 0xffff) {
      send(std::vector<uint8_t>(length, 0));
      return;
    }
    violations.push_back("MEM_READ64 outside the device's memory");
  }

  void flush() {
    if (flushing_) return;   // (a send inside the host's answer: the loop below picks it up)
    flushing_ = true;
    while (!outbox_.empty() && !mhi_.channels[kDown].posted.empty()) {
      const std::vector<uint8_t> p = outbox_.front();
      outbox_.pop_front();
      (void)mhi_.send(kDown, p);
    }
    flushing_ = false;
  }

  FakeQcomAicMhi& mhi_;
  std::deque<std::vector<uint8_t>> outbox_;
  bool flushing_ = false;
  Step current_{};
  bool awaiting_ = false;
  std::vector<uint8_t> received_;
  uint32_t transfers_ = 0;
};

}  // namespace drivertest
