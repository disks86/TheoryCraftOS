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

// A model of the Tegra234/Tegra264 Display Controller Engine's firmware as the CPU sees it (docs/Hardware/Nvidia/Tegra.Display234.md 5 and 6), written
// from the document: the HSP block (shared mailboxes with their full bit, IR, IE, shared semaphore 0), the boot commands of 5.4 with their replies on
// mailbox 7, the IVC queues of 5.8 (its own endpoint code, not the driver's), the admin commands of 5.7 and the RM RPCs of 6.1/6.2, and events sent on
// the notify channel.
//
// Assumptions of this model (each a point the document leaves open or that no board has confirmed):
//  - IR shows bit (8 + i) whenever mailbox i holds a word with bit 31 set, whatever IE says; the model raises its line only when that bit is also set in
//    IE(1).
//  - A "to" mailbox is taken (written back to 0) by the firmware as soon as the CPU writes it.
//  - Boot-command replies are interrupt words of type 1 on mailbox 7; a word waits until the CPU released the previous one (writing 0).
//  - Addresses the CPU gives (SET_ADDR, IPC_CREATE, SET_AST_IOVA) are bus addresses of host memory (the IOMMU, if any, maps them 1:1).
//  - Admin replies are {u32 error; u32 pad; results}; RM replies reuse the request's header with rpc_result 0, the request's function and sequence.
//  - After LOCK every boot command is refused with error 6 (locked).
#pragma once
#include <stdint.h>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraDce final : public hardware::driver::IRegisterSpace {
 public:
  struct Layout {
    uint32_t ie, ir, sm, ss;
  };
  static constexpr Layout kTegra234 = {0x150100, 0x150304, 0x160000, 0x1A0000};
  static constexpr Layout kTegra264 = {0x100100, 0x100304, 0x110000, 0x150000};

  FakeNvTegraDce(bool tegra264, EventLog* log = nullptr) : layout_(tegra264 ? kTegra264 : kTegra234), log_(log) {}

  // --- Switches.
  bool booted = true;                 // SS0 bit 0 at reset
  bool boot_on_request = true;        // setting SS0 bit 31 makes it boot and send READY
  bool abort_on_request = false;      // ... or abort instead (interrupt word bit 19)
  uint32_t refuse_boot_command = 0xFF;   // a boot command answered with error 1
  uint32_t fail_admin_command = 0xFFFFFFFF;   // an admin command answered with error 0x10
  bool never_answer_admin = false;
  bool never_answer_rm = false;
  bool never_take_mailbox = false;    // "to" mailboxes stay full
  uint32_t rpc_result = 0;            // rpc_result of every RM reply
  uint32_t fail_alloc_class = 0xFFFFFFFF;   // GSP_RM_ALLOC of this class answers status 0x1F
  uint32_t fail_control = 0;          // GSP_RM_CONTROL of this command answers status 0x1F
  std::string build = "620.85.02";
  bool wrong_sequence_once = false;   // one RM reply with a wrong sequence before the right one
  uint32_t boot_version = 2, admin_version = 4, firmware_frame_bytes = 2048;
  FakeInterruptLines* lines = nullptr;   // raised when a "from" mailbox fills and its IE(1) bit is set
  uint32_t line = 0;

  // --- What the CPU did.
  struct Rpc {
    uint32_t function = 0, sequence = 0;
    std::vector<uint8_t> payload;
  };
  std::vector<uint32_t> boot_commands;   // every word written to mailbox 6
  std::vector<uint32_t> admin_commands;
  std::vector<Rpc> rpcs;
  uint32_t stream_id = 0;
  uint64_t ast_length = 0, ast_iova = 0, read_queue = 0, write_queue = 0;
  uint32_t nframes = 0, fsize = 0;
  bool channel_init = false, locked = false, rm_bootstrapped = false;
  uint32_t log_flags = 0, log_size = 0, log_level = 0, log_sid = 0;
  uint64_t log_iova = 0;
  uint32_t reads_of_dead = 0;

  bool established(uint32_t channel) {
    std::lock_guard<std::mutex> guard(mutex_);
    return ends_[channel].valid && ends_[channel].state() == 0 && peer_state(ends_[channel]) == 0;
  }
  uint32_t ie1() {
    std::lock_guard<std::mutex> guard(mutex_);
    return ie_[1];
  }
  uint32_t full_ie(uint32_t mailbox) {
    std::lock_guard<std::mutex> guard(mutex_);
    return full_ie_[mailbox];
  }

  // Sends an event on the notify channel: the RPC header with `function`, then `payload`. False if the channel is not up or full.
  bool send_event(uint32_t function, const std::vector<uint8_t>& payload) {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      End& e = ends_[2];
      if (!e.valid || e.state() != 0) return false;
      std::vector<uint8_t> message = header(function, 0, static_cast<uint32_t>(payload.size()));
      message.insert(message.end(), payload.begin(), payload.end());
      if (!e.write(message)) return false;
      raise = deliver(2, 1u << 31);
    }
    if (raise) raise_line();
    return true;
  }
  // An interrupt word (type 0) with `status` bits on mailbox 7: READY, log overflow, crash, abort, SC7.
  void send_interrupt(uint32_t status) {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      raise = interrupt_word(0, status);
    }
    if (raise) raise_line();
  }
  // The firmware resets channel `channel` (it restarted).
  void reset_channel(uint32_t channel) {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      End& e = ends_[channel];
      if (!e.valid) return;
      e.set_state(1);
      raise = deliver(kFrom[channel], 1u << 31);
    }
    if (raise) raise_line();
  }
  // Raw access to a channel's frames, for corrupting them.
  uint8_t* cpu_receive_queue(uint32_t channel) {
    std::lock_guard<std::mutex> guard(mutex_);
    return ends_[channel].tx;
  }

  // --- IRegisterSpace.
  uint64_t length() const override { return 0x800000; }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (bytes != 4) return ~uint64_t{0};
    if (dead_) {
      ++reads_of_dead;
      return 0xFFFFFFFF;
    }
    const uint32_t o = static_cast<uint32_t>(offset);
    if (o == layout_.ir) {
      uint32_t ir = 0;
      for (uint32_t i = 0; i < 8; ++i) ir |= (sm_[i] >> 31) << (8 + i);
      return ir;
    }
    for (uint32_t i = 0; i < 8; ++i) {
      if (o == layout_.ie + 4 * i) return ie_[i];
      if (o == layout_.sm + 0x8000 * i) return sm_[i];
      if (o == layout_.sm + 0x8000 * i + 4) return full_ie_[i];
      if (o == layout_.sm + 0x8000 * i + 8) return 0;
    }
    if (o == layout_.ss) return ss();
    return 0;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    bool raise = false;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      if (bytes != 4 || dead_) return;
      const uint32_t o = static_cast<uint32_t>(offset), v = static_cast<uint32_t>(value);
      if (log_) log_->add("dce w " + hex(o) + " " + hex(v));
      for (uint32_t i = 0; i < 8; ++i) {
        if (o == layout_.ie + 4 * i) ie_[i] = v;
        if (o == layout_.sm + 0x8000 * i + 4) full_ie_[i] = v;
        if (o == layout_.sm + 0x8000 * i) raise |= mailbox_written(i, v);
      }
      if (o == layout_.ss + 4) {
        (void)ss();
        ss0_ |= v;
        if ((v & (1u << 31)) && !(ss0_ & 1)) {
          if (abort_on_request) raise |= interrupt_word(0, 1u << 19);
          else if (boot_on_request) {
            ss0_ |= 1;
            raise |= interrupt_word(0, 1u << 23);
          }
        }
      }
      if (o == layout_.ss + 8) {
        (void)ss();
        ss0_ &= ~v;
      }
    }
    if (raise) raise_line();
  }
  void set_dead(bool dead) {
    std::lock_guard<std::mutex> guard(mutex_);
    dead_ = dead;
  }
  void reboot() {   // the firmware restarts (SC7): every channel and the boot lock gone
    std::lock_guard<std::mutex> guard(mutex_);
    for (End& e : ends_) e = End();
    locked = channel_init = rm_bootstrapped = false;
    for (uint32_t& m : sm_) m = 0;
    pending_words_.clear();
  }

 private:
  static constexpr uint32_t kFrom[3] = {4, 0, 2}, kTo[3] = {5, 1, 3};

  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof(text), "0x%x", v);
    return text;
  }

  // One firmware-side IVC endpoint (5.8): `rx` the queue the firmware reads (the CPU's transmit queue), `tx` the one it writes.
  struct End {
    bool valid = false;
    uint8_t* rx = nullptr;
    uint8_t* tx = nullptr;
    uint32_t frame = 0, frames = 0, tx_pos = 0, rx_pos = 0;
    // The header words and frame lengths are shared with the driver's NvTegraIvc on another thread: acquire loads and release stores, as the
    // firmware's own accesses are ordered by its barriers (the words are 4-byte aligned: the queue is 64-byte aligned, frames a multiple of 4).
    static uint32_t get(const uint8_t* q, uint32_t off) { return __atomic_load_n(reinterpret_cast<const uint32_t*>(q + off), __ATOMIC_ACQUIRE); }
    static void put(uint8_t* q, uint32_t off, uint32_t v) { __atomic_store_n(reinterpret_cast<uint32_t*>(q + off), v, __ATOMIC_RELEASE); }
    uint32_t state() const { return get(tx, 4); }
    void set_state(uint32_t s) { put(tx, 4, s); }
    // The firmware's half of the handshake.
    bool notified() {
      const uint32_t peer = get(rx, 4), own = state();
      if (peer == 1 || (own == 1 && peer == 2)) {
        put(tx, 0, 0);
        put(rx, 64, 0);
        tx_pos = rx_pos = 0;
        set_state(peer == 1 ? 2 : 0);
        return true;
      }
      if (own == 2) {
        set_state(0);
        return true;
      }
      return false;
    }
    bool read(std::vector<uint8_t>* out) {
      if (state() != 0) return false;
      const uint32_t ready = get(rx, 0) - get(rx, 64);
      if (ready == 0 || ready > frames) return false;
      const uint8_t* f = rx + 128 + rx_pos * frame;
      const uint32_t len = get(f, 0);
      if (len > frame - 4) return false;
      out->assign(f + 4, f + 4 + len);
      put(rx, 64, get(rx, 64) + 1);
      rx_pos = (rx_pos + 1) % frames;
      return true;
    }
    bool write(const std::vector<uint8_t>& message) {
      if (state() != 0 || message.size() > frame - 4) return false;
      if (get(tx, 0) - get(tx, 64) >= frames) return false;
      uint8_t* f = tx + 128 + tx_pos * frame;
      put(f, 0, static_cast<uint32_t>(message.size()));
      if (!message.empty()) std::memcpy(f + 4, message.data(), message.size());
      put(tx, 0, get(tx, 0) + 1);
      tx_pos = (tx_pos + 1) % frames;
      return true;
    }
  };
  static uint32_t peer_state(const End& e) { return End::get(e.rx, 4); }

  static std::vector<uint8_t> header(uint32_t function, uint32_t sequence, uint32_t payload_bytes, uint32_t result = 0) {
    std::vector<uint8_t> h(32, 0);
    const uint32_t words[8] = {0x03000000, 0x43505256, 32 + payload_bytes, function, result, 0, sequence, 0};
    std::memcpy(h.data(), words, 32);
    return h;
  }

  void raise_line() {
    if (lines) lines->raise(line);
  }

  // A word into a "from" mailbox: now if it is free, else after the CPU released it. True: raise the line.
  bool deliver(uint32_t mailbox, uint32_t word) {
    if (sm_[mailbox] & (1u << 31)) {
      if (mailbox == 7) pending_words_.push_back(word);   // (doorbells merge)
      return false;
    }
    sm_[mailbox] = word | (1u << 31);
    return (ie_[1] >> (8 + mailbox)) & 1;
  }
  bool interrupt_word(uint32_t type, uint32_t status) { return deliver(7, (1u << 31) | (type << 27) | (status & 0xFFFFFF)); }

  bool mailbox_written(uint32_t mailbox, uint32_t value) {
    sm_[mailbox] = value;
    if (mailbox == 0 || mailbox == 2 || mailbox == 4 || mailbox == 7) {
      // The CPU released a "from" mailbox.
      if (value == 0 && mailbox == 7 && !pending_words_.empty()) {
        const uint32_t next = pending_words_.front();
        pending_words_.pop_front();
        return deliver(7, next);
      }
      return false;
    }
    if (!(value & (1u << 31))) return false;
    if (never_take_mailbox) return false;
    sm_[mailbox] = 0;   // taken
    if (mailbox == 6) return boot_command(value);
    const uint32_t channel = mailbox == 5 ? 0 : mailbox == 1 ? 1 : 2;
    return doorbell(channel);
  }

  bool boot_command(uint32_t word) {
    boot_commands.push_back(word);
    const uint32_t command = (word >> 27) & 0xF, parameter = word & 0xFFFFF;
    const bool high = word & (1u << 25), write_queue_flag = word & (1u << 24);
    if (locked) return interrupt_word(1, (1u << 23) | 6);
    if (command == refuse_boot_command) return interrupt_word(1, (1u << 23) | 1);
    uint32_t reply = 0;
    auto set_part = [&](uint64_t& target) {
      if (high) target = (target & 0xFFFFF) | (uint64_t{parameter} << 20);
      else target = (target & ~uint64_t{0xFFFFF}) | parameter;
    };
    switch (command) {
      case 0: reply = boot_version; break;
      case 1: stream_id = parameter; break;
      case 2:
        channel_init = true;
        open_end(0, read_queue, write_queue, fsize, nframes);
        break;
      case 3: set_part(write_queue_flag ? write_queue : read_queue); break;
      case 4: reply = firmware_frame_bytes; break;
      case 5: nframes = parameter; break;
      case 7: locked = true; break;
      case 8: set_part(ast_length); break;
      case 9: set_part(ast_iova); break;
      case 0xA: fsize = parameter; break;
      default: return interrupt_word(1, (1u << 23) | 2);
    }
    return interrupt_word(1, reply);
  }

  void open_end(uint32_t channel, uint64_t read_iova, uint64_t write_iova, uint32_t frame, uint32_t frames) {
    End e;
    e.valid = read_iova != 0 && write_iova != 0 && frame != 0 && frames != 0;
    e.rx = reinterpret_cast<uint8_t*>(read_iova);
    e.tx = reinterpret_cast<uint8_t*>(write_iova);
    e.frame = frame;
    e.frames = frames;
    ends_[channel] = e;
  }

  bool doorbell(uint32_t channel) {
    End& e = ends_[channel];
    if (!e.valid) return false;
    bool raise = false;
    if (e.notified()) raise |= deliver(kFrom[channel], 1u << 31);
    if (channel == 1 && !deferred_reply_.empty() && e.write(deferred_reply_)) {
      deferred_reply_.clear();
      raise |= deliver(0, 1u << 31);
    }
    std::vector<uint8_t> message;
    while (e.read(&message)) {
      std::vector<uint8_t> reply;
      if (channel == 0) {
        if (!admin(message, &reply)) continue;
      } else if (channel == 1) {
        if (!rm(message, &reply)) continue;
      } else {
        continue;   // (the CPU sends nothing on the notify channel)
      }
      if (e.write(reply)) raise |= deliver(kFrom[channel], 1u << 31);
    }
    return raise;
  }

  static uint32_t u32(const std::vector<uint8_t>& m, size_t off) {
    uint32_t v = 0;
    if (off + 4 <= m.size()) std::memcpy(&v, m.data() + off, 4);
    return v;
  }
  static uint64_t u64(const std::vector<uint8_t>& m, size_t off) { return u32(m, off) | uint64_t{u32(m, off + 4)} << 32; }
  static void set32(std::vector<uint8_t>& m, size_t off, uint32_t v) {
    if (m.size() < off + 4) m.resize(off + 4, 0);
    std::memcpy(m.data() + off, &v, 4);
  }

  bool admin(const std::vector<uint8_t>& message, std::vector<uint8_t>* reply) {
    if (never_answer_admin) return false;
    const uint32_t command = u32(message, 0);
    admin_commands.push_back(command);
    reply->assign(16, 0);
    if (command == fail_admin_command) {
      set32(*reply, 0, 0x10);
      return true;
    }
    switch (command) {
      case 0x00: set32(*reply, 8, admin_version); break;
      case 0x07: {
        const uint32_t type = u32(message, 8), frame = u32(message, 32), frames = u32(message, 36);
        const uint64_t rd = u64(message, 16), wr = u64(message, 24);
        const bool rm_shape = type == 1 && frame == 4096 && frames == 1, notify_shape = type == 3 && frame == 4096 && frames == 4;
        if (!rm_shape && !notify_shape) {
          set32(*reply, 0, 1);
          break;
        }
        open_end(type == 1 ? 1 : 2, rd, wr, frame, frames);
        break;
      }
      case 0x0A:
        log_flags = u32(message, 8);
        log_iova = u64(message, 16);
        log_size = u32(message, 24);
        log_level = u32(message, 28);
        log_sid = u32(message, 32);
        break;
      case 0x15: rm_bootstrapped = true; break;
      default: set32(*reply, 0, 0x11); break;
    }
    return true;
  }

  bool rm(const std::vector<uint8_t>& message, std::vector<uint8_t>* reply) {
    if (never_answer_rm) return false;
    Rpc call;
    call.function = u32(message, 12);
    call.sequence = u32(message, 24);
    if (message.size() < 32 || u32(message, 4) != 0x43505256 || u32(message, 0) != 0x03000000 || u32(message, 8) != message.size()) {
      call.function = 0xDEAD;
      rpcs.push_back(call);
      return false;
    }
    call.payload.assign(message.begin() + 32, message.end());
    rpcs.push_back(call);
    std::vector<uint8_t> p = call.payload;
    switch (call.function) {
      case 168:   // DCE_RM_INIT
        if (p.size() == 24 && p[0]) set32(p, 4, 0xC1E00000);
        break;
      case 76: {   // GSP_RM_CONTROL
        const uint32_t command = u32(p, 8);
        if (command == fail_control) set32(p, 12, 0x1F);
        else if (command == 0x13E && p.size() >= 24 + 1032) {
          std::memset(p.data() + 24, 0, 256);
          std::memcpy(p.data() + 24, build.data(), build.size() < 256 ? build.size() : 256);
        }
        break;
      }
      case 103:   // GSP_RM_ALLOC
        if (u32(p, 12) == fail_alloc_class) set32(p, 16, 0x1F);
        break;
      case 10: break;   // FREE
      default: break;
    }
    if (wrong_sequence_once) {
      wrong_sequence_once = false;
      std::vector<uint8_t> stray = header(call.function, call.sequence + 100, static_cast<uint32_t>(p.size()), rpc_result);
      stray.insert(stray.end(), p.begin(), p.end());
      // The stray reply goes first, the real one is queued behind it (the RM channel has one frame: the real one is sent when the CPU frees it).
      deferred_reply_ = header(call.function, call.sequence, static_cast<uint32_t>(p.size()), rpc_result);
      deferred_reply_.insert(deferred_reply_.end(), p.begin(), p.end());
      *reply = stray;
      return true;
    }
    *reply = header(call.function, call.sequence, static_cast<uint32_t>(p.size()), rpc_result);
    reply->insert(reply->end(), p.begin(), p.end());
    return true;
  }

 private:
  Layout layout_;
  EventLog* log_;
  std::mutex mutex_;
  bool dead_ = false;
  uint32_t ie_[8] = {}, sm_[8] = {}, full_ie_[8] = {}, ss0_ = 0;
  std::deque<uint32_t> pending_words_;
  End ends_[3];
  std::vector<uint8_t> deferred_reply_;

 public:
  // SS0 as the firmware left it before the CPU looked: boot complete or not (`booted`, read at the first access).
  uint32_t ss() {
    if (!ss_init_) {
      ss_init_ = true;
      ss0_ = booted ? 1 : 0;
    }
    return ss0_;
  }
  bool ss_init_ = false;
};

}  // namespace drivertest
