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

// A model of the AGX GPU coprocessor as the OS sees it through the `asc` window: the CPU_CONTROL run bit, the asc-mailbox-v4 FIFOs, and the
// RTKit firmware side of the management protocol and the system endpoints (docs/Hardware/Apple/Agx.md 5.1, 6.1, 6.2, 15.3). Written from
// the document, not from the driver: it checks what the AP sends against the protocol and answers as the document says the coprocessor does.
//
// Assumptions of this model (the document leaves them open; each is a switch or a stated choice):
//  1. The coprocessor sends HELLO when the AP sets CPU_CONTROL.RUN (the bootloader left it waiting for a handshake). `hello_on_run`.
//  2. It announces its endpoints in one EPMAP message per base of 32 endpoints that holds any, lowest base first, the last with bit 51,
//     and waits for each reply before the next.
//  3. It asks for its buffers (crash log, syslog, I/O report, OS log) when the endpoint is started, with IOVA 0 unless `iova_for` says
//     otherwise, and sends the syslog INIT after the syslog buffer reply.
//  4. It reports IOP power ON once every system endpoint it announced has been started (`iop_ack_state` changes the state reported).
//  5. A power request is acknowledged at once with the requested state (`ap_ack_state` / `iop_ack_state_later` override it).
//  6. It consumes an AP message the moment SEND1 is written unless `stall_sends` (then the A2I FIFO fills up to `a2i_capacity`).
//  7. Reading I2A_RECV1 pops the receive FIFO; it carries bookkeeping bits above bit 31 that a driver must ignore.
#pragma once
#include <stdint.h>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

namespace drivertest {

struct FakeAgxAscOptions {
  uint32_t min_version = 11, max_version = 12;
  std::vector<uint8_t> endpoints = {0, 1, 2, 3, 4, 8, 0x20, 0x21};
  uint32_t crash_pages = 4, syslog_pages = 2, ioreport_pages = 1, oslog_bytes = 0x3000;
  uint32_t syslog_entries = 8, syslog_message_bytes = 0x60;
  bool hello_on_run = true;
  bool never_iop_ack = false, never_ap_ack = false;
  uint32_t iop_ack_state = 0x20;            // what the boot-time IOP acknowledgement reports
  int64_t ap_ack_state = -1;                // -1: the requested state
  int64_t iop_ack_state_later = -1;         // for later IOP requests; -1: the requested state
  bool stall_sends = false;
  uint32_t a2i_capacity = 4;
  std::map<uint8_t, uint64_t> iova_for;     // endpoint -> the IOVA its buffer request names (0: none)
};

class FakeAgxAsc final : public hardware::driver::IRegisterSpace {
 public:
  using Options = FakeAgxAscOptions;
  struct Sent {
    uint8_t endpoint;
    uint64_t payload;
  };

  explicit FakeAgxAsc(Options options = {}) : options_(std::move(options)) {}

  // --- what the test drives
  // Translates a buffer IOVA the AP answered with into memory the model can write (the test's host knows the mapping).
  std::function<uint8_t*(uint64_t iova, uint64_t bytes)> resolve;
  // The application firmware behind endpoints 0x20 and above (FakeAgxFirmware.hpp): sees each message the AP sends there and may answer.
  std::function<void(const Sent& message, std::vector<Sent>& replies)> on_application;
  void emit(uint8_t endpoint, uint64_t payload) {
    std::lock_guard<std::mutex> guard(mutex_);
    inbound_.push_back({endpoint, payload});
  }
  // Writes one syslog entry into the syslog buffer and sends LOG for it. False when there is no buffer yet.
  bool emit_syslog(uint32_t index, const std::string& context, const std::string& text) {
    uint64_t iova = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      iova = buffer_iova_[2];
    }
    if (!iova || !resolve) return false;
    const uint64_t entry_bytes = 0x20 + options_.syslog_message_bytes;
    if (index < options_.syslog_entries) {
      uint8_t* entry = resolve(iova + index * entry_bytes, entry_bytes);
      if (!entry) return false;
      for (uint64_t i = 0; i < entry_bytes; ++i) entry[i] = 0;
      for (size_t i = 0; i < context.size() && i < 24; ++i) entry[8 + i] = uint8_t(context[i]);
      for (size_t i = 0; i < text.size() && i < options_.syslog_message_bytes; ++i) entry[0x20 + i] = uint8_t(text[i]);
    }
    emit(2, (uint64_t{5} << 52) | (index & 0xFF));
    return true;
  }
  // The coprocessor crashes: a second type-1 message on the crash-log endpoint, after writing `log` into its buffer.
  void crash(const std::string& log) {
    uint64_t iova = 0;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      iova = buffer_iova_[1];
    }
    if (iova && resolve) {
      uint8_t* buffer = resolve(iova, log.size());
      if (buffer) for (size_t i = 0; i < log.size(); ++i) buffer[i] = uint8_t(log[i]);
    }
    emit(1, (uint64_t{1} << 52) | (uint64_t{options_.crash_pages} << 44));
  }
  // Lets a stalled FIFO drain (the coprocessor processes what is queued).
  void unstall() {
    std::lock_guard<std::mutex> guard(mutex_);
    options_.stall_sends = false;
    while (!a2i_.empty()) {
      const Sent message = a2i_.front();
      a2i_.pop_front();
      process(message);
    }
  }

  // --- what the test checks
  std::vector<Sent> received() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return received_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  uint32_t version() const { std::lock_guard<std::mutex> guard(mutex_); return version_; }
  bool started(uint8_t endpoint) const { std::lock_guard<std::mutex> guard(mutex_); return started_.count(endpoint) != 0; }
  bool stopped(uint8_t endpoint) const { std::lock_guard<std::mutex> guard(mutex_); return stopped_.count(endpoint) != 0; }
  uint64_t buffer_iova(uint8_t endpoint) const { std::lock_guard<std::mutex> guard(mutex_); auto f = buffer_iova_.find(endpoint); return f == buffer_iova_.end() ? 0 : f->second; }
  uint64_t buffer_bytes(uint8_t endpoint) const { std::lock_guard<std::mutex> guard(mutex_); auto f = buffer_bytes_.find(endpoint); return f == buffer_bytes_.end() ? 0 : f->second; }
  std::vector<uint32_t> syslog_acks() const { std::lock_guard<std::mutex> guard(mutex_); return syslog_acks_; }
  std::vector<uint64_t> ioreport_echoes() const { std::lock_guard<std::mutex> guard(mutex_); return ioreport_echoes_; }
  std::vector<Sent> application_messages() const { std::lock_guard<std::mutex> guard(mutex_); return application_; }
  uint32_t ap_state() const { std::lock_guard<std::mutex> guard(mutex_); return ap_state_; }
  uint32_t iop_state() const { std::lock_guard<std::mutex> guard(mutex_); return iop_state_; }
  bool running_bit() const { std::lock_guard<std::mutex> guard(mutex_); return (cpu_control_ & hardware::agx::reg::kAscCpuControlRun) != 0; }

  // --- hardware::driver::IRegisterSpace
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    using namespace hardware::agx::reg;
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset == kAscCpuControl && bytes == 4) return cpu_control_;
    if (offset == kMailboxBase + kA2iControl && bytes == 4) {
      return (a2i_.size() >= options_.a2i_capacity ? kControlFull : 0) | (a2i_.empty() ? kControlEmpty : 0);
    }
    if (offset == kMailboxBase + kI2aControl && bytes == 4) return (inbound_.empty() ? kControlEmpty : 0) | (inbound_.size() >= 16 ? kControlFull : 0);
    if (offset == kMailboxBase + kI2aRecv0 && bytes == 8) {
      recv0_read_ = true;
      return inbound_.empty() ? 0 : inbound_.front().payload;
    }
    if (offset == kMailboxBase + kI2aRecv1 && bytes == 8) {
      if (!recv0_read_) violations_.push_back("RECV1 read before RECV0");
      recv0_read_ = false;
      if (inbound_.empty()) {
        violations_.push_back("RECV1 read with the FIFO empty");
        return 0;
      }
      const Sent message = inbound_.front();
      inbound_.pop_front();
      const uint64_t count = inbound_.size();
      return message.endpoint | (0xABCull << 8) | ((count & 0xF) << 40) | ((count & 0x1F) << 52);
    }
    violations_.push_back("read of " + hex(offset) + " width " + std::to_string(bytes));
    return 0;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    using namespace hardware::agx::reg;
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset == kAscCpuControl && bytes == 4) {
      const bool was_running = cpu_control_ & kAscCpuControlRun;
      cpu_control_ = static_cast<uint32_t>(value);
      if ((cpu_control_ & kAscCpuControlRun) && options_.hello_on_run && !hello_sent_) {
        hello_sent_ = true;
        inbound_.push_back({0, (uint64_t{1} << 52) | (uint64_t{options_.max_version} << 16) | options_.min_version});
      }
      (void)was_running;
      return;
    }
    if (offset == kMailboxBase + kA2iSend0 && bytes == 8) {
      send0_ = value;
      send0_written_ = true;
      return;
    }
    if (offset == kMailboxBase + kA2iSend1 && bytes == 8) {
      if (!send0_written_) violations_.push_back("SEND1 without SEND0");
      send0_written_ = false;
      if ((value >> 32) != 0) violations_.push_back("SEND1 with bits above 31");
      if (a2i_.size() >= options_.a2i_capacity) {
        violations_.push_back("send while the FIFO is full");
        return;
      }
      const Sent message{static_cast<uint8_t>(value & 0xFF), send0_};
      received_.push_back(message);
      if (options_.stall_sends) {
        a2i_.push_back(message);
        return;
      }
      process(message);
      return;
    }
    violations_.push_back("write of " + hex(offset) + " width " + std::to_string(bytes));
  }
  uint64_t length() const override { return 0x40000; }

 private:
  static std::string hex(uint64_t value) {
    char text[32];
    snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
  }
  static uint64_t take(uint64_t v, uint32_t shift, uint32_t bits) { return (v >> shift) & ((uint64_t{1} << bits) - 1); }
  bool announced(uint8_t endpoint) const {
    for (uint8_t e : options_.endpoints) if (e == endpoint) return true;
    return false;
  }
  uint32_t highest_base() const {
    uint32_t base = 0;
    for (uint8_t e : options_.endpoints) base = std::max<uint32_t>(base, e / 32);
    return base;
  }
  void send_epmap(uint32_t base) {
    uint32_t bitmap = 0;
    for (uint8_t e : options_.endpoints) if (e / 32 == base) bitmap |= 1u << (e % 32);
    const bool last = base == highest_base();
    inbound_.push_back({0, (uint64_t{8} << 52) | (last ? uint64_t{1} << 51 : 0) | (uint64_t{base} << 32) | bitmap});
  }
  void maybe_iop_ack() {
    if (iop_acked_ || options_.never_iop_ack) return;
    for (uint8_t e : {1, 2, 3, 4, 8}) if (announced(e) && !started_.count(e)) return;
    iop_acked_ = true;
    iop_state_ = options_.iop_ack_state;
    inbound_.push_back({0, (uint64_t{7} << 52) | options_.iop_ack_state});
  }
  void request_buffer(uint8_t endpoint) {
    const auto f = options_.iova_for.find(endpoint);
    const uint64_t iova = f == options_.iova_for.end() ? 0 : f->second;
    if (endpoint == 8) {
      inbound_.push_back({8, (uint64_t{1} << 56) | (uint64_t{options_.oslog_bytes} << 36) | (iova >> 12)});
      return;
    }
    const uint32_t pages = endpoint == 1 ? options_.crash_pages : endpoint == 2 ? options_.syslog_pages : options_.ioreport_pages;
    inbound_.push_back({endpoint, (uint64_t{1} << 52) | (uint64_t{pages} << 44) | iova});
  }
  void process(const Sent& message) {   // (mutex_ held)
    const uint64_t p = message.payload;
    if (message.endpoint >= 0x20) {
      if (!started_.count(message.endpoint) || stopped_.count(message.endpoint)) violations_.push_back("message to an endpoint not started");
      if (!(iop_state_ == 0x20 && ap_state_ == 0x20)) violations_.push_back("application message while not running");
      application_.push_back(message);
      if (on_application) {
        std::vector<Sent> replies;
        on_application(message, replies);   // (the model's mutex is held: the hook must not call back into this object)
        for (const Sent& reply : replies) inbound_.push_back(reply);
      }
      return;
    }
    const uint32_t type = static_cast<uint32_t>(take(p, 52, 8));
    switch (message.endpoint) {
      case 0:
        switch (type) {
          case 2: {
            const uint32_t a = static_cast<uint32_t>(take(p, 0, 16)), b = static_cast<uint32_t>(take(p, 16, 16));
            if (a != b || a < options_.min_version || a > options_.max_version || a < 11 || a > 12) violations_.push_back("bad HELLO_REPLY");
            version_ = a;
            send_epmap(0);
            return;
          }
          case 8: {
            const uint32_t base = static_cast<uint32_t>(take(p, 32, 3));
            const bool last = base == highest_base();
            if (last ? !take(p, 51, 1) : (take(p, 51, 1) || !take(p, 0, 1))) violations_.push_back("bad EPMAP_REPLY flags");
            if (!last) send_epmap(base + 1);
            return;
          }
          case 5: {
            const uint8_t endpoint = static_cast<uint8_t>(take(p, 32, 8));
            const uint32_t flag = static_cast<uint32_t>(take(p, 0, 2));
            if (!announced(endpoint)) violations_.push_back("START_EP of an endpoint not announced");
            if (flag == 2) {
              if (endpoint >= 0x20 && !(iop_state_ == 0x20 && ap_state_ == 0x20)) violations_.push_back("START_EP of an application endpoint while not running");
              started_.insert(endpoint);
              stopped_.erase(endpoint);
              if (endpoint == 1 || endpoint == 2 || endpoint == 4 || endpoint == 8) request_buffer(endpoint);
              maybe_iop_ack();
            } else if (flag == 1) {
              stopped_.insert(endpoint);
            } else {
              violations_.push_back("START_EP with flag " + std::to_string(flag));
            }
            return;
          }
          case 6: {
            const uint32_t state = static_cast<uint32_t>(take(p, 0, 16));
            const uint32_t answer = options_.iop_ack_state_later >= 0 ? static_cast<uint32_t>(options_.iop_ack_state_later) : state;
            iop_state_ = answer;
            inbound_.push_back({0, (uint64_t{7} << 52) | answer});
            return;
          }
          case 0xB: {
            const uint32_t state = static_cast<uint32_t>(take(p, 0, 16));
            if (options_.never_ap_ack) return;
            const uint32_t answer = options_.ap_ack_state >= 0 ? static_cast<uint32_t>(options_.ap_ack_state) : state;
            ap_state_ = answer;
            inbound_.push_back({0, (uint64_t{0xB} << 52) | answer});
            return;
          }
          default: violations_.push_back("unknown management type " + std::to_string(type)); return;
        }
      case 1:
      case 4:
        if (type == 1) {
          buffer_iova_[message.endpoint] = take(p, 0, 44);
          buffer_bytes_[message.endpoint] = take(p, 44, 8) * 4096;
          return;
        }
        if (message.endpoint == 4 && (type == 8 || type == 0xC)) {
          ioreport_echoes_.push_back(p);
          return;
        }
        violations_.push_back("unexpected message on endpoint " + std::to_string(message.endpoint));
        return;
      case 2:
        if (type == 1) {
          buffer_iova_[2] = take(p, 0, 44);
          buffer_bytes_[2] = take(p, 44, 8) * 4096;
          inbound_.push_back({2, (uint64_t{8} << 52) | (uint64_t{options_.syslog_message_bytes} << 24) | options_.syslog_entries});
          return;
        }
        if (type == 5) {
          syslog_acks_.push_back(static_cast<uint32_t>(take(p, 0, 8)));
          return;
        }
        violations_.push_back("unexpected syslog message");
        return;
      case 8:
        if (take(p, 56, 8) == 1) {
          buffer_iova_[8] = take(p, 0, 36) << 12;
          buffer_bytes_[8] = take(p, 36, 20);
          return;
        }
        violations_.push_back("unexpected OS log message");
        return;
      default: violations_.push_back("message to system endpoint " + std::to_string(message.endpoint)); return;
    }
  }

  mutable std::mutex mutex_;
  Options options_;
  uint32_t cpu_control_ = 0;
  bool hello_sent_ = false, iop_acked_ = false;
  bool recv0_read_ = false, send0_written_ = false;
  uint64_t send0_ = 0;
  uint32_t version_ = 0, iop_state_ = 0, ap_state_ = 0;
  std::deque<Sent> inbound_, a2i_;
  std::vector<Sent> received_, application_;
  std::set<uint8_t> started_, stopped_;
  std::map<uint8_t, uint64_t> buffer_iova_, buffer_bytes_;
  std::vector<uint32_t> syslog_acks_;
  std::vector<uint64_t> ioreport_echoes_;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
