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

// The ASC run control and the asc-mailbox-v4 (Agx.md 5.1, 6.1) against a register model: exact write orders, the full-FIFO wait and its
// 500 ms timeout, draining, and senders on several threads.
#include <stdio.h>
#include <deque>
#include <set>
#include <mutex>
#include <thread>
#include <vector>
#include <atomic>
#include <chrono>
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxMailbox.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kA2iControl = reg::kMailboxBase + reg::kA2iControl, kI2aControl = reg::kMailboxBase + reg::kI2aControl;
constexpr uint64_t kSend0 = reg::kMailboxBase + reg::kA2iSend0, kSend1 = reg::kMailboxBase + reg::kA2iSend1;
constexpr uint64_t kRecv0 = reg::kMailboxBase + reg::kI2aRecv0, kRecv1 = reg::kMailboxBase + reg::kI2aRecv1;

struct Asc {
  RegisterModel model{"asc", 0x40000, nullptr, true};
  std::mutex lock;
  std::deque<std::pair<uint64_t, uint64_t>> inbound;   // (word 0, word 1) waiting for the AP
  Asc() {
    model.define(reg::kAscCpuControl);
    model.define(kA2iControl).read_only().reset_value(reg::kControlEmpty);
    model.define(kI2aControl).read_only().on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(lock);
      return inbound.empty() ? reg::kControlEmpty : 0;
    });
    model.define(kSend0).width(8);
    model.define(kSend1).width(8);
    model.define(kRecv0).width(8).read_only().on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(lock);
      return inbound.empty() ? 0 : inbound.front().first;
    });
    model.define(kRecv1).width(8).read_only().on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(lock);
      if (inbound.empty()) return 0;
      const uint64_t word = inbound.front().second;
      inbound.pop_front();
      return word;
    });
  }
  void push(uint64_t payload, uint64_t word1) {
    std::lock_guard<std::mutex> guard(lock);
    inbound.emplace_back(payload, word1);
  }
};

void test_run_control() {
  Asc asc;
  FakeDriverTime time;
  AgxMailbox mailbox(asc.model, time);
  CHECK(mailbox.valid());
  asc.model.poke(reg::kAscCpuControl, 0x3);
  CHECK(!mailbox.coprocessor_running());
  mailbox.start_coprocessor();
  CHECK(asc.model.wrote_exactly({{reg::kAscCpuControl, 0x13}}));   // read-modify-write: the other bits stay
  CHECK(mailbox.coprocessor_running());
  mailbox.start_coprocessor();   // harmless again
  CHECK(asc.model.peek(reg::kAscCpuControl) == 0x13);

  RegisterModel small("small", 0x8000);
  AgxMailbox too_small(small, time);
  CHECK(!too_small.valid());
}

void test_send() {
  Asc asc;
  FakeDriverTime time;
  AgxMailbox mailbox(asc.model, time);
  CHECK(mailbox.send({0x0020000000000000ull | 0x1234, 0x21}) == Status::Ok);
  CHECK(asc.model.wrote_exactly({{kSend0, 0x0020000000001234ull}, {kSend1, 0x21}}));
  CHECK(time.total_delay_us() == 0 && mailbox.messages_sent() == 1);

  // FULL for three reads: polled every 100 us, then sent.
  asc.model.clear_log();
  asc.model.define(kA2iControl).script({reg::kControlFull, reg::kControlFull, reg::kControlFull});
  CHECK(mailbox.send({7, 0}) == Status::Ok);
  CHECK(time.total_delay_us() == 300 && asc.model.wrote_exactly({{kSend0, 7}, {kSend1, 0}}));
  CHECK(asc.model.read_count(kA2iControl) == 4);

  // Always full: TimedOut after 500 ms and nothing written.
  asc.model.clear_log();
  asc.model.poke(kA2iControl, reg::kControlFull);
  const uint64_t before = time.total_delay_us();
  CHECK(mailbox.send({9, 0x20}) == Status::TimedOut);
  CHECK(time.total_delay_us() - before >= AgxMailbox::kSendTimeoutUs && time.total_delay_us() - before <= AgxMailbox::kSendTimeoutUs + 100);
  CHECK(asc.model.writes().empty() && mailbox.messages_sent() == 2);
  CHECK(asc.model.violations().empty());
}

void test_receive() {
  Asc asc;
  FakeDriverTime time;
  AgxMailbox mailbox(asc.model, time);
  MailboxMessage message;
  CHECK(!mailbox.has_message() && !mailbox.receive(&message));
  CHECK(asc.model.read_count(kRecv0) == 0);   // nothing read while EMPTY
  // Word 1 carries FIFO bookkeeping above bit 31 and junk in bits 31..8: only the low 8 bits are the endpoint.
  asc.push(0x1111, 0x0000'0F23'0000'0020ull | (0x5Aull << 8));
  asc.push(0x2222, 0x0000'0000'0000'0001ull);
  CHECK(mailbox.has_message());
  CHECK(mailbox.receive(&message) && message.payload == 0x1111 && message.endpoint == 0x20);
  CHECK(mailbox.receive(&message) && message.payload == 0x2222 && message.endpoint == 0x01);
  CHECK(!mailbox.receive(&message) && mailbox.messages_received() == 2);
  // RECV0 is read before RECV1 every time (RECV1 pops the FIFO).
  std::vector<RegisterModel::Access> accesses = asc.model.accesses();
  int last = -1;
  bool ordered = true;
  for (const auto& access : accesses) {
    if (access.offset == kRecv0) ordered &= last != 0, last = 0;
    if (access.offset == kRecv1) ordered &= last == 0, last = 1;
  }
  CHECK(ordered && asc.model.writes().empty() && asc.model.violations().empty());
}

void test_threads() {
  Asc asc;
  FakeDriverTime time;
  AgxMailbox mailbox(asc.model, time);
  // A FIFO that is full every other read, so senders wait and contend.
  uint32_t reads = 0;
  asc.model.define(kA2iControl).on_read([&](uint64_t) -> uint64_t { return (__atomic_fetch_add(&reads, 1, __ATOMIC_RELAXED) & 1) ? reg::kControlFull : 0; });
  constexpr int kThreads = 4, kEach = 200;
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kEach; ++i) CHECK(mailbox.send({(uint64_t(t) << 32) | uint64_t(i), uint8_t(0x20 + t)}) == Status::Ok);
    });
  }
  for (auto& thread : threads) thread.join();
  // Every SEND0 is followed by the SEND1 of the same message: senders never interleave.
  const auto writes = asc.model.writes();
  CHECK(writes.size() == kThreads * kEach * 2);
  int next[kThreads] = {};
  bool paired = true;
  for (size_t i = 0; i + 1 < writes.size(); i += 2) {
    paired &= writes[i].offset == kSend0 && writes[i + 1].offset == kSend1;
    const int t = static_cast<int>(writes[i].value >> 32);
    paired &= t >= 0 && t < kThreads && writes[i + 1].value == uint64_t(0x20 + t) && (writes[i].value & 0xFFFFFFFF) == uint64_t(next[t]);
    if (t >= 0 && t < kThreads) ++next[t];
  }
  CHECK(paired && mailbox.messages_sent() == kThreads * kEach);
}

// The interrupt routine empties the FIFO into the ring; a full ring leaves the rest in the FIFO; receive() then takes only from the ring.
void test_interrupt_ring() {
  Asc asc;
  FakeDriverTime time;
  AgxMailbox mailbox(asc.model, time);
  CHECK(!mailbox.drain_from_interrupt());   // nothing there: not ours
  mailbox.set_interrupt_driven(true);
  const uint32_t total = AgxMailbox::kRingEntries + 6;
  for (uint32_t i = 0; i < total; ++i) asc.push(i, 0x20);
  CHECK(mailbox.drain_from_interrupt());
  CHECK(mailbox.ring_full_events() == 1 && asc.inbound.size() == 6);
  MailboxMessage message;
  for (uint32_t i = 0; i < AgxMailbox::kRingEntries; ++i) CHECK(mailbox.receive(&message) && message.payload == i && message.endpoint == 0x20);
  CHECK(!mailbox.receive(&message));        // the FIFO is the routine's: receive() does not read it
  CHECK(asc.inbound.size() == 6);
  CHECK(mailbox.drain_from_interrupt());    // the level line fires again
  for (uint32_t i = AgxMailbox::kRingEntries; i < total; ++i) CHECK(mailbox.receive(&message) && message.payload == i);
  CHECK(asc.inbound.empty() && mailbox.messages_received() == total);
  // Interrupt-driven off: the FIFO is read directly again, after whatever is still in the ring.
  asc.push(0x99, 0x21);
  CHECK(mailbox.drain_from_interrupt());
  asc.push(0x9A, 0x21);
  mailbox.set_interrupt_driven(false);
  CHECK(mailbox.receive(&message) && message.payload == 0x99);
  CHECK(mailbox.receive(&message) && message.payload == 0x9A);
  CHECK(asc.model.violations().empty());
}

struct Dispatcher {
  AgxMailbox* mailbox = nullptr;
  std::mutex lock;
  std::vector<uint64_t> got;
  std::atomic<int> runs{0};
  static void run(void* context) {
    Dispatcher* self = static_cast<Dispatcher*>(context);
    ++self->runs;
    MailboxMessage message;
    while (self->mailbox->receive(&message)) {
      std::lock_guard<std::mutex> guard(self->lock);
      self->got.push_back(message.payload);
    }
  }
  size_t count() {
    std::lock_guard<std::mutex> guard(lock);
    return got.size();
  }
  bool wait_for(size_t n) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (count() < n && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return count() >= n;
  }
};

// recv-not-empty attached: the routine drains, the thread half dispatches.
void test_interrupt_attached() {
  Asc asc;
  FakeDriverTime time;
  FakeInterruptLines lines;
  AgxMailbox mailbox(asc.model, time);
  Dispatcher dispatcher;
  dispatcher.mailbox = &mailbox;
  hardware::driver::PlatformInterrupt line;
  line.number = 578;
  // A message already waiting before the line is attached: the level line is asserted, so it fires as soon as it is attached.
  asc.push(0x10, 0x20);
  {
    AgxMailboxInterrupts interrupts(mailbox, time);
    interrupts.start(&lines, &line, &Dispatcher::run, &dispatcher);
    CHECK(interrupts.attached() && interrupts.threaded() && lines.attached(578) == 1);
    CHECK(mailbox.interrupt_driven());
    CHECK(lines.raise(578));
    CHECK(dispatcher.wait_for(1));
    CHECK(!lines.raise(578) && lines.unhandled(578) == 1);   // an empty FIFO: not this mailbox's
    for (uint64_t i = 1; i <= 100; ++i) {
      asc.push(0x10 + i, 0x20);
      if (i % 7 == 0) CHECK(lines.raise(578));
    }
    CHECK(lines.raise(578));
    CHECK(asc.inbound.empty());   // the routine emptied the FIFO: the level line is low again
    CHECK(dispatcher.wait_for(101));
    // Several cores raising while the thread drains.
    std::vector<std::thread> raisers;
    for (int t = 0; t < 3; ++t) {
      raisers.emplace_back([&, t] {
        for (int i = 0; i < 200; ++i) {
          asc.push(0x1000 + t * 1000 + i, 0x20);
          (void)lines.raise(578);
        }
      });
    }
    for (auto& r : raisers) r.join();
    (void)lines.raise(578);
    CHECK(dispatcher.wait_for(701));
  }
  // stop(): detached, the FIFO given back to receive().
  CHECK(lines.attached(578) == 0 && !mailbox.interrupt_driven());
  std::set<uint64_t> unique(dispatcher.got.begin(), dispatcher.got.end());
  CHECK(unique.size() == 701 && dispatcher.got.size() == 701);
}

// No interrupt delivery: the owner's wait loop polls, the thread half still dispatches.
void test_interrupt_refused() {
  Asc asc;
  FakeDriverTime time;
  FakeInterruptLines lines;
  lines.refuse_attach = true;
  AgxMailbox mailbox(asc.model, time);
  Dispatcher dispatcher;
  dispatcher.mailbox = &mailbox;
  hardware::driver::PlatformInterrupt line;
  line.number = 578;
  AgxMailboxInterrupts interrupts(mailbox, time);
  interrupts.start(&lines, &line, &Dispatcher::run, &dispatcher);
  CHECK(!interrupts.attached() && !mailbox.interrupt_driven());
  interrupts.poll();
  asc.push(0x55, 0x20);
  asc.push(0x56, 0x20);
  interrupts.poll();
  CHECK(dispatcher.wait_for(2));
  // Without a line at all (the binding named none) it is the same.
  AgxMailboxInterrupts no_line(mailbox, time);
  interrupts.stop();
  no_line.start(&lines, nullptr, &Dispatcher::run, &dispatcher);
  asc.push(0x57, 0x20);
  no_line.poll();
  CHECK(dispatcher.wait_for(3) && !no_line.attached());
}

}  // namespace

int main() {
  test_run_control();
  test_send();
  test_receive();
  test_threads();
  test_interrupt_ring();
  test_interrupt_attached();
  test_interrupt_refused();
  if (g_failed) {
    printf("AgxMailboxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxMailboxTest: all passed\n");
  return 0;
}
